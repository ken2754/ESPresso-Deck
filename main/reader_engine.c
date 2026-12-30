#include "reader_engine.h"
#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "md4c.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DECK_HOST_TEST
#include "esp_heap_caps.h"
static void *rd_alloc(size_t sz)
{
    void *p = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(sz);
}
static void *rd_realloc(void *ptr, size_t sz)
{
    void *p = heap_caps_realloc(ptr, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : realloc(ptr, sz);
}
#else
static void *rd_alloc(size_t sz) { return malloc(sz); }
static void *rd_realloc(void *ptr, size_t sz) { return realloc(ptr, sz); }
#endif

#define READER_MARGIN_X         18
#define READER_TOP_H            26
#define READER_MARGIN_TOP       (READER_TOP_H + 8)
#define READER_STATUS_H         28
#define READER_LINE_GAP         5
#define READER_QUOTE_INDENT     16
#define READER_LIST_INDENT      22
#define READER_CODE_PAD_X       10
#define READER_MAX_LIST_DEPTH   8

#define LINE_FLAG_CODE_FIRST    READER_LINE_FLAG_CODE_FIRST
#define LINE_FLAG_CODE_LAST     READER_LINE_FLAG_CODE_LAST
#define LINE_FLAG_HEADING_RULE  READER_LINE_FLAG_HEADING_RULE

static int checkbox_box_size(int body_font_idx)
{
    static const int k_cb_sz[3] = { 14, 16, 18 };
    if (body_font_idx < 0) body_font_idx = 0;
    if (body_font_idx > 2) body_font_idx = 2;
    return k_cb_sz[body_font_idx];
}

static int checkbox_slot_width(int body_font_idx)
{
    return checkbox_box_size(body_font_idx) + 8;
}

enum {
    FONT_ROLE_BODY_REG = 0,
    FONT_ROLE_BODY_BOLD,
    FONT_ROLE_H1,
    FONT_ROLE_H2,
    FONT_ROLE_H3,
    FONT_ROLE_MONO,
};

/* --- Japanese Kinsoku (禁則処理) --- */

bool reader_is_kinsoku_head(uint32_t cp)
{
    switch (cp) {
        /* Japanese punctuation, closing brackets, iteration & small kana */
        case 0x3001: /* 、 */ case 0x3002: /* 。 */ case 0xFF0C: /* ， */ case 0xFF0E: /* ． */
        case 0x30FB: /* ・ */ case 0xFF1A: /* ： */ case 0xFF1B: /* ； */ case 0xFF1F: /* ？ */
        case 0xFF01: /* ！ */ case 0x30FC: /* ー */ case 0x3005: /* 々 */ case 0x309D: /* ゝ */
        case 0x309E: /* ゞ */ case 0x30FD: /* ヽ */ case 0x30FE: /* ヾ */
        case 0xFF09: /* ） */ case 0xFF3D: /* ］ */ case 0xFF5D: /* ｝ */
        case 0x300D: /* 」 */ case 0x300F: /* 』 */ case 0x3011: /* 】 */
        case 0x3009: /* 〉 */ case 0x300B: /* 》 */ case 0x3015: /* 〕 */
        case 0x3041: /* ぁ */ case 0x3043: /* ぃ */ case 0x3045: /* ぅ */ case 0x3047: /* ぇ */
        case 0x3049: /* ぉ */ case 0x3063: /* っ */ case 0x3083: /* ゃ */ case 0x3085: /* ゅ */
        case 0x3087: /* ょ */ case 0x308E: /* ゎ */
        case 0x30A1: /* ァ */ case 0x30A3: /* ィ */ case 0x30A5: /* ゥ */ case 0x30A7: /* ェ */
        case 0x30A9: /* ォ */ case 0x30C3: /* ッ */ case 0x30E3: /* ャ */ case 0x30E5: /* ュ */
        case 0x30E7: /* ョ */ case 0x30EE: /* ヮ */ case 0x30F5: /* ヵ */ case 0x30F6: /* ヶ */
        /* ASCII closing punctuation */
        case ',': case '.': case '!': case '?': case ':': case ';':
        case ')': case ']': case '}':
            return true;
        default:
            return false;
    }
}

bool reader_is_kinsoku_tail(uint32_t cp)
{
    switch (cp) {
        case 0xFF08: /* （ */ case 0xFF3B: /* ［ */ case 0xFF5B: /* ｛ */
        case 0x300C: /* 「 */ case 0x300E: /* 『 */ case 0x3010: /* 【 */
        case 0x3008: /* 〈 */ case 0x300A: /* 《 */ case 0x3014: /* 〔 */
        case '(': case '[': case '{':
            return true;
        default:
            return false;
    }
}

static bool is_ascii_word_char(uint32_t cp)
{
    return (cp < 0x80) && (isalnum((int)cp) || cp == '_' || cp == '-' || cp == '\'');
}

/* --- Font resolution --- */

static const epd_font_t *resolve_role_font(int body_font_idx, uint8_t role)
{
    static const char *reg_names[3]  = { "jp_16_reg",  "jp_20_reg",  "jp_24_reg"  };
    static const char *bold_names[3] = { "jp_20_bold", "jp_20_bold", "jp_24_bold" };
    if (body_font_idx < 0) body_font_idx = 0;
    if (body_font_idx > 2) body_font_idx = 2;

    const epd_font_t *f = NULL;
    switch (role) {
        case FONT_ROLE_H1:        f = epd_jp_font_get("jp_32_bold"); break;
        case FONT_ROLE_H2:        f = epd_jp_font_get("jp_24_bold"); break;
        case FONT_ROLE_H3:        f = epd_jp_font_get("jp_20_bold"); break;
        case FONT_ROLE_BODY_BOLD: f = epd_jp_font_get(bold_names[body_font_idx]); break;
        case FONT_ROLE_MONO:      f = epd_jp_font_get("jp_16_mono"); break;
        case FONT_ROLE_BODY_REG:
        default:                  f = epd_jp_font_get(reg_names[body_font_idx]); break;
    }
    if (!f) f = epd_jp_font_get("jp_20_reg");
    if (!f) f = epd_jp_font_get("jp_24_reg");
    return f;
}

/* --- Dynamic array helpers on reader_doc_t --- */

void reader_doc_init(reader_doc_t *rd)
{
    if (!rd) return;
    memset(rd, 0, sizeof(*rd));
}

void reader_doc_free(reader_doc_t *rd)
{
    if (!rd) return;
    free(rd->text_pool);
    free(rd->runs);
    free(rd->lines);
    free(rd->page_starts);
    memset(rd, 0, sizeof(*rd));
}

static uint32_t pool_append(reader_doc_t *rd, const char *s, size_t len)
{
    if (rd->text_len + len + 1 > rd->text_cap) {
        size_t ncap = rd->text_cap ? (rd->text_cap * 2) : 8192;
        while (ncap < rd->text_len + len + 1) ncap *= 2;
        char *nb = (char *)rd_realloc(rd->text_pool, ncap);
        if (!nb) return UINT32_MAX;
        rd->text_pool = nb;
        rd->text_cap = ncap;
    }
    uint32_t off = (uint32_t)rd->text_len;
    if (len > 0) memcpy(rd->text_pool + off, s, len);
    rd->text_len += len;
    rd->text_pool[rd->text_len] = '\0';
    return off;
}

static reader_run_t *push_run(reader_doc_t *rd)
{
    if (rd->run_count + 1 > rd->run_cap) {
        size_t ncap = rd->run_cap ? (rd->run_cap * 2) : 256;
        reader_run_t *nb = (reader_run_t *)rd_realloc(rd->runs, ncap * sizeof(reader_run_t));
        if (!nb) return NULL;
        rd->runs = nb;
        rd->run_cap = ncap;
    }
    reader_run_t *r = &rd->runs[rd->run_count++];
    memset(r, 0, sizeof(*r));
    return r;
}

static reader_line_t *push_line(reader_doc_t *rd)
{
    if (rd->line_count + 1 > rd->line_cap) {
        size_t ncap = rd->line_cap ? (rd->line_cap * 2) : 128;
        reader_line_t *nb = (reader_line_t *)rd_realloc(rd->lines, ncap * sizeof(reader_line_t));
        if (!nb) return NULL;
        rd->lines = nb;
        rd->line_cap = ncap;
    }
    reader_line_t *ln = &rd->lines[rd->line_count++];
    memset(ln, 0, sizeof(*ln));
    return ln;
}

/* --- Layout Builder Context --- */

typedef struct {
    bool ordered;
    int next_num;
} list_level_t;

/* Temporary per-paragraph inline token buffer before Kinsoku line-wrapping */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} str_buf_t;

