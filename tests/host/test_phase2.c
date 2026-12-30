#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ble_hid_kbd.h"
#include "doc_buffer.h"
#include "editor_ui.h"
#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "jp_input.h"

typedef struct {
    kbd_event_t evts[16];
    size_t count;
} evt_collector_t;

static void collect_cb(const kbd_event_t *evt, void *ctx)
{
    evt_collector_t *c = (evt_collector_t *)ctx;
    if (c->count < 16) {
        c->evts[c->count++] = *evt;
    }
}

static void nkro_set(uint8_t *rep, uint8_t usage)
{
    /* ZMK NKRO: Byte 0=mods, Byte 1=reserved pad, Byte 2.. = usage bitmap */
    rep[2 + (usage >> 3)] |= (uint8_t)(1U << (usage & 7U));
}

static void test_ble_hid_zmk_nkro_and_6kro(void)
{
    ble_hid_kbd_parser_t parser;
    ble_hid_kbd_parser_reset(&parser);
    evt_collector_t col = {0};

    /* 1. ZMK Standard 15-byte NKRO: simultaneous 'a' (0x04) + 'k' (0x0E) + Shift */
    uint8_t nkro15[15] = {0};
    nkro15[0] = HID_MOD_LSHIFT;
    nkro_set(nkro15, HID_KEY_A);
    nkro_set(nkro15, 0x0E); /* 'k' */

    size_t n = ble_hid_kbd_parse_report(&parser, nkro15, sizeof(nkro15), collect_cb, &col);
    assert(n == 2 && col.count == 2);
    assert(col.evts[0].key == KBD_KEY_CHAR && col.evts[0].ascii == 'A');
    assert(col.evts[1].key == KBD_KEY_CHAR && col.evts[1].ascii == 'K');

    /* Holding same keys must NOT re-emit key-down */
    col.count = 0;
    n = ble_hid_kbd_parse_report(&parser, nkro15, sizeof(nkro15), collect_cb, &col);
    assert(n == 0 && col.count == 0);

    /* Adding a 3rd key while holding first two emits ONLY the new key */
    nkro_set(nkro15, HID_KEY_1); /* Shift+1 -> '!' */
    n = ble_hid_kbd_parse_report(&parser, nkro15, sizeof(nkro15), collect_cb, &col);
    assert(n == 1 && col.evts[0].ascii == '!');

    /* 2. ZMK Extended 21-byte NKRO: LANG1 (0x90) and LANG2 (0x91) */
    uint8_t nkro21[21] = {0};
    nkro_set(nkro21, HID_KEY_LANG1);
    col.count = 0;
    n = ble_hid_kbd_parse_report(&parser, nkro21, sizeof(nkro21), collect_cb, &col);
    assert(n == 1 && col.evts[0].key == KBD_KEY_LANG1);

    memset(nkro21, 0, sizeof(nkro21));
    nkro_set(nkro21, HID_KEY_LANG2);
    col.count = 0;
    n = ble_hid_kbd_parse_report(&parser, nkro21, sizeof(nkro21), collect_cb, &col);
    assert(n == 1 && col.evts[0].key == KBD_KEY_LANG2);

    /* 3. Standard Boot 6KRO 8-byte report */
    ble_hid_kbd_parser_reset(&parser);
    uint8_t boot8[8] = {HID_MOD_RSHIFT, 0x00, HID_KEY_APOSTROPHE, HID_KEY_SLASH, 0, 0, 0, 0};
    col.count = 0;
    n = ble_hid_kbd_parse_report(&parser, boot8, sizeof(boot8), collect_cb, &col);
    assert(n == 2);
    assert(col.evts[0].ascii == '"');
    assert(col.evts[1].ascii == '?');

    /* 4. Composite ZMK Report Map (Keyboard ID=1, Consumer ID=2, Cirque Mouse ID=3) */
    const uint8_t zmk_composite_map[] = {
        /* Keyboard Collection (Report ID 1, NKRO) */
        0x05, 0x01,       /* Usage Page (Generic Desktop) */
        0x09, 0x06,       /* Usage (Keyboard) */
        0xA1, 0x01,       /* Collection (Application) */
        0x85, 0x01,       /*   Report ID (1) */
        0x05, 0x07,       /*   Usage Page (Keyboard/Keypad) */
        0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
        0x95, 0x01, 0x75, 0x08, 0x81, 0x03, /* Reserved byte */
        0x19, 0x00, 0x29, 0x67, 0x75, 0x01, 0x95, 0x68, 0x81, 0x02, /* NKRO bitmap */
        0xC0,             /* End Collection */
        /* Consumer Control Collection (Report ID 2) */
        0x05, 0x0C,       /* Usage Page (Consumer) */
        0x09, 0x01,       /* Usage (Consumer Control) */
        0xA1, 0x01,       /* Collection (Application) */
        0x85, 0x02,       /*   Report ID (2) */
        0x15, 0x00, 0x26, 0xFF, 0x0F, 0x19, 0x00, 0x2A, 0xFF, 0x0F, 0x75, 0x10, 0x95, 0x06, 0x81, 0x00,
        0xC0,             /* End Collection */
        /* Cirque Mouse / Pointing Collection (Report ID 3) */
        0x05, 0x01,       /* Usage Page (Generic Desktop) */
        0x09, 0x02,       /* Usage (Mouse) */
        0xA1, 0x01,       /* Collection (Application) */
        0x85, 0x03,       /*   Report ID (3) */
        0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x75, 0x01, 0x95, 0x05, 0x81, 0x02,
        0xC0, 0xC0,
    };
    uint32_t kbd_mask = ble_hid_parse_report_map_kbd_ids(zmk_composite_map, sizeof(zmk_composite_map));
    assert(kbd_mask == (1UL << 1)); /* ONLY Report ID 1 is Keyboard; ID 2 (Consumer) & ID 3 (Mouse) excluded */

    printf("[PASS] BLE HID ZMK NKRO (15B/21B) + 6KRO + US layout + Report Map IDs\n");
}

