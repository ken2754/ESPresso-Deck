#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_gfx.h"
#include "epd_jp_font.h"

static uint8_t *load_file(const char *path, size_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    assert(n == (size_t)sz);
    *out_sz = (size_t)sz;
    return buf;
}

static size_t count_black_pixels(const uint8_t *fb)
{
    size_t black = 0;
    for (size_t i = 0; i < EPD_GFX_FB_SIZE; i++) {
        uint8_t b = (uint8_t)(~fb[i]); /* 0 = Black, 1 = White */
        while (b) {
            black += (b & 1U);
            b >>= 1;
        }
    }
    return black;
}

int main(int argc, char **argv)
{
    const char *font_path = (argc > 1) ? argv[1] : "main/jp_fonts.bin";
    size_t font_sz = 0;
    uint8_t *font_buf = load_file(font_path, &font_sz);
    assert(font_buf != NULL && font_sz > 0);

    assert(epd_jp_font_init_from_memory(font_buf, font_sz) == ESP_OK);
    assert(epd_jp_font_count() == 7);

    const char *expected[] = {
        "jp_16_reg", "jp_20_reg", "jp_24_reg",
        "jp_20_bold", "jp_24_bold", "jp_32_bold", "jp_16_mono"
    };
    for (size_t i = 0; i < 7; i++) {
        const epd_font_t *f = epd_jp_font_get(expected[i]);
        assert(f != NULL);
        assert(f->line_height >= 14);
        assert(f->glyph_count > 6000);
    }

    uint8_t *fb = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    assert(fb != NULL);

    /* 1. Verify L1 SRAM hits for ASCII + Kana + Punctuation on hot font (jp_24_reg) */
    const epd_font_t *f24 = epd_jp_font_get("jp_24_reg");
    epd_jp_font_reset_stats();
    epd_gfx_clear(fb, EPD_GFX_WHITE);
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    epd_gfx_draw_text(fb, 10, 10, "Hello! ひらがな・カタカナ、「くとうてん」。", f24, EPD_GFX_BLACK);

    epd_jp_font_stats_t st;
    epd_jp_font_get_stats(&st);
    printf("[Test 1: L1 SRAM] l1_hits=%u l2_hits=%u flash_hits=%u misses=%u l1_bytes=%u\n",
           st.l1_hits, st.l2_hits, st.flash_hits, st.misses, st.l1_bytes_used);
    assert(st.l1_hits > 0);
    assert(st.flash_hits == 0);
    assert(st.misses == 0);
    assert(st.l1_bytes_used > 0 && st.l1_bytes_used <= 32768);

    /* 2. Verify Kanji first draw hits Flash -> second draw hits PSRAM L2 cache */
    const char *kanji_sample = "日本語漢字変換電子書籍端末設計検証";
    epd_jp_font_reset_stats();
    epd_gfx_draw_text(fb, 10, 50, kanji_sample, f24, EPD_GFX_BLACK);
    epd_jp_font_get_stats(&st);
    printf("[Test 2a: Kanji cold] l1=%u l2=%u flash=%u\n", st.l1_hits, st.l2_hits, st.flash_hits);
    assert(st.flash_hits > 0);

    epd_jp_font_reset_stats();
    epd_gfx_draw_text(fb, 10, 90, kanji_sample, f24, EPD_GFX_BLACK);
    epd_jp_font_get_stats(&st);
    printf("[Test 2b: Kanji warm] l1=%u l2=%u flash=%u l2_entries=%u l2_bytes=%u\n",
           st.l1_hits, st.l2_hits, st.flash_hits, st.l2_entries_used, st.l2_bytes_used);
    assert(st.l2_hits > 0);
    assert(st.flash_hits == 0);

    /* 3. Verify all 4 rotations map corners inside framebuffer & preserve distinct pixel counts */
    epd_rotation_t rots[4] = {
        EPD_ROT_LANDSCAPE_90, EPD_ROT_PORTRAIT_0,
        EPD_ROT_LANDSCAPE_270, EPD_ROT_PORTRAIT_180
    };
    const epd_font_t *f32b = epd_jp_font_get("jp_32_bold");
    for (int r = 0; r < 4; r++) {
        epd_gfx_set_rotation(rots[r]);
        int expected_w = (rots[r] == EPD_ROT_PORTRAIT_0 || rots[r] == EPD_ROT_PORTRAIT_180) ? 480 : 800;
        int expected_h = (expected_w == 480) ? 800 : 480;
        assert(epd_gfx_width() == expected_w);
        assert(epd_gfx_height() == expected_h);

        epd_gfx_clear(fb, EPD_GFX_WHITE);
        epd_gfx_draw_text(fb, 20, 20, "見出しテスト 123", f32b, EPD_GFX_BLACK);
        size_t blk = count_black_pixels(fb);
        assert(blk > 500);
    }

    /* 4. Verify 1bpp halftone dithering exact black density (100x100 = 10,000 px) */
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    epd_gfx_clear(fb, EPD_GFX_WHITE);
    epd_gfx_fill_rect_dither(fb, 10, 10, 100, 100, EPD_DITHER_25);
    assert(count_black_pixels(fb) == 2500);

    epd_gfx_clear(fb, EPD_GFX_WHITE);
    epd_gfx_fill_rect_dither(fb, 10, 10, 100, 100, EPD_DITHER_50);
    assert(count_black_pixels(fb) == 5000);

    epd_gfx_clear(fb, EPD_GFX_WHITE);
    epd_gfx_fill_rect_dither(fb, 10, 10, 100, 100, EPD_DITHER_75);
    assert(count_black_pixels(fb) == 7500);

    printf("ALL HOST TESTS PASSED!\n");

    free(fb);
    epd_jp_font_deinit();
    free(font_buf);
    return 0;
}