typedef struct {
    uint32_t off;
    uint16_t len;
    uint8_t flags;
    uint8_t font_role;
} pending_span_t;

typedef struct {
    reader_doc_t *rd;
    int body_font_idx;
    int canvas_w;
    int canvas_h;

    /* Active block state */
    int heading_level;
    int quote_depth;
    bool in_code_block;
    bool in_table;
    bool in_table_head;
    bool in_table_row;
    int table_col_idx;
    bool in_image;

    list_level_t lists[READER_MAX_LIST_DEPTH];
    int list_depth;
    char pending_li_marker[24];
    bool pending_is_task;
    bool pending_task_checked;
    uint32_t pending_task_offset;

    /* Active inline style flags */
    uint8_t span_flags;

    /* Paragraph accumulator (text + styled spans) */
    str_buf_t para_text;
    pending_span_t *para_spans;
    size_t para_span_count;
    size_t para_span_cap;

    /* Code block accumulator */
    str_buf_t code_buf;
} builder_t;

static void sb_append(str_buf_t *sb, const char *s, size_t n)
{
    if (n == 0) return;
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? (sb->cap * 2) : 512;
        while (ncap < sb->len + n + 1) ncap *= 2;
        char *nb = (char *)rd_realloc(sb->buf, ncap);
        if (!nb) return;
        sb->buf = nb;
        sb->cap = ncap;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_clear(str_buf_t *sb)
{
    sb->len = 0;
    if (sb->buf) sb->buf[0] = '\0';
}

static uint8_t current_font_role(const builder_t *b)
{
    if (b->span_flags & READER_RUN_CODE) return FONT_ROLE_MONO;
    if (b->heading_level == 1) return FONT_ROLE_H1;
    if (b->heading_level == 2) return FONT_ROLE_H2;
    if (b->heading_level >= 3) return FONT_ROLE_H3;
    if (b->span_flags & READER_RUN_BOLD) return FONT_ROLE_BODY_BOLD;
    return FONT_ROLE_BODY_REG;
}

static void para_push_text(builder_t *b, const char *s, size_t n, uint8_t flags, uint8_t role)
{
    if (n == 0) return;
    uint32_t off = (uint32_t)b->para_text.len;
    sb_append(&b->para_text, s, n);

    if (b->para_span_count > 0) {
        pending_span_t *prev = &b->para_spans[b->para_span_count - 1];
        if (prev->flags == flags && prev->font_role == role &&
            (prev->off + prev->len == off) && ((size_t)prev->len + n <= 60000)) {
            prev->len = (uint16_t)(prev->len + n);
            return;
        }
    }

    if (b->para_span_count + 1 > b->para_span_cap) {
        size_t ncap = b->para_span_cap ? (b->para_span_cap * 2) : 64;
        pending_span_t *nb = (pending_span_t *)rd_realloc(b->para_spans, ncap * sizeof(pending_span_t));
        if (!nb) return;
        b->para_spans = nb;
        b->para_span_cap = ncap;
    }
    pending_span_t *sp = &b->para_spans[b->para_span_count++];
    sp->off = off;
    sp->len = (uint16_t)n;
    sp->flags = flags;
    sp->font_role = role;
}

static void add_spacer(builder_t *b, int px)
{
    if (b->rd->line_count == 0) return;
    if (b->rd->lines[b->rd->line_count - 1].kind == READER_LINE_SPACER) {
        if (b->rd->lines[b->rd->line_count - 1].height < px) {
            b->rd->lines[b->rd->line_count - 1].height = (int16_t)px;
        }
        return;
    }
    reader_line_t *ln = push_line(b->rd);
    if (!ln) return;
    ln->kind = READER_LINE_SPACER;
    ln->height = (int16_t)px;
}

/* Glyph atom inside a paragraph for accurate Kinsoku + multi-style wrapping */
typedef struct {
    uint32_t byte_off;   /* Offset in para_text */
    uint8_t byte_len;    /* 1..4 */
    uint32_t cp;
    uint8_t flags;
    uint8_t font_role;
    uint8_t adv;
    uint8_t line_h;
} glyph_atom_t;

static reader_line_t *emit_atoms_as_line(builder_t *b, const glyph_atom_t *atoms, size_t start, size_t end,
                                         int left_x, bool is_heading_last)
{
    reader_line_t *ln = push_line(b->rd);
    if (!ln) return NULL;

    ln->kind = READER_LINE_TEXT;
    ln->heading_level = (uint8_t)b->heading_level;
    ln->quote_depth = (uint8_t)b->quote_depth;
    ln->left_x = (int16_t)left_x;
    ln->first_run = (uint32_t)b->rd->run_count;
    if (is_heading_last && (b->heading_level == 1 || b->heading_level == 2)) {
        ln->flags |= LINE_FLAG_HEADING_RULE;
    }

    const epd_font_t *bf = resolve_role_font(b->body_font_idx, FONT_ROLE_BODY_REG);
    int max_lh = bf ? bf->line_height : 20;
    int pen_x = 0;
    size_t i = start;
    while (i < end) {
        uint8_t flags = atoms[i].flags;
        uint8_t role = atoms[i].font_role;
        size_t j = i;
        int run_w = 0;
        size_t b_start = atoms[i].byte_off;
        size_t b_len = 0;

        while (j < end && atoms[j].flags == flags && atoms[j].font_role == role &&
               atoms[j].byte_off == b_start + b_len) {
            run_w += atoms[j].adv;
            b_len += atoms[j].byte_len;
            if (atoms[j].line_h > max_lh) max_lh = atoms[j].line_h;
            j++;
        }

        uint32_t pool_off = pool_append(b->rd, b->para_text.buf + b_start, b_len);
        reader_run_t *r = push_run(b->rd);
        if (r && pool_off != UINT32_MAX) {
            r->text_off = pool_off;
            r->text_len = (uint16_t)b_len;
            r->flags = flags;
            r->font_role = role;
            r->x_offset = (int16_t)pen_x;
            r->width = (int16_t)run_w;
            ln->run_count++;
        }
        pen_x += run_w;
        i = j;
    }

    int extra = (ln->flags & LINE_FLAG_HEADING_RULE) ? 8 : READER_LINE_GAP;
    ln->height = (int16_t)(max_lh + extra);
    return ln;
}

static void flush_paragraph(builder_t *b, bool add_trailing_space)
{
    if (b->para_span_count == 0 && b->pending_li_marker[0] == '\0' && !b->pending_is_task) return;

    bool is_task = b->pending_is_task;
    bool task_checked = b->pending_task_checked;
    uint32_t task_offset = b->pending_task_offset;
    b->pending_is_task = false;

    int base_left = READER_MARGIN_X + b->quote_depth * READER_QUOTE_INDENT;
    int list_indent = (b->list_depth > 0) ? (b->list_depth * READER_LIST_INDENT) : 0;
    int first_left = base_left + ((b->list_depth > 0) ? ((b->list_depth - 1) * READER_LIST_INDENT) : 0);
    int cont_left = base_left + list_indent;
    if (is_task) {
        int cb_slot = checkbox_slot_width(b->body_font_idx);
        first_left += cb_slot;
        if (cont_left < first_left) cont_left = first_left;
    }

    /* Tokenize styled spans into glyph atoms */
    size_t est_atoms = b->para_text.len + 32;
    glyph_atom_t *atoms = (glyph_atom_t *)rd_alloc(est_atoms * sizeof(glyph_atom_t));
    if (!atoms) {
        sb_clear(&b->para_text);
        b->para_span_count = 0;
        b->pending_li_marker[0] = '\0';
        return;
    }
    size_t atom_count = 0;

    /* Prepend non-task list marker (e.g., "• ", "1. ") if pending */
    if (!is_task && b->pending_li_marker[0] != '\0') {
        size_t mlen = strlen(b->pending_li_marker);
        uint32_t m_off = (uint32_t)b->para_text.len;
        sb_append(&b->para_text, b->pending_li_marker, mlen);
        const epd_font_t *mf = resolve_role_font(b->body_font_idx, FONT_ROLE_BODY_REG);
        const char *p = b->para_text.buf + m_off;
        const char *end = p + mlen;
        while (p < end && atom_count < est_atoms) {
            const char *prev = p;
            uint32_t cp = epd_gfx_utf8_next(&p);
            glyph_atom_t *a = &atoms[atom_count++];
            a->byte_off = (uint32_t)(prev - b->para_text.buf);
            a->byte_len = (uint8_t)(p - prev);
            a->cp = cp;
            a->flags = READER_RUN_NORMAL;
            a->font_role = FONT_ROLE_BODY_REG;
            a->adv = (uint8_t)epd_gfx_char_advance(mf, cp);
            a->line_h = mf ? mf->line_height : 20;
        }
        b->pending_li_marker[0] = '\0';
    } else {
        b->pending_li_marker[0] = '\0';
    }

    for (size_t s = 0; s < b->para_span_count; s++) {
        const pending_span_t *sp = &b->para_spans[s];
        const epd_font_t *f = resolve_role_font(b->body_font_idx, sp->font_role);
        const char *p = b->para_text.buf + sp->off;
        const char *end = p + sp->len;
        while (p < end && atom_count < est_atoms) {
            const char *prev = p;
            uint32_t cp = epd_gfx_utf8_next(&p);
            glyph_atom_t *a = &atoms[atom_count++];
            a->byte_off = (uint32_t)(prev - b->para_text.buf);
            a->byte_len = (uint8_t)(p - prev);
            a->cp = cp;
            a->flags = sp->flags;
            a->font_role = sp->font_role;
            a->adv = (cp == '\n') ? 0 : (uint8_t)epd_gfx_char_advance(f, cp);
            a->line_h = f ? f->line_height : 20;
        }
    }

    if (atom_count == 0 && is_task) {
        reader_line_t *ln = emit_atoms_as_line(b, atoms, 0, 0, first_left, true);
        if (ln) {
            ln->flags |= READER_LINE_FLAG_TASK_ITEM;
            if (task_checked) ln->flags |= READER_LINE_FLAG_TASK_CHECKED;
            ln->task_mark_offset = task_offset;
        }
    }

    /* Greedy Kinsoku + ASCII word-wrap line breaking */
    size_t idx = 0;
    int line_num = 0;
    while (idx < atom_count) {
        int cur_left = (line_num == 0) ? first_left : cont_left;
        int max_w = b->canvas_w - cur_left - READER_MARGIN_X;
        if (max_w < 80) max_w = 80;

        /* Skip leading ASCII space on wrapped continuation lines */
        if (line_num > 0 && atoms[idx].cp == ' ') {
            idx++;
            if (idx >= atom_count) break;
        }

        size_t start = idx;
        size_t end = idx;
        int cur_w = 0;
        bool forced_nl = false;

        while (end < atom_count) {
            if (atoms[end].cp == '\n') {
                forced_nl = true;
                break;
            }
            int adv = atoms[end].adv;
            if (cur_w + adv > max_w && end > start) {
                break;
            }
            cur_w += adv;
            end++;
        }

        if (!forced_nl && end < atom_count) {
            /* 1. ASCII word boundary wrap */
            if (is_ascii_word_char(atoms[end].cp) && end > start && is_ascii_word_char(atoms[end - 1].cp)) {
                size_t wb = end;
                while (wb > start && is_ascii_word_char(atoms[wb - 1].cp)) {
                    wb--;
                }
                if (wb > start) {
                    end = wb;
                }
            }

            /* 2. Japanese Line-End Kinsoku (行末禁則: don't leave 「 ( [ at end of line) */
            while (end > start + 1 && reader_is_kinsoku_tail(atoms[end - 1].cp)) {
                end--;
            }

            /* 3. Japanese Line-Start Kinsoku (行頭禁則: don't start next line with 、。」ー etc.) */
            if (end < atom_count && reader_is_kinsoku_head(atoms[end].cp)) {
                if (end > start + 1 && !reader_is_kinsoku_tail(atoms[end - 1].cp)) {
                    /* Push-out (追い出し): pull previous glyph down with the forbidden punctuation */
                    end--;
                    while (end > start + 1 && reader_is_kinsoku_tail(atoms[end - 1].cp)) {
                        end--;
                    }
                }
            }
        }

        bool is_last = (end >= atom_count) || (forced_nl && end + 1 >= atom_count);
        reader_line_t *ln = emit_atoms_as_line(b, atoms, start, end, cur_left, is_last);
        if (ln && line_num == 0 && is_task) {
            ln->flags |= READER_LINE_FLAG_TASK_ITEM;
            if (task_checked) ln->flags |= READER_LINE_FLAG_TASK_CHECKED;
            ln->task_mark_offset = task_offset;
        }
        line_num++;

        idx = forced_nl ? (end + 1) : end;
    }

    free(atoms);
    sb_clear(&b->para_text);
    b->para_span_count = 0;

    if (add_trailing_space) {
        add_spacer(b, b->heading_level > 0 ? 8 : 6);
    }
}

static void flush_code_block(builder_t *b)
{
    if (b->code_buf.len == 0) return;

    const epd_font_t *mono = resolve_role_font(b->body_font_idx, FONT_ROLE_MONO);
    int left_x = READER_MARGIN_X + b->quote_depth * READER_QUOTE_INDENT + READER_CODE_PAD_X;
    int max_w = b->canvas_w - left_x - READER_MARGIN_X - READER_CODE_PAD_X;
    if (max_w < 80) max_w = 80;
    int lh = mono ? mono->line_height : 16;

    size_t first_code_line = b->rd->line_count;
    const char *p = b->code_buf.buf;
    const char *end = p + b->code_buf.len;

    /* Strip single trailing newline typical of fenced code blocks */
    if (end > p && end[-1] == '\n') end--;

    while (p <= end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;

        /* Wrap long code lines cleanly by character */
        const char *seg = p;
        do {
            const char *q = seg;
            int w = 0;
            while (q < line_end) {
                const char *nq = q;
                uint32_t cp = epd_gfx_utf8_next(&nq);
                int adv = (cp == '\t') ? (epd_gfx_char_advance(mono, ' ') * 4) : epd_gfx_char_advance(mono, cp);
                if (w + adv > max_w && q > seg) break;
                w += adv;
                q = nq;
            }

            reader_line_t *ln = push_line(b->rd);
            if (ln) {
                ln->kind = READER_LINE_CODE;
                ln->quote_depth = (uint8_t)b->quote_depth;
                ln->left_x = (int16_t)left_x;
                ln->height = (int16_t)(lh + 4);
                ln->first_run = (uint32_t)b->rd->run_count;

                if (q > seg) {
                    uint32_t poff = pool_append(b->rd, seg, (size_t)(q - seg));
                    reader_run_t *r = push_run(b->rd);
                    if (r && poff != UINT32_MAX) {
                        r->text_off = poff;
                        r->text_len = (uint16_t)(q - seg);
                        r->flags = READER_RUN_CODE;
                        r->font_role = FONT_ROLE_MONO;
                        r->x_offset = 0;
                        r->width = (int16_t)w;
                        ln->run_count = 1;
                    }
                }
            }
            seg = q;
        } while (seg < line_end);

        if (!nl) break;
        p = nl + 1;
    }

    if (b->rd->line_count > first_code_line) {
        b->rd->lines[first_code_line].flags |= LINE_FLAG_CODE_FIRST;
        b->rd->lines[first_code_line].height += 6;
        b->rd->lines[b->rd->line_count - 1].flags |= LINE_FLAG_CODE_LAST;
        b->rd->lines[b->rd->line_count - 1].height += 6;
    }

    sb_clear(&b->code_buf);
    add_spacer(b, 8);
}

/* --- md4c Callbacks --- */

static int md_enter_block(MD_BLOCKTYPE type, void *detail, void *userdata)
{
    builder_t *b = (builder_t *)userdata;
    switch (type) {
        case MD_BLOCK_H: {
            const MD_BLOCK_H_DETAIL *d = (const MD_BLOCK_H_DETAIL *)detail;
            flush_paragraph(b, true);
            if (b->rd->line_count > 0) add_spacer(b, 8);
            b->heading_level = d ? (int)d->level : 1;
            break;
        }
        case MD_BLOCK_P:
            break;
        case MD_BLOCK_QUOTE:
            flush_paragraph(b, true);
            b->quote_depth++;
            break;
        case MD_BLOCK_UL:
            flush_paragraph(b, false);
            if (b->list_depth < READER_MAX_LIST_DEPTH) {
                b->lists[b->list_depth].ordered = false;
                b->lists[b->list_depth].next_num = 1;
                b->list_depth++;
            }
            break;
        case MD_BLOCK_OL: {
            const MD_BLOCK_OL_DETAIL *d = (const MD_BLOCK_OL_DETAIL *)detail;
            flush_paragraph(b, false);
            if (b->list_depth < READER_MAX_LIST_DEPTH) {
                b->lists[b->list_depth].ordered = true;
                b->lists[b->list_depth].next_num = d ? (int)d->start : 1;
                b->list_depth++;
            }
            break;
        }
        case MD_BLOCK_LI: {
            const MD_BLOCK_LI_DETAIL *d = (const MD_BLOCK_LI_DETAIL *)detail;
            flush_paragraph(b, false);
            if (d && d->is_task) {
                b->pending_is_task = true;
                b->pending_task_checked = (d->task_mark == 'x' || d->task_mark == 'X');
                b->pending_task_offset = (uint32_t)d->task_mark_offset;
                b->pending_li_marker[0] = '\0';
            } else if (b->list_depth > 0 && b->lists[b->list_depth - 1].ordered) {
                b->pending_is_task = false;
                snprintf(b->pending_li_marker, sizeof(b->pending_li_marker), "%d. ",
                         b->lists[b->list_depth - 1].next_num++);
            } else {
                b->pending_is_task = false;
                snprintf(b->pending_li_marker, sizeof(b->pending_li_marker), "• ");
            }
            break;
        }
        case MD_BLOCK_CODE:
            flush_paragraph(b, true);
            b->in_code_block = true;
            sb_clear(&b->code_buf);
            break;
        case MD_BLOCK_HR: {
            flush_paragraph(b, true);
            reader_line_t *ln = push_line(b->rd);
            if (ln) {
                ln->kind = READER_LINE_HR;
                ln->quote_depth = (uint8_t)b->quote_depth;
                ln->left_x = (int16_t)(READER_MARGIN_X + b->quote_depth * READER_QUOTE_INDENT);
                ln->height = 14;
            }
            break;
        }
        case MD_BLOCK_TABLE:
            flush_paragraph(b, true);
            b->in_table = true;
            break;
        case MD_BLOCK_THEAD:
            b->in_table_head = true;
            break;
        case MD_BLOCK_TR:
            b->in_table_row = true;
            b->table_col_idx = 0;
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            if (b->table_col_idx > 0) {
                para_push_text(b, " | ", 3, READER_RUN_NORMAL, FONT_ROLE_BODY_REG);
            }
            if (type == MD_BLOCK_TH) b->span_flags |= READER_RUN_BOLD;
            b->table_col_idx++;
            break;
        default:
            break;
    }
    return 0;
}

static int md_leave_block(MD_BLOCKTYPE type, void *detail, void *userdata)
{
    (void)detail;
    builder_t *b = (builder_t *)userdata;
    switch (type) {
        case MD_BLOCK_H:
            flush_paragraph(b, true);
            b->heading_level = 0;
            break;
        case MD_BLOCK_P:
            flush_paragraph(b, b->list_depth == 0);
            break;
        case MD_BLOCK_QUOTE:
            flush_paragraph(b, true);
            if (b->quote_depth > 0) b->quote_depth--;
            break;
        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            flush_paragraph(b, false);
            if (b->list_depth > 0) b->list_depth--;
            if (b->list_depth == 0) add_spacer(b, 6);
            break;
        case MD_BLOCK_LI:
            flush_paragraph(b, false);
            break;
        case MD_BLOCK_CODE:
            flush_code_block(b);
            b->in_code_block = false;
            break;
        case MD_BLOCK_TH:
            b->span_flags &= (uint8_t)(~READER_RUN_BOLD);
            break;
        case MD_BLOCK_TR:
            flush_paragraph(b, false);
            if (b->in_table_head) {
                reader_line_t *ln = push_line(b->rd);
                if (ln) {
                    ln->kind = READER_LINE_HR;
                    ln->left_x = READER_MARGIN_X;
                    ln->height = 8;
                }
            }
            b->in_table_row = false;
            break;
        case MD_BLOCK_THEAD:
            b->in_table_head = false;
            break;
        case MD_BLOCK_TABLE:
            b->in_table = false;
            add_spacer(b, 8);
            break;
        default:
            break;
    }
    return 0;
}

static int md_enter_span(MD_SPANTYPE type, void *detail, void *userdata)
{
    (void)detail;
    builder_t *b = (builder_t *)userdata;
    switch (type) {
        case MD_SPAN_STRONG: b->span_flags |= READER_RUN_BOLD; break;
        case MD_SPAN_EM:     b->span_flags |= READER_RUN_ITALIC; break;
        case MD_SPAN_DEL:    b->span_flags |= READER_RUN_STRIKE; break;
        case MD_SPAN_CODE:   b->span_flags |= READER_RUN_CODE; break;
        case MD_SPAN_A:      b->span_flags |= READER_RUN_LINK; break;
        case MD_SPAN_IMG:
            b->in_image = true;
            para_push_text(b, "[IMG: ", 6, READER_RUN_ITALIC, FONT_ROLE_BODY_REG);
            break;
        default:
            break;
    }
    return 0;
}

static int md_leave_span(MD_SPANTYPE type, void *detail, void *userdata)
{
    (void)detail;
    builder_t *b = (builder_t *)userdata;
    switch (type) {
        case MD_SPAN_STRONG: b->span_flags &= (uint8_t)(~READER_RUN_BOLD); break;
        case MD_SPAN_EM:     b->span_flags &= (uint8_t)(~READER_RUN_ITALIC); break;
        case MD_SPAN_DEL:    b->span_flags &= (uint8_t)(~READER_RUN_STRIKE); break;
        case MD_SPAN_CODE:   b->span_flags &= (uint8_t)(~READER_RUN_CODE); break;
        case MD_SPAN_A:      b->span_flags &= (uint8_t)(~READER_RUN_LINK); break;
        case MD_SPAN_IMG:
            para_push_text(b, "]", 1, READER_RUN_ITALIC, FONT_ROLE_BODY_REG);
            b->in_image = false;
            break;
        default:
            break;
    }
    return 0;
}

static int md_text_cb(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata)
{
    builder_t *b = (builder_t *)userdata;
    if (b->in_code_block) {
        sb_append(&b->code_buf, text, size);
        return 0;
    }

    switch (type) {
        case MD_TEXT_BR:
            para_push_text(b, "\n", 1, b->span_flags, current_font_role(b));
            break;
        case MD_TEXT_SOFTBR:
            /* Soft break in Japanese/Markdown: insert space only after ASCII */
            if (b->para_text.len > 0 && (uint8_t)b->para_text.buf[b->para_text.len - 1] < 0x80) {
                para_push_text(b, " ", 1, b->span_flags, current_font_role(b));
            }
            break;
        case MD_TEXT_NORMAL:
        case MD_TEXT_CODE:
        case MD_TEXT_ENTITY:
        case MD_TEXT_LATEXMATH:
            para_push_text(b, text, size, b->span_flags, current_font_role(b));
            break;
        default:
            break;
    }
    return 0;
}

/* --- Plain Text Layout --- */

static void layout_plain_text(builder_t *b, const char *src, size_t len)
{
    const char *p = src;
    const char *end = src + len;

    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;
        const char *clean_end = line_end;
        if (clean_end > p && clean_end[-1] == '\r') clean_end--;

        if (clean_end == p) {
            const epd_font_t *f = resolve_role_font(b->body_font_idx, FONT_ROLE_BODY_REG);
            add_spacer(b, f ? (f->line_height / 2 + 4) : 14);
        } else {
            para_push_text(b, p, (size_t)(clean_end - p), READER_RUN_NORMAL, FONT_ROLE_BODY_REG);
            flush_paragraph(b, false);
        }
        if (!nl) break;
        p = nl + 1;
    }
}