static void feed_string(jp_input_t *jp, const char *in, char *out, size_t cap)
{
    out[0] = '\0';
    size_t len = 0;
    for (const char *p = in; *p; p++) {
        char chunk[32];
        size_t n = jp_input_feed_char(jp, *p, chunk, sizeof(chunk));
        if (n > 0 && len + n < cap) {
            memcpy(out + len, chunk, n);
            len += n;
            out[len] = '\0';
        }
    }
    char tail[32];
    size_t tn = jp_input_flush(jp, true, tail, sizeof(tail));
    if (tn > 0 && len + tn < cap) {
        memcpy(out + len, tail, tn);
        len += tn;
        out[len] = '\0';
    }
}

static void test_jp_romaji_engine(void)
{
    jp_input_t jp;
    char out[256];

    /* Hiragana: nn+ni (konnnichiha), n+consonant, punctuation, brackets, ASCII passthrough */
    jp_input_init(&jp, JP_MODE_HIRAGANA);
    feed_string(&jp, "konnnichiha, sekai! nihongo[tesuto].", out, sizeof(out));
    assert(strcmp(out, "こんにちは、 せかい! にほんご「てすと」。") == 0);

    jp_input_init(&jp, JP_MODE_HIRAGANA);
    feed_string(&jp, "kon'nichiha", out, sizeof(out));
    assert(strcmp(out, "こんにちは") == 0);

    /* Sokuon (double consonant) + Yoon + small kana + n' */
    jp_input_init(&jp, JP_MODE_HIRAGANA);
    feed_string(&jp, "zasshi kitte nippon shacho chotto kin'en", out, sizeof(out));
    assert(strcmp(out, "ざっし きって にっぽん しゃちょ ちょっと きんえん") == 0);

    /* Katakana mode */
    jp_input_init(&jp, JP_MODE_KATAKANA);
    feed_string(&jp, "konpyu-ta- fa-suto", out, sizeof(out));
    assert(strcmp(out, "コンピューター ファースト") == 0);

    /* Backspace inside preedit */
    jp_input_init(&jp, JP_MODE_HIRAGANA);
    char chunk[32];
    assert(jp_input_feed_char(&jp, 'k', chunk, sizeof(chunk)) == 0);
    assert(jp_input_has_preedit(&jp));
    assert(jp_input_backspace(&jp) == true);
    assert(!jp_input_has_preedit(&jp));
    assert(jp_input_backspace(&jp) == false);

    /* Trailing 'n' flushed to ん */
    jp_input_init(&jp, JP_MODE_HIRAGANA);
    assert(jp_input_feed_char(&jp, 'n', chunk, sizeof(chunk)) == 0);
    assert(jp_input_flush(&jp, false, chunk, sizeof(chunk)) == strlen("ん"));
    assert(strcmp(chunk, "ん") == 0);

    /* Uppercase, digits, and Markdown symbols pass through cleanly alongside kana */
    jp_input_init(&jp, JP_MODE_HIRAGANA);
    feed_string(&jp, "# API 2026 tesuto", out, sizeof(out));
    assert(strcmp(out, "# API 2026 てすと") == 0);

    jp_input_init(&jp, JP_MODE_ASCII);
    feed_string(&jp, "# Title 2026", out, sizeof(out));
    assert(strcmp(out, "# Title 2026") == 0);

    printf("[PASS] Japanese Romaji -> Hiragana / Katakana engine\n");
}

