#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "editor_ui.h"
#include "epd_jp_font.h"
#include "gdrive_sync.h"

static void test_md5_vectors(void)
{
    char hex[GDRIVE_MD5_HEX_LEN];

    /* Official RFC 1321 test vectors */
    gdrive_md5_hex("", 0, hex);
    assert(strcmp(hex, "d41d8cd98f00b204e9800998ecf8427e") == 0);

    gdrive_md5_hex("a", 1, hex);
    assert(strcmp(hex, "0cc175b9c0f1b6a831c399e269772661") == 0);

    gdrive_md5_hex("abc", 3, hex);
    assert(strcmp(hex, "900150983cd24fb0d6963f7d28e17f72") == 0);

    gdrive_md5_hex("message digest", 14, hex);
    assert(strcmp(hex, "f96b697d7cb7938d525a2f31aaf161d0") == 0);

    gdrive_md5_hex("abcdefghijklmnopqrstuvwxyz", 26, hex);
    assert(strcmp(hex, "c3fcd3d76192e4007dfb496cca67e13b") == 0);

    /* Multi-block (>64 bytes) test vector */
    const char *long_str =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    gdrive_md5_hex(long_str, strlen(long_str), hex);
    assert(strcmp(hex, "d174ab98d277d9f5a5611c2c9f419d9f") == 0);

    /* >128 bytes Japanese UTF-8 Markdown payload determinism */
    const char *jp = "# 日本語メモ\n今日はいい天気です。Google Drive と双方向同期します。\n"
                     "- アイテム1\n- アイテム2\n- アイテム3\n";
    char hex2[GDRIVE_MD5_HEX_LEN];
    gdrive_md5_hex(jp, strlen(jp), hex);
    gdrive_md5_hex(jp, strlen(jp), hex2);
    assert(strcmp(hex, hex2) == 0);
    assert(strlen(hex) == 32);

    printf("[PASS] RFC 1321 MD5 digest vectors\n");
}

static void test_three_way_decision_matrix(void)
{
    const char *H_BASE = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const char *H_BASE_UP = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    const char *H_LOC  = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    const char *H_REM  = "cccccccccccccccccccccccccccccccc";

    /* Identical local & remote (case-insensitive MD5 compare) */
    assert(gdrive_sync_decide(true, H_BASE, true, H_BASE_UP, true, H_BASE) == GDRIVE_ACT_RECORD_ONLY);
    assert(gdrive_sync_decide(true, H_LOC, true, H_LOC, false, NULL) == GDRIVE_ACT_RECORD_ONLY);

    /* Absent on both sides */
    assert(gdrive_sync_decide(false, NULL, false, NULL, true, H_BASE) == GDRIVE_ACT_PRUNE_STATE);
    assert(gdrive_sync_decide(false, NULL, false, NULL, false, NULL) == GDRIVE_ACT_PRUNE_STATE);

    /* Local only */
    assert(gdrive_sync_decide(true, H_LOC, false, NULL, false, NULL) == GDRIVE_ACT_UPLOAD_NEW);
    assert(gdrive_sync_decide(true, H_BASE, false, NULL, true, H_BASE) == GDRIVE_ACT_DELETE_LOCAL);
    assert(gdrive_sync_decide(true, H_LOC, false, NULL, true, H_BASE) == GDRIVE_ACT_UPLOAD_NEW);

    /* Remote only */
    assert(gdrive_sync_decide(false, NULL, true, H_REM, false, NULL) == GDRIVE_ACT_DOWNLOAD_NEW);
    assert(gdrive_sync_decide(false, NULL, true, H_BASE, true, H_BASE) == GDRIVE_ACT_TRASH_REMOTE);
    assert(gdrive_sync_decide(false, NULL, true, H_REM, true, H_BASE) == GDRIVE_ACT_DOWNLOAD_NEW);

    /* Both exist, different MD5 */
    assert(gdrive_sync_decide(true, H_BASE, true, H_REM, true, H_BASE) == GDRIVE_ACT_DOWNLOAD_UPDATE);
    assert(gdrive_sync_decide(true, H_LOC, true, H_BASE, true, H_BASE) == GDRIVE_ACT_UPLOAD_UPDATE);
    assert(gdrive_sync_decide(true, H_LOC, true, H_REM, true, H_BASE) == GDRIVE_ACT_CONFLICT);
    assert(gdrive_sync_decide(true, H_LOC, true, H_REM, false, NULL) == GDRIVE_ACT_CONFLICT);

    printf("[PASS] 3-Way sync decision matrix (all 12 branches)\n");
}

