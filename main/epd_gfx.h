#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "epd_jp_font.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Physical 1bpp framebuffer layout (800 x 480, 1 = White, 0 = Black, 48,000 bytes).
 * Logical canvas dimensions adapt dynamically via epd_gfx_set_rotation().
 */
#define EPD_GFX_FB_WIDTH  800
#define EPD_GFX_FB_HEIGHT 480
#define EPD_GFX_FB_SIZE   (EPD_GFX_FB_WIDTH * EPD_GFX_FB_HEIGHT / 8)

#define EPD_GFX_BLACK     0
#define EPD_GFX_WHITE     1

typedef enum {
    EPD_ROT_LANDSCAPE_90 = 0,   // 800x480 Writer's Deck default (90 deg CW from ESPresso portrait)
    EPD_ROT_PORTRAIT_0,         // 480x800 Reader portrait (matches ESPresso upright portrait)
    EPD_ROT_LANDSCAPE_270,      // 800x480 Writer's Deck flipped 180 deg
    EPD_ROT_PORTRAIT_180,       // 480x800 Reader portrait flipped 180 deg
} epd_rotation_t;

typedef enum {
    EPD_ALIGN_LEFT = 0,
    EPD_ALIGN_CENTER,
    EPD_ALIGN_RIGHT,
} epd_align_t;

typedef enum {
    EPD_DITHER_25 = 0,  // Light gray (25% black dots, ideal for code block background)
    EPD_DITHER_50,      // Mid gray (50% checkerboard, ideal for rules/badges/quotes)
    EPD_DITHER_75,      // Dark gray (75% black dots)
} epd_dither_t;

void epd_gfx_set_rotation(epd_rotation_t rot);
epd_rotation_t epd_gfx_get_rotation(void);
int epd_gfx_width(void);
int epd_gfx_height(void);

void epd_gfx_clear(uint8_t *fb, uint8_t color);
void epd_gfx_pixel(uint8_t *fb, int x, int y, uint8_t color);
uint8_t epd_gfx_get_pixel(const uint8_t *fb, int x, int y);
void epd_gfx_hline(uint8_t *fb, int x, int y, int w, uint8_t color);
void epd_gfx_vline(uint8_t *fb, int x, int y, int h, uint8_t color);
void epd_gfx_line(uint8_t *fb, int x0, int y0, int x1, int y1, uint8_t color);
void epd_gfx_rect(uint8_t *fb, int x, int y, int w, int h, uint8_t color);
void epd_gfx_fill_rect(uint8_t *fb, int x, int y, int w, int h, uint8_t color);
void epd_gfx_fill_rect_dither(uint8_t *fb, int x, int y, int w, int h, epd_dither_t pattern);
void epd_gfx_rounded_rect(uint8_t *fb, int x, int y, int w, int h, int r, uint8_t color);
void epd_gfx_fill_rounded_rect(uint8_t *fb, int x, int y, int w, int h, int r, uint8_t color);
void epd_gfx_invert_rect(uint8_t *fb, int x, int y, int w, int h);
void epd_gfx_copy_rect(uint8_t *dst_fb, const uint8_t *src_fb, int x, int y, int w, int h);

uint32_t epd_gfx_utf8_next(const char **p);
int epd_gfx_char_advance(const epd_font_t *font, uint32_t codepoint);
int epd_gfx_measure_text(const epd_font_t *font, const char *text);
void epd_gfx_measure_text_bounds(const epd_font_t *font, const char *text,
                                 int *out_w, int *out_top, int *out_bottom);

int epd_gfx_draw_char(uint8_t *fb, int x, int y, uint32_t codepoint,
                      const epd_font_t *font, uint8_t color);
void epd_gfx_draw_text(uint8_t *fb, int x, int y, const char *text,
                       const epd_font_t *font, uint8_t color);
void epd_gfx_draw_text_aligned(uint8_t *fb, int x, int y, int box_w, const char *text,
                               const epd_font_t *font, uint8_t color, epd_align_t align);
void epd_gfx_draw_text_centered_xy(uint8_t *fb, int cx, int cy, const char *text,
                                   const epd_font_t *font, uint8_t color);
void epd_gfx_draw_text_truncated(uint8_t *fb, int x, int y, int max_w, const char *text,
                                 const epd_font_t *font, uint8_t color);
int epd_gfx_draw_text_wrapped(uint8_t *fb, int x, int y, int max_w, int max_y,
                              int line_pitch, int max_lines, const char *text,
                              const epd_font_t *font, uint8_t color,
                              bool ellipsis_on_overflow);

/**
 * @brief Draw right-aligned BLE + Battery status inside a header bar [y .. y+bar_h),
 *        automatically abbreviating on narrow portrait screens (< 600px).
 * @return Leftmost X edge usable by the title on the left (with padding already subtracted).
 */
int epd_gfx_draw_top_status(uint8_t *fb, int y, int bar_h,
                            const char *ble_status, int bat_pct, bool is_charging);

#ifdef __cplusplus
}
#endif
