#include "epd_gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EPD_FB_STRIDE_BYTES (EPD_GFX_FB_WIDTH / 8) /* 100 bytes per physical row */

static epd_rotation_t s_rotation = EPD_ROT_LANDSCAPE_90;

void epd_gfx_set_rotation(epd_rotation_t rot)
{
    s_rotation = rot;
}

epd_rotation_t epd_gfx_get_rotation(void)
{
    return s_rotation;
}

int epd_gfx_width(void)
{
    if (s_rotation == EPD_ROT_PORTRAIT_0 || s_rotation == EPD_ROT_PORTRAIT_180) {
        return 480;
    }
    return 800;
}

int epd_gfx_height(void)
{
    if (s_rotation == EPD_ROT_PORTRAIT_0 || s_rotation == EPD_ROT_PORTRAIT_180) {
        return 800;
    }
    return 480;
}

static inline void map_to_physical(int x, int y, int *phys_x, int *phys_y)
{
    /*
     * Derived from ESPresso's verified upright portrait mapping:
     *   Portrait_0 (480x800): phys_x = y, phys_y = x
     * All 4 rotations preserve right-handed upright orientation (det = +1).
     */
    switch (s_rotation) {
        case EPD_ROT_PORTRAIT_0:
            *phys_x = y;
            *phys_y = x;
            break;
        case EPD_ROT_PORTRAIT_180:
            *phys_x = (EPD_GFX_FB_WIDTH - 1) - y;
            *phys_y = (EPD_GFX_FB_HEIGHT - 1) - x;
            break;
        case EPD_ROT_LANDSCAPE_270:
            *phys_x = x;
            *phys_y = (EPD_GFX_FB_HEIGHT - 1) - y;
            break;
        case EPD_ROT_LANDSCAPE_90:
        default:
            *phys_x = (EPD_GFX_FB_WIDTH - 1) - x;
            *phys_y = y;
            break;
    }
}

