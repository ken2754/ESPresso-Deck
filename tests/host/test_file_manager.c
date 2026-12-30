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

    /* 6. Reader + BLE OFF -> NO edit mode switch; BLE ON -> HAS edit mode switch */
    submenu_ctx_t rctx = {
        .view = SUBMENU_VIEW_READER,
        .ble_connected = false,
        .sd_mounted = true,
    };
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_GOTO_FILE_LIST));
    assert(submenu_has_action(items, n, SUB_ACT_READER_TOGGLE_MD));
    assert(submenu_has_action(items, n, SUB_ACT_CYCLE_FONT));
    assert(submenu_has_action(items, n, SUB_ACT_DRIVE_SYNC));
    assert(!submenu_has_action(items, n, SUB_ACT_GOTO_EDITOR));

    rctx.ble_connected = true;
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has_action(items, n, SUB_ACT_GOTO_EDITOR));

    printf("[PASS] Context submenu & BLE-disconnected filtering\n");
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

    epd_jp_font_deinit();
    free(fbuf);
    printf("ALL FILE MANAGER & LAYOUT HOST TESTS PASSED!\n");
    return 0;
}
