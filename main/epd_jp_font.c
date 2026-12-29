#include "epd_jp_font.h"

#include <stdlib.h>
#include <string.h>

#ifndef EPDF_HOST_TEST
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#define FONT_LOGI(fmt, ...) ESP_LOGI(TAG, fmt, ##__VA_ARGS__)
#define FONT_LOGW(fmt, ...) ESP_LOGW(TAG, fmt, ##__VA_ARGS__)
#define FONT_LOGE(fmt, ...) ESP_LOGE(TAG, fmt, ##__VA_ARGS__)
#else
#include <stdio.h>
#define FONT_LOGI(fmt, ...) ((void)0)
#define FONT_LOGW(fmt, ...) fprintf(stderr, "[epd_jp_font WARN] " fmt "\n", ##__VA_ARGS__)
#define FONT_LOGE(fmt, ...) fprintf(stderr, "[epd_jp_font ERR ] " fmt "\n", ##__VA_ARGS__)
#endif

#ifndef EPDF_HOST_TEST
static const char *TAG = "epd_jp_font";
#endif

#define MAX_JP_FONTS            16

/*
 * L1 Cache (Internal SRAM): Direct-indexed O(1) hot table for active typing/UI font
 *   0..94    : ASCII 0x0020..0x007E (95)
 *   95..158  : CJK Symbols & Punctuation 0x3000..0x303F (64)
 *   159..254 : Hiragana 0x3040..0x309F (96)
 *   255..350 : Katakana 0x30A0..0x30FF (96)
 */
#define L1_ASCII_COUNT          95
#define L1_PUNCT_COUNT          64
#define L1_HIRA_COUNT           96
#define L1_KATA_COUNT           96
#define L1_TOTAL_SLOTS          (L1_ASCII_COUNT + L1_PUNCT_COUNT + L1_HIRA_COUNT + L1_KATA_COUNT) /* 351 */
#define L1_ARENA_BYTES          (32 * 1024) /* 32 KB in internal SRAM */

/*
 * L2 Cache (PSRAM): Direct-mapped / 2-way associative hash cache for Kanji & secondary fonts
 */
#define L2_CACHE_SLOTS          4096        /* Must be power of 2 */
#define L2_CACHE_MASK           (L2_CACHE_SLOTS - 1)
#define L2_ARENA_BYTES          (512 * 1024) /* 512 KB bitmap arena in PSRAM */

typedef struct __attribute__((packed)) {
    char magic[4];
    uint16_t version;
    uint16_t font_count;
} epdf_header_t;

typedef struct __attribute__((packed)) {
    char name[16];
    uint8_t line_height;
    uint8_t ascent;
    uint8_t descent;
    uint8_t reserved;
    uint32_t glyph_count;
    uint32_t glyphs_offset;
    uint32_t bitmap_offset;
    uint32_t bitmap_size;
} epdf_entry_t;

typedef struct __attribute__((packed)) {
    uint32_t codepoint;
    uint32_t bitmap_offset;
    uint8_t width;
    uint8_t height;
    int8_t x_offset;
    int8_t y_offset;
    uint8_t x_advance;
    uint8_t reserved[3];
} epdf_glyph_t;

typedef struct {
    uint8_t slot_index;
    char name[16];
    uint32_t glyph_count;
    const epdf_glyph_t *glyphs;
    const uint8_t *bitmap;
    uint32_t bitmap_size;
    epd_font_t font;
} jp_font_slot_t;

typedef struct {
    bool valid;
    epd_glyph_t glyph;
    const uint8_t *bmp_ptr; /* Points into s_l1_arena or NULL for whitespace */
} l1_entry_t;

typedef struct {
    uint32_t key;           /* (slot_index << 24) | (codepoint & 0x00FFFFFF) */
    uint8_t occupied;
    epd_glyph_t glyph;
    const uint8_t *bmp_ptr; /* Points into s_l2_arena or NULL for whitespace */
} l2_entry_t;

static const uint8_t *s_mmap_base = NULL;
static size_t s_mmap_size = 0;
#ifndef EPDF_HOST_TEST
static esp_partition_mmap_handle_t s_mmap_handle = 0;
static bool s_has_mmap_handle = false;
#endif

static jp_font_slot_t s_slots[MAX_JP_FONTS];
static size_t s_slot_count = 0;