/* --- Pagination --- */

static void paginate_lines(reader_doc_t *rd)
{
    free(rd->page_starts);
    rd->page_starts = NULL;
    rd->page_count = 0;
    rd->page_cap = 0;

    int avail_h = rd->layout_h - READER_MARGIN_TOP - READER_STATUS_H - 6;
    if (avail_h < 60) avail_h = 60;

    size_t cap = 64;
    rd->page_starts = (uint32_t *)rd_alloc(cap * sizeof(uint32_t));
    if (!rd->page_starts) return;
    rd->page_cap = cap;

    size_t i = 0;
    while (i < rd->line_count) {
        /* Skip leading blank spacers at page top */
        while (i < rd->line_count && rd->lines[i].kind == READER_LINE_SPACER) {
            i++;
        }
        if (i >= rd->line_count) break;

        if (rd->page_count + 2 > rd->page_cap) {
            size_t ncap = rd->page_cap * 2;
            uint32_t *nb = (uint32_t *)rd_realloc(rd->page_starts, ncap * sizeof(uint32_t));
            if (!nb) break;
            rd->page_starts = nb;
            rd->page_cap = ncap;
        }
        rd->page_starts[rd->page_count++] = (uint32_t)i;

        int used_h = 0;
        size_t start_i = i;
        while (i < rd->line_count) {
            int lh = rd->lines[i].height;
            if (used_h + lh > avail_h && i > start_i) {
                break;
            }
            /* Prevent orphaned headings at bottom of a page */
            if (rd->lines[i].heading_level > 0 && i > start_i && (i + 1) < rd->line_count) {
                int next_h = rd->lines[i + 1].height;
                if (used_h + lh + next_h > avail_h) {
                    break;
                }
            }
            used_h += lh;
            i++;
        }
    }

    /* Guarantee at least 1 page even for empty files */
    if (rd->page_count == 0) {
        rd->page_starts[0] = 0;
        rd->page_count = 1;
    }
    rd->page_starts[rd->page_count] = (uint32_t)rd->line_count;
}