static void test_conflict_naming_and_folder_spec(void)
{
    char out[128];

    assert(gdrive_make_conflict_name("note.md", "20261229-2145", out, sizeof(out)));
    assert(strcmp(out, "note.conflict-20261229-2145.md") == 0);

    assert(gdrive_make_conflict_name("journal/2026/日記.md", "20261229-2145", out, sizeof(out)));
    assert(strcmp(out, "journal/2026/日記.conflict-20261229-2145.md") == 0);

    assert(gdrive_make_conflict_name("README", "20261229-2145", out, sizeof(out)));
    assert(strcmp(out, "README.conflict-20261229-2145") == 0);

    /* Folder URL -> ID */
    assert(gdrive_parse_folder_spec(
        "https://drive.google.com/drive/folders/1AbC_dEf-1234567890?usp=sharing",
        out, sizeof(out)) == true);
    assert(strcmp(out, "1AbC_dEf-1234567890") == 0);

    assert(gdrive_parse_folder_spec(
        "https://drive.google.com/drive/u/0/folders/1XyZ9876543210_abc/",
        out, sizeof(out)) == true);
    assert(strcmp(out, "1XyZ9876543210_abc") == 0);

    /* Raw Drive Folder ID */
    assert(gdrive_parse_folder_spec("  1AbC_dEf-1234567890abcdef  ", out, sizeof(out)) == true);
    assert(strcmp(out, "1AbC_dEf-1234567890abcdef") == 0);

    /* Plain folder name */
    assert(gdrive_parse_folder_spec("  執筆ノート  ", out, sizeof(out)) == false);
    assert(strcmp(out, "執筆ノート") == 0);

    assert(gdrive_parse_folder_spec("ESPresso-Deck", out, sizeof(out)) == false);
    assert(strcmp(out, "ESPresso-Deck") == 0);

    /* Empty -> default folder name */
    assert(gdrive_parse_folder_spec("   ", out, sizeof(out)) == false);
    assert(strcmp(out, GDRIVE_DEFAULT_FOLDER) == 0);

    printf("[PASS] Conflict naming & Drive folder URL/ID/name parser\n");
}

static void test_url_encode_and_multipart_body(void)
{
    char enc[256];
    gdrive_url_encode("name='My Notes' and trashed=false", enc, sizeof(enc));
    assert(strcmp(enc, "name%3D%27My%20Notes%27%20and%20trashed%3Dfalse") == 0);

    const char *content = "# タイトル\n本文テスト\n";
    size_t mp_len = 0;
    char *mp = gdrive_build_multipart_body("メモ.md", "folder12345",
                                           "text/markdown; charset=utf-8",
                                           content, strlen(content), &mp_len);
    assert(mp != NULL && mp_len > strlen(content));
    assert(strstr(mp, "--" GDRIVE_MULTIPART_BOUNDARY "\r\n") != NULL);
    assert(strstr(mp, "\"name\":\"メモ.md\"") != NULL);
    assert(strstr(mp, "\"parents\":[\"folder12345\"]") != NULL);
    assert(strstr(mp, "Content-Type: text/markdown; charset=utf-8\r\n\r\n# タイトル\n本文テスト\n") != NULL);
    assert(strstr(mp, "\r\n--" GDRIVE_MULTIPART_BOUNDARY "--") != NULL);
    free(mp);

    printf("[PASS] URL encoding & RFC 2046 multipart/related upload builder\n");
}

static void test_state_json_roundtrip(void)
{
    gdrive_state_t st;
    gdrive_state_init(&st);
    strncpy(st.folder_id, "1FolderID_987654321", sizeof(st.folder_id) - 1);

    gdrive_state_entry_t e1 = {
        .path = "note_01.md",
        .id = "file_id_1",
        .md5 = "d41d8cd98f00b204e9800998ecf8427e",
        .modified_time = "2026-12-29T12:00:00.000Z",
    };
    gdrive_state_entry_t e2 = {
        .path = "sub/日本語メモ.md",
        .id = "file_id_2",
        .md5 = "900150983cd24fb0d6963f7d28e17f72",
        .modified_time = "2026-12-29T13:30:00.000Z",
    };
    assert(gdrive_state_upsert(&st, &e1));
    assert(gdrive_state_upsert(&st, &e2));

    /* Upsert existing path updates in-place without duplicating */
    snprintf(e1.md5, sizeof(e1.md5), "%s", "0cc175b9c0f1b6a831c399e269772661");
    assert(gdrive_state_upsert(&st, &e1));
    assert(st.count == 2);

    char *json = gdrive_state_serialize_json(&st);
    assert(json != NULL);
    gdrive_state_free(&st);

    gdrive_state_t parsed;
    gdrive_state_init(&parsed);
    assert(gdrive_state_parse_json(json, &parsed) == ESP_OK);
    free(json);

    assert(strcmp(parsed.folder_id, "1FolderID_987654321") == 0);
    assert(parsed.count == 2);

    const gdrive_state_entry_t *p1 = gdrive_state_find(&parsed, "note_01.md");
    assert(p1 != NULL);
    assert(strcmp(p1->id, "file_id_1") == 0);
    assert(strcmp(p1->md5, "0cc175b9c0f1b6a831c399e269772661") == 0);

    const gdrive_state_entry_t *p2 = gdrive_state_find(&parsed, "sub/日本語メモ.md");
    assert(p2 != NULL);
    assert(strcmp(p2->id, "file_id_2") == 0);
    assert(strcmp(p2->modified_time, "2026-12-29T13:30:00.000Z") == 0);

    assert(gdrive_state_find(&parsed, "missing.md") == NULL);
    gdrive_state_free(&parsed);

    printf("[PASS] Sync state JSON serialization & round-trip\n");
}

static void test_editor_ctrl_g_shortcut(const char *font_bin)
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

    kbd_event_t ev = {0};
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'g';
    ev.modifiers = KBD_MOD_CTRL;
    bool redraw = false;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_DRIVE_SYNC);

    editor_deinit(&ed);
    epd_jp_font_deinit();
    free(fbuf);

    printf("[PASS] Editor Ctrl+G -> EDITOR_ACTION_DRIVE_SYNC\n");
}

int main(int argc, char **argv)
{
    const char *font_bin = (argc > 1) ? argv[1] : "main/jp_fonts.bin";

    test_md5_vectors();
    test_three_way_decision_matrix();
    test_conflict_naming_and_folder_spec();
    test_url_encode_and_multipart_body();
    test_state_json_roundtrip();
    test_editor_ctrl_g_shortcut(font_bin);

    printf("\nAll Phase 5 host tests PASSED!\n");
    return 0;
}
