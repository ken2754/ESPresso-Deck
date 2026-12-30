#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

#include "editor_ui.h"
#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "reader_engine.h"
#include "sd_storage.h"
#include "submenu_model.h"
#include "wifi_manager.h"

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

static size_t count_black_pixels_in_rect(const uint8_t *fb, int x0, int y0, int w, int h)
{
    size_t black = 0;
    for (int y = y0; y < y0 + h; y++) {
        for (int x = x0; x < x0 + w; x++) {
            /* Direct check via framebuffer bit after reading logical coordinates */
            int px = x, py = y;
            switch (epd_gfx_get_rotation()) {
                case EPD_ROT_PORTRAIT_0:
                    px = y;
                    py = x;
                    break;
                case EPD_ROT_PORTRAIT_180:
                    px = (EPD_GFX_FB_WIDTH - 1) - y;
                    py = (EPD_GFX_FB_HEIGHT - 1) - x;
                    break;
                case EPD_ROT_LANDSCAPE_270:
                    px = x;
                    py = (EPD_GFX_FB_HEIGHT - 1) - y;
                    break;
                case EPD_ROT_LANDSCAPE_90:
                default:
                    px = (EPD_GFX_FB_WIDTH - 1) - x;
                    py = y;
                    break;
            }
            if (px < 0 || px >= EPD_GFX_FB_WIDTH || py < 0 || py >= EPD_GFX_FB_HEIGHT) continue;
            size_t idx = (size_t)py * (EPD_GFX_FB_WIDTH / 8) + (size_t)(px >> 3);
            uint8_t mask = (uint8_t)(0x80U >> (px & 7));
            if ((fb[idx] & mask) == 0) black++;
        }
    }
    return black;
}

static void test_path_depth_and_validation(void)
{
    assert(sd_storage_path_depth("") == 0);
    assert(sd_storage_path_depth(NULL) == 0);
    assert(sd_storage_path_depth("work") == 1);
    assert(sd_storage_path_depth("a/b/c/d") == 4);
    assert(sd_storage_path_depth("/a/b/") == 2);

    /* Folder name validation (no dot) */
    assert(sd_storage_validate_ascii_name("work", false));
    assert(sd_storage_validate_ascii_name("2026_notes-01", false));
    assert(!sd_storage_validate_ascii_name("", false));
    assert(!sd_storage_validate_ascii_name("dir.name", false));
    assert(!sd_storage_validate_ascii_name("bad name", false));
    assert(!sd_storage_validate_ascii_name("a/b", false));
    assert(!sd_storage_validate_ascii_name("..", false));
    assert(!sd_storage_validate_ascii_name("フォルダ", false));

    /* File name validation & normalization */
    assert(sd_storage_validate_ascii_name("draft_01.md", true));
    assert(!sd_storage_validate_ascii_name(".hidden.md", true));
    assert(!sd_storage_validate_ascii_name("trail.", true));
    assert(!sd_storage_validate_ascii_name("a..b.md", true));

    char out[SD_FILENAME_MAX];
    assert(sd_storage_normalize_doc_name("meeting", "note_01.md", out, sizeof(out)));
    assert(strcmp(out, "meeting.md") == 0);

    assert(sd_storage_normalize_doc_name("plain", "memo.txt", out, sizeof(out)));
    assert(strcmp(out, "plain.txt") == 0);

    assert(sd_storage_normalize_doc_name("explicit.md", "memo.txt", out, sizeof(out)));
    assert(strcmp(out, "explicit.md") == 0);

    assert(sd_storage_normalize_doc_name("explicit.TXT", "memo.md", out, sizeof(out)));
    assert(strcmp(out, "explicit.TXT") == 0);

    assert(!sd_storage_normalize_doc_name("日本語", "memo.md", out, sizeof(out)));
    assert(!sd_storage_normalize_doc_name("", "memo.md", out, sizeof(out)));

    printf("[PASS] Path depth, ASCII validation, and document name normalization\n");
}

static void test_sort_mtime_desc(void)
{
    sd_file_entry_t arr[5];
    memset(arr, 0, sizeof(arr));

    strcpy(arr[0].name, "old.md");     arr[0].is_dir = false; arr[0].mtime = 1700001000;
    strcpy(arr[1].name, "dir_old");    arr[1].is_dir = true;  arr[1].mtime = 1700000500;
    strcpy(arr[2].name, "newest.md");  arr[2].is_dir = false; arr[2].mtime = 1700009000;
    strcpy(arr[3].name, "dir_new");    arr[3].is_dir = true;  arr[3].mtime = 1700008000;
    strcpy(arr[4].name, "mid.txt");    arr[4].is_dir = false; arr[4].mtime = 1700005000;

    sd_storage_sort_entries_mtime_desc(arr, 5);

    assert(arr[0].is_dir && strcmp(arr[0].name, "dir_new") == 0);
    assert(arr[1].is_dir && strcmp(arr[1].name, "dir_old") == 0);
    assert(!arr[2].is_dir && strcmp(arr[2].name, "newest.md") == 0);
    assert(!arr[3].is_dir && strcmp(arr[3].name, "mid.txt") == 0);
    assert(!arr[4].is_dir && strcmp(arr[4].name, "old.md") == 0);

    printf("[PASS] Fixed mtime-descending sort (directories first)\n");
}