bool reader_doc_layout(reader_doc_t *rd,
                       const char *utf8_src,
                       size_t src_len,
                       bool is_markdown,
                       int body_font_idx)
{
    if (!rd) return false;
    reader_doc_free(rd);

    if (body_font_idx < 0) body_font_idx = 0;
    if (body_font_idx > 2) body_font_idx = 2;

    rd->layout_w = epd_gfx_width();
    rd->layout_h = epd_gfx_height();
    rd->body_font_idx = body_font_idx;
    rd->markdown_mode = is_markdown;

    /* Preload active body font into SRAM L1 cache for fast page turns */
    const epd_font_t *body_f = resolve_role_font(body_font_idx, FONT_ROLE_BODY_REG);
    if (body_f) epd_jp_font_set_hot_font(body_f);

    builder_t b;
    memset(&b, 0, sizeof(b));
    b.rd = rd;
    b.body_font_idx = body_font_idx;
    b.canvas_w = rd->layout_w;
    b.canvas_h = rd->layout_h;

    if (utf8_src && src_len > 0) {
        if (is_markdown) {
            MD_PARSER parser;
            memset(&parser, 0, sizeof(parser));
            parser.flags = MD_DIALECT_GITHUB;
            parser.enter_block = md_enter_block;
            parser.leave_block = md_leave_block;
            parser.enter_span = md_enter_span;
            parser.leave_span = md_leave_span;
            parser.text = md_text_cb;
            md_parse(utf8_src, (MD_SIZE)src_len, &parser, &b);
            flush_paragraph(&b, false);
            flush_code_block(&b);
        } else {
            layout_plain_text(&b, utf8_src, src_len);
        }
    }

    free(b.para_text.buf);
    free(b.para_spans);
    free(b.code_buf.buf);

    paginate_lines(rd);
    return true;
}

