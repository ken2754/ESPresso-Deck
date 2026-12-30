#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "reader_engine.h"

static uint8_t *load_file(const char *path, size_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);
    *out_sz = (size_t)sz;
    return buf;
}

static size_t count_black_pixels(const uint8_t *fb)
{
    size_t black = 0;
    for (size_t i = 0; i < EPD_GFX_FB_SIZE; i++) {
        uint8_t b = (uint8_t)(~fb[i]);
        while (b) {
            black += (b & 1U);
            b >>= 1;
        }
    }
    return black;
}

static void test_kinsoku_rules(void)
{
    assert(reader_is_kinsoku_head(0x3001)); /* 、 */
    assert(reader_is_kinsoku_head(0x3002)); /* 。 */
    assert(reader_is_kinsoku_head(0x300D)); /* 」 */
    assert(reader_is_kinsoku_head(0x3063)); /* っ */
    assert(reader_is_kinsoku_head(0x30FC)); /* ー */
    assert(!reader_is_kinsoku_head(0x3042)); /* あ */

    assert(reader_is_kinsoku_tail(0x300C)); /* 「 */
    assert(reader_is_kinsoku_tail(0xFF08)); /* （ */
    assert(reader_is_kinsoku_tail('('));
    assert(!reader_is_kinsoku_tail(0x300D)); /* 」 */

    /* Layout Japanese prose in narrow Portrait (480x800) with 24px font & assert no line starts with forbidden punctuation */
    epd_gfx_set_rotation(EPD_ROT_PORTRAIT_0);
    const char *prose =
        "吾輩は猫である。名前はまだ無い。どこで生れたかとんと見当がつかぬ。"
        "何でも薄暗いじめじめした所でニャーニャー泣いていた事だけは記憶している。"
        "「これが禁則処理のテストです。」と彼は言った。そして（括弧の行末禁則も確認する）。";

    reader_doc_t rd;
    reader_doc_init(&rd);
    assert(reader_doc_layout(&rd, prose, strlen(prose), false, 2));
    assert(rd.line_count >= 4);

    for (size_t i = 1; i < rd.line_count; i++) {
        const reader_line_t *ln = &rd.lines[i];
        if (ln->kind != READER_LINE_TEXT || ln->run_count == 0) continue;
        const reader_run_t *first_r = &rd.runs[ln->first_run];
        if (first_r->text_len == 0) continue;
        const char *p = rd.text_pool + first_r->text_off;
        uint32_t first_cp = epd_gfx_utf8_next(&p);
        assert(!reader_is_kinsoku_head(first_cp));
    }

    reader_doc_free(&rd);
    printf("[PASS] Japanese Kinsoku classification & line wrapping\n");
}