static void set_mtime(const char *path, time_t t)
{
    struct utimbuf ut = { .actime = t, .modtime = t };
    assert(utime(path, &ut) == 0);
}

static void test_posix_folder_and_file_ops(void)
{
    char tmpl[] = "/tmp/espresso_deck_fm_XXXXXX";
    char *root = mkdtemp(tmpl);
    assert(root != NULL);

    char p1[384], p2[384], p3[384], p4[384], p5[384], p_hidden[384];
    snprintf(p1, sizeof(p1), "%s/d1", root);
    snprintf(p2, sizeof(p2), "%s/d1/d2", root);
    snprintf(p3, sizeof(p3), "%s/d1/d2/d3", root);
    snprintf(p4, sizeof(p4), "%s/d1/d2/d3/d4", root);
    snprintf(p5, sizeof(p5), "%s/d1/d2/d3/d4/d5", root);
    snprintf(p_hidden, sizeof(p_hidden), "%s/.sync", root);

    /* Create nested folders up to depth 5 + hidden */
    assert(sd_storage_create_dir(p1) == ESP_OK);
    assert(sd_storage_create_dir(p1) == ESP_ERR_INVALID_STATE); /* duplicate rejected */
    assert(sd_storage_create_dir(p2) == ESP_OK);
    assert(sd_storage_create_dir(p3) == ESP_OK);
    assert(sd_storage_create_dir(p4) == ESP_OK);
    assert(sd_storage_create_dir(p5) == ESP_OK);
    assert(sd_storage_create_dir(p_hidden) == ESP_OK);

    /* list_all_dirs must cap at SD_MAX_DIR_DEPTH (4) and skip dotfiles */
    char dirs[16][SD_REL_PATH_MAX];
    size_t dcount = 0;
    assert(sd_storage_list_all_dirs(root, dirs, 16, &dcount) == ESP_OK);
    assert(dcount == 5); /* "", d1, d1/d2, d1/d2/d3, d1/d2/d3/d4 (excludes d5 & .sync) */
    assert(strcmp(dirs[0], "") == 0);
    assert(strcmp(dirs[1], "d1") == 0);
    assert(strcmp(dirs[4], "d1/d2/d3/d4") == 0);

    /* Empty-directory delete rules */
    assert(!sd_storage_is_dir_empty(p4)); /* has d5 */
    assert(sd_storage_remove_empty_dir(p4) == ESP_ERR_INVALID_STATE);
    assert(sd_storage_is_dir_empty(p5));
    assert(sd_storage_remove_empty_dir(p5) == ESP_OK);
    assert(sd_storage_is_dir_empty(p4));

    /* Write files with distinct mtimes and verify list_notes sort order */
    char f_old[384], f_new[384], f_moved[384], f_renamed[384];
    snprintf(f_old, sizeof(f_old), "%s/alpha.md", root);
    snprintf(f_new, sizeof(f_new), "%s/beta.txt", root);
    snprintf(f_renamed, sizeof(f_renamed), "%s/gamma.md", root);
    snprintf(f_moved, sizeof(f_moved), "%s/d1/gamma.md", root);

    assert(sd_storage_write_file_atomic(f_old, "hello", 5) == ESP_OK);
    assert(sd_storage_write_file_atomic(f_new, "world", 5) == ESP_OK);
    set_mtime(f_old, 1700001000);
    set_mtime(f_new, 1700009000);

    sd_file_entry_t list[8];
    size_t n = 0;
    assert(sd_storage_list_notes(root, list, 8, &n) == ESP_OK);
    assert(n == 3);
    assert(list[0].is_dir && strcmp(list[0].name, "d1") == 0);
    assert(!list[1].is_dir && strcmp(list[1].name, "beta.txt") == 0);
    assert(!list[2].is_dir && strcmp(list[2].name, "alpha.md") == 0);

    /* Rename file without overwrite, then move into subfolder */
    assert(sd_storage_rename_entry(f_old, f_new) == ESP_ERR_INVALID_STATE);
    assert(sd_storage_rename_entry(f_old, f_renamed) == ESP_OK);
    assert(sd_storage_rename_entry(f_renamed, f_moved) == ESP_OK);

    /* Verify moved file exists in d1 */
    char *read_buf = NULL;
    size_t read_len = 0;
    assert(sd_storage_read_file(f_moved, &read_buf, &read_len, 1024) == ESP_OK);
    assert(read_len == 5 && strcmp(read_buf, "hello") == 0);
    free(read_buf);

    /* Cleanup temp tree */
    unlink(f_moved);
    unlink(f_new);
    rmdir(p4);
    rmdir(p3);
    rmdir(p2);
    rmdir(p1);
    rmdir(p_hidden);
    rmdir(root);

    printf("[PASS] POSIX folder depth-4, empty-dir delete, rename/move, and mtime listing\n");
}