size_t reader_doc_page_count(const reader_doc_t *rd)
{
    return (rd && rd->page_count > 0) ? rd->page_count : 1;
}

size_t reader_doc_page_for_permille(const reader_doc_t *rd, int permille)
{
    size_t pages = reader_doc_page_count(rd);
    if (pages <= 1 || permille <= 0) return 0;
    if (permille >= 1000) return pages - 1;
    size_t idx = (size_t)((permille * (int)(pages - 1) + 500) / 1000);
    return (idx >= pages) ? (pages - 1) : idx;
}

int reader_doc_permille_for_page(const reader_doc_t *rd, size_t page_idx)
{
    size_t pages = reader_doc_page_count(rd);
    if (pages <= 1) return 0;
    if (page_idx >= pages - 1) return 1000;
    return (int)((page_idx * 1000U) / (pages - 1));
}

/* --- Page Rendering --- */

static void draw_run_slice(uint8_t *fb, int x, int y, const char *text, size_t len,
                           const epd_font_t *font, uint8_t color)
{
    int pen_x = x;
    const char *p = text;
    const char *end = text + len;
    while (p < end) {
        uint32_t cp = epd_gfx_utf8_next(&p);
        if (cp == '\t') {
            pen_x += epd_gfx_char_advance(font, ' ') * 4;
            continue;
        }
        pen_x += epd_gfx_draw_char(fb, pen_x, y, cp, font, color);
    }
}

