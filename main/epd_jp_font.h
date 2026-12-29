#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef EPDF_HOST_TEST
#include "esp_err.h"
#else
typedef int esp_err_t;
#define ESP_OK                  0
#define ESP_FAIL               -1
#define ESP_ERR_NO_MEM          0x101
#define ESP_ERR_INVALID_ARG     0x102
#define ESP_ERR_INVALID_STATE   0x103
#define ESP_ERR_INVALID_SIZE    0x104
#define ESP_ERR_NOT_FOUND       0x105
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Single glyph metadata in a 1bpp packed bitmap font.
 *
 * Glyph bitmaps are MSB-first, row-major, ((width + 7) / 8) bytes per row,
 * where bit=1 represents a foreground pixel and bit=0 is transparent.
 */
typedef struct {
    uint32_t codepoint;
    uint8_t width;
    uint8_t height;
    int8_t x_offset;
    int8_t y_offset;
    uint8_t x_advance;
    uint16_t bitmap_offset;
} epd_glyph_t;

typedef struct {
    uint8_t line_height;
    uint8_t ascent;
    uint8_t descent;
    uint16_t glyph_count;
    const epd_glyph_t *glyphs;
    const uint8_t *bitmap;
    const void *ext_font;   /* Non-NULL for mmap'd EPDF binary fonts */
} epd_font_t;

typedef struct {
    uint32_t l1_hits;       /* Internal SRAM direct-index cache hits (ASCII + Kana + Punct) */
    uint32_t l2_hits;       /* PSRAM hash cache hits (Kanji & secondary fonts) */
    uint32_t flash_hits;    /* Direct Flash mmap fallback reads */
    uint32_t misses;        /* Codepoints not found even after '?' fallback */
    uint32_t l1_bytes_used;
    uint32_t l2_bytes_used;
    uint32_t l2_entries_used;
    uint32_t l2_resets;
} epd_jp_font_stats_t;

/**
 * @brief Memory-map the 'fonts' flash partition and initialize SRAM L1 / PSRAM L2 caches.
 */
esp_err_t epd_jp_font_init(void);

/**
 * @brief Initialize font engine directly from an in-memory EPDF buffer (used for host testing).
 */
esp_err_t epd_jp_font_init_from_memory(const uint8_t *base, size_t size);

/**
 * @brief Release L1/L2 caches and unmap font partition (optional cleanup).
 */
void epd_jp_font_deinit(void);

/**
 * @brief Retrieve a registered Japanese font by name (e.g., "jp_24_reg", "jp_32_bold", "jp_16_mono").
 */
const epd_font_t *epd_jp_font_get(const char *name);

/**
 * @brief Return number of loaded font slots and optional slot name at index.
 */
size_t epd_jp_font_count(void);
const char *epd_jp_font_name_at(size_t index);

/**
 * @brief Preload ASCII + CJK Punctuation + Hiragana + Katakana of the given font
 *        into the Internal SRAM L1 direct-index cache for O(1) zero-Flash typing.
 */
esp_err_t epd_jp_font_set_hot_font(const epd_font_t *font);

/**
 * @brief Look up a glyph via L1 (SRAM) -> L2 (PSRAM) -> Flash mmap direct read.
 */
bool epd_jp_font_find_glyph(const void *ext_font, uint32_t codepoint,
                            epd_glyph_t *out_glyph, const uint8_t **out_bitmap);

void epd_jp_font_get_stats(epd_jp_font_stats_t *out_stats);
void epd_jp_font_reset_stats(void);

#ifdef __cplusplus
}
#endif