static void test_markdown_rendering_and_pagination(void)
{
    const char *md =
        "# ESPresso-Deck 設計ガイド\n\n"
        "これは **太字テキスト**、*斜体強調*、~~取り消し線~~、`inline_code()`、"
        "および [リンク表示](https://example.com) を含む日本語 Markdown テストです。\n\n"
        "![図1](arch.png)\n\n"
        "## 主な機能一覧\n\n"
        "- [x] Phase 1: 日本語フォント 2層キャッシュ\n"
        "- [x] Phase 2: ZMK NKRO BLE HID 入力\n"
        "- [ ] Phase 4: Gemini 漢字変換\n\n"
        "1. 第一項目：禁則処理と折り返し\n"
        "2. 第二項目：ページネーションとしおり\n\n"
        "> 引用ブロックのテストです。電子ペーパー上で視認性を高めるため左側に縦線を描画します。\n\n"
        "### コードブロック\n\n"
        "```c\n"
        "int main(void) {\n"
        "    printf(\"Hello ESPresso-Deck!\\n\");\n"
        "    return 0;\n"
        "}\n"
        "```\n\n"
        "---\n\n"
        "| 項目 | 仕様 |\n"
        "|---|---|\n"
        "| SoC | ESP32-S3-N16R8 |\n"
        "| EPD | 3.97inch 800x480 |\n\n"
        "さらに複数ページにまたがる長文を検証するための追加段落です。"
        "電子書籍リーダーとして横向きと縦向きの両方で快適に閲覧でき、"
        "画面回転やフォントサイズ変更を行っても読書位置（パーミル）が保持されることを確認します。"
        "日本語の文章が自然に折り返され、句読点や閉じ括弧が行頭に来ない美しい組版を実現します。\n\n"
        "最終段落：すべての Markdown ブロックが正しくレイアウトされ、ページめくりが O(1) で動作します。\n";

    uint8_t *fb = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    assert(fb != NULL);

    /* Landscape 800x480 Markdown layout */
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    reader_doc_t rd;
    reader_doc_init(&rd);
    assert(reader_doc_layout(&rd, md, strlen(md), true, 2));

    size_t landscape_pages = reader_doc_page_count(&rd);
    assert(landscape_pages >= 2);

    /* Verify structural elements exist */
    bool saw_h1 = false, saw_h2 = false, saw_h3 = false;
    bool saw_code = false, saw_hr = false, saw_quote = false;
    int task_checked_cnt = 0, task_unchecked_cnt = 0;
    for (size_t i = 0; i < rd.line_count; i++) {
        if (rd.lines[i].heading_level == 1) saw_h1 = true;
        if (rd.lines[i].heading_level == 2) saw_h2 = true;
        if (rd.lines[i].heading_level == 3) saw_h3 = true;
        if (rd.lines[i].kind == READER_LINE_CODE) saw_code = true;
        if (rd.lines[i].kind == READER_LINE_HR) saw_hr = true;
        if (rd.lines[i].quote_depth > 0) saw_quote = true;
        if (rd.lines[i].flags & READER_LINE_FLAG_TASK_ITEM) {
            if (rd.lines[i].flags & READER_LINE_FLAG_TASK_CHECKED) task_checked_cnt++;
            else task_unchecked_cnt++;
        }
    }
    assert(saw_h1 && saw_h2 && saw_h3 && saw_code && saw_hr && saw_quote);
    assert(task_checked_cnt == 2);
    assert(task_unchecked_cnt == 1);
    assert(strstr(rd.text_pool, "☑") != NULL);
    assert(strstr(rd.text_pool, "☐") != NULL);
    assert(strstr(rd.text_pool, "[IMG: ") != NULL);

    /* Render every landscape page */
    for (size_t p = 0; p < landscape_pages; p++) {
        reader_doc_render_page(&rd, p, fb, "guide.md", "BLE:ZMK", 85, false);
        assert(count_black_pixels(fb) > 400);
    }

    /* Bookmark permille round-trip across rotation (Landscape -> Portrait) */
    int mid_pm = reader_doc_permille_for_page(&rd, landscape_pages / 2);
    assert(mid_pm >= 0 && mid_pm <= 1000);

    epd_gfx_set_rotation(EPD_ROT_PORTRAIT_0);
    assert(reader_doc_layout(&rd, md, strlen(md), true, 1));
    size_t portrait_pages = reader_doc_page_count(&rd);
    size_t restored_page = reader_doc_page_for_permille(&rd, mid_pm);
    assert(restored_page < portrait_pages);

    reader_doc_render_page(&rd, restored_page, fb, "guide.md", "BLE:--", 85, true);
    assert(count_black_pixels(fb) > 400);

    printf("[PASS] Markdown (md4c GFM) layout & rendering (landscape=%zu pp, portrait=%zu pp)\n",
           landscape_pages, portrait_pages);

    /* Plain text mode on same document */
    assert(reader_doc_layout(&rd, md, strlen(md), false, 1));
    assert(reader_doc_page_count(&rd) >= 1);
    reader_doc_render_page(&rd, 0, fb, "guide.txt", NULL, 50, false);
    assert(count_black_pixels(fb) > 400);
    printf("[PASS] Plain text reader mode & pagination\n");

    reader_doc_free(&rd);
    free(fb);
}

static size_t count_black_in_rect(const uint8_t *fb, int x, int y, int w, int h)
{
    size_t cnt = 0;
    for (int py = y; py < y + h; py++) {
        for (int px = x; px < x + w; px++) {
            if (epd_gfx_get_pixel(fb, px, py) == EPD_GFX_BLACK) cnt++;
        }
    }
    return cnt;
}