static void test_top_status_and_portrait_landscape_renders(void)
{
    uint8_t *fb = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    assert(fb != NULL);

    /* 1. Landscape (800x480) top status */
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    epd_gfx_clear(fb, EPD_GFX_WHITE);
    int re_land = epd_gfx_draw_top_status(fb, 0, 26, "BLE:Cirque36(88%)", 76, true);
    assert(re_land > 500 && re_land < 760);
    assert(count_black_pixels_in_rect(fb, re_land, 0, 800 - re_land, 26) > 80);

    /* 2. Portrait (480x800) compact top status leaves ample title space */
    epd_gfx_set_rotation(EPD_ROT_PORTRAIT_0);
    epd_gfx_clear(fb, EPD_GFX_WHITE);
    int re_port = epd_gfx_draw_top_status(fb, 0, 26, "BLE:VeryLongKeyboardName(100%)", 100, true);
    assert(re_port >= 240 && re_port < 450);
    assert(count_black_pixels_in_rect(fb, re_port, 0, 480 - re_port, 26) > 60);

    /* 3. Editor render smoke test in both orientations */
    editor_state_t ed;
    assert(editor_init(&ed));
    editor_set_file(&ed, "very_long_document_filename_2026.md", "/sdcard/notes/very_long_document_filename_2026.md");
    const char *sample = "# タイトル\n日本語の編集テストです。\n";
    doc_buf_load(&ed.doc, sample, strlen(sample));

    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    editor_render(&ed, fb, 1000000LL, "BLE:Cirque36", 82, false);
    assert(count_black_pixels_in_rect(fb, 0, 0, 800, 26) > 100);
    assert(count_black_pixels_in_rect(fb, 0, 452, 800, 28) > 100);

    epd_gfx_set_rotation(EPD_ROT_PORTRAIT_0);
    editor_render(&ed, fb, 1000000LL, "BLE:Cirque36", 82, true);
    assert(count_black_pixels_in_rect(fb, 0, 0, 480, 26) > 100);
    assert(count_black_pixels_in_rect(fb, 0, 772, 480, 28) > 80);

    /* 4. Reader render smoke test in Portrait (480x800) */
    reader_doc_t rd;
    reader_doc_init(&rd);
    assert(reader_doc_layout(&rd, sample, strlen(sample), true, 1));
    reader_doc_render_page(&rd, 0, fb, "very_long_document_filename_2026.md", "BLE:Cirque36", 64, false);
    assert(count_black_pixels_in_rect(fb, 0, 0, 480, 26) > 100);
    assert(count_black_pixels_in_rect(fb, 0, 772, 480, 28) > 80);

    reader_doc_free(&rd);
    editor_deinit(&ed);
    free(fb);

    printf("[PASS] Top-right status bar & Portrait/Landscape Editor/Reader rendering\n");
}