/* L1 (Internal SRAM) state */
static int s_l1_hot_slot = -1;
static l1_entry_t *s_l1_table = NULL;
static uint8_t *s_l1_arena = NULL;
static size_t s_l1_arena_used = 0;

/* L2 (PSRAM) state */
static l2_entry_t *s_l2_table = NULL;
static uint8_t *s_l2_arena = NULL;
static size_t s_l2_arena_used = 0;
static uint32_t s_l2_entries_used = 0;

static epd_jp_font_stats_t s_stats = {0};

static void *alloc_internal(size_t sz)
{
#ifndef EPDF_HOST_TEST
    void *p = heap_caps_calloc(1, sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : calloc(1, sz);
#else
    return calloc(1, sz);
#endif
}

static void *alloc_psram(size_t sz)
{
#ifndef EPDF_HOST_TEST
    void *p = heap_caps_calloc(1, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : calloc(1, sz);
#else
    return calloc(1, sz);
#endif
}

static inline int l1_index_for_cp(uint32_t cp)
{
    if (cp >= 0x0020 && cp <= 0x007E) {
        return (int)(cp - 0x0020);
    }
    if (cp >= 0x3000 && cp <= 0x30FF) {
        return L1_ASCII_COUNT + (int)(cp - 0x3000);
    }
    return -1;
}

static inline uint32_t l2_make_key(uint8_t slot_index, uint32_t cp)
{
    return ((uint32_t)slot_index << 24) | (cp & 0x00FFFFFFU);
}

static inline uint32_t l2_hash(uint32_t key)
{
    key ^= key >> 16;
    key *= 0x7FEB352DU;
    key ^= key >> 15;
    key *= 0x846CA68BU;
    key ^= key >> 16;
    return key & L2_CACHE_MASK;
}

static inline size_t glyph_bitmap_bytes(uint8_t w, uint8_t h)
{
    return (size_t)((w + 7U) >> 3) * (size_t)h;
}

static const epdf_glyph_t *bsearch_glyph(const jp_font_slot_t *slot, uint32_t cp)
{
    if (!slot || !slot->glyphs || slot->glyph_count == 0) return NULL;
    uint32_t lo = 0;
    uint32_t hi = slot->glyph_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t mcp = slot->glyphs[mid].codepoint;
        if (mcp == cp) {
            return &slot->glyphs[mid];
        } else if (mcp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

static void fill_epd_glyph(const epdf_glyph_t *src, epd_glyph_t *dst)
{
    dst->codepoint = src->codepoint;
    dst->width = src->width;
    dst->height = src->height;
    dst->x_offset = src->x_offset;
    dst->y_offset = src->y_offset;
    dst->x_advance = src->x_advance;
    dst->bitmap_offset = 0;
}

static void l2_reset(void)
{
    if (s_l2_table) {
        memset(s_l2_table, 0, sizeof(l2_entry_t) * L2_CACHE_SLOTS);
    }
    s_l2_arena_used = 0;
    s_l2_entries_used = 0;
    s_stats.l2_resets++;
}

static const uint8_t *l2_insert(const jp_font_slot_t *slot, uint32_t cp,
                                const epdf_glyph_t *g, const uint8_t *flash_bmp)
{
    if (!s_l2_table || !s_l2_arena) return flash_bmp;

    size_t bmp_bytes = (flash_bmp != NULL) ? glyph_bitmap_bytes(g->width, g->height) : 0;
    if (bmp_bytes > L2_ARENA_BYTES) return flash_bmp;

    if (s_l2_arena_used + bmp_bytes > L2_ARENA_BYTES) {
        l2_reset();
    }

    uint32_t key = l2_make_key(slot->slot_index, cp);
    uint32_t idx = l2_hash(key);
    /* 2-way probe to reduce conflict evictions while keeping O(1) */
    uint32_t idx2 = (idx + 1U) & L2_CACHE_MASK;
    l2_entry_t *e = &s_l2_table[idx];
    if (e->occupied && e->key != key) {
        l2_entry_t *e2 = &s_l2_table[idx2];
        if (!e2->occupied || e2->key == key) {
            e = e2;
        }
    }

    const uint8_t *cached_bmp = NULL;
    if (bmp_bytes > 0) {
        uint8_t *dst = s_l2_arena + s_l2_arena_used;
        memcpy(dst, flash_bmp, bmp_bytes);
        s_l2_arena_used += bmp_bytes;
        cached_bmp = dst;
    }

    if (!e->occupied) {
        s_l2_entries_used++;
    }
    e->key = key;
    e->occupied = 1;
    fill_epd_glyph(g, &e->glyph);
    e->bmp_ptr = cached_bmp;
    return cached_bmp;
}

static bool l2_lookup(uint8_t slot_index, uint32_t cp,
                      epd_glyph_t *out_glyph, const uint8_t **out_bitmap)
{
    if (!s_l2_table) return false;
    uint32_t key = l2_make_key(slot_index, cp);
    uint32_t idx = l2_hash(key);

    for (uint32_t probe = 0; probe < 2; probe++) {
        const l2_entry_t *e = &s_l2_table[(idx + probe) & L2_CACHE_MASK];
        if (e->occupied && e->key == key) {
            if (out_glyph) *out_glyph = e->glyph;
            if (out_bitmap) *out_bitmap = e->bmp_ptr;
            return true;
        }
    }
    return false;
}

static esp_err_t init_caches(void)
{
    if (!s_l1_table) {
        s_l1_table = (l1_entry_t *)alloc_internal(sizeof(l1_entry_t) * L1_TOTAL_SLOTS);
    }
    if (!s_l1_arena) {
        s_l1_arena = (uint8_t *)alloc_internal(L1_ARENA_BYTES);
    }
    if (!s_l2_table) {
        s_l2_table = (l2_entry_t *)alloc_psram(sizeof(l2_entry_t) * L2_CACHE_SLOTS);
    }
    if (!s_l2_arena) {
        s_l2_arena = (uint8_t *)alloc_psram(L2_ARENA_BYTES);
    }

    s_l1_hot_slot = -1;
    s_l1_arena_used = 0;
    s_l2_arena_used = 0;
    s_l2_entries_used = 0;
    memset(&s_stats, 0, sizeof(s_stats));

    FONT_LOGI("Font caches ready: L1(SRAM)=%s (%uKB), L2(PSRAM)=%s (%u slots / %uKB)",
              (s_l1_table && s_l1_arena) ? "ON" : "OFF",
              (unsigned)(L1_ARENA_BYTES / 1024),
              (s_l2_table && s_l2_arena) ? "ON" : "OFF",
              (unsigned)L2_CACHE_SLOTS,
              (unsigned)(L2_ARENA_BYTES / 1024));
    return ESP_OK;
}

static esp_err_t parse_epdf_buffer(const uint8_t *base, size_t size)
{
    if (!base || size < sizeof(epdf_header_t)) {
        FONT_LOGE("EPDF buffer too small");
        return ESP_ERR_INVALID_SIZE;
    }

    const epdf_header_t *hdr = (const epdf_header_t *)base;
    if (memcmp(hdr->magic, "EPDF", 4) != 0 || hdr->version != 1) {
        FONT_LOGW("Invalid EPDF header (magic=%.4s, ver=%u); flash jp_fonts.bin",
                  hdr->magic, (unsigned)hdr->version);
        return ESP_ERR_INVALID_STATE;
    }

    uint16_t count = hdr->font_count;
    if (count > MAX_JP_FONTS) count = MAX_JP_FONTS;

    size_t entries_end = sizeof(epdf_header_t) + (size_t)count * sizeof(epdf_entry_t);
    if (entries_end > size) {
        FONT_LOGE("Corrupt EPDF entry table");
        return ESP_ERR_INVALID_SIZE;
    }

    const epdf_entry_t *entries = (const epdf_entry_t *)(base + sizeof(epdf_header_t));
    s_slot_count = 0;

    for (uint16_t i = 0; i < count; i++) {
        const epdf_entry_t *e = &entries[i];
        size_t g_bytes = (size_t)e->glyph_count * sizeof(epdf_glyph_t);
        if ((size_t)e->glyphs_offset + g_bytes > size ||
            (size_t)e->bitmap_offset + (size_t)e->bitmap_size > size) {
            FONT_LOGE("Font '%.*s' out of partition bounds", 16, e->name);
            continue;
        }

        jp_font_slot_t *slot = &s_slots[s_slot_count];
        memset(slot, 0, sizeof(*slot));
        slot->slot_index = (uint8_t)s_slot_count;
        memcpy(slot->name, e->name, 15);
        slot->name[15] = '\0';
        slot->glyph_count = e->glyph_count;
        slot->glyphs = (const epdf_glyph_t *)(base + e->glyphs_offset);
        slot->bitmap = base + e->bitmap_offset;
        slot->bitmap_size = e->bitmap_size;

        slot->font.line_height = e->line_height;
        slot->font.ascent = e->ascent;
        slot->font.descent = e->descent;
        slot->font.glyph_count = (e->glyph_count > 0xFFFFU) ? 0xFFFFU : (uint16_t)e->glyph_count;
        slot->font.glyphs = NULL;
        slot->font.bitmap = NULL;
        slot->font.ext_font = slot;

        FONT_LOGI("Loaded font[%u] '%s': %lu glyphs, %lu bitmap bytes (lh=%u)",
                  (unsigned)slot->slot_index, slot->name,
                  (unsigned long)slot->glyph_count, (unsigned long)slot->bitmap_size,
                  (unsigned)slot->font.line_height);
        s_slot_count++;
    }

    init_caches();

    /* Default hot font in SRAM L1: prefer jp_24_reg, fallback to slot 0 */
    const epd_font_t *hot = epd_jp_font_get("jp_24_reg");
    if (!hot && s_slot_count > 0) {
        hot = &s_slots[0].font;
    }
    if (hot) {
        epd_jp_font_set_hot_font(hot);
    }

    return ESP_OK;
}

esp_err_t epd_jp_font_init_from_memory(const uint8_t *base, size_t size)
{
    s_mmap_base = base;
    s_mmap_size = size;
    return parse_epdf_buffer(base, size);
}

esp_err_t epd_jp_font_init(void)
{
#ifdef EPDF_HOST_TEST
    return ESP_ERR_NOT_FOUND;
#else
    if (s_mmap_base != NULL && s_slot_count > 0) {
        return ESP_OK;
    }

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, 0x40, "fonts");
    if (!part) {
        FONT_LOGW("Partition 'fonts' not found; Japanese fonts unavailable");
        return ESP_ERR_NOT_FOUND;
    }

    if (s_mmap_base == NULL) {
        const void *ptr = NULL;
        esp_err_t err = esp_partition_mmap(part, 0, part->size,
                                           ESP_PARTITION_MMAP_DATA, &ptr, &s_mmap_handle);
        if (err != ESP_OK || !ptr) {
            FONT_LOGE("esp_partition_mmap failed: %s", esp_err_to_name(err));
            return (err != ESP_OK) ? err : ESP_FAIL;
        }
        s_mmap_base = (const uint8_t *)ptr;
        s_mmap_size = part->size;
        s_has_mmap_handle = true;
    }

    return parse_epdf_buffer(s_mmap_base, s_mmap_size);
#endif
}

void epd_jp_font_deinit(void)
{
    free(s_l1_table); s_l1_table = NULL;
    free(s_l1_arena); s_l1_arena = NULL;
    free(s_l2_table); s_l2_table = NULL;
    free(s_l2_arena); s_l2_arena = NULL;
    s_l1_hot_slot = -1;
    s_l1_arena_used = 0;
    s_l2_arena_used = 0;
    s_l2_entries_used = 0;
    s_slot_count = 0;

#ifndef EPDF_HOST_TEST
    if (s_has_mmap_handle) {
        esp_partition_munmap(s_mmap_handle);
        s_has_mmap_handle = false;
    }
#endif
    s_mmap_base = NULL;
    s_mmap_size = 0;
}

const epd_font_t *epd_jp_font_get(const char *name)
{
    if (!name) return NULL;
    for (size_t i = 0; i < s_slot_count; i++) {
        if (strcmp(s_slots[i].name, name) == 0) {
            return &s_slots[i].font;
        }
    }
    return NULL;
}

size_t epd_jp_font_count(void)
{
    return s_slot_count;
}

const char *epd_jp_font_name_at(size_t index)
{
    if (index >= s_slot_count) return NULL;
    return s_slots[index].name;
}

static void l1_preload_cp(const jp_font_slot_t *slot, uint32_t cp)
{
    int idx = l1_index_for_cp(cp);
    if (idx < 0 || idx >= L1_TOTAL_SLOTS) return;

    const epdf_glyph_t *g = bsearch_glyph(slot, cp);
    if (!g) return;

    size_t bmp_bytes = (g->width > 0 && g->height > 0) ? glyph_bitmap_bytes(g->width, g->height) : 0;
    if (bmp_bytes > 0 && (s_l1_arena_used + bmp_bytes > L1_ARENA_BYTES)) {
        return; /* L1 arena full; remaining glyphs seamlessly fall back to L2/Flash */
    }

    const uint8_t *dst_bmp = NULL;
    if (bmp_bytes > 0 && ((size_t)g->bitmap_offset + bmp_bytes <= slot->bitmap_size)) {
        uint8_t *p = s_l1_arena + s_l1_arena_used;
        memcpy(p, slot->bitmap + g->bitmap_offset, bmp_bytes);
        s_l1_arena_used += bmp_bytes;
        dst_bmp = p;
    }

    s_l1_table[idx].valid = true;
    fill_epd_glyph(g, &s_l1_table[idx].glyph);
    s_l1_table[idx].bmp_ptr = dst_bmp;
}

esp_err_t epd_jp_font_set_hot_font(const epd_font_t *font)
{
    if (!font || !font->ext_font) return ESP_ERR_INVALID_ARG;
    if (!s_l1_table || !s_l1_arena) return ESP_ERR_INVALID_STATE;

    const jp_font_slot_t *slot = (const jp_font_slot_t *)font->ext_font;
    if (s_l1_hot_slot == (int)slot->slot_index) {
        return ESP_OK;
    }

    memset(s_l1_table, 0, sizeof(l1_entry_t) * L1_TOTAL_SLOTS);
    s_l1_arena_used = 0;
    s_l1_hot_slot = (int)slot->slot_index;

    for (uint32_t cp = 0x0020; cp <= 0x007E; cp++) l1_preload_cp(slot, cp);
    for (uint32_t cp = 0x3000; cp <= 0x30FF; cp++) l1_preload_cp(slot, cp);

    FONT_LOGI("SRAM L1 hot cache loaded '%s': %u / %u bytes used",
              slot->name, (unsigned)s_l1_arena_used, (unsigned)L1_ARENA_BYTES);
    return ESP_OK;
}

bool epd_jp_font_find_glyph(const void *ext_font, uint32_t codepoint,
                            epd_glyph_t *out_glyph, const uint8_t **out_bitmap)
{
    const jp_font_slot_t *slot = (const jp_font_slot_t *)ext_font;
    if (!slot) return false;

    /* 1. Tier 1: Internal SRAM direct-indexed O(1) lookup */
    if ((int)slot->slot_index == s_l1_hot_slot && s_l1_table != NULL) {
        int l1_idx = l1_index_for_cp(codepoint);
        if (l1_idx >= 0 && s_l1_table[l1_idx].valid) {
            s_stats.l1_hits++;
            if (out_glyph) *out_glyph = s_l1_table[l1_idx].glyph;
            if (out_bitmap) *out_bitmap = s_l1_table[l1_idx].bmp_ptr;
            return true;
        }
    }

    /* 2. Tier 2: PSRAM 2-way hash cache lookup */
    if (l2_lookup(slot->slot_index, codepoint, out_glyph, out_bitmap)) {
        s_stats.l2_hits++;
        return true;
    }

    /* 3. Base Tier: Direct Flash mmap binary search */
    uint32_t resolved_cp = codepoint;
    const epdf_glyph_t *g = bsearch_glyph(slot, resolved_cp);
    if (!g && resolved_cp != '?') {
        resolved_cp = '?';
        g = bsearch_glyph(slot, resolved_cp);
    }
    if (!g) {
        s_stats.misses++;
        return false;
    }

    s_stats.flash_hits++;
    const uint8_t *flash_bmp = (g->width > 0 && g->height > 0) ? (slot->bitmap + g->bitmap_offset) : NULL;

    /* Promote Kanji / secondary font glyphs into PSRAM L2 cache */
    const uint8_t *final_bmp = l2_insert(slot, codepoint, g, flash_bmp);

    if (out_glyph) {
        fill_epd_glyph(g, out_glyph);
    }
    if (out_bitmap) {
        *out_bitmap = final_bmp;
    }
    return true;
}

void epd_jp_font_get_stats(epd_jp_font_stats_t *out_stats)
{
    if (!out_stats) return;
    *out_stats = s_stats;
    out_stats->l1_bytes_used = (uint32_t)s_l1_arena_used;
    out_stats->l2_bytes_used = (uint32_t)s_l2_arena_used;
    out_stats->l2_entries_used = s_l2_entries_used;
}

void epd_jp_font_reset_stats(void)
{
    s_stats.l1_hits = 0;
    s_stats.l2_hits = 0;
    s_stats.flash_hits = 0;
    s_stats.misses = 0;
}