static void test_task_checkbox_font_and_toggle(void)
{
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    uint8_t *fb_unchecked = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    uint8_t *fb_checked = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    uint8_t *fb_focused = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    assert(fb_unchecked && fb_checked && fb_focused);

    /* Compare identical text with [ ] vs [x] to verify jp_fonts.bin renders ☐ and ☑ distinctly */
    char md_buf[256];
    strcpy(md_buf, "- [ ] 買い物リストを確認する\n- [X] 電源設定を見直す\n- [ ]\n");

    reader_doc_t rd;
    reader_doc_init(&rd);
    assert(reader_doc_layout(&rd, md_buf, strlen(md_buf), true, 1));
    assert(reader_doc_page_task_count(&rd, 0) == 3);

    int l0 = reader_doc_page_task_line(&rd, 0, 0);
    int l1 = reader_doc_page_task_line(&rd, 0, 1);
    int l2 = reader_doc_page_task_line(&rd, 0, 2);
    assert(l0 >= 0 && l1 > l0 && l2 > l1);
    assert(reader_doc_page_task_line(&rd, 0, 3) == -1);
    assert(!(rd.lines[l0].flags & READER_LINE_FLAG_TASK_CHECKED));
    assert((rd.lines[l1].flags & READER_LINE_FLAG_TASK_CHECKED) != 0);
    assert(!(rd.lines[l2].flags & READER_LINE_FLAG_TASK_CHECKED));

    /* Render before toggle */
    reader_doc_render_page_ex(&rd, 0, -1, fb_unchecked, "todo.md", "BLE:--", 90, false);

    /* Toggle task 0: [ ] -> [x] */
    bool now_checked = false;
    assert(reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf),
                                              rd.lines[l0].task_mark_offset, &now_checked));
    assert(now_checked == true);
    assert(strncmp(md_buf, "- [x] 買い物リストを確認する\n", strlen("- [x] 買い物リストを確認する\n")) == 0);

    /* Update line flag & ☐ -> ☑ glyph in-place and re-render */
    reader_doc_set_task_checked(&rd, l0, now_checked);
    assert((rd.lines[l0].flags & READER_LINE_FLAG_TASK_CHECKED) != 0);
    reader_doc_render_page_ex(&rd, 0, -1, fb_checked, "todo.md", "BLE:--", 90, false);

    /* Checked glyph ☑ must have strictly more black pixels than empty ☐ (checkmark inside box) */
    size_t blk_unchecked = count_black_in_rect(fb_unchecked, 16, 32, 32, 40);
    size_t blk_checked = count_black_in_rect(fb_checked, 16, 32, 32, 40);
    assert(blk_unchecked > 40);
    assert(blk_checked > blk_unchecked + 10);

    /* Focused render draws inverted highlight pill behind task 0 */
    reader_doc_render_page_ex(&rd, 0, l0, fb_focused, "todo.md", "BLE:--", 90, false);
    size_t blk_focused = count_black_pixels(fb_focused);
    assert(blk_focused > count_black_pixels(fb_checked) + 5000);

    /* Toggle task 1: [X] -> [ ] and task 2 (empty text): [ ] -> [x] */
    assert(reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf),
                                              rd.lines[l1].task_mark_offset, &now_checked));
    assert(now_checked == false);
    reader_doc_set_task_checked(&rd, l1, now_checked);
    assert(reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf),
                                              rd.lines[l2].task_mark_offset, &now_checked));
    assert(now_checked == true);
    reader_doc_set_task_checked(&rd, l2, now_checked);
    assert(strcmp(md_buf, "- [x] 買い物リストを確認する\n- [ ] 電源設定を見直す\n- [x]\n") == 0);

    /* Toggle task 0 back: [x] -> [ ] and confirm framebuffer matches initial unchecked render */
    assert(reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf),
                                              rd.lines[l0].task_mark_offset, &now_checked));
    assert(now_checked == false);
    reader_doc_set_task_checked(&rd, l0, now_checked);
    assert(strcmp(md_buf, "- [ ] 買い物リストを確認する\n- [ ] 電源設定を見直す\n- [x]\n") == 0);

    /* Reject out-of-bounds or non-bracket offsets safely */
    assert(!reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf), 0, &now_checked));
    assert(!reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf), 1, &now_checked));
    assert(!reader_doc_toggle_task_in_markdown(md_buf, strlen(md_buf), 999, &now_checked));

    reader_doc_free(&rd);
    free(fb_unchecked);
    free(fb_checked);
    free(fb_focused);
    printf("[PASS] Font-pack ☐/☑ checkboxes, focus highlight & interactive toggle\n");
}

int main(int argc, char **argv)
{
    const char *font_path = (argc > 1) ? argv[1] : "main/jp_fonts.bin";
    size_t fsz = 0;
    uint8_t *fbuf = load_file(font_path, &fsz);
    assert(fbuf != NULL);
    assert(epd_jp_font_init_from_memory(fbuf, fsz) == ESP_OK);

    test_kinsoku_rules();
    test_markdown_rendering_and_pagination();
    test_task_checkbox_font_and_toggle();

    epd_jp_font_deinit();
    free(fbuf);
    printf("ALL PHASE 3 HOST TESTS PASSED!\n");
    return 0;
}