static void test_wifi_strongest_ap_selection(void)
{
    wifi_credential_t creds[WIFI_MAX_CREDENTIALS];
    memset(creds, 0, sizeof(creds));
    strcpy(creds[0].ssid, "HomeAP");     strcpy(creds[0].password, "pw0");
    strcpy(creds[1].ssid, "OfficeAP");   strcpy(creds[1].password, "pw1");
    strcpy(creds[2].ssid, "CafeAP");     strcpy(creds[2].password, "pw2");
    strcpy(creds[3].ssid, "PhoneHotsp"); strcpy(creds[3].password, "pw3");
    strcpy(creds[4].ssid, "TravelAP");   strcpy(creds[4].password, "pw4");

    wifi_scan_ap_t scanned[6] = {
        { .ssid = "NeighborStrong", .bssid = {1,1,1,1,1,1}, .channel = 1,  .rssi = -30 }, /* Unregistered */
        { .ssid = "HomeAP",         .bssid = {2,2,2,2,2,1}, .channel = 6,  .rssi = -78 }, /* Weak mesh node */
        { .ssid = "PhoneHotsp",     .bssid = {4,4,4,4,4,4}, .channel = 11, .rssi = -42 }, /* Strongest registered */
        { .ssid = "HomeAP",         .bssid = {2,2,2,2,2,9}, .channel = 1,  .rssi = -55 }, /* Stronger mesh node */
        { .ssid = "TravelAP",       .bssid = {5,5,5,5,5,5}, .channel = 3,  .rssi = -68 },
        { .ssid = "UnknownFree",    .bssid = {9,9,9,9,9,9}, .channel = 9,  .rssi = -25 },
    };

    wifi_matched_ap_t matched[WIFI_MAX_CREDENTIALS];
    int cnt = wifi_manager_select_strongest_aps(creds, 5, scanned, 6, matched, WIFI_MAX_CREDENTIALS);
    assert(cnt == 3);

    /* #1: PhoneHotsp (cred 3, -42 dBm, ch 11) */
    assert(matched[0].cred_idx == 3);
    assert(matched[0].rssi == -42);
    assert(matched[0].channel == 11);

    /* #2: HomeAP strongest BSSID (cred 0, -55 dBm, ch 1, bssid[5]==9) */
    assert(matched[1].cred_idx == 0);
    assert(matched[1].rssi == -55);
    assert(matched[1].channel == 1);
    assert(matched[1].bssid[5] == 9);

    /* #3: TravelAP (cred 4, -68 dBm, ch 3) */
    assert(matched[2].cred_idx == 4);
    assert(matched[2].rssi == -68);
    assert(matched[2].channel == 3);

    /* Zero matches -> returns 0 immediately */
    wifi_scan_ap_t none_scanned[1] = {
        { .ssid = "OtherAP", .bssid = {7,7,7,7,7,7}, .channel = 6, .rssi = -40 },
    };
    assert(wifi_manager_select_strongest_aps(creds, 5, none_scanned, 1, matched, WIFI_MAX_CREDENTIALS) == 0);

    printf("[PASS] Wi-Fi 5-AP strongest-RSSI & best-BSSID selection\n");
}

static bool submenu_has_action(const submenu_item_t *items, size_t n, submenu_action_t act)
{
    for (size_t i = 0; i < n; i++) {
        if (items[i].action == act) return true;
    }
    return false;
}

