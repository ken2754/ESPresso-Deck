#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "editor_ui.h"
#include "epd_jp_font.h"
#include "gemini_kanji.h"

static bool is_valid_utf8(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x80U) {
            i += 1;
        } else if ((c & 0xE0U) == 0xC0U) {
            if (i + 1 >= len || ((uint8_t)s[i + 1] & 0xC0U) != 0x80U) return false;
            i += 2;
        } else if ((c & 0xF0U) == 0xE0U) {
            if (i + 2 >= len ||
                ((uint8_t)s[i + 1] & 0xC0U) != 0x80U ||
                ((uint8_t)s[i + 2] & 0xC0U) != 0x80U) return false;
            i += 3;
        } else if ((c & 0xF8U) == 0xF0U) {
            if (i + 3 >= len ||
                ((uint8_t)s[i + 1] & 0xC0U) != 0x80U ||
                ((uint8_t)s[i + 2] & 0xC0U) != 0x80U ||
                ((uint8_t)s[i + 3] & 0xC0U) != 0x80U) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

static void test_paragraph_bounds(void)
{
    const char *doc =
        "# たいとる\n"
        "だいいちだんらくのぶんです。\n"
        "\n"
        "だいにだんらくです。\n"
        "にぎょうめもあります。\n"
        "\n"
        "さいごのだんらく。";
    size_t len = strlen(doc);
    size_t s = 0, e = 0;

    /* 1. Cursor in first paragraph */
    gemini_kanji_find_paragraph_bounds(doc, len, 4, &s, &e);
    assert(s == 0);
    assert(strncmp(doc + s, "# たいとる\nだいいちだんらくのぶんです。", e - s) == 0);
    assert(e == strlen("# たいとる\nだいいちだんらくのぶんです。"));

    /* 2. Cursor inside second paragraph */
    const char *p2 = strstr(doc, "にぎょうめ");
    assert(p2 != NULL);
    gemini_kanji_find_paragraph_bounds(doc, len, (size_t)(p2 - doc), &s, &e);
    const char *p2_expected = "だいにだんらくです。\nにぎょうめもあります。";
    assert(e - s == strlen(p2_expected));
    assert(strncmp(doc + s, p2_expected, e - s) == 0);

    /* 3. Cursor at EOF -> final paragraph */
    gemini_kanji_find_paragraph_bounds(doc, len, len, &s, &e);
    const char *p3_expected = "さいごのだんらく。";
    assert(e == len);
    assert(e - s == strlen(p3_expected));
    assert(strncmp(doc + s, p3_expected, e - s) == 0);

    /* 4. Single paragraph (no blank lines) */
    const char *single = "ひとりのだんらく\nにかいぎょう";
    gemini_kanji_find_paragraph_bounds(single, strlen(single), 3, &s, &e);
    assert(s == 0 && e == strlen(single));

    /* 5. Empty text */
    gemini_kanji_find_paragraph_bounds("", 0, 0, &s, &e);
    assert(s == 0 && e == 0);

    printf("[PASS] gemini_kanji_find_paragraph_bounds\n");
}

static void test_chunk_splitting(void)
{
    gemini_chunk_t chunks[GEMINI_KANJI_MAX_CHUNKS];

    /* 1. Short text -> 1 chunk, no context */
    const char *short_txt = "きょうはいいてんきですね。";
    size_t n = gemini_kanji_split_chunks(short_txt, strlen(short_txt), 300, chunks, GEMINI_KANJI_MAX_CHUNKS);
    assert(n == 1);
    assert(chunks[0].start == 0 && chunks[0].len == strlen(short_txt));
    assert(chunks[0].ctx_len == 0);

    /* 2. Paragraph-aligned split ("\n\n") */
    const char *para_doc =
        "だいいちだんらくのてすとぶんです。ここはながめに書いています。\n\n"
        "だいにだんらくのてすとぶんです。ここもながめに書いています。\n\n"
        "だいさんだんらくのてすとぶんです。さいごのぶんです。";
    size_t para_len = strlen(para_doc);
    n = gemini_kanji_split_chunks(para_doc, para_len, 120, chunks, GEMINI_KANJI_MAX_CHUNKS);
    assert(n >= 2);
    size_t reassembled = 0;
    for (size_t i = 0; i < n; i++) {
        assert(chunks[i].start == reassembled);
        assert(chunks[i].len > 0 && chunks[i].len <= 120);
        assert(is_valid_utf8(para_doc + chunks[i].start, chunks[i].len));
        if (i + 1 < n) {
            /* Must end on "\n\n" */
            const char *endp = para_doc + chunks[i].start + chunks[i].len;
            assert(endp[-1] == '\n' && endp[-2] == '\n');
        }
        if (i > 0) {
            assert(chunks[i].ctx_len > 0);
            assert(chunks[i].ctx_start + chunks[i].ctx_len == chunks[i].start);
            assert(is_valid_utf8(para_doc + chunks[i].ctx_start, chunks[i].ctx_len));
        }
        reassembled += chunks[i].len;
    }
    assert(reassembled == para_len);

    /* 3. Heading-aligned split ("\n#") when no "\n\n" exists */
    const char *md_doc =
        "# しょう1\nほんぶんいちぎょうめです。\nほんぶんにぎょうめです。\n"
        "## しょう2\nつぎのせくしょんのほんぶんです。\nさらにぎょうをついか。";
    size_t md_len = strlen(md_doc);
    n = gemini_kanji_split_chunks(md_doc, md_len, 110, chunks, GEMINI_KANJI_MAX_CHUNKS);
    assert(n >= 2);
    /* First split should align cleanly right before "## しょう2" */
    assert(strncmp(md_doc + chunks[1].start, "## ", 3) == 0);

    /* 4. Single long line of 3-byte Japanese UTF-8 (no newlines) -> UTF-8 safe split */
    char long_line[512];
    long_line[0] = '\0';
    for (int i = 0; i < 40; i++) {
        strcat(long_line, "あいうえお"); /* 15 bytes each -> 600? 40*15=600 -> cap 30 */
        if (strlen(long_line) >= 420) break;
    }
    size_t ll_len = strlen(long_line);
    /* Intentionally pick max_chunk_bytes=70 (not divisible by 3!) */
    n = gemini_kanji_split_chunks(long_line, ll_len, 70, chunks, GEMINI_KANJI_MAX_CHUNKS);
    assert(n >= 6);
    reassembled = 0;
    for (size_t i = 0; i < n; i++) {
        assert(chunks[i].start == reassembled);
        assert(chunks[i].len > 0 && chunks[i].len <= 70);
        assert((chunks[i].len % 3) == 0);
        assert(is_valid_utf8(long_line + chunks[i].start, chunks[i].len));
        if (chunks[i].ctx_len > 0) {
            assert(is_valid_utf8(long_line + chunks[i].ctx_start, chunks[i].ctx_len));
        }
        reassembled += chunks[i].len;
    }
    assert(reassembled == ll_len);

    printf("[PASS] gemini_kanji_split_chunks (paragraph, heading, UTF-8 safe)\n");
}

static void test_request_json_and_response_extract(void)
{
    /* 1. Build request JSON without context */
    const char *target = "きょうはにほんごのてすとです。";
    char *json_plain = gemini_kanji_build_request_json(target, strlen(target), NULL, 0);
    assert(json_plain != NULL);

    cJSON *root = cJSON_Parse(json_plain);
    assert(root != NULL);
    cJSON *si = cJSON_GetObjectItem(root, "system_instruction");
    cJSON *si_parts = si ? cJSON_GetObjectItem(si, "parts") : NULL;
    cJSON *si_p0 = si_parts ? cJSON_GetArrayItem(si_parts, 0) : NULL;
    cJSON *si_txt = si_p0 ? cJSON_GetObjectItem(si_p0, "text") : NULL;
    assert(si_txt && cJSON_IsString(si_txt) && strstr(si_txt->valuestring, "Markdown") != NULL);

    cJSON *contents = cJSON_GetObjectItem(root, "contents");
    cJSON *c0 = contents ? cJSON_GetArrayItem(contents, 0) : NULL;
    cJSON *role = c0 ? cJSON_GetObjectItem(c0, "role") : NULL;
    assert(role && strcmp(role->valuestring, "user") == 0);
    cJSON *parts = cJSON_GetObjectItem(c0, "parts");
    cJSON *p0 = parts ? cJSON_GetArrayItem(parts, 0) : NULL;
    cJSON *utxt = p0 ? cJSON_GetObjectItem(p0, "text") : NULL;
    assert(utxt && strcmp(utxt->valuestring, target) == 0);

    cJSON *gcfg = cJSON_GetObjectItem(root, "generationConfig");
    cJSON *temp = gcfg ? cJSON_GetObjectItem(gcfg, "temperature") : NULL;
    assert(temp && cJSON_IsNumber(temp) && fabs(temp->valuedouble - 0.1) < 1e-6);

    cJSON_Delete(root);
    free(json_plain);

    /* 2. Build request JSON WITH context */
    const char *ctx = "前の段落は技術仕様書です。";
    char *json_ctx = gemini_kanji_build_request_json(target, strlen(target), ctx, strlen(ctx));
    assert(json_ctx != NULL);
    root = cJSON_Parse(json_ctx);
    assert(root != NULL);
    utxt = cJSON_GetObjectItem(
        cJSON_GetArrayItem(
            cJSON_GetObjectItem(
                cJSON_GetArrayItem(cJSON_GetObjectItem(root, "contents"), 0),
                "parts"),
            0),
        "text");
    assert(utxt != NULL);
    assert(strstr(utxt->valuestring, "<context>\n前の段落は技術仕様書です。\n</context>") != NULL);
    assert(strstr(utxt->valuestring, "<target>\nきょうはにほんごのてすとです。\n</target>") != NULL);
    cJSON_Delete(root);
    free(json_ctx);

    /* 3. Extract normal response */
    const char *resp_ok =
        "{\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":["
        "{\"text\":\"今日は日本語のテストです。\"}"
        "]}}]}";
    char *out = NULL;
    size_t out_len = 0;
    assert(gemini_kanji_extract_response_text(resp_ok, &out, &out_len) == ESP_OK);
    assert(out != NULL && out_len == strlen("今日は日本語のテストです。"));
    assert(strcmp(out, "今日は日本語のテストです。") == 0);
    free(out);

    /* 4. Multi-part response + accidental <target> tag stripping */
    const char *resp_wrapped =
        "{\"candidates\":[{\"content\":{\"parts\":["
        "{\"text\":\"<target>\\n# 見出し\\n\"},"
        "{\"text\":\"本文です。\\n</target>\"}"
        "]}}]}";
    assert(gemini_kanji_extract_response_text(resp_wrapped, &out, &out_len) == ESP_OK);
    assert(out != NULL && strcmp(out, "# 見出し\n本文です。") == 0);
    assert(out_len == strlen("# 見出し\n本文です。"));
    free(out);

    /* 5. Error handling */
    assert(gemini_kanji_extract_response_text("{invalid", &out, &out_len) == ESP_ERR_INVALID_RESPONSE);
    assert(out == NULL);
    assert(gemini_kanji_extract_response_text("{\"candidates\":[]}", &out, &out_len) == ESP_ERR_INVALID_RESPONSE);
    assert(gemini_kanji_extract_response_text("{\"error\":{\"code\":403}}", &out, &out_len) == ESP_ERR_INVALID_RESPONSE);

    printf("[PASS] gemini_kanji JSON request builder & response parser\n");
}

static void test_editor_phase4_shortcuts(const char *font_bin)
{
    FILE *fp = fopen(font_bin, "rb");
    assert(fp != NULL);
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    assert(fsz > 0);
    fseek(fp, 0, SEEK_SET);
    uint8_t *fbuf = (uint8_t *)malloc((size_t)fsz);
    assert(fbuf != NULL);
    assert(fread(fbuf, 1, (size_t)fsz, fp) == (size_t)fsz);
    fclose(fp);

    assert(epd_jp_font_init_from_memory(fbuf, (size_t)fsz) == ESP_OK);

    editor_state_t ed;
    assert(editor_init(&ed));

    /* Verify preedit flush + Phase 4 shortcut dispatch */
    kbd_event_t ev = {0};
    bool redraw = false;

    /* Ctrl+K -> GEMINI_MENU */
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'k';
    ev.modifiers = KBD_MOD_CTRL;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_GEMINI_MENU);

    /* Ctrl+Shift+K -> GEMINI_PARAGRAPH */
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'K';
    ev.modifiers = KBD_MOD_CTRL | KBD_MOD_SHIFT;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_GEMINI_PARAGRAPH);

    /* Ctrl+Shift+W -> WIFI_PORTAL */
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'W';
    ev.modifiers = KBD_MOD_CTRL | KBD_MOD_SHIFT;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_WIFI_PORTAL);

    /* Ctrl+W (no Shift) -> NONE (safety against accidental portal launch) */
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'w';
    ev.modifiers = KBD_MOD_CTRL;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_NONE);

    editor_deinit(&ed);
    epd_jp_font_deinit();
    free(fbuf);
    printf("[PASS] Editor Phase 4 shortcuts (Ctrl+K, Ctrl+Shift+K, Ctrl+Shift+W)\n");
}

int main(int argc, char **argv)
{
    const char *font_bin = (argc > 1) ? argv[1] : "main/jp_fonts.bin";

    test_paragraph_bounds();
    test_chunk_splitting();
    test_request_json_and_response_extract();
    test_editor_phase4_shortcuts(font_bin);

    printf("\nAll Phase 4 host tests PASSED!\n");
    return 0;
}