static void render_reader_top_header(uint8_t *fb,
                                     const char *filename,
                                     const char *ble_status,
                                     int bat_pct,
                                     bool is_charging)
{
    const epd_font_t *f16 = epd_jp_font_get("jp_16_reg");
    if (!f16) return;

    int w = epd_gfx_width();
    epd_gfx_fill_rect(fb, 0, 0, w, READER_TOP_H, EPD_GFX_WHITE);
    epd_gfx_hline(fb, 0, READER_TOP_H, w, EPD_GFX_BLACK);

    int right_edge = epd_gfx_draw_top_status(fb, 0, READER_TOP_H, ble_status, bat_pct, is_charging);
    if (filename && filename[0] != '\0' && right_edge > 30) {
        epd_gfx_draw_text_truncated(fb, 10, 2, right_edge - 10, filename, f16, EPD_GFX_BLACK);
    }
}

size_t reader_doc_page_task_count(const reader_doc_t *rd, size_t page_idx)
{
    if (!rd || !rd->page_starts || rd->page_count == 0 || page_idx >= rd->page_count) {
        return 0;
    }
    uint32_t l_start = rd->page_starts[page_idx];
    uint32_t l_end = rd->page_starts[page_idx + 1];
    size_t count = 0;
    for (uint32_t li = l_start; li < l_end && li < rd->line_count; li++) {
        if (rd->lines[li].flags & READER_LINE_FLAG_TASK_ITEM) {
            count++;
        }
    }
    return count;
}