static void test_submenu_ble_filtering(void)
{
    submenu_item_t items[SUBMENU_MAX_ITEMS];

    /* 1. File List + BLE OFF + Document selected: move/read/sync/portal allowed, NO edit/rename/new */
    submenu_ctx_t ctx = {
        .view = SUBMENU_VIEW_FILE_LIST,
        .ble_connected = false,
        .sd_mounted = true,
        .in_subfolder = true,
        .can_create_dir = true,
        .has_selection = true,
        .sel_is_dir = false,
        .sel_dir_is_empty = false,
    };
    size_t n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_OPEN_READER));
    assert(submenu_has_action(items, n, SUB_ACT_MOVE_FILE));
    assert(submenu_has_action(items, n, SUB_ACT_PARENT_DIR));
    assert(submenu_has_action(items, n, SUB_ACT_DRIVE_SYNC));
    assert(submenu_has_action(items, n, SUB_ACT_TOGGLE_ROTATION));
    assert(submenu_has_action(items, n, SUB_ACT_BLE_SCAN));
    assert(submenu_has_action(items, n, SUB_ACT_WIFI_PORTAL));
    assert(submenu_has_action(items, n, SUB_ACT_SLEEP));
    assert(!submenu_has_action(items, n, SUB_ACT_OPEN_EDITOR));
    assert(!submenu_has_action(items, n, SUB_ACT_RENAME_ENTRY));
    assert(!submenu_has_action(items, n, SUB_ACT_NEW_DIR));
    assert(!submenu_has_action(items, n, SUB_ACT_NEW_NOTE));
    assert(!submenu_has_action(items, n, SUB_ACT_GOTO_EDITOR));

    /* 2. File List + BLE OFF + Empty dir selected -> delete empty dir available, NO rename/new */
    ctx.sel_is_dir = true;
    ctx.sel_dir_is_empty = true;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_ENTER_DIR));
    assert(submenu_has_action(items, n, SUB_ACT_DELETE_EMPTY_DIR));
    assert(!submenu_has_action(items, n, SUB_ACT_RENAME_ENTRY));
    assert(!submenu_has_action(items, n, SUB_ACT_NEW_DIR));

    /* 3. Non-empty dir -> NO delete empty dir */
    ctx.sel_dir_is_empty = false;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(!submenu_has_action(items, n, SUB_ACT_DELETE_EMPTY_DIR));

    /* 4. File List + BLE ON + Doc selected -> edit/rename/new folder/new note available */
    ctx.ble_connected = true;
    ctx.sel_is_dir = false;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_OPEN_EDITOR));
    assert(submenu_has_action(items, n, SUB_ACT_RENAME_ENTRY));
    assert(submenu_has_action(items, n, SUB_ACT_NEW_DIR));
    assert(submenu_has_action(items, n, SUB_ACT_NEW_NOTE));

    /* 5. At max depth 4 (can_create_dir == false) -> NO new folder even with BLE ON */
    ctx.can_create_dir = false;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(!submenu_has_action(items, n, SUB_ACT_NEW_DIR));

    /* 6. Reader + BLE OFF -> HAS Gemini conversion, NO edit/search; BLE ON -> HAS edit & search */
    submenu_ctx_t rctx = {
        .view = SUBMENU_VIEW_READER,
        .ble_connected = false,
        .sd_mounted = true,
    };
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_GOTO_FILE_LIST));
    assert(submenu_has_action(items, n, SUB_ACT_GEMINI_ALL));
    assert(submenu_has_action(items, n, SUB_ACT_READER_TOGGLE_MD));
    assert(submenu_has_action(items, n, SUB_ACT_CYCLE_FONT));
    assert(submenu_has_action(items, n, SUB_ACT_DRIVE_SYNC));
    assert(!submenu_has_action(items, n, SUB_ACT_GOTO_EDITOR));
    assert(!submenu_has_action(items, n, SUB_ACT_SEARCH_DOC));

    rctx.ble_connected = true;
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_GOTO_EDITOR));
    assert(submenu_has_action(items, n, SUB_ACT_SEARCH_DOC));
    assert(submenu_has_action(items, n, SUB_ACT_GEMINI_ALL));

    /* Reader viewing a trashed file -> NO Gemini conversion, NO edit, NO sync */
    rctx.in_trash = true;
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(!submenu_has_action(items, n, SUB_ACT_GEMINI_ALL));
    assert(!submenu_has_action(items, n, SUB_ACT_GOTO_EDITOR));
    assert(!submenu_has_action(items, n, SUB_ACT_DRIVE_SYNC));

    /* 7. File List: Trash & Delete File available even with BLE OFF; Global Search only with BLE ON */
    ctx.ble_connected = false;
    ctx.sel_is_dir = false;
    ctx.in_trash = false;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_DELETE_FILE));
    assert(submenu_has_action(items, n, SUB_ACT_OPEN_TRASH));
    assert(!submenu_has_action(items, n, SUB_ACT_SEARCH_GLOBAL));

    ctx.ble_connected = true;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_SEARCH_GLOBAL));

    /* 8. Inside Trash view: read/restore/close ONLY; NO manual delete, NO edit, NO sync */
    ctx.in_trash = true;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_OPEN_READER));
    assert(submenu_has_action(items, n, SUB_ACT_RESTORE_TRASH_FILE));
    assert(submenu_has_action(items, n, SUB_ACT_CLOSE_TRASH));
    assert(!submenu_has_action(items, n, SUB_ACT_DELETE_FILE));
    assert(!submenu_has_action(items, n, SUB_ACT_OPEN_EDITOR));
    assert(!submenu_has_action(items, n, SUB_ACT_RENAME_ENTRY));
    assert(!submenu_has_action(items, n, SUB_ACT_NEW_NOTE));
    assert(!submenu_has_action(items, n, SUB_ACT_DRIVE_SYNC));

    printf("[PASS] Context submenu, trash rules & BLE-disconnected filtering\n");
}

static void write_sized_file_with_mtime(const char *path, size_t size, time_t mtime)
{
    char *buf = (char *)malloc(size);
    assert(buf != NULL);
    memset(buf, 'A', size);
    assert(sd_storage_write_file_atomic(path, buf, size) == ESP_OK);
    free(buf);
    struct utimbuf ut = { .actime = mtime, .modtime = mtime };
    assert(utime(path, &ut) == 0);
}