static void test_doc_buffer(void)
{
    doc_buffer_t doc;
    assert(doc_buf_init(&doc, 4096));

    /* Load with CRLF normalization */
    const char *init_text = "あいう\r\nABC\r\n漢字";
    assert(doc_buf_load(&doc, init_text, strlen(init_text)));
    assert(doc_buf_utf8_char_count(&doc) == 10); /* あ,い,う,\n,A,B,C,\n,漢,字 */
    assert(!doc_buf_is_dirty(&doc));

    /* Cursor navigation across multi-byte UTF-8 */
    doc_buf_move_right(&doc); /* after あ */
    doc_buf_insert(&doc, "え", strlen("え"));
    size_t len = 0;
    char *all = doc_buf_extract_all(&doc, &len);
    assert(strcmp(all, "あえいう\nABC\n漢字") == 0);
    free(all);

    /* Move down preserves column (col 2 -> after 'B') */
    doc_buf_move_down(&doc);
    size_t line = 0, col = 0;
    doc_buf_cursor_line_col(&doc, &line, &col);
    assert(line == 2 && col == 3);

    /* Delete previous ASCII and Undo/Redo */
    assert(doc_buf_delete_prev_char(&doc)); /* deletes 'B' */
    all = doc_buf_extract_all(&doc, &len);
    assert(strcmp(all, "あえいう\nAC\n漢字") == 0);
    free(all);

    assert(doc_buf_undo(&doc)); /* restores 'B' */
    all = doc_buf_extract_all(&doc, &len);
    assert(strcmp(all, "あえいう\nABC\n漢字") == 0);
    free(all);

    assert(doc_buf_undo(&doc)); /* removes 'え' */
    all = doc_buf_extract_all(&doc, &len);
    assert(strcmp(all, "あいう\nABC\n漢字") == 0);
    free(all);

    assert(doc_buf_redo(&doc)); /* re-inserts 'え' */
    all = doc_buf_extract_all(&doc, &len);
    assert(strcmp(all, "あえいう\nABC\n漢字") == 0);
    free(all);

    /* Dynamic growth beyond initial 4KB */
    for (int i = 0; i < 600; i++) {
        assert(doc_buf_insert(&doc, "あいうえお\n", strlen("あいうえお\n")));
    }
    assert(doc_buf_length(&doc) > 8000);

    doc_buf_free(&doc);
    printf("[PASS] PSRAM Gap Buffer + UTF-8 navigation + Undo/Redo\n");
}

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

static void test_editor_end_to_end(const char *font_path)
{
    size_t fsz = 0;
    uint8_t *fbuf = load_file(font_path, &fsz);
    assert(fbuf != NULL);
    assert(epd_jp_font_init_from_memory(fbuf, fsz) == ESP_OK);

    editor_state_t ed;
    assert(editor_init(&ed));

    /* Type "nihongo" via simulated kbd events in Hiragana mode */
    const char *keys = "nihongo";
    for (const char *p = keys; *p; p++) {
        kbd_event_t evt = { .key = KBD_KEY_CHAR, .ascii = *p };
        bool redraw = false;
        assert(editor_handle_key(&ed, &evt, &redraw) == EDITOR_ACTION_NONE);
        assert(redraw);
    }
    /* Leave 's' in preedit to test preedit rendering */
    kbd_event_t pre = { .key = KBD_KEY_CHAR, .ascii = 's' };
    bool redraw = false;
    editor_handle_key(&ed, &pre, &redraw);
    assert(jp_input_has_preedit(&ed.jp));

    size_t len = 0;
    char *all = doc_buf_extract_all(&ed.doc, &len);
    assert(strcmp(all, "にほんご") == 0);
    free(all);

    /* Render editor to framebuffer and verify non-blank output */
    uint8_t *fb = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    assert(fb != NULL);
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    editor_render(&ed, fb, 0, "BLE:ZMK", 92, false);

    size_t black = 0;
    for (size_t i = 0; i < EPD_GFX_FB_SIZE; i++) {
        if (fb[i] != 0xFF) black++;
    }
    assert(black > 200);

    /* Ctrl+S flushes preedit & returns EDITOR_ACTION_SAVE */
    kbd_event_t save_evt = { .key = KBD_KEY_CHAR, .ascii = 's', .modifiers = KBD_MOD_CTRL };
    assert(editor_handle_key(&ed, &save_evt, &redraw) == EDITOR_ACTION_SAVE);
    assert(!jp_input_has_preedit(&ed.jp));

    /* LANG1 toggles Hiragana <-> Katakana; LANG2 forces ASCII; LANG1 from ASCII -> Hiragana */
    assert(ed.jp.mode == JP_MODE_HIRAGANA);
    kbd_event_t lang1 = { .key = KBD_KEY_LANG1 };
    kbd_event_t lang2 = { .key = KBD_KEY_LANG2 };
    editor_handle_key(&ed, &lang1, &redraw);
    assert(ed.jp.mode == JP_MODE_KATAKANA);
    editor_handle_key(&ed, &lang1, &redraw);
    assert(ed.jp.mode == JP_MODE_HIRAGANA);
    editor_handle_key(&ed, &lang2, &redraw);
    assert(ed.jp.mode == JP_MODE_ASCII);
    editor_handle_key(&ed, &lang1, &redraw);
    assert(ed.jp.mode == JP_MODE_HIRAGANA);

    free(fb);
    editor_deinit(&ed);
    epd_jp_font_deinit();
    free(fbuf);
    printf("[PASS] Editor end-to-end (ZMK input -> Romaji -> GapBuffer -> EPD render)\n");
}

int main(int argc, char **argv)
{
    const char *font_path = (argc > 1) ? argv[1] : "main/jp_fonts.bin";
    test_ble_hid_zmk_nkro_and_6kro();
    test_jp_romaji_engine();
    test_doc_buffer();
    test_editor_end_to_end(font_path);
    printf("ALL PHASE 2 HOST TESTS PASSED!\n");
    return 0;
}