uint32_t epd_gfx_utf8_next(const char **p)
{
    const uint8_t *s = (const uint8_t *)(*p);
    if (!s || *s == 0) return 0;

    uint8_t c0 = s[0];
    if (c0 < 0x80) {
        *p += 1;
        return c0;
    }
    if ((c0 & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *p += 2;
        return ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *p += 3;
        return ((uint32_t)(c0 & 0x0F) << 12) |
               ((uint32_t)(s[1] & 0x3F) << 6) |
               (uint32_t)(s[2] & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *p += 4;
        return ((uint32_t)(c0 & 0x07) << 18) |
               ((uint32_t)(s[1] & 0x3F) << 12) |
               ((uint32_t)(s[2] & 0x3F) << 6) |
               (uint32_t)(s[3] & 0x3F);
    }
    *p += 1;
    return '?';
}

static uint32_t normalize_latin_cp(uint32_t cp)
{
    if (cp >= 0x00C0 && cp <= 0x00C5) return 'A';
    if (cp == 0x00C7) return 'C';
    if (cp >= 0x00C8 && cp <= 0x00CB) return 'E';
    if (cp >= 0x00CC && cp <= 0x00CF) return 'I';
    if (cp == 0x00D1) return 'N';
    if ((cp >= 0x00D2 && cp <= 0x00D6) || cp == 0x00D8) return 'O';
    if (cp >= 0x00D9 && cp <= 0x00DC) return 'U';
    if (cp == 0x00DD) return 'Y';
    if (cp >= 0x00E0 && cp <= 0x00E5) return 'a';
    if (cp == 0x00E7) return 'c';
    if (cp >= 0x00E8 && cp <= 0x00EB) return 'e';
    if (cp >= 0x00EC && cp <= 0x00EF) return 'i';
    if (cp == 0x00F1) return 'n';
    if ((cp >= 0x00F2 && cp <= 0x00F6) || cp == 0x00F8) return 'o';
    if (cp >= 0x00F9 && cp <= 0x00FC) return 'u';
    if (cp == 0x00FD || cp == 0x00FF) return 'y';
    return cp;
}

static bool resolve_glyph(const epd_font_t *font, uint32_t cp,
                          epd_glyph_t *out_glyph, const uint8_t **out_bitmap)
{
    if (!font) return false;
    if (cp >= 0x0300 && cp <= 0x036F) return false; // Combining marks

    cp = normalize_latin_cp(cp);

    if (font->ext_font != NULL) {
        return epd_jp_font_find_glyph(font->ext_font, cp, out_glyph, out_bitmap);
    }

    if (!font->glyphs || font->glyph_count == 0) return false;
    for (uint16_t i = 0; i < font->glyph_count; i++) {
        if (font->glyphs[i].codepoint == cp) {
            const epd_glyph_t *g = &font->glyphs[i];
            if (out_glyph) *out_glyph = *g;
            if (out_bitmap) {
                *out_bitmap = (g->width > 0 && g->height > 0 && font->bitmap)
                                  ? (font->bitmap + g->bitmap_offset)
                                  : NULL;
            }
            return true;
        }
    }
    return false;
}

void epd_gfx_clear(uint8_t *fb, uint8_t color)
{
    if (!fb) return;
    memset(fb, color ? 0xFF : 0x00, EPD_GFX_FB_SIZE);
}

void epd_gfx_pixel(uint8_t *fb, int x, int y, uint8_t color)
{
    int w = epd_gfx_width();
    int h = epd_gfx_height();
    if (!fb || x < 0 || x >= w || y < 0 || y >= h) return;

    int px, py;
    map_to_physical(x, y, &px, &py);
    size_t idx = (size_t)py * EPD_FB_STRIDE_BYTES + ((size_t)px >> 3);
    uint8_t mask = (uint8_t)(0x80U >> (px & 7));
    if (color) {
        fb[idx] |= mask;
    } else {
        fb[idx] &= (uint8_t)(~mask);
    }
}

uint8_t epd_gfx_get_pixel(const uint8_t *fb, int x, int y)
{
    int w = epd_gfx_width();
    int h = epd_gfx_height();
    if (!fb || x < 0 || x >= w || y < 0 || y >= h) return EPD_GFX_WHITE;

    int px, py;
    map_to_physical(x, y, &px, &py);
    size_t idx = (size_t)py * EPD_FB_STRIDE_BYTES + ((size_t)px >> 3);
    uint8_t mask = (uint8_t)(0x80U >> (px & 7));
    return (fb[idx] & mask) ? EPD_GFX_WHITE : EPD_GFX_BLACK;
}

void epd_gfx_hline(uint8_t *fb, int x, int y, int w, uint8_t color)
{
    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    if (!fb || w <= 0 || y < 0 || y >= ch) return;
    int x0 = (x < 0) ? 0 : x;
    int x1 = (x + w - 1 >= cw) ? (cw - 1) : (x + w - 1);
    for (int lx = x0; lx <= x1; lx++) {
        epd_gfx_pixel(fb, lx, y, color);
    }
}

void epd_gfx_vline(uint8_t *fb, int x, int y, int h, uint8_t color)
{
    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    if (!fb || h <= 0 || x < 0 || x >= cw) return;
    int y0 = (y < 0) ? 0 : y;
    int y1 = (y + h - 1 >= ch) ? (ch - 1) : (y + h - 1);
    for (int ly = y0; ly <= y1; ly++) {
        epd_gfx_pixel(fb, x, ly, color);
    }
}

void epd_gfx_line(uint8_t *fb, int x0, int y0, int x1, int y1, uint8_t color)
{
    if (!fb) return;
    if (y0 == y1) {
        int xmin = (x0 < x1) ? x0 : x1;
        epd_gfx_hline(fb, xmin, y0, abs(x1 - x0) + 1, color);
        return;
    }
    if (x0 == x1) {
        int ymin = (y0 < y1) ? y0 : y1;
        epd_gfx_vline(fb, x0, ymin, abs(y1 - y0) + 1, color);
        return;
    }

    int dx = abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        epd_gfx_pixel(fb, x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void epd_gfx_rect(uint8_t *fb, int x, int y, int w, int h, uint8_t color)
{
    if (!fb || w <= 0 || h <= 0) return;
    epd_gfx_hline(fb, x, y, w, color);
    if (h > 1) epd_gfx_hline(fb, x, y + h - 1, w, color);
    if (h > 2) {
        epd_gfx_vline(fb, x, y + 1, h - 2, color);
        if (w > 1) epd_gfx_vline(fb, x + w - 1, y + 1, h - 2, color);
    }
}

void epd_gfx_fill_rect(uint8_t *fb, int x, int y, int w, int h, uint8_t color)
{
    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    if (!fb || w <= 0 || h <= 0) return;
    int x0 = (x < 0) ? 0 : x;
    int x1 = (x + w > cw) ? cw : (x + w);
    int y0 = (y < 0) ? 0 : y;
    int y1 = (y + h > ch) ? ch : (y + h);
    for (int ly = y0; ly < y1; ly++) {
        for (int lx = x0; lx < x1; lx++) {
            epd_gfx_pixel(fb, lx, ly, color);
        }
    }
}

void epd_gfx_fill_rect_dither(uint8_t *fb, int x, int y, int w, int h, epd_dither_t pattern)
{
    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    if (!fb || w <= 0 || h <= 0) return;
    int x0 = (x < 0) ? 0 : x;
    int x1 = (x + w > cw) ? cw : (x + w);
    int y0 = (y < 0) ? 0 : y;
    int y1 = (y + h > ch) ? ch : (y + h);

    for (int ly = y0; ly < y1; ly++) {
        for (int lx = x0; lx < x1; lx++) {
            bool is_black = false;
            if (pattern == EPD_DITHER_25) {
                is_black = (((lx & 1) == 0) && ((ly & 1) == 0));
            } else if (pattern == EPD_DITHER_50) {
                is_black = (((lx + ly) & 1) == 0);
            } else { // EPD_DITHER_75
                is_black = !(((lx & 1) == 0) && ((ly & 1) == 0));
            }
            epd_gfx_pixel(fb, lx, ly, is_black ? EPD_GFX_BLACK : EPD_GFX_WHITE);
        }
    }
}

static void draw_circle_quadrants(uint8_t *fb, int cx0, int cy0, int cx1, int cy1,
                                  int dx, int dy, uint8_t color)
{
    epd_gfx_pixel(fb, cx0 - dx, cy0 - dy, color);
    epd_gfx_pixel(fb, cx0 - dy, cy0 - dx, color);
    epd_gfx_pixel(fb, cx1 + dx, cy0 - dy, color);
    epd_gfx_pixel(fb, cx1 + dy, cy0 - dx, color);
    epd_gfx_pixel(fb, cx0 - dx, cy1 + dy, color);
    epd_gfx_pixel(fb, cx0 - dy, cy1 + dx, color);
    epd_gfx_pixel(fb, cx1 + dx, cy1 + dy, color);
    epd_gfx_pixel(fb, cx1 + dy, cy1 + dx, color);
}

void epd_gfx_rounded_rect(uint8_t *fb, int x, int y, int w, int h, int r, uint8_t color)
{
    if (!fb || w <= 0 || h <= 0) return;
    if (r <= 0) { epd_gfx_rect(fb, x, y, w, h, color); return; }
    int max_r = ((w < h) ? w : h) / 2;
    if (r > max_r) r = max_r;

    epd_gfx_hline(fb, x + r, y, w - 2 * r, color);
    epd_gfx_hline(fb, x + r, y + h - 1, w - 2 * r, color);
    epd_gfx_vline(fb, x, y + r, h - 2 * r, color);
    epd_gfx_vline(fb, x + w - 1, y + r, h - 2 * r, color);

    int cx0 = x + r, cy0 = y + r, cx1 = x + w - 1 - r, cy1 = y + h - 1 - r;
    int dx = 0, dy = r, d = 1 - r;
    draw_circle_quadrants(fb, cx0, cy0, cx1, cy1, dx, dy, color);
    while (dx < dy) {
        dx++;
        if (d < 0) d += 2 * dx + 1;
        else { dy--; d += 2 * (dx - dy) + 1; }
        draw_circle_quadrants(fb, cx0, cy0, cx1, cy1, dx, dy, color);
    }
}

void epd_gfx_fill_rounded_rect(uint8_t *fb, int x, int y, int w, int h, int r, uint8_t color)
{
    if (!fb || w <= 0 || h <= 0) return;
    if (r <= 0) { epd_gfx_fill_rect(fb, x, y, w, h, color); return; }
    int max_r = ((w < h) ? w : h) / 2;
    if (r > max_r) r = max_r;

    epd_gfx_fill_rect(fb, x, y + r, w, h - 2 * r, color);
    int cx0 = x + r, cy0 = y + r, cy1 = y + h - 1 - r;
    int span_base = w - 2 * r;
    int dx = 0, dy = r, d = 1 - r;
    while (dx <= dy) {
        epd_gfx_hline(fb, cx0 - dx, cy0 - dy, span_base + 2 * dx, color);
        epd_gfx_hline(fb, cx0 - dx, cy1 + dy, span_base + 2 * dx, color);
        epd_gfx_hline(fb, cx0 - dy, cy0 - dx, span_base + 2 * dy, color);
        epd_gfx_hline(fb, cx0 - dy, cy1 + dx, span_base + 2 * dy, color);
        dx++;
        if (d < 0) d += 2 * dx + 1;
        else { dy--; d += 2 * (dx - dy) + 1; }
    }
}

void epd_gfx_invert_rect(uint8_t *fb, int x, int y, int w, int h)
{
    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    if (!fb || w <= 0 || h <= 0) return;
    int x0 = (x < 0) ? 0 : x;
    int x1 = (x + w > cw) ? cw : (x + w);
    int y0 = (y < 0) ? 0 : y;
    int y1 = (y + h > ch) ? ch : (y + h);

    for (int ly = y0; ly < y1; ly++) {
        for (int lx = x0; lx < x1; lx++) {
            int px, py;
            map_to_physical(lx, ly, &px, &py);
            size_t idx = (size_t)py * EPD_FB_STRIDE_BYTES + ((size_t)px >> 3);
            fb[idx] ^= (uint8_t)(0x80U >> (px & 7));
        }
    }
}

void epd_gfx_copy_rect(uint8_t *dst_fb, const uint8_t *src_fb, int x, int y, int w, int h)
{
    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    if (!dst_fb || !src_fb || w <= 0 || h <= 0) return;
    int x0 = (x < 0) ? 0 : x;
    int x1 = (x + w > cw) ? cw : (x + w);
    int y0 = (y < 0) ? 0 : y;
    int y1 = (y + h > ch) ? ch : (y + h);

    for (int ly = y0; ly < y1; ly++) {
        for (int lx = x0; lx < x1; lx++) {
            epd_gfx_pixel(dst_fb, lx, ly, epd_gfx_get_pixel(src_fb, lx, ly));
        }
    }
}

int epd_gfx_char_advance(const epd_font_t *font, uint32_t codepoint)
{
    epd_glyph_t g;
    if (resolve_glyph(font, codepoint, &g, NULL)) {
        return g.x_advance;
    }
    return 0;
}

int epd_gfx_measure_text(const epd_font_t *font, const char *text)
{
    if (!font || !text) return 0;
    int w = 0;
    const char *p = text;
    while (*p) {
        uint32_t cp = epd_gfx_utf8_next(&p);
        if (cp == '\n' || cp == '\r') break;
        w += epd_gfx_char_advance(font, cp);
    }
    return w;
}

void epd_gfx_measure_text_bounds(const epd_font_t *font, const char *text,
                                 int *out_w, int *out_top, int *out_bottom)
{
    if (!font || !text) {
        if (out_w) *out_w = 0;
        if (out_top) *out_top = 0;
        if (out_bottom) *out_bottom = 0;
        return;
    }
    int w = 0, top = 127, bottom = -127;
    const char *p = text;
    while (*p) {
        uint32_t cp = epd_gfx_utf8_next(&p);
        if (cp == '\n' || cp == '\r') break;
        epd_glyph_t g;
        if (!resolve_glyph(font, cp, &g, NULL)) continue;
        if (g.height > 0) {
            if (g.y_offset < top) top = g.y_offset;
            if (g.y_offset + g.height > bottom) bottom = g.y_offset + g.height;
        }
        w += g.x_advance;
    }
    if (top > bottom) {
        top = 0;
        bottom = font->line_height;
    }
    if (out_w) *out_w = w;
    if (out_top) *out_top = top;
    if (out_bottom) *out_bottom = bottom;
}

static void draw_glyph(uint8_t *fb, int pen_x, int pen_y,
                       const epd_glyph_t *g, const uint8_t *bmp, uint8_t color)
{
    if (!g || !bmp || g->width == 0 || g->height == 0) return;
    int gx = pen_x + g->x_offset;
    int gy = pen_y + g->y_offset;
    int row_bytes = (g->width + 7) >> 3;
    int ch = epd_gfx_height();

    for (int row = 0; row < g->height; row++) {
        int ly = gy + row;
        if (ly < 0 || ly >= ch) continue;
        const uint8_t *row_ptr = bmp + row * row_bytes;
        for (int col = 0; col < g->width; col++) {
            if (row_ptr[col >> 3] & (0x80U >> (col & 7))) {
                epd_gfx_pixel(fb, gx + col, ly, color);
            }
        }
    }
}

int epd_gfx_draw_char(uint8_t *fb, int x, int y, uint32_t codepoint,
                      const epd_font_t *font, uint8_t color)
{
    if (!fb || !font) return 0;
    epd_glyph_t g;
    const uint8_t *bmp = NULL;
    if (!resolve_glyph(font, codepoint, &g, &bmp)) return 0;
    draw_glyph(fb, x, y, &g, bmp, color);
    return g.x_advance;
}

void epd_gfx_draw_text(uint8_t *fb, int x, int y, const char *text,
                       const epd_font_t *font, uint8_t color)
{
    if (!fb || !text || !font) return;
    int pen_x = x;
    int pen_y = y;
    const char *p = text;
    while (*p) {
        uint32_t cp = epd_gfx_utf8_next(&p);
        if (cp == '\r') continue;
        if (cp == '\n') {
            pen_x = x;
            pen_y += font->line_height;
            continue;
        }
        pen_x += epd_gfx_draw_char(fb, pen_x, pen_y, cp, font, color);
    }
}

void epd_gfx_draw_text_aligned(uint8_t *fb, int x, int y, int box_w, const char *text,
                               const epd_font_t *font, uint8_t color, epd_align_t align)
{
    if (!fb || !text || !font) return;
    int tw = epd_gfx_measure_text(font, text);
    int draw_x = x;
    if (align == EPD_ALIGN_CENTER) draw_x = x + (box_w - tw) / 2;
    else if (align == EPD_ALIGN_RIGHT) draw_x = x + box_w - tw;
    epd_gfx_draw_text(fb, draw_x, y, text, font, color);
}

void epd_gfx_draw_text_centered_xy(uint8_t *fb, int cx, int cy, const char *text,
                                   const epd_font_t *font, uint8_t color)
{
    if (!fb || !text || !font) return;
    int w = 0, top = 0, bottom = 0;
    epd_gfx_measure_text_bounds(font, text, &w, &top, &bottom);
    epd_gfx_draw_text(fb, cx - (w / 2), cy - ((top + bottom) / 2), text, font, color);
}

void epd_gfx_draw_text_truncated(uint8_t *fb, int x, int y, int max_w, const char *text,
                                 const epd_font_t *font, uint8_t color)
{
    if (!fb || !text || !font || max_w <= 0) return;
    if (epd_gfx_measure_text(font, text) <= max_w) {
        epd_gfx_draw_text(fb, x, y, text, font, color);
        return;
    }

    int ellipsis_w = epd_gfx_measure_text(font, "...");
    if (max_w < ellipsis_w) return;
    int budget = max_w - ellipsis_w;

    int pen_x = x;
    const char *p = text;
    while (*p) {
        uint32_t cp = epd_gfx_utf8_next(&p);
        if (cp == '\n' || cp == '\r') break;
        epd_glyph_t g;
        const uint8_t *bmp = NULL;
        if (!resolve_glyph(font, cp, &g, &bmp)) continue;
        if ((pen_x - x) + g.x_advance > budget) break;
        draw_glyph(fb, pen_x, y, &g, bmp, color);
        pen_x += g.x_advance;
    }
    epd_gfx_draw_text(fb, pen_x, y, "...", font, color);
}

int epd_gfx_draw_text_wrapped(uint8_t *fb, int x, int y, int max_w, int max_y,
                              int line_pitch, int max_lines, const char *text,
                              const epd_font_t *font, uint8_t color,
                              bool ellipsis_on_overflow)
{
    if (!fb || !text || !font || max_w <= 0) return y;
    int pitch = (line_pitch > 0) ? line_pitch : font->line_height;
    if (pitch <= 0) pitch = 16;

    int cur_y = y;
    int lines_drawn = 0;
    const char *p = text;
    int ch = epd_gfx_height();

    while (*p) {
        if (max_lines > 0 && lines_drawn >= max_lines) break;
        if (max_y > 0 && cur_y + pitch > max_y) {
            if (ellipsis_on_overflow && cur_y + font->line_height <= ch) {
                char line_buf[256];
                size_t copy_len = 0;
                const char *eol = p;
                while (*eol && *eol != '\n' && *eol != '\r' && copy_len < sizeof(line_buf) - 1) {
                    line_buf[copy_len++] = *eol++;
                }
                line_buf[copy_len] = '\0';
                epd_gfx_draw_text_truncated(fb, x, cur_y, max_w, line_buf, font, color);
            }
            break;
        }

        if (*p == '\r' || *p == '\n') {
            if (*p == '\r') p++;
            if (*p == '\n') p++;
            cur_y += pitch;
            lines_drawn++;
            continue;
        }

        const char *line_start = p;
        const char *line_end = p;
        int line_w = 0;
        bool hit_nl = false;

        while (*p) {
            if (*p == '\r' || *p == '\n') {
                hit_nl = true;
                break;
            }
            const char *next_p = p;
            uint32_t cp = epd_gfx_utf8_next(&next_p);
            int adv = epd_gfx_char_advance(font, cp);
            if (line_w + adv > max_w && line_end > line_start) break;
            line_w += adv;
            line_end = next_p;
            p = next_p;
        }

        if (hit_nl) {
            if (*p == '\r') p++;
            if (*p == '\n') p++;
        }

        bool is_last = (max_lines > 0 && (lines_drawn + 1) >= max_lines);
        if (is_last && *p != '\0' && ellipsis_on_overflow) {
            int ellipsis_w = epd_gfx_measure_text(font, "...");
            int budget = max_w - ellipsis_w;
            int pen_x = x;
            const char *q = line_start;
            while (q < line_end) {
                uint32_t cp = epd_gfx_utf8_next(&q);
                epd_glyph_t g;
                const uint8_t *bmp = NULL;
                if (!resolve_glyph(font, cp, &g, &bmp)) continue;
                if ((pen_x - x) + g.x_advance > budget) break;
                draw_glyph(fb, pen_x, cur_y, &g, bmp, color);
                pen_x += g.x_advance;
            }
            epd_gfx_draw_text(fb, pen_x, cur_y, "...", font, color);
        } else {
            int pen_x = x;
            const char *q = line_start;
            while (q < line_end) {
                uint32_t cp = epd_gfx_utf8_next(&q);
                pen_x += epd_gfx_draw_char(fb, pen_x, cur_y, cp, font, color);
            }
        }
        cur_y += pitch;
        lines_drawn++;
    }
    return cur_y;
}

int epd_gfx_draw_top_status(uint8_t *fb, int y, int bar_h,
                            const char *ble_status, int bat_pct, bool is_charging)
{
    int w = epd_gfx_width();
    const epd_font_t *f16 = epd_jp_font_get("jp_16_reg");
    if (!fb || !f16) return w - 12;

    bool compact = (w < 600);
    int text_y = y + (bar_h - f16->line_height) / 2;
    if (text_y < y + 2) text_y = y + 2;

    /* 1. Battery badge on far right */
    char bat[24];
    if (compact) {
        if (bat_pct >= 0) snprintf(bat, sizeof(bat), is_charging ? "+%d%%" : "%d%%", bat_pct);
        else snprintf(bat, sizeof(bat), "--%%");
    } else {
        if (bat_pct >= 0) snprintf(bat, sizeof(bat), "BAT:%d%%", bat_pct);
        else snprintf(bat, sizeof(bat), "BAT:--");
    }
    int bat_w = epd_gfx_measure_text(f16, bat) + 10;
    int bat_x = w - bat_w - 8;
    int pill_h = bar_h - 6;
    if (pill_h < 18) pill_h = 18;
    if (is_charging) {
        epd_gfx_fill_rounded_rect(fb, bat_x, y + (bar_h - pill_h) / 2, bat_w, pill_h, 4, EPD_GFX_BLACK);
        epd_gfx_draw_text(fb, bat_x + 5, text_y, bat, f16, EPD_GFX_WHITE);
    } else {
        epd_gfx_draw_text(fb, bat_x + 5, text_y, bat, f16, EPD_GFX_BLACK);
    }

    int right_edge = bat_x - 8;

    /* 2. BLE / Sleep status to the left of battery (auto-abbreviated on portrait) */
    if (ble_status && ble_status[0] != '\0') {
        char ble_buf[48];
        int max_ble_w = compact ? 116 : 230;
        if (compact && strncmp(ble_status, "BLE:", 4) == 0) {
            snprintf(ble_buf, sizeof(ble_buf), "BT:%s", ble_status + 4);
        } else {
            snprintf(ble_buf, sizeof(ble_buf), "%s", ble_status);
        }
        int bw = epd_gfx_measure_text(f16, ble_buf);
        if (bw > max_ble_w) bw = max_ble_w;
        right_edge -= bw;
        epd_gfx_draw_text_truncated(fb, right_edge, text_y, bw, ble_buf, f16, EPD_GFX_BLACK);
        right_edge -= 10;
    }

    return right_edge;
}