static void test_trash_and_90pct_auto_purge(void)
{
    char root[] = "/tmp/espresso_trash_test_XXXXXX";
    assert(mkdtemp(root) != NULL);

    char notes[256], trash[256];
    snprintf(notes, sizeof(notes), "%s/notes", root);
    snprintf(trash, sizeof(trash), "%s/.trash", root);
    assert(sd_storage_ensure_dir(notes) == ESP_OK);

    char f1[320], f2[320], f3[320], fdup[320];
    snprintf(f1, sizeof(f1), "%s/old.md", notes);
    snprintf(f2, sizeof(f2), "%s/mid.md", notes);
    snprintf(f3, sizeof(f3), "%s/new.md", notes);
    snprintf(fdup, sizeof(fdup), "%s/old.md", notes);

    write_sized_file_with_mtime(f1, 500, 1700000100);
    write_sized_file_with_mtime(f2, 600, 1700000200);
    write_sized_file_with_mtime(f3, 400, 1700000300);

    char tname[SD_FILENAME_MAX];
    assert(sd_storage_move_to_trash(f1, trash, tname, sizeof(tname)) == ESP_OK);
    assert(strcmp(tname, "old.md") == 0);
    assert(sd_storage_move_to_trash(f2, trash, tname, sizeof(tname)) == ESP_OK);
    assert(strcmp(tname, "mid.md") == 0);
    assert(sd_storage_move_to_trash(f3, trash, tname, sizeof(tname)) == ESP_OK);
    assert(strcmp(tname, "new.md") == 0);

    /* Collision handling: moving another old.md into trash gets old_1.md */
    write_sized_file_with_mtime(fdup, 100, 1700000400);
    assert(sd_storage_move_to_trash(fdup, trash, tname, sizeof(tname)) == ESP_OK);
    assert(strcmp(tname, "old_1.md") == 0);

    /* At exactly 90% usage -> NO deletion */
    size_t deleted = 99;
    assert(sd_storage_purge_trash_until_under(trash, 10000, 9000, 90, &deleted) == ESP_OK);
    assert(deleted == 0);

    /* Above 90% (9800/10000 = 98%): must delete old.md (500 -> 9300) and mid.md (600 -> 8700 <= 9000)
     * and STOP, preserving new.md (400) and old_1.md (100)! */
    assert(sd_storage_purge_trash_until_under(trash, 10000, 9800, 90, &deleted) == ESP_OK);
    assert(deleted == 2);

    sd_file_entry_t rem[8];
    size_t rem_cnt = 0;
    assert(sd_storage_list_notes(trash, rem, 8, &rem_cnt) == ESP_OK);
    assert(rem_cnt == 2);

    /* Restore new.md back into notes */
    char rname[SD_FILENAME_MAX];
    assert(sd_storage_restore_from_trash(trash, "new.md", notes, rname, sizeof(rname)) == ESP_OK);
    assert(strcmp(rname, "new.md") == 0);

    sd_file_entry_t notes_list[8];
    size_t notes_cnt = 0;
    assert(sd_storage_list_notes(notes, notes_list, 8, &notes_cnt) == ESP_OK);
    assert(notes_cnt == 1);
    assert(strcmp(notes_list[0].name, "new.md") == 0);

    /* Cleanup */
    char rm_p[384];
    snprintf(rm_p, sizeof(rm_p), "%s/new.md", notes); unlink(rm_p);
    snprintf(rm_p, sizeof(rm_p), "%s/old_1.md", trash); unlink(rm_p);
    rmdir(notes);
    rmdir(trash);
    rmdir(root);

    printf("[PASS] Trash move/restore, collision naming & >90%% oldest-first auto-purge\n");
}