int reader_doc_page_task_line(const reader_doc_t *rd, size_t page_idx, int task_idx)
{
    if (!rd || !rd->page_starts || rd->page_count == 0 || page_idx >= rd->page_count || task_idx < 0) {
        return -1;
    }
    uint32_t l_start = rd->page_starts[page_idx];
    uint32_t l_end = rd->page_starts[page_idx + 1];
    int seen = 0;
    for (uint32_t li = l_start; li < l_end && li < rd->line_count; li++) {
        if (rd->lines[li].flags & READER_LINE_FLAG_TASK_ITEM) {
            if (seen == task_idx) return (int)li;
            seen++;
        }
    }
    return -1;
}

bool reader_doc_toggle_task_in_markdown(char *utf8_buf,
                                        size_t len,
                                        uint32_t mark_offset,
                                        bool *out_now_checked)
{
    if (!utf8_buf || mark_offset == 0 || (size_t)mark_offset + 1 >= len) {
        return false;
    }
    if (utf8_buf[mark_offset - 1] != '[' || utf8_buf[mark_offset + 1] != ']') {
        return false;
    }
    char cur = utf8_buf[mark_offset];
    if (cur == ' ') {
        utf8_buf[mark_offset] = 'x';
        if (out_now_checked) *out_now_checked = true;
        return true;
    }
    if (cur == 'x' || cur == 'X') {
        utf8_buf[mark_offset] = ' ';
        if (out_now_checked) *out_now_checked = false;
        return true;
    }
    return false;
}

static void draw_task_checkbox(uint8_t *fb, int x, int y, int sz, bool checked, uint8_t fg)
{
    if (sz < 10) sz = 10;
    /* Crisp 2px rounded border so empty [ ] and checked [x] are unmistakable on 1bpp e-paper */
    epd_gfx_rounded_rect(fb, x, y, sz, sz, 2, fg);
    epd_gfx_rect(fb, x + 1, y + 1, sz - 2, sz - 2, fg);

    if (checked) {
        /* Bold 2px checkmark inside the inner clear region */
        int x0 = x + 3;
        int y0 = y + sz / 2;
        int x1 = x + (sz * 42) / 100;
        int y1 = y + sz - 4;
        int x2 = x + sz - 4;
        int y2 = y + 4;
        epd_gfx_line(fb, x0, y0, x1, y1, fg);
        epd_gfx_line(fb, x0, y0 - 1, x1, y1 - 1, fg);
        epd_gfx_line(fb, x1, y1, x2, y2, fg);
        epd_gfx_line(fb, x1, y1 - 1, x2, y2 - 1, fg);
    }
}