static void test_global_search_and_doc_find(void)
{
    char root[] = "/tmp/espresso_search_test_XXXXXX";
    assert(mkdtemp(root) != NULL);

    char sub[256], hidden_dir[256];
    snprintf(sub, sizeof(sub), "%s/journal", root);
    snprintf(hidden_dir, sizeof(hidden_dir), "%s/.trash", root);
    assert(sd_storage_ensure_dir(sub) == ESP_OK);
    assert(sd_storage_ensure_dir(hidden_dir) == ESP_OK);

    char p1[320], p2[320], p3[320], p_hidden[320];
    snprintf(p1, sizeof(p1), "%s/readme_deck.md", root);
    snprintf(p2, sizeof(p2), "%s/diary.md", sub);
    snprintf(p3, sizeof(p3), "%s/espresso_memo.txt", sub);
    snprintf(p_hidden, sizeof(p_hidden), "%s/deleted.md", hidden_dir);

    const char *t1 = "Hello ESPRESSO World!\n日本語テストの本文です。";
    const char *t2 = "今日は晴れ。\n日本語テストをサブフォルダで検索する。";
    const char *t3 = "just plain notes";
    const char *t4 = "日本語テスト (ゴミ箱なので除外されるべき)";

    assert(sd_storage_write_file_atomic(p1, t1, strlen(t1)) == ESP_OK);
    assert(sd_storage_write_file_atomic(p2, t2, strlen(t2)) == ESP_OK);
    assert(sd_storage_write_file_atomic(p3, t3, strlen(t3)) == ESP_OK);
    assert(sd_storage_write_file_atomic(p_hidden, t4, strlen(t4)) == ESP_OK);

    sd_search_hit_t hits[SD_SEARCH_MAX_RESULTS];
    size_t cnt = 0;

    /* 1. Japanese UTF-8 global search: hits root & subfolder, skips .trash */
    assert(sd_storage_global_search(root, "日本語テスト", hits, SD_SEARCH_MAX_RESULTS, &cnt) == ESP_OK);
    assert(cnt == 2);
    for (size_t i = 0; i < cnt; i++) {
        assert(strstr(hits[i].rel_path, ".trash") == NULL);
        assert(hits[i].byte_offset > 0);
        assert(strstr(hits[i].snippet, "日本語テスト") != NULL);
    }

    /* 2. Case-insensitive ASCII search matches both content (ESPRESSO) and filename (espresso_memo.txt) */
    assert(sd_storage_global_search(root, "espresso", hits, SD_SEARCH_MAX_RESULTS, &cnt) == ESP_OK);
    assert(cnt == 2);

    /* 3. doc_buf_find forward, backward, wrap & UTF-8 */
    doc_buffer_t doc;
    assert(doc_buf_init(&doc, 256));
    const char *sample = "Alpha あいう Beta あいう alpha";
    assert(doc_buf_load(&doc, sample, strlen(sample)));

    size_t pos = 0;
    assert(doc_buf_find(&doc, "あいう", 0, true, true, &pos));
    size_t first_jp = pos;
    assert(first_jp == 6);
    assert(doc_buf_find(&doc, "あいう", first_jp + 1, true, true, &pos));
    size_t second_jp = pos;
    assert(second_jp > first_jp);
    /* Wrap around forward back to first_jp */
    assert(doc_buf_find(&doc, "あいう", second_jp + 1, true, true, &pos));
    assert(pos == first_jp);
    /* Backward from first_jp - 1 wraps to second_jp */
    assert(doc_buf_find(&doc, "あいう", first_jp - 1, false, true, &pos));
    assert(pos == second_jp);
    /* ASCII case-insensitive */
    assert(doc_buf_find(&doc, "ALPHA", 1, true, false, &pos));
    assert(pos > second_jp);

    doc_buf_free(&doc);

    unlink(p1); unlink(p2); unlink(p3); unlink(p_hidden);
    rmdir(sub); rmdir(hidden_dir); rmdir(root);

    printf("[PASS] Global search (UTF-8/CI, skipping .trash) & doc_buf_find\n");
}

static void test_editor_selection_clipboard_and_visual_lines(void)
{
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);

    editor_state_t ed;
    assert(editor_init(&ed));
    editor_set_font_size(&ed, 2); /* 24px */

    /* Long single logical paragraph (no '\n') that wraps onto >= 3 visual lines at 800px */
    const char *long_para =
        "これは折り返し表示された長い日本語の段落であり、カーソル上下移動が見た目の行単位で動作することを確認するためのテスト文章です。"
        "二行目から三行目へと見た目の行で自然に移動できなければなりません。";
    assert(doc_buf_load(&ed.doc, long_para, strlen(long_para)));
    doc_buf_move_to(&ed.doc, 0);

    /* Move right 5 characters on visual line 0 */
    bool redraw = false;
    kbd_event_t ev = {0};
    for (int i = 0; i < 5; i++) {
        ev.key = KBD_KEY_RIGHT;
        ev.modifiers = 0;
        editor_handle_key(&ed, &ev, &redraw);
    }
    size_t pos_vl0 = doc_buf_cursor(&ed.doc);
    assert(pos_vl0 > 0 && pos_vl0 < 30);

    /* Press Down -> must move to visual line 1 inside the SAME logical paragraph (not EOF!) */
    ev.key = KBD_KEY_DOWN;
    ev.modifiers = 0;
    editor_handle_key(&ed, &ev, &redraw);
    size_t pos_vl1 = doc_buf_cursor(&ed.doc);
    assert(pos_vl1 > pos_vl0);
    assert(pos_vl1 < doc_buf_length(&ed.doc));

    /* Press Down again -> moves to visual line 2 */
    editor_handle_key(&ed, &ev, &redraw);
    size_t pos_vl2 = doc_buf_cursor(&ed.doc);
    assert(pos_vl2 > pos_vl1);

    /* Press Up twice -> returns to visual line 0 at the exact preserved X column */
    ev.key = KBD_KEY_UP;
    editor_handle_key(&ed, &ev, &redraw);
    assert(doc_buf_cursor(&ed.doc) == pos_vl1);
    editor_handle_key(&ed, &ev, &redraw);
    assert(doc_buf_cursor(&ed.doc) == pos_vl0);

    /* Selection with Shift+Right and Ctrl+Right, Copy (^C), Cut (^X), Paste (^V), Undo (^Z) */
    assert(doc_buf_load(&ed.doc, "Hello 日本語 World", strlen("Hello 日本語 World")));
    doc_buf_move_to(&ed.doc, 6); /* Before '日' */

    /* Select '日' with Shift+Right, then '本' and '語' with Ctrl+Right */
    ev.key = KBD_KEY_RIGHT;
    ev.modifiers = KBD_MOD_SHIFT;
    editor_handle_key(&ed, &ev, &redraw);
    ev.modifiers = KBD_MOD_CTRL;
    editor_handle_key(&ed, &ev, &redraw);
    editor_handle_key(&ed, &ev, &redraw);

    size_t ss = 0, se = 0;
    assert(editor_get_selection_range(&ed, &ss, &se));
    assert(ss == 6 && se == 15); /* "日本語" = 9 UTF-8 bytes */

    /* Render with selection active (inverted black highlight) */
    uint8_t *fb = (uint8_t *)malloc(EPD_GFX_FB_SIZE);
    assert(fb != NULL);
    editor_render(&ed, fb, 1000000LL, "BLE:Cirque36", 80, false);
    assert(count_black_pixels_in_rect(fb, 16, 32, 400, 40) > 150);

    /* Ctrl+C Copy */
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'c';
    ev.modifiers = KBD_MOD_CTRL;
    editor_handle_key(&ed, &ev, &redraw);
    assert(ed.clipboard != NULL && strcmp(ed.clipboard, "日本語") == 0);

    /* Ctrl+X Cut */
    ev.ascii = 'x';
    editor_handle_key(&ed, &ev, &redraw);
    assert(!editor_has_selection(&ed));
    char *txt = doc_buf_extract_all(&ed.doc, NULL);
    assert(strcmp(txt, "Hello  World") == 0);
    free(txt);

    /* Ctrl+Z Undo restores cut text in 1 atomic step */
    ev.ascii = 'z';
    editor_handle_key(&ed, &ev, &redraw);
    txt = doc_buf_extract_all(&ed.doc, NULL);
    assert(strcmp(txt, "Hello 日本語 World") == 0);
    free(txt);

    /* Move to end and Ctrl+V Paste */
    ev.key = KBD_KEY_END;
    ev.modifiers = 0;
    editor_handle_key(&ed, &ev, &redraw);
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'v';
    ev.modifiers = KBD_MOD_CTRL;
    editor_handle_key(&ed, &ev, &redraw);
    txt = doc_buf_extract_all(&ed.doc, NULL);
    assert(strcmp(txt, "Hello 日本語 World日本語") == 0);
    free(txt);

    /* Ctrl+A Select All + Backspace clears entire document */
    ev.ascii = 'a';
    ev.modifiers = KBD_MOD_CTRL;
    editor_handle_key(&ed, &ev, &redraw);
    assert(editor_get_selection_range(&ed, &ss, &se) && ss == 0 && se == doc_buf_length(&ed.doc));
    ev.key = KBD_KEY_BACKSPACE;
    ev.modifiers = 0;
    editor_handle_key(&ed, &ev, &redraw);
    assert(doc_buf_length(&ed.doc) == 0);

    /* Search shortcuts: Ctrl+F, Ctrl+Shift+F, F3, Shift+F3 */
    ev.key = KBD_KEY_CHAR;
    ev.ascii = 'f';
    ev.modifiers = KBD_MOD_CTRL;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_SEARCH);
    ev.modifiers = KBD_MOD_CTRL | KBD_MOD_SHIFT;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_SEARCH_NEXT);
    ev.key = KBD_KEY_F3;
    ev.modifiers = 0;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_SEARCH_NEXT);
    ev.modifiers = KBD_MOD_SHIFT;
    assert(editor_handle_key(&ed, &ev, &redraw) == EDITOR_ACTION_SEARCH_PREV);

    free(fb);
    editor_deinit(&ed);
    printf("[PASS] Visual-line Up/Down (gj/gk), Shift/Ctrl selection, ^C/^X/^V/^Z/^A & ^F/F3\n");
}

int main(int argc, char **argv)
{
    const char *font_path = (argc > 1) ? argv[1] : "main/jp_fonts.bin";
    size_t fsz = 0;
    uint8_t *fbuf = load_file(font_path, &fsz);
    assert(fbuf != NULL);
    assert(epd_jp_font_init_from_memory(fbuf, fsz) == ESP_OK);

    test_path_depth_and_validation();
    test_sort_mtime_desc();
    test_posix_folder_and_file_ops();
    test_top_status_and_portrait_landscape_renders();
    test_wifi_strongest_ap_selection();
    test_submenu_ble_filtering();
    test_trash_and_90pct_auto_purge();
    test_global_search_and_doc_find();
    test_editor_selection_clipboard_and_visual_lines();

    epd_jp_font_deinit();
    free(fbuf);
    printf("ALL FILE MANAGER & LAYOUT HOST TESTS PASSED!\n");
    return 0;
}