static void render_reader_status_bar(const reader_doc_t *rd,
                                     size_t page_idx,
                                     bool task_focused,
                                     uint8_t *fb,
                                     const char *filename,
                                     const char *ble_status,
                                     int bat_pct,
                                     bool is_charging)
{
    render_reader_top_header(fb, filename, ble_status, bat_pct, is_charging);

    const epd_font_t *f16 = epd_jp_font_get("jp_16_reg");
    if (!f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int bar_y = h - READER_STATUS_H;

    epd_gfx_fill_rect(fb, 0, bar_y, w, READER_STATUS_H, EPD_GFX_WHITE);
    epd_gfx_hline(fb, 0, bar_y, w, EPD_GFX_BLACK);

    /* Left: Mode pill [MD]/[TXT] + font size (+ compact hints on landscape) */
    const char *mode = rd->markdown_mode ? "MD" : "TXT";
    int pw = epd_gfx_measure_text(f16, mode) + 12;
    epd_gfx_fill_rounded_rect(fb, 8, bar_y + 3, pw, READER_STATUS_H - 6, 4, EPD_GFX_BLACK);
    epd_gfx_draw_text(fb, 14, bar_y + 5, mode, f16, EPD_GFX_WHITE);

    /* Right: Page counter & progress % */
    size_t pages = reader_doc_page_count(rd);
    int pct = (pages <= 1) ? 100 : (int)(((page_idx + 1) * 100U) / pages);
    char pg[32];
    snprintf(pg, sizeof(pg), "P.%u/%u (%d%%)", (unsigned)(page_idx + 1), (unsigned)pages, pct);
    int pg_w = epd_gfx_measure_text(f16, pg);
    int right_edge = w - pg_w - 10;
    epd_gfx_draw_text(fb, right_edge, bar_y + 5, pg, f16, EPD_GFX_BLACK);
    right_edge -= 10;

    bool kbd_connected = (ble_status != NULL &&
                          strncmp(ble_status, "BLE:", 4) == 0 &&
                          strcmp(ble_status, "BLE:--") != 0 &&
                          strcmp(ble_status, "BLE:SCAN") != 0);

    static const int k_font_px[3] = { 16, 20, 24 };
    int fpx = (rd->body_font_idx >= 0 && rd->body_font_idx < 3) ? k_font_px[rd->body_font_idx] : 20;
    char linfo[128];
    if (task_focused) {
        if (w >= 640) {
            snprintf(linfo, sizeof(linfo), "%dpx  押:チェック切替  上下:移動  BOOT短:メニュー", fpx);
        } else {
            snprintf(linfo, sizeof(linfo), "%dpx  押:切替 BOOT短:メニュー", fpx);
        }
    } else if (kbd_connected) {
        if (w >= 640) {
            snprintf(linfo, sizeof(linfo), "%dpx  /:検索 e:編集 m:MD/TXT ^G:同期", fpx);
        } else {
            snprintf(linfo, sizeof(linfo), "%dpx  /:検索 e:編集", fpx);
        }
    } else {
        if (w >= 640) {
            snprintf(linfo, sizeof(linfo), "%dpx  押:一覧  BOOT短:メニュー", fpx);
        } else {
            snprintf(linfo, sizeof(linfo), "%dpx  BOOT短:メニュー", fpx);
        }
    }
    int left_x = 8 + pw + 8;
    if (right_edge - left_x > 20) {
        epd_gfx_draw_text_truncated(fb, left_x, bar_y + 5, right_edge - left_x, linfo, f16, EPD_GFX_BLACK);
    }
}

void reader_doc_render_page_ex(const reader_doc_t *rd,
                               size_t page_idx,
                               int focused_line_idx,
                               uint8_t *fb,
                               const char *filename,
                               const char *ble_status,
                               int bat_pct,
                               bool is_charging)
{
    if (!rd || !fb) return;
    epd_gfx_clear(fb, EPD_GFX_WHITE);

    bool task_focused = false;

    if (rd->page_starts && rd->page_count > 0) {
        if (page_idx >= rd->page_count) page_idx = rd->page_count - 1;
        uint32_t l_start = rd->page_starts[page_idx];
        uint32_t l_end = rd->page_starts[page_idx + 1];

        int w = epd_gfx_width();
        int pen_y = READER_MARGIN_TOP;

        for (uint32_t li = l_start; li < l_end && li < rd->line_count; li++) {
            const reader_line_t *ln = &rd->lines[li];

            /* Blockquote left bar(s) */
            for (uint8_t q = 0; q < ln->quote_depth; q++) {
                int qx = READER_MARGIN_X + (int)q * READER_QUOTE_INDENT;
                epd_gfx_fill_rect(fb, qx, pen_y, 3, ln->height, EPD_GFX_BLACK);
            }

            if (ln->kind == READER_LINE_SPACER) {
                pen_y += ln->height;
                continue;
            }

            if (ln->kind == READER_LINE_HR) {
                int ry = pen_y + ln->height / 2;
                epd_gfx_fill_rect_dither(fb, ln->left_x, ry, w - ln->left_x - READER_MARGIN_X, 2, EPD_DITHER_50);
                pen_y += ln->height;
                continue;
            }

            if (ln->kind == READER_LINE_CODE) {
                int box_x = ln->left_x - READER_CODE_PAD_X;
                int box_w = w - box_x - READER_MARGIN_X;
                int top_pad = (ln->flags & LINE_FLAG_CODE_FIRST) ? 4 : 0;
                /* 25% halftone outer margin + clean white inner reading strip */
                epd_gfx_fill_rect_dither(fb, box_x, pen_y, box_w, ln->height, EPD_DITHER_25);
                epd_gfx_fill_rect(fb, box_x + 4, pen_y + top_pad, box_w - 8,
                                  ln->height - top_pad - ((ln->flags & LINE_FLAG_CODE_LAST) ? 4 : 0),
                                  EPD_GFX_WHITE);
                epd_gfx_vline(fb, box_x, pen_y, ln->height, EPD_GFX_BLACK);
                epd_gfx_vline(fb, box_x + box_w - 1, pen_y, ln->height, EPD_GFX_BLACK);
                if (ln->flags & LINE_FLAG_CODE_FIRST) {
                    epd_gfx_hline(fb, box_x, pen_y, box_w, EPD_GFX_BLACK);
                }
                if (ln->flags & LINE_FLAG_CODE_LAST) {
                    epd_gfx_hline(fb, box_x, pen_y + ln->height - 1, box_w, EPD_GFX_BLACK);
                }

                for (uint16_t ri = 0; ri < ln->run_count; ri++) {
                    const reader_run_t *r = &rd->runs[ln->first_run + ri];
                    const epd_font_t *f = resolve_role_font(rd->body_font_idx, r->font_role);
                    if (f && r->text_len > 0) {
                        draw_run_slice(fb, ln->left_x + r->x_offset, pen_y + top_pad + 2,
                                       rd->text_pool + r->text_off, r->text_len, f, EPD_GFX_BLACK);
                    }
                }
                pen_y += ln->height;
                continue;
            }

            /* Normal / Heading / List / Task / Table text line */
            bool is_task = (ln->flags & READER_LINE_FLAG_TASK_ITEM) != 0;
            bool is_focused = (focused_line_idx >= 0 && li == (uint32_t)focused_line_idx);
            int text_h = ln->height - READER_LINE_GAP;
            if (text_h < 16) text_h = ln->height;
            uint8_t fg = EPD_GFX_BLACK;

            if (is_focused) {
                int slot_w = is_task ? checkbox_slot_width(rd->body_font_idx) : 0;
                int pill_x = ln->left_x - slot_w - 6;
                if (pill_x < 4) pill_x = 4;
                int pill_w = w - pill_x - (READER_MARGIN_X - 6);
                if (pill_w > 0) {
                    epd_gfx_fill_rounded_rect(fb, pill_x, pen_y - 1, pill_w, text_h + 2, 4, EPD_GFX_BLACK);
                    fg = EPD_GFX_WHITE;
                }
                if (is_task) task_focused = true;
            }

            if (is_task) {
                int sz = checkbox_box_size(rd->body_font_idx);
                int cb_x = ln->left_x - checkbox_slot_width(rd->body_font_idx);
                int cb_y = pen_y + (text_h - sz) / 2;
                if (cb_y < pen_y) cb_y = pen_y;
                draw_task_checkbox(fb, cb_x, cb_y, sz,
                                   (ln->flags & READER_LINE_FLAG_TASK_CHECKED) != 0, fg);
            }

            for (uint16_t ri = 0; ri < ln->run_count; ri++) {
                const reader_run_t *r = &rd->runs[ln->first_run + ri];
                const epd_font_t *f = resolve_role_font(rd->body_font_idx, r->font_role);
                if (!f || r->text_len == 0) continue;

                int rx = ln->left_x + r->x_offset;
                int ry = pen_y;

                /* Inline code badge box */
                if (r->flags & READER_RUN_CODE) {
                    epd_gfx_rect(fb, rx - 2, ry, r->width + 4, f->line_height + 2, fg);
                    ry += 1;
                }

                draw_run_slice(fb, rx, ry, rd->text_pool + r->text_off, r->text_len, f, fg);

                /* Underline for *italic* or [link] */
                if (r->flags & (READER_RUN_ITALIC | READER_RUN_LINK)) {
                    epd_gfx_hline(fb, rx, ry + f->line_height - 1, r->width, fg);
                }

                /* Strikethrough for ~~del~~ */
                if (r->flags & READER_RUN_STRIKE) {
                    epd_gfx_hline(fb, rx, ry + (f->line_height / 2), r->width, fg);
                }
            }

            /* Heading bottom rule (H1 = 2px, H2 = 1px) */
            if (ln->flags & LINE_FLAG_HEADING_RULE) {
                int rule_y = pen_y + ln->height - 4;
                int rule_w = w - ln->left_x - READER_MARGIN_X;
                epd_gfx_hline(fb, ln->left_x, rule_y, rule_w, fg);
                if (ln->heading_level == 1) {
                    epd_gfx_hline(fb, ln->left_x, rule_y + 1, rule_w, fg);
                }
            }

            pen_y += ln->height;
        }
    }

    render_reader_status_bar(rd, page_idx, task_focused, fb, filename, ble_status, bat_pct, is_charging);
}

void reader_doc_render_page(const reader_doc_t *rd,
                            size_t page_idx,
                            uint8_t *fb,
                            const char *filename,
                            const char *ble_status,
                            int bat_pct,
                            bool is_charging)
{
    reader_doc_render_page_ex(rd, page_idx, -1, fb, filename, ble_status, bat_pct, is_charging);
}
