#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/rtc_io.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "ble_hid_kbd.h"
#include "board_pins.h"
#include "bookmarks.h"
#include "doc_buffer.h"
#include "editor_ui.h"
#include "epd_3in97.h"
#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "gdrive_sync.h"
#include "gemini_kanji.h"
#include "google_auth.h"
#include "google_client.h"
#include "input_driver.h"
#include "reader_engine.h"
#include "rtc_pcf85063.h"
#include "sd_storage.h"
#include "submenu_model.h"
#include "today_sync.h"
#include "wifi_manager.h"
#include "wifi_portal.h"

static const char *TAG = "DECK_MAIN";

#define AUTO_SAVE_DELAY_US      (5 * 1000 * 1000LL)
#define FILE_LIST_MAX_ITEMS     32
#define NVS_STATE_NS            "deck_state"
#define NVS_KEY_SESSION         "session"
#define NVS_KEY_LAST_SYNC       "last_sync"

typedef enum {
    APP_VIEW_EDITOR = 0,
    APP_VIEW_READER,
    APP_VIEW_FILE_LIST,
} app_view_t;

typedef enum {
    OVERLAY_NONE = 0,
    OVERLAY_SUBMENU,
    OVERLAY_GEMINI_MENU,
    OVERLAY_GEMINI_CONFIRM,
    OVERLAY_NAME_INPUT,
    OVERLAY_MOVE_FOLDER,
    OVERLAY_DELETE_CONFIRM,
    OVERLAY_SEARCH_INPUT,
    OVERLAY_SEARCH_RESULTS,
} app_overlay_t;

typedef enum {
    NAME_OP_NEW_DIR = 0,
    NAME_OP_RENAME_FILE,
    NAME_OP_RENAME_DIR,
} name_op_t;

typedef struct {
    uint8_t view;          /* app_view_t to restore on wakeup (READER or FILE_LIST) */
    uint8_t rotation;      /* epd_rotation_t */
    char filename[128];
    char full_path[256];
} deck_session_state_t;

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;
static QueueHandle_t s_input_queue = NULL;
static QueueHandle_t s_kbd_queue = NULL;

/* Decoupled triple-buffer async EPD rendering so keystrokes never drop */
static uint8_t *s_draw_fb = NULL;
static uint8_t *s_shared_fb = NULL;
static uint8_t *s_tx_fb = NULL;
static SemaphoreHandle_t s_fb_mutex = NULL;
static TaskHandle_t s_epd_task_handle = NULL;
static volatile bool s_frame_pending = false;
static volatile bool s_frame_force_full = false;
static volatile bool s_frame_allow_auto_full = true;
static volatile bool s_suppress_auto_full = false;
static volatile bool s_epd_task_stop = false;

static editor_state_t s_editor;
static reader_doc_t s_reader;
static size_t s_reader_page = 0;
static int s_reader_font_idx = 1;
static bool s_reader_raw_mode = false;
static int s_reader_task_cursor = -1; /* -1 = page-level; 0..N-1 = focused checkbox on current page */

static app_view_t s_view = APP_VIEW_FILE_LIST;
static app_overlay_t s_overlay = OVERLAY_NONE;
static char s_current_rel_dir[SD_REL_PATH_MAX] = {0};
static bool s_in_trash_view = false;
static bool s_is_today_doc = false;
static today_state_t s_today_state;
static sd_file_entry_t s_files[FILE_LIST_MAX_ITEMS];
static size_t s_file_count = 0;
static int s_file_cursor = 0;

/* Context submenu (opened via BOOT short press) */
static submenu_item_t s_submenu_items[SUBMENU_MAX_ITEMS];
static size_t s_submenu_count = 0;
static int s_submenu_cursor = 0;

/* File manager modal states (ASCII rename / new folder / move / delete) */
static name_op_t s_name_op = NAME_OP_NEW_DIR;
static char s_name_orig[SD_FILENAME_MAX] = {0};
static char s_name_input[84] = {0};
static size_t s_name_len = 0;

static char s_move_file_name[SD_FILENAME_MAX] = {0};
static char s_move_dirs[32][SD_REL_PATH_MAX];
static size_t s_move_dir_count = 0;
static int s_move_dir_cursor = 0;

static char s_del_target_name[SD_FILENAME_MAX] = {0};
static bool s_del_is_file = false;
static bool s_del_confirm_yes = false;

/* Global & In-Document Search state */
static bool s_search_is_global = false;
static jp_input_t s_search_jp;
static char s_search_input_buf[96] = {0};
static size_t s_search_input_len = 0;
static char s_last_search_query[96] = {0};
static sd_search_hit_t s_search_hits[SD_SEARCH_MAX_RESULTS];
static size_t s_search_hit_count = 0;
static int s_search_hit_cursor = 0;
static size_t s_reader_last_match_pos = 0;
static bool s_reader_has_match = false;

/* In-memory rollback snapshot for Gemini Kanji conversion */
static char *s_kanji_rollback_buf = NULL;
static size_t s_kanji_rollback_len = 0;
static size_t s_kanji_rollback_cursor = 0;

/* Transient status banner (used across Editor/Reader/File List for Drive sync & file ops) */
static char s_banner_title[48] = "Google Drive Sync";
static char s_sync_banner[96] = {0};
static int64_t s_sync_banner_until_us = 0;

static int s_sleep_timeout_min = 15;
static int64_t s_last_activity_us = 0;
static int64_t s_last_edit_us = 0;

static uint8_t *alloc_psram_fb(void)
{
    uint8_t *p = (uint8_t *)heap_caps_malloc(EPD_3IN97_FRAME_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : (uint8_t *)malloc(EPD_3IN97_FRAME_BUFFER_SIZE);
}

static bool filename_is_markdown(const char *name)
{
    if (!name) return false;
    size_t len = strlen(name);
    return (len > 3 && strcasecmp(name + len - 3, ".md") == 0);
}

static void clear_kanji_rollback(void)
{
    free(s_kanji_rollback_buf);
    s_kanji_rollback_buf = NULL;
    s_kanji_rollback_len = 0;
    s_kanji_rollback_cursor = 0;
    if (s_overlay == OVERLAY_GEMINI_CONFIRM) {
        s_overlay = OVERLAY_NONE;
    }
}

static esp_err_t init_i2c_bus(void)
{
    s_i2c_mutex = xSemaphoreCreateMutex();
    if (!s_i2c_mutex) return ESP_ERR_NO_MEM;

    i2c_master_bus_config_t cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_MASTER_PORT,
        .sda_io_num = I2C_MASTER_SDA_GPIO,
        .scl_io_num = I2C_MASTER_SCL_GPIO,
        .glitch_ignore_cnt = 7,
        .trans_queue_depth = 0,
    };
    return i2c_new_master_bus(&cfg, &s_i2c_bus);
}

static void epd_render_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        if (s_epd_task_stop) break;
        if (!s_frame_pending) continue;

        bool force_full = false;
        bool allow_auto_full = true;
        if (xSemaphoreTake(s_fb_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            memcpy(s_tx_fb, s_shared_fb, EPD_3IN97_FRAME_BUFFER_SIZE);
            force_full = s_frame_force_full;
            allow_auto_full = s_frame_allow_auto_full;
            s_frame_pending = false;
            s_frame_force_full = false;
            xSemaphoreGive(s_fb_mutex);
        } else {
            continue;
        }

        epd_3in97_display_frame_ex(s_tx_fb, !force_full, allow_auto_full);
    }
    vTaskDelete(NULL);
}

static void submit_frame(bool force_full)
{
    if (xSemaphoreTake(s_fb_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        memcpy(s_shared_fb, s_draw_fb, EPD_3IN97_FRAME_BUFFER_SIZE);
        s_frame_pending = true;
        s_frame_allow_auto_full = (!s_suppress_auto_full) && (s_view != APP_VIEW_EDITOR);
        if (force_full) s_frame_force_full = true;
        xSemaphoreGive(s_fb_mutex);
        if (s_epd_task_handle) {
            xTaskNotifyGive(s_epd_task_handle);
        }
    }
}

static void format_ble_status(char *out, size_t cap)
{
    if (ble_hid_kbd_is_connected()) {
        int kb = ble_hid_kbd_battery_level();
        if (kb >= 0) snprintf(out, cap, "BLE:%s(%d%%)", ble_hid_kbd_peer_name(), kb);
        else snprintf(out, cap, "BLE:%s", ble_hid_kbd_peer_name());
    } else if (ble_hid_kbd_is_scanning()) {
        snprintf(out, cap, "BLE:SCAN");
    } else {
        snprintf(out, cap, "BLE:--");
    }
}

static bool save_current_document(bool show_toast)
{
    if (!sd_storage_is_mounted()) {
        if (show_toast) {
            editor_set_toast(&s_editor, "SD not mounted: save failed", esp_timer_get_time(), 2500000LL);
        }
        return false;
    }

    size_t len = 0;
    char *all = doc_buf_extract_all(&s_editor.doc, &len);
    if (!all) return false;

    esp_err_t err = sd_storage_write_file_atomic(s_editor.full_path, all, len);
    free(all);

    if (err == ESP_OK) {
        doc_buf_mark_clean(&s_editor.doc);
        ESP_LOGI(TAG, "Saved %s (%u bytes)", s_editor.full_path, (unsigned)len);
        if (show_toast) {
            editor_set_toast(&s_editor, "Saved", esp_timer_get_time(), 1800000LL);
        }
        return true;
    }
    if (show_toast) {
        editor_set_toast(&s_editor, "Save Error", esp_timer_get_time(), 2500000LL);
    }
    return false;
}

static void save_history_backup(const char *orig_text, size_t orig_len)
{
    if (!sd_storage_is_mounted() || !orig_text) return;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    char path[320];
    if (now >= 1700000000) {
        snprintf(path, sizeof(path), "%s/%s.%04d%02d%02d_%02d%02d%02d.bak",
                 SD_HISTORY_DIR, s_editor.filename,
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec);
    } else {
        snprintf(path, sizeof(path), "%s/%s.%llu.bak",
                 SD_HISTORY_DIR, s_editor.filename,
                 (unsigned long long)(esp_timer_get_time() / 1000000ULL));
    }

    if (sd_storage_write_file_atomic(path, orig_text, orig_len) == ESP_OK) {
        ESP_LOGI(TAG, "Backup written to %s", path);
    }
}

static void save_reader_bookmark(void)
{
    if (s_in_trash_view || s_editor.filename[0] == '\0') return;
    reader_bookmark_t bm = {
        .permille = reader_doc_permille_for_page(&s_reader, s_reader_page),
        .font_size_idx = s_reader_font_idx,
        .raw_text = s_reader_raw_mode,
    };
    bookmarks_save(s_editor.filename, &bm);
}

static void relayout_reader(int restore_permille)
{
    size_t len = 0;
    char *all = doc_buf_extract_all(&s_editor.doc, &len);
    bool use_md = (!s_reader_raw_mode) && filename_is_markdown(s_editor.filename);
    reader_doc_layout(&s_reader, all ? all : "", len, use_md, s_reader_font_idx);
    free(all);
    s_reader_page = reader_doc_page_for_permille(&s_reader, restore_permille);
    s_reader_task_cursor = -1;
}

static void enter_reader_view(bool load_saved_bookmark)
{
    clear_kanji_rollback();
    if (!s_in_trash_view && doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

    int target_permille = 0;
    if (load_saved_bookmark && !s_in_trash_view) {
        reader_bookmark_t bm;
        if (bookmarks_load(s_editor.filename, &bm)) {
            target_permille = bm.permille;
            s_reader_font_idx = bm.font_size_idx;
            s_reader_raw_mode = bm.raw_text;
        } else {
            s_reader_raw_mode = false;
        }
    } else if (s_in_trash_view) {
        s_reader_raw_mode = false;
    }

    relayout_reader(target_permille);
    s_view = APP_VIEW_READER;
}

static bool has_kbd(void)
{
    return ble_hid_kbd_is_connected();
}

static void leave_reader_to_editor(void)
{
    if (!has_kbd() || s_in_trash_view || s_is_today_doc) return;
    save_reader_bookmark();
    editor_set_font_size(&s_editor, s_editor.font_size_idx);
    s_view = APP_VIEW_EDITOR;
}

static void show_banner(const char *title, const char *msg, int64_t duration_us)
{
    if (title && title[0]) {
        strncpy(s_banner_title, title, sizeof(s_banner_title) - 1);
        s_banner_title[sizeof(s_banner_title) - 1] = '\0';
    }
    if (msg && msg[0]) {
        strncpy(s_sync_banner, msg, sizeof(s_sync_banner) - 1);
        s_sync_banner[sizeof(s_sync_banner) - 1] = '\0';
        s_sync_banner_until_us = esp_timer_get_time() + duration_us;
    } else {
        s_sync_banner[0] = '\0';
        s_sync_banner_until_us = 0;
    }
}

static int reader_focused_task_line(void)
{
    if (s_in_trash_view || s_overlay != OVERLAY_NONE || s_reader_task_cursor < 0) {
        return -1;
    }
    return reader_doc_page_task_line(&s_reader, s_reader_page, s_reader_task_cursor);
}

static bool reader_step_next(void)
{
    size_t pages = reader_doc_page_count(&s_reader);
    if (!s_in_trash_view && s_overlay == OVERLAY_NONE) {
        size_t n = reader_doc_page_task_count(&s_reader, s_reader_page);
        if (n > 0) {
            if (s_reader_task_cursor < (int)n - 1) {
                s_reader_task_cursor++;
                return true;
            }
            if (s_reader_page + 1 < pages) {
                s_reader_page++;
                s_reader_task_cursor = -1;
                return true;
            }
            /* On last page after last checkbox: return to page-level (-1) so push can exit */
            if (s_reader_task_cursor >= 0) {
                s_reader_task_cursor = -1;
                return true;
            }
            return false;
        }
    }
    if (s_reader_page + 1 < pages) {
        s_reader_page++;
        s_reader_task_cursor = -1;
        return true;
    }
    return false;
}

static bool reader_step_prev(void)
{
    if (!s_in_trash_view && s_overlay == OVERLAY_NONE) {
        if (s_reader_task_cursor > 0) {
            s_reader_task_cursor--;
            return true;
        }
        if (s_reader_task_cursor == 0) {
            s_reader_task_cursor = -1;
            return true;
        }
    }
    if (s_reader_page > 0) {
        s_reader_page--;
        if (!s_in_trash_view && s_overlay == OVERLAY_NONE) {
            size_t pn = reader_doc_page_task_count(&s_reader, s_reader_page);
            s_reader_task_cursor = (pn > 0) ? ((int)pn - 1) : -1;
        } else {
            s_reader_task_cursor = -1;
        }
        return true;
    }
    return false;
}

static bool toggle_focused_reader_checkbox(void)
{
    int line_idx = reader_focused_task_line();
    if (line_idx < 0 || (size_t)line_idx >= s_reader.line_count) return false;

    reader_line_t *ln = &s_reader.lines[line_idx];
    if (!(ln->flags & READER_LINE_FLAG_TASK_ITEM)) return false;

    size_t len = 0;
    char *all = doc_buf_extract_all(&s_editor.doc, &len);
    if (!all) return false;

    bool now_checked = false;
    bool ok = reader_doc_toggle_task_in_markdown(all, len, ln->task_mark_offset, &now_checked);
    if (ok) {
        int global_task_idx = s_is_today_doc ? reader_doc_global_task_index(&s_reader, line_idx) : -1;
        size_t prev_cur = doc_buf_cursor(&s_editor.doc);
        if (doc_buf_load(&s_editor.doc, all, len)) {
            if (prev_cur <= len) doc_buf_move_to(&s_editor.doc, prev_cur);
            reader_doc_set_task_checked(&s_reader, line_idx, now_checked);
            if (!save_current_document(false)) {
                show_banner("Save Error", "Failed to write to SD card", 2500000LL);
            } else if (s_is_today_doc && global_task_idx >= 0) {
                if (today_state_toggle_task(&s_today_state, (size_t)global_task_idx, now_checked)) {
                    today_state_save_file(TODAY_STATE_PATH, &s_today_state);
                }
            }
        }
    }
    free(all);
    return ok;
}

static void build_current_abs_dir(char *out, size_t cap)
{
    if (s_in_trash_view) {
        snprintf(out, cap, "%s", SD_TRASH_DIR);
    } else if (s_current_rel_dir[0] != '\0') {
        snprintf(out, cap, "%s/%s", SD_NOTES_DIR, s_current_rel_dir);
    } else {
        snprintf(out, cap, "%s", SD_NOTES_DIR);
    }
}

static void build_current_item_path(const char *name, char *out, size_t cap)
{
    char dir_abs[224];
    build_current_abs_dir(dir_abs, sizeof(dir_abs));
    snprintf(out, cap, "%s/%s", dir_abs, name);
}

static int file_list_new_note_row(void)
{
    if (s_in_trash_view) return -1;
    return has_kbd() ? 0 : -1;
}

static int file_list_today_row(void)
{
    if (s_in_trash_view || s_current_rel_dir[0] != '\0') return -1;
    return has_kbd() ? 1 : 0;
}

static int file_list_parent_row(void)
{
    if (s_in_trash_view) return 0; /* [..] Back to Notes */
    if (s_current_rel_dir[0] == '\0') return -1;
    return has_kbd() ? 1 : 0;
}

static int file_list_prefix_rows(void)
{
    if (s_in_trash_view) return 1;
    int rows = 0;
    if (has_kbd()) rows++;                       /* [+] New Note (BLE keyboard only) */
    if (file_list_today_row() >= 0) rows++;      /* TODAY.md (root only) */
    if (s_current_rel_dir[0] != '\0') rows++;    /* [..] Parent folder */
    return rows;
}

static int file_list_total_rows(void)
{
    return file_list_prefix_rows() + (int)s_file_count;
}

static void clamp_file_cursor(void)
{
    int max_idx = file_list_total_rows() - 1;
    if (max_idx < 0) max_idx = 0;
    if (s_file_cursor < 0) s_file_cursor = 0;
    if (s_file_cursor > max_idx) s_file_cursor = max_idx;
}

static const sd_file_entry_t *file_list_selected_entry(void)
{
    int pfx = file_list_prefix_rows();
    if (s_file_cursor >= pfx && (size_t)(s_file_cursor - pfx) < s_file_count) {
        return &s_files[s_file_cursor - pfx];
    }
    return NULL;
}

static bool select_entry_by_name(const char *name)
{
    if (!name || name[0] == '\0') return false;
    int today_row = file_list_today_row();
    if (today_row >= 0 && strcmp(name, TODAY_DOC_NAME) == 0) {
        s_file_cursor = today_row;
        return true;
    }
    int pfx = file_list_prefix_rows();
    for (size_t i = 0; i < s_file_count; i++) {
        if (strcmp(s_files[i].name, name) == 0) {
            s_file_cursor = pfx + (int)i;
            return true;
        }
    }
    return false;
}

static void create_new_note(void)
{
    if (!has_kbd()) return;
    s_in_trash_view = false;
    s_is_today_doc = false;
    s_reader_has_match = false;
    clear_kanji_rollback();
    if (s_view == APP_VIEW_READER) save_reader_bookmark();
    if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    char fname[64];
    if (now >= 1700000000) {
        snprintf(fname, sizeof(fname), "note_%04d%02d%02d_%02d%02d%02d.md",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec);
    } else {
        snprintf(fname, sizeof(fname), "note_%llu.md", (unsigned long long)(esp_timer_get_time() / 1000000ULL));
    }

    char full[448];
    build_current_item_path(fname, full, sizeof(full));

    doc_buf_clear(&s_editor.doc);
    editor_set_file(&s_editor, fname, full);
    editor_set_toast(&s_editor, "New Note", esp_timer_get_time(), 2000000LL);
    s_view = APP_VIEW_EDITOR;
}

static void open_today_document(void)
{
    clear_kanji_rollback();
    if (s_view == APP_VIEW_READER) save_reader_bookmark();
    if (!s_in_trash_view && doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

    if (sd_storage_is_mounted()) {
        today_state_load_file(TODAY_STATE_PATH, &s_today_state);
    }
    size_t len = 0;
    char *md = today_load_markdown_or_placeholder(TODAY_DOC_PATH, &len);
    if (md) {
        doc_buf_load(&s_editor.doc, md, len);
        free(md);
    } else {
        doc_buf_clear(&s_editor.doc);
    }
    editor_set_file(&s_editor, TODAY_DOC_NAME, TODAY_DOC_PATH);
    s_in_trash_view = false;
    s_is_today_doc = true;
    s_reader_has_match = false;
    enter_reader_view(true);
}

static void open_note_entry(const sd_file_entry_t *ent, bool open_in_reader)
{
    if (!ent || ent->is_dir) return;
    clear_kanji_rollback();
    if (s_view == APP_VIEW_READER) save_reader_bookmark();
    if (!s_in_trash_view && doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

    char full[448];
    build_current_item_path(ent->name, full, sizeof(full));

    char *buf = NULL;
    size_t len = 0;
    esp_err_t err = sd_storage_read_file(full, &buf, &len, DOC_BUF_MAX_CAPACITY - 4096);
    if (err == ESP_OK && buf) {
        doc_buf_load(&s_editor.doc, buf, len);
        free(buf);
        editor_set_file(&s_editor, ent->name, full);
        s_is_today_doc = false;
        s_reader_has_match = false;
        if (open_in_reader || s_in_trash_view || !has_kbd()) {
            enter_reader_view(!s_in_trash_view);
        } else {
            s_view = APP_VIEW_EDITOR;
        }
    } else {
        show_banner("Read Error", "Failed to read file", 2500000LL);
    }
}

static void refresh_file_list(void)
{
    s_file_count = 0;
    if (sd_storage_is_mounted()) {
        char cur_abs[256];
        build_current_abs_dir(cur_abs, sizeof(cur_abs));
        if (sd_storage_list_notes(cur_abs, s_files, FILE_LIST_MAX_ITEMS, &s_file_count) != ESP_OK &&
            !s_in_trash_view && s_current_rel_dir[0] != '\0') {
            /* Fallback to root if current subfolder no longer exists (e.g. after remote sync) */
            s_current_rel_dir[0] = '\0';
            sd_storage_list_notes(SD_NOTES_DIR, s_files, FILE_LIST_MAX_ITEMS, &s_file_count);
        }
    }
    clamp_file_cursor();
}

static void return_to_file_list(const char *focus_name)
{
    refresh_file_list();
    if (!select_entry_by_name(focus_name)) {
        /* Fallback to first document/entry in current directory */
        s_file_cursor = (s_file_count > 0) ? file_list_prefix_rows() : 0;
        clamp_file_cursor();
    }
    s_view = APP_VIEW_FILE_LIST;
}

static void navigate_into_dir(const char *dir_name)
{
    if (s_in_trash_view || !dir_name || dir_name[0] == '\0') return;
    if (sd_storage_path_depth(s_current_rel_dir) >= SD_MAX_DIR_DEPTH) {
        show_banner("Folder Limit", "Max folder depth is 4", 2500000LL);
        return;
    }
    char next_rel[384];
    int n = (s_current_rel_dir[0] != '\0')
                ? snprintf(next_rel, sizeof(next_rel), "%s/%s", s_current_rel_dir, dir_name)
                : snprintf(next_rel, sizeof(next_rel), "%s", dir_name);
    if (n <= 0 || (size_t)n >= sizeof(s_current_rel_dir)) {
        show_banner("Folder Limit", "Path is too long", 2500000LL);
        return;
    }
    memcpy(s_current_rel_dir, next_rel, (size_t)n + 1);
    s_file_cursor = 0;
    refresh_file_list();
}

static void navigate_parent_dir(void)
{
    if (s_in_trash_view) {
        s_in_trash_view = false;
        s_file_cursor = 0;
        refresh_file_list();
        return;
    }
    if (s_current_rel_dir[0] == '\0') return;
    char *slash = strrchr(s_current_rel_dir, '/');
    if (slash) *slash = '\0';
    else s_current_rel_dir[0] = '\0';
    s_file_cursor = 0;
    refresh_file_list();
}

static void render_overlay_banner(const char *line1, const char *line2)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = w - 40;
    int box_h = 68;
    int bx = 20;
    int by = h - 28 - box_h - 10;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 6, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 6, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 5, EPD_GFX_BLACK);

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 14, by + 10, box_w - 28, line1, f20b, EPD_GFX_BLACK);
    if (line2) {
        epd_gfx_draw_text_truncated(s_draw_fb, bx + 14, by + 38, box_w - 28, line2, f16, EPD_GFX_BLACK);
    }
}

static void render_name_input_modal(void)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f20 || !f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = (w > 540) ? 500 : (w - 32);
    int box_h = 136;
    int bx = (w - box_w) / 2;
    int by = (h - box_h) / 2;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 7, EPD_GFX_BLACK);

    const char *title = "New Folder (ASCII/-/_)";
    if (s_name_op == NAME_OP_RENAME_FILE) title = "Rename File (ASCII/-/_/.)";
    else if (s_name_op == NAME_OP_RENAME_DIR) title = "Rename Folder (ASCII/-/_)";
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 14, box_w - 32, title, f20b, EPD_GFX_BLACK);

    int fx = bx + 16;
    int fy = by + 50;
    int fw = box_w - 32;
    int fh = 38;
    epd_gfx_fill_rect(s_draw_fb, fx, fy, fw, fh, EPD_GFX_WHITE);
    epd_gfx_rect(s_draw_fb, fx, fy, fw, fh, EPD_GFX_BLACK);

    char disp[96];
    snprintf(disp, sizeof(disp), "%s_", s_name_input);
    epd_gfx_draw_text_truncated(s_draw_fb, fx + 8, fy + 5, fw - 16, disp, f20, EPD_GFX_BLACK);

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 100, box_w - 32,
                                "[Enter] Confirm   [BS] Delete   [Esc] Cancel", f16, EPD_GFX_BLACK);
}

static void render_move_folder_modal(void)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f20 || !f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = (w > 560) ? 520 : (w - 32);
    int max_rows = (h > 600) ? 10 : 6;
    int row_h = f20->line_height + 6;
    int box_h = 48 + max_rows * row_h + 36;
    if (box_h > h - 48) box_h = h - 48;
    int bx = (w - box_w) / 2;
    int by = (h - box_h) / 2;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 7, EPD_GFX_BLACK);

    char hdr[192];
    snprintf(hdr, sizeof(hdr), "Move to Folder: %s", s_move_file_name);
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 12, box_w - 32, hdr, f20b, EPD_GFX_BLACK);
    epd_gfx_hline(s_draw_fb, bx + 12, by + 44, box_w - 24, EPD_GFX_BLACK);

    int list_y = by + 50;
    int start = 0;
    if (s_move_dir_cursor >= max_rows) start = s_move_dir_cursor - max_rows + 1;

    for (int i = start; i < (int)s_move_dir_count && i < start + max_rows; i++) {
        bool sel = (i == s_move_dir_cursor);
        if (sel) {
            epd_gfx_fill_rounded_rect(s_draw_fb, bx + 14, list_y, box_w - 28, row_h - 2, 4, EPD_GFX_BLACK);
        }
        char dlabel[224];
        bool is_cur = (strcmp(s_move_dirs[i], s_current_rel_dir) == 0);
        if (s_move_dirs[i][0] == '\0') {
            snprintf(dlabel, sizeof(dlabel), "/ (Root)%s", is_cur ? " [Current]" : "");
        } else {
            snprintf(dlabel, sizeof(dlabel), "/%s%s", s_move_dirs[i], is_cur ? " [Current]" : "");
        }
        epd_gfx_draw_text_truncated(s_draw_fb, bx + 22, list_y + 2, box_w - 44, dlabel, f20,
                                    sel ? EPD_GFX_WHITE : EPD_GFX_BLACK);
        list_y += row_h;
    }

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + box_h - 28, box_w - 32,
                                "U/D:Select   Push/Enter:Move   BOOT/Esc:Cancel", f16, EPD_GFX_BLACK);
}

static void render_submenu_modal(void)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f20 || !f16 || s_submenu_count == 0) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = (w > 540) ? 440 : (w - 32);
    int row_h = f20->line_height + 6;
    int max_rows = (h > 600) ? 12 : 8;
    int visible = ((int)s_submenu_count < max_rows) ? (int)s_submenu_count : max_rows;
    int box_h = 46 + visible * row_h + 34;
    if (box_h > h - 36) box_h = h - 36;
    int bx = (w - box_w) / 2;
    int by = (h - box_h) / 2;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 7, EPD_GFX_BLACK);

    const char *title = s_in_trash_view ? "Menu (Trash)" : "Menu (Notes)";
    if (s_view == APP_VIEW_READER) title = "Menu (Reader)";
    else if (s_view == APP_VIEW_EDITOR) title = "Menu (Editor)";
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 10, box_w - 32, title, f20b, EPD_GFX_BLACK);
    epd_gfx_hline(s_draw_fb, bx + 12, by + 42, box_w - 24, EPD_GFX_BLACK);

    int list_y = by + 48;
    int start = 0;
    if (s_submenu_cursor >= visible) start = s_submenu_cursor - visible + 1;

    for (int i = start; i < (int)s_submenu_count && i < start + visible; i++) {
        bool sel = (i == s_submenu_cursor);
        if (sel) {
            epd_gfx_fill_rounded_rect(s_draw_fb, bx + 14, list_y, box_w - 28, row_h - 2, 4, EPD_GFX_BLACK);
        }
        epd_gfx_draw_text_truncated(s_draw_fb, bx + 22, list_y + 2, box_w - 44,
                                    s_submenu_items[i].label, f20,
                                    sel ? EPD_GFX_WHITE : EPD_GFX_BLACK);
        list_y += row_h;
    }

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + box_h - 26, box_w - 32,
                                "U/D:Select   Push/Enter:Run   BOOT/Esc:Close", f16, EPD_GFX_BLACK);
}

static void render_delete_confirm_modal(void)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f20 || !f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = (w > 520) ? 460 : (w - 32);
    int box_h = 152;
    int bx = (w - box_w) / 2;
    int by = (h - box_h) / 2;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 7, EPD_GFX_BLACK);

    const char *title = s_del_is_file ? "Confirm Move to Trash" : "Confirm Delete Folder";
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 12, box_w - 32, title, f20b, EPD_GFX_BLACK);
    char msg[224];
    if (s_del_is_file) {
        snprintf(msg, sizeof(msg), "Move '%s' to Trash?", s_del_target_name);
    } else {
        snprintf(msg, sizeof(msg), "Delete empty folder '%s'?", s_del_target_name);
    }
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 46, box_w - 32, msg, f20, EPD_GFX_BLACK);

    int btn_w = (box_w - 48) / 2;
    int btn_h = 34;
    int btn_y = by + 84;
    int bx0 = bx + 16;
    int bx1 = bx + 32 + btn_w;

    /* Button 0: Cancel */
    if (!s_del_confirm_yes) {
        epd_gfx_fill_rounded_rect(s_draw_fb, bx0, btn_y, btn_w, btn_h, 4, EPD_GFX_BLACK);
    } else {
        epd_gfx_rounded_rect(s_draw_fb, bx0, btn_y, btn_w, btn_h, 4, EPD_GFX_BLACK);
    }
    int cw = epd_gfx_measure_text(f20, "Cancel");
    epd_gfx_draw_text(s_draw_fb, bx0 + (btn_w - cw) / 2, btn_y + 2, "Cancel", f20,
                      !s_del_confirm_yes ? EPD_GFX_WHITE : EPD_GFX_BLACK);

    /* Button 1: Confirm */
    const char *yes_lbl = s_del_is_file ? "Move to Trash" : "Delete";
    if (s_del_confirm_yes) {
        epd_gfx_fill_rounded_rect(s_draw_fb, bx1, btn_y, btn_w, btn_h, 4, EPD_GFX_BLACK);
    } else {
        epd_gfx_rounded_rect(s_draw_fb, bx1, btn_y, btn_w, btn_h, 4, EPD_GFX_BLACK);
    }
    int dw = epd_gfx_measure_text(f20, yes_lbl);
    epd_gfx_draw_text(s_draw_fb, bx1 + (btn_w - dw) / 2, btn_y + 2, yes_lbl, f20,
                      s_del_confirm_yes ? EPD_GFX_WHITE : EPD_GFX_BLACK);

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + box_h - 26, box_w - 32,
                                "Arrows:Switch   Push/Enter:OK   BOOT/Esc:Cancel", f16, EPD_GFX_BLACK);
}

static void render_search_input_modal(void)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f20 || !f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = (w > 560) ? 520 : (w - 32);
    int box_h = 140;
    int bx = (w - box_w) / 2;
    int by = (h - box_h) / 2;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 7, EPD_GFX_BLACK);

    const char *title = s_search_is_global ? "Search All Notes" : "Find in Document";
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 12, box_w - 96, title, f20b, EPD_GFX_BLACK);

    /* Mode pill on top right of search modal */
    const char *mlabel = jp_input_mode_label(jp_input_get_mode(&s_search_jp));
    int pw = epd_gfx_measure_text(f16, mlabel) + 12;
    epd_gfx_fill_rounded_rect(s_draw_fb, bx + box_w - 16 - pw, by + 14, pw, 22, 4, EPD_GFX_BLACK);
    epd_gfx_draw_text(s_draw_fb, bx + box_w - 16 - pw + 6, by + 15, mlabel, f16, EPD_GFX_WHITE);

    int fx = bx + 16;
    int fy = by + 50;
    int fw = box_w - 32;
    int fh = 38;
    epd_gfx_fill_rect(s_draw_fb, fx, fy, fw, fh, EPD_GFX_WHITE);
    epd_gfx_rect(s_draw_fb, fx, fy, fw, fh, EPD_GFX_BLACK);

    const char *pre = jp_input_preedit(&s_search_jp);
    char disp[160];
    if (s_search_input_len == 0 && pre[0] == '\0' && s_last_search_query[0] != '\0') {
        snprintf(disp, sizeof(disp), "(Last: %s)", s_last_search_query);
        epd_gfx_draw_text_truncated(s_draw_fb, fx + 8, fy + 5, fw - 16, disp, f20, EPD_GFX_BLACK);
    } else {
        snprintf(disp, sizeof(disp), "%s%s_", s_search_input_buf, pre);
        epd_gfx_draw_text_truncated(s_draw_fb, fx + 8, fy + 5, fw - 16, disp, f20, EPD_GFX_BLACK);
    }

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 102, box_w - 32,
                                "[Enter] Find  [LANG1/2/^Spc] IME  [Esc] Cancel", f16, EPD_GFX_BLACK);
}

static void render_search_results_modal(void)
{
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    if (!f20b || !f16 || s_search_hit_count == 0) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int box_w = (w > 640) ? (w - 60) : (w - 24);
    int row_h = (f16->line_height * 2) + 8;
    int max_rows = (h - 120) / row_h;
    if (max_rows < 2) max_rows = 2;
    int visible = ((int)s_search_hit_count < max_rows) ? (int)s_search_hit_count : max_rows;
    int box_h = 46 + visible * row_h + 32;
    if (box_h > h - 32) box_h = h - 32;
    int bx = (w - box_w) / 2;
    int by = (h - box_h) / 2;

    epd_gfx_fill_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_WHITE);
    epd_gfx_rounded_rect(s_draw_fb, bx, by, box_w, box_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, bx + 1, by + 1, box_w - 2, box_h - 2, 7, EPD_GFX_BLACK);

    char hdr[160];
    snprintf(hdr, sizeof(hdr), "Results: %s (%u)",
             s_last_search_query, (unsigned)s_search_hit_count);
    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + 10, box_w - 32, hdr, f20b, EPD_GFX_BLACK);
    epd_gfx_hline(s_draw_fb, bx + 12, by + 42, box_w - 24, EPD_GFX_BLACK);

    int list_y = by + 48;
    int start = 0;
    if (s_search_hit_cursor >= visible) start = s_search_hit_cursor - visible + 1;

    for (int i = start; i < (int)s_search_hit_count && i < start + visible; i++) {
        bool sel = (i == s_search_hit_cursor);
        uint8_t fg = sel ? EPD_GFX_WHITE : EPD_GFX_BLACK;
        if (sel) {
            epd_gfx_fill_rounded_rect(s_draw_fb, bx + 12, list_y, box_w - 24, row_h - 3, 4, EPD_GFX_BLACK);
        }
        epd_gfx_draw_text_truncated(s_draw_fb, bx + 20, list_y + 2, box_w - 40,
                                    s_search_hits[i].rel_path, f16, fg);
        epd_gfx_draw_text_truncated(s_draw_fb, bx + 28, list_y + f16->line_height + 2, box_w - 48,
                                    s_search_hits[i].snippet, f16, fg);
        list_y += row_h;
    }

    epd_gfx_draw_text_truncated(s_draw_fb, bx + 16, by + box_h - 26, box_w - 32,
                                "U/D:Select  Push/Enter:Open  r:Read  BOOT/Esc:Close", f16, EPD_GFX_BLACK);
}

static void format_entry_mtime(time_t mtime, bool compact, char *out, size_t cap)
{
    if (mtime >= 1700000000) {
        struct tm tm;
        localtime_r(&mtime, &tm);
        if (compact) {
            snprintf(out, cap, "%02d/%02d %02d:%02d",
                     tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
        } else {
            snprintf(out, cap, "%02d/%02d/%02d %02d:%02d",
                     (tm.tm_year + 1900) % 100, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min);
        }
    } else {
        snprintf(out, cap, "%s", compact ? "--/-- --:--" : "--/--/-- --:--");
    }
}

static void render_file_list_view(const char *ble_status, int bat_pct, bool is_charging)
{
    epd_gfx_clear(s_draw_fb, EPD_GFX_WHITE);

    const epd_font_t *f24b = epd_jp_font_get("jp_24_bold");
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    int w = epd_gfx_width();
    int h = epd_gfx_height();
    bool compact = (w < 600);
    bool kbd_on = has_kbd();

    /* Top Title Bar: Left = Title / Current Path, Right = BLE + Battery */
    int header_h = compact ? 30 : 36;
    int right_edge = epd_gfx_draw_top_status(s_draw_fb, 0, header_h, ble_status, bat_pct, is_charging);
    const epd_font_t *hdr_font = compact ? f20b : f24b;
    if (hdr_font) {
        char title[224];
        if (s_in_trash_view) {
            snprintf(title, sizeof(title), "%s", compact ? "Trash" : "Trash (auto-purge >90% SD)");
        } else if (s_current_rel_dir[0] != '\0') {
            snprintf(title, sizeof(title), "/%s", s_current_rel_dir);
        } else {
            snprintf(title, sizeof(title), "%s", compact ? "Notes" : "ESPresso-Deck  Notes");
        }
        int ty = (header_h - hdr_font->line_height) / 2;
        if (ty < 2) ty = 2;
        if (right_edge > 24) {
            epd_gfx_draw_text_truncated(s_draw_fb, 12, ty, right_edge - 12, title, hdr_font, EPD_GFX_BLACK);
        }
    }
    epd_gfx_hline(s_draw_fb, 0, header_h, w, EPD_GFX_BLACK);

    int y = header_h + 6;
    int footer_h = 26;

    if (f20) {
        int row_h = f20->line_height + 8;
        int max_rows = (h - y - footer_h - 4) / row_h;
        if (max_rows < 1) max_rows = 1;

        clamp_file_cursor();
        int new_row = file_list_new_note_row();
        int today_row = file_list_today_row();
        int parent_row = file_list_parent_row();
        int pfx = file_list_prefix_rows();
        int total_items = file_list_total_rows();

        if (total_items == 0) {
            epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 16, w - 36,
                                        "No documents found", f20, EPD_GFX_BLACK);
            if (f16) {
                epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 54, w - 36,
                                            "Press BOOT for Sync, BLE Scan, or Setup Portal",
                                            f16, EPD_GFX_BLACK);
            }
        } else {
            int start = 0;
            if (s_file_cursor >= max_rows) start = s_file_cursor - max_rows + 1;

            for (int i = start; i < total_items && i < start + max_rows; i++) {
                bool selected = (i == s_file_cursor);
                uint8_t fg = selected ? EPD_GFX_WHITE : EPD_GFX_BLACK;
                if (selected) {
                    epd_gfx_fill_rounded_rect(s_draw_fb, 10, y, w - 20, row_h - 2, 4, EPD_GFX_BLACK);
                }

                if (i == new_row) {
                    epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 3, w - 36,
                                                "[+] New Note", f20, fg);
                } else if (i == today_row) {
                    int name_max_w = w - 36;
                    if (f16) {
                        char ts[32];
                        size_t pend = today_state_pending_count(&s_today_state);
                        if (s_today_state.last_sync_epoch > 0) {
                            char raw_ts[24];
                            format_entry_mtime((time_t)s_today_state.last_sync_epoch, compact,
                                               raw_ts, sizeof(raw_ts));
                            if (pend > 0) snprintf(ts, sizeof(ts), "*%s", raw_ts);
                            else snprintf(ts, sizeof(ts), "%s", raw_ts);
                        } else {
                            snprintf(ts, sizeof(ts), "Not synced");
                        }
                        int tsw = epd_gfx_measure_text(f16, ts);
                        int ts_x = w - 18 - tsw;
                        int ts_y = y + (row_h - f16->line_height) / 2;
                        epd_gfx_draw_text(s_draw_fb, ts_x, ts_y, ts, f16, fg);
                        name_max_w = ts_x - 28;
                    }
                    if (name_max_w > 24) {
                        epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 3, name_max_w,
                                                    TODAY_DOC_NAME, f20, fg);
                    }
                } else if (i == parent_row) {
                    epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 3, w - 36,
                                                s_in_trash_view ? "[..] Back to Notes" : "[..] Parent Folder",
                                                f20, fg);
                } else {
                    const sd_file_entry_t *e = &s_files[i - pfx];
                    int name_max_w = w - 36;
                    if (f16) {
                        char ts[24];
                        format_entry_mtime(e->mtime, compact, ts, sizeof(ts));
                        int tsw = epd_gfx_measure_text(f16, ts);
                        int ts_x = w - 18 - tsw;
                        int ts_y = y + (row_h - f16->line_height) / 2;
                        epd_gfx_draw_text(s_draw_fb, ts_x, ts_y, ts, f16, fg);
                        name_max_w = ts_x - 28;
                    }

                    char label[160];
                    if (e->is_dir) snprintf(label, sizeof(label), "[DIR] %s", e->name);
                    else snprintf(label, sizeof(label), "%s", e->name);
                    if (name_max_w > 24) {
                        epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 3, name_max_w, label, f20, fg);
                    }
                }
                y += row_h;
            }
            if (s_in_trash_view && s_file_count == 0 && f16) {
                epd_gfx_draw_text_truncated(s_draw_fb, 18, y + 12, w - 36,
                                            "Trash is empty", f16, EPD_GFX_BLACK);
            }
        }
    }

    /* Bottom Hint Bar (adapts to BLE keyboard presence; BLE & Battery live in Top-Right header) */
    if (f16) {
        int bar_y = h - footer_h;
        epd_gfx_fill_rect(s_draw_fb, 0, bar_y, w, footer_h, EPD_GFX_WHITE);
        epd_gfx_hline(s_draw_fb, 0, bar_y, w, EPD_GFX_BLACK);
        const char *hints;
        if (s_in_trash_view) {
            hints = compact
                ? "Push:Read BOOT:Menu(Restore)"
                : "U/D:Sel  Push/Enter:Read  BOOT:Menu  Hold:Refresh";
        } else if (kbd_on) {
            hints = compact
                ? "Ret:Open r:Read /:Find n:Ren m:Mov f:+D"
                : "Enter:Open r:Read /:Find n:Ren m:Mov f:Dir g:Sync BOOT:Menu";
        } else {
            hints = compact
                ? "U/D:Sel Push:Open BOOT:Menu"
                : "U/D:Sel  Push:Open  BOOT:Menu  Hold:Refresh";
        }
        epd_gfx_draw_text_truncated(s_draw_fb, 10, bar_y + 4, w - 20, hints, f16, EPD_GFX_BLACK);
    }
}

static void render_ui(bool force_full)
{
    int64_t now = esp_timer_get_time();
    char ble[48];
    format_ble_status(ble, sizeof(ble));
    int bat = pmic_get_battery_percentage();
    bool chg = pmic_is_charging();

    if (s_view == APP_VIEW_FILE_LIST) {
        render_file_list_view(ble, bat, chg);
        if (s_overlay == OVERLAY_NAME_INPUT) {
            render_name_input_modal();
        } else if (s_overlay == OVERLAY_MOVE_FOLDER) {
            render_move_folder_modal();
        } else if (s_overlay == OVERLAY_DELETE_CONFIRM) {
            render_delete_confirm_modal();
        }
    } else if (s_view == APP_VIEW_READER) {
        reader_doc_render_page_ex(&s_reader, s_reader_page, reader_focused_task_line(),
                                  s_draw_fb, s_editor.filename, ble, bat, chg);
    } else {
        editor_render(&s_editor, s_draw_fb, now, ble, bat, chg);
        if (s_overlay == OVERLAY_GEMINI_MENU) {
            char mdl[64] = {0};
            get_gemini_model(mdl, sizeof(mdl));
            char hdr[96];
            snprintf(hdr, sizeof(hdr), "Gemini Kanji Convert (%s)", mdl);
            render_overlay_banner(hdr, "[1] Paragraph only   [2] Entire file   [Esc] Cancel");
        }
    }

    if (s_overlay == OVERLAY_GEMINI_CONFIRM) {
        render_overlay_banner("Gemini Kanji conversion complete",
                              "[Enter/Push] Accept & Save   [Esc/BOOT] Revert (.history saved)");
    } else if (s_overlay == OVERLAY_SEARCH_INPUT) {
        render_search_input_modal();
    } else if (s_overlay == OVERLAY_SEARCH_RESULTS) {
        render_search_results_modal();
    } else if (s_overlay == OVERLAY_SUBMENU) {
        render_submenu_modal();
    }

    if (s_sync_banner[0] != '\0' && now < s_sync_banner_until_us) {
        render_overlay_banner(s_banner_title[0] ? s_banner_title : "Notice", s_sync_banner);
    } else if (s_sync_banner[0] != '\0') {
        s_sync_banner[0] = '\0';
    }

    submit_frame(force_full);
}

/* ---------- Dedicated 16KB Network/TLS Worker Task ---------- */
/* Runs Wi-Fi / mbedTLS / Gemini / Drive sync on a guaranteed 16KB stack
 * so the main task never overflows even if sdkconfig retains default stack size. */

typedef struct {
    void (*fn)(void *);
    void *arg;
    SemaphoreHandle_t done_sem;
} net_worker_req_t;

static void net_worker_task(void *pv)
{
    net_worker_req_t *req = (net_worker_req_t *)pv;
    if (req && req->fn) {
        req->fn(req->arg);
    }
    if (req && req->done_sem) {
        xSemaphoreGive(req->done_sem);
    }
    vTaskDelete(NULL);
}

static void run_on_net_worker(void (*fn)(void *), void *arg)
{
    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    if (!sem) {
        fn(arg);
        return;
    }
    net_worker_req_t req = { .fn = fn, .arg = arg, .done_sem = sem };
    if (xTaskCreatePinnedToCore(net_worker_task, "net_worker", 16384, &req, 5, NULL, 0) == pdPASS) {
        xSemaphoreTake(sem, portMAX_DELAY);
    } else {
        ESP_LOGW(TAG, "Failed to spawn net_worker (16KB); running inline");
        fn(arg);
    }
    vSemaphoreDelete(sem);
}

/* ---------- Gemini Kanji Conversion (On-Demand Wi-Fi) ---------- */

static void gemini_status_notify(const char *msg, int64_t duration_us)
{
    if (s_view == APP_VIEW_EDITOR) {
        editor_set_toast(&s_editor, msg, esp_timer_get_time(), duration_us);
    } else {
        show_banner("Gemini Kanji Convert", msg, duration_us);
    }
}

static void confirm_gemini_conversion(void)
{
    clear_kanji_rollback();
    save_current_document(s_view == APP_VIEW_EDITOR);
    if (s_view == APP_VIEW_READER) {
        show_banner("Gemini Kanji Convert", "Conversion accepted and saved", 2200000LL);
    }
}

static void rollback_gemini_conversion(void)
{
    if (s_kanji_rollback_buf) {
        doc_buf_load(&s_editor.doc, s_kanji_rollback_buf, s_kanji_rollback_len);
        doc_buf_move_to(&s_editor.doc, s_kanji_rollback_cursor);
        s_editor.doc.dirty = (s_view == APP_VIEW_EDITOR);
        if (s_view == APP_VIEW_READER) {
            int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
            relayout_reader(pm);
        }
    }
    clear_kanji_rollback();
    gemini_status_notify("Conversion reverted", 2200000LL);
}

static void gemini_progress_cb(int cur, int total, void *ctx)
{
    (void)ctx;
    char msg[64];
    snprintf(msg, sizeof(msg), "Gemini converting (%d/%d)...", cur, total);
    gemini_status_notify(msg, 60000000LL);
    render_ui(false);
}

static void run_gemini_conversion_impl(void *arg)
{
    bool whole_document = (*(const bool *)arg);
    s_overlay = OVERLAY_NONE;
    clear_kanji_rollback();

    size_t orig_len = 0;
    char *orig_all = doc_buf_extract_all(&s_editor.doc, &orig_len);
    if (!orig_all || orig_len == 0) {
        free(orig_all);
        gemini_status_notify("No text to convert", 2500000LL);
        render_ui(false);
        return;
    }

    size_t orig_cursor = doc_buf_cursor(&s_editor.doc);
    size_t target_start = 0, target_end = orig_len;
    if (!whole_document) {
        gemini_kanji_find_paragraph_bounds(orig_all, orig_len, orig_cursor, &target_start, &target_end);
        if (target_end <= target_start) {
            free(orig_all);
            gemini_status_notify("Current paragraph is empty", 2500000LL);
            render_ui(false);
            return;
        }
    }

    /* 1. Save safety backup to SD card before modifying anything */
    save_history_backup(orig_all, orig_len);

    /* 2. On-demand Wi-Fi connection */
    gemini_status_notify("Connecting Wi-Fi...", 30000000LL);
    render_ui(false);

    esp_err_t werr = wifi_manager_connect(10000);
    if (werr != ESP_OK) {
        free(orig_all);
        gemini_status_notify("Wi-Fi connect failed (check Setup Portal)", 3500000LL);
        render_ui(false);
        return;
    }

    /* Opportunistic SNTP time sync for accurate RTC timestamps */
    sntp_sync_init();

    /* Preceding context for single-paragraph conversion */
    const char *ctx_ptr = NULL;
    size_t ctx_len = 0;
    if (!whole_document && target_start > 0) {
        size_t cs = (target_start > GEMINI_KANJI_CONTEXT_BYTES) ? (target_start - GEMINI_KANJI_CONTEXT_BYTES) : 0;
        while (cs < target_start && (((uint8_t)orig_all[cs] & 0xC0U) == 0x80U)) cs++;
        ctx_ptr = orig_all + cs;
        ctx_len = target_start - cs;
    }

    char *converted = NULL;
    size_t conv_len = 0;
    char err_msg[64] = {0};

    esp_err_t cerr = gemini_kanji_convert_text(orig_all + target_start,
                                               target_end - target_start,
                                               ctx_ptr, ctx_len,
                                               gemini_progress_cb, NULL,
                                               &converted, &conv_len,
                                               err_msg, sizeof(err_msg));

    /* 3. Immediately stop Wi-Fi RF for power saving & clean BLE coexistence */
    google_http_close_client();
    wifi_manager_disconnect();

    if (cerr != ESP_OK || !converted) {
        free(converted);
        free(orig_all);
        gemini_status_notify(err_msg[0] ? err_msg : "Gemini conversion failed", 4000000LL);
        render_ui(false);
        return;
    }

    /* 4. Splice converted range into new document text */
    size_t new_len = target_start + conv_len + (orig_len - target_end);
    char *new_doc = (char *)google_psram_malloc(new_len + 1);
    if (!new_doc) {
        free(converted);
        free(orig_all);
        gemini_status_notify("Out of memory", 3000000LL);
        render_ui(false);
        return;
    }

    if (target_start > 0) memcpy(new_doc, orig_all, target_start);
    if (conv_len > 0) memcpy(new_doc + target_start, converted, conv_len);
    if (orig_len > target_end) memcpy(new_doc + target_start + conv_len, orig_all + target_end, orig_len - target_end);
    new_doc[new_len] = '\0';
    free(converted);

    /* Keep original document in PSRAM for instant Esc/BOOT rollback */
    s_kanji_rollback_buf = orig_all;
    s_kanji_rollback_len = orig_len;
    s_kanji_rollback_cursor = orig_cursor;

    doc_buf_load(&s_editor.doc, new_doc, new_len);
    doc_buf_move_to(&s_editor.doc, target_start + conv_len);
    s_editor.doc.dirty = true;
    free(new_doc);

    if (s_view == APP_VIEW_READER) {
        int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
        relayout_reader(pm);
    }

    s_overlay = OVERLAY_GEMINI_CONFIRM;
    editor_set_toast(&s_editor, "", 0, 0);
    show_banner("", "", 0);
    render_ui(false);
}

static void run_gemini_conversion(bool whole_document)
{
    run_on_net_worker(run_gemini_conversion_impl, &whole_document);
}

/* ---------- Google Drive 3-Way Bidirectional Sync (On-Demand Wi-Fi) ---------- */

static void set_sync_banner(const char *msg, int64_t duration_us)
{
    show_banner("Google Drive Sync", msg, duration_us);
}

static void gdrive_progress_cb(const char *status_msg, void *ctx)
{
    (void)ctx;
    set_sync_banner(status_msg, 60000000LL);
    render_ui(false);
}

typedef enum {
    SYNC_MODE_DRIVE_ONLY = 0,
    SYNC_MODE_TODAY_ONLY,
    SYNC_MODE_ALL,
} sync_mode_t;

static void today_progress_cb(const char *status_line, void *user_ctx)
{
    (void)user_ctx;
    if (status_line && status_line[0]) {
        show_banner("Calendar/Tasks Sync", status_line, 30000000LL);
        render_ui(false);
    }
}

static void run_sync_impl(void *arg)
{
    sync_mode_t mode = (sync_mode_t)(uintptr_t)arg;
    bool do_drive = (mode == SYNC_MODE_DRIVE_ONLY || mode == SYNC_MODE_ALL);
    bool do_today = (mode == SYNC_MODE_TODAY_ONLY || mode == SYNC_MODE_ALL);

    s_overlay = OVERLAY_NONE;
    clear_kanji_rollback();

    if (!sd_storage_is_mounted()) {
        set_sync_banner("SD not mounted: cannot sync", 3000000LL);
        render_ui(false);
        return;
    }
    if (!has_google_token_json()) {
        set_sync_banner("Google OAuth not set (register token.json in Portal)", 4000000LL);
        render_ui(false);
        return;
    }

    /* 1. Flush any unsaved edits & reader bookmark before syncing */
    if (s_view == APP_VIEW_READER) {
        save_reader_bookmark();
    } else if (doc_buf_is_dirty(&s_editor.doc)) {
        save_current_document(false);
    }

    /* 2. On-demand Wi-Fi connect (single session for Drive and/or Calendar+Tasks).
     * Suppress auto full refreshes during intermediate progress banners so only
     * the single final full refresh runs at the end. */
    s_suppress_auto_full = true;
    set_sync_banner("Connecting Wi-Fi...", 30000000LL);
    render_ui(false);

    esp_err_t werr = wifi_manager_connect(10000);
    if (werr != ESP_OK) {
        s_suppress_auto_full = false;
        set_sync_banner("Wi-Fi connect failed (check Setup Portal)", 3500000LL);
        render_ui(false);
        return;
    }

    sntp_sync_init();

    gdrive_sync_stats_t dstats;
    memset(&dstats, 0, sizeof(dstats));
    char derr_msg[64] = {0};
    esp_err_t d_err = ESP_OK;

    if (do_drive) {
        const char *active_rel = NULL;
        size_t notes_prefix_len = strlen(SD_NOTES_DIR);
        if (!s_is_today_doc && strncmp(s_editor.full_path, SD_NOTES_DIR "/", notes_prefix_len + 1) == 0) {
            active_rel = s_editor.full_path + notes_prefix_len + 1;
        }
        d_err = gdrive_sync_run(active_rel, gdrive_progress_cb, NULL,
                                &dstats, derr_msg, sizeof(derr_msg));
    }

    today_sync_summary_t tsum;
    memset(&tsum, 0, sizeof(tsum));
    bool t_ok = true;

    if (do_today) {
        char tlist[64] = {0}, caln[64] = {0};
        get_task_list_name(tlist, sizeof(tlist));
        get_cal_name(caln, sizeof(caln));
        t_ok = today_sync_run(tlist, caln, today_progress_cb, NULL, &tsum);
    }

    /* 3. Immediately shut down Wi-Fi RF for power saving & clean BLE coexistence */
    google_http_close_client();
    wifi_manager_disconnect();

    /* 4. Refresh SD listing, check >90% trash auto-purge & reload active file if updated */
    if (do_today && t_ok) {
        today_state_load_file(TODAY_STATE_PATH, &s_today_state);
    }
    if (do_drive) {
        sd_storage_auto_purge_trash_if_needed(NULL);
        refresh_file_list();
    }

    if (do_today && t_ok && s_is_today_doc) {
        size_t len = 0;
        char *md = today_load_markdown_or_placeholder(TODAY_DOC_PATH, &len);
        if (md) {
            doc_buf_load(&s_editor.doc, md, len);
            free(md);
            if (s_view == APP_VIEW_READER) {
                relayout_reader(0);
            }
        }
    } else if (do_drive && dstats.current_file_updated && !s_is_today_doc && s_editor.full_path[0]) {
        char *buf = NULL;
        size_t len = 0;
        if (sd_storage_read_file(s_editor.full_path, &buf, &len, DOC_BUF_MAX_CAPACITY - 4096) == ESP_OK && buf) {
            doc_buf_load(&s_editor.doc, buf, len);
            free(buf);
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                relayout_reader(pm);
            }
        } else {
            /* Active file was deleted remotely -> switch to file list safely */
            s_view = APP_VIEW_FILE_LIST;
        }
    }

    if ((do_drive && d_err == ESP_OK) || (do_today && t_ok)) {
        time_t now_t = time(NULL);
        if (now_t >= 1700000000) {
            nvs_handle_t h;
            if (nvs_open(NVS_STATE_NS, NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_i64(h, NVS_KEY_LAST_SYNC, (int64_t)now_t);
                nvs_commit(h);
                nvs_close(h);
            }
        }
    }

    char banner[160] = {0};
    if (mode == SYNC_MODE_TODAY_ONLY) {
        if (t_ok) {
            if (tsum.pushed_tasks > 0 || tsum.push_errors > 0) {
                snprintf(banner, sizeof(banner), "Today sync OK (Ev:%d / Task:%d / Push:%d)",
                         tsum.event_count, tsum.task_count, tsum.pushed_tasks);
            } else {
                snprintf(banner, sizeof(banner), "Today sync OK (Ev:%d / Task:%d)",
                         tsum.event_count, tsum.task_count);
            }
        } else {
            snprintf(banner, sizeof(banner), "Today sync failed: %.80s",
                     tsum.error_msg[0] ? tsum.error_msg : "Network error");
        }
    } else if (mode == SYNC_MODE_ALL) {
        if (d_err == ESP_OK && t_ok) {
            snprintf(banner, sizeof(banner), "All sync OK (Today Ev:%d/Task:%d)",
                     tsum.event_count, tsum.task_count);
        } else if (d_err == ESP_OK && !t_ok) {
            snprintf(banner, sizeof(banner), "Drive OK / Today failed: %.64s",
                     tsum.error_msg[0] ? tsum.error_msg : "Error");
        } else if (d_err != ESP_OK && t_ok) {
            snprintf(banner, sizeof(banner), "Today OK / Drive failed: %.64s",
                     derr_msg[0] ? derr_msg : "Error");
        } else {
            snprintf(banner, sizeof(banner), "Sync failed: %.80s",
                     derr_msg[0] ? derr_msg : (tsum.error_msg[0] ? tsum.error_msg : "Network error"));
        }
    } else {
        if (d_err == ESP_OK || dstats.summary[0] != '\0') {
            snprintf(banner, sizeof(banner), "%s",
                     dstats.summary[0] ? dstats.summary : "Google Drive sync complete");
        } else {
            snprintf(banner, sizeof(banner), "%s",
                     derr_msg[0] ? derr_msg : "Google Drive sync failed");
        }
    }

    if (s_view == APP_VIEW_EDITOR) {
        set_sync_banner("", 0);
        editor_set_toast(&s_editor, banner, esp_timer_get_time(), 4000000LL);
    } else {
        set_sync_banner(banner, 4000000LL);
    }
    s_suppress_auto_full = false;
    render_ui(s_view != APP_VIEW_EDITOR);
}

static void run_sync(sync_mode_t mode)
{
    run_on_net_worker(run_sync_impl, (void *)(uintptr_t)mode);
}

static void run_gdrive_sync(void)
{
    run_sync(SYNC_MODE_DRIVE_ONLY);
}

static void run_today_sync(void)
{
    run_sync(SYNC_MODE_TODAY_ONLY);
}

static void run_all_sync(void)
{
    run_sync(SYNC_MODE_ALL);
}

/* ---------- #TODO -> Google Tasks One-Way Push (On-Demand Wi-Fi) ---------- */

static void todo_push_status_notify(const char *msg, int64_t duration_us)
{
    if (s_view == APP_VIEW_EDITOR) {
        editor_set_toast(&s_editor, msg, esp_timer_get_time(), duration_us);
    } else {
        show_banner("Send #TODO to Tasks", msg, duration_us);
    }
}

static void todo_push_progress_cb(const char *status_line, void *user_ctx)
{
    (void)user_ctx;
    if (status_line && status_line[0]) {
        todo_push_status_notify(status_line, 30000000LL);
        render_ui(false);
    }
}

static void run_push_todos_impl(void *arg)
{
    (void)arg;
    s_overlay = OVERLAY_NONE;
    clear_kanji_rollback();

    if (!sd_storage_is_mounted()) {
        todo_push_status_notify("SD not mounted: cannot send", 3000000LL);
        render_ui(false);
        return;
    }
    if (!has_google_token_json()) {
        todo_push_status_notify("Google OAuth not set (register token.json in Portal)", 4000000LL);
        render_ui(false);
        return;
    }
    if (s_in_trash_view || s_is_today_doc || s_editor.full_path[0] == '\0') {
        todo_push_status_notify("Open a regular note first", 3000000LL);
        render_ui(false);
        return;
    }

    if (s_view == APP_VIEW_EDITOR) {
        char tail[32];
        size_t tn = jp_input_flush(&s_editor.jp, false, tail, sizeof(tail));
        if (tn > 0) doc_buf_insert(&s_editor.doc, tail, tn);
        if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
    }

    size_t orig_len = 0;
    char *orig_all = doc_buf_extract_all(&s_editor.doc, &orig_len);
    if (!orig_all || orig_len == 0) {
        free(orig_all);
        todo_push_status_notify("No #TODO items found", 2500000LL);
        render_ui(false);
        return;
    }

    if (today_extract_todos_from_markdown(orig_all, orig_len, time(NULL), NULL, 0) == 0) {
        free(orig_all);
        todo_push_status_notify("No #TODO items found", 2500000LL);
        render_ui(false);
        return;
    }

    /* Safety backup before removing pushed #TODO lines */
    save_history_backup(orig_all, orig_len);

    s_suppress_auto_full = true;
    todo_push_status_notify("Connecting Wi-Fi...", 30000000LL);
    render_ui(false);

    if (wifi_manager_connect(10000) != ESP_OK) {
        s_suppress_auto_full = false;
        free(orig_all);
        todo_push_status_notify("Wi-Fi connect failed (check Setup Portal)", 3500000LL);
        render_ui(false);
        return;
    }

    sntp_sync_init();

    char tlist[64] = {0}, caln[64] = {0};
    get_task_list_name(tlist, sizeof(tlist));
    get_cal_name(caln, sizeof(caln));

    char *updated_md = NULL;
    size_t updated_len = 0;
    today_todo_push_summary_t psum;
    memset(&psum, 0, sizeof(psum));

    today_push_todos_from_markdown(orig_all, orig_len, tlist,
                                   todo_push_progress_cb, NULL,
                                   &updated_md, &updated_len, &psum);
    free(orig_all);

    bool today_refreshed = false;
    if (psum.pushed_count > 0 && updated_md) {
        size_t prev_cursor = doc_buf_cursor(&s_editor.doc);
        doc_buf_load(&s_editor.doc, updated_md, updated_len);
        doc_buf_move_to(&s_editor.doc, (prev_cursor <= updated_len) ? prev_cursor : updated_len);
        save_current_document(false);

        if (s_view == APP_VIEW_READER) {
            int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
            relayout_reader(pm);
        }

        /* Refresh TODAY.md in the same Wi-Fi session so newly pushed tasks appear immediately */
        today_sync_summary_t tsum;
        memset(&tsum, 0, sizeof(tsum));
        today_refreshed = today_sync_run(tlist, caln, todo_push_progress_cb, NULL, &tsum);
    }
    free(updated_md);

    google_http_close_client();
    wifi_manager_disconnect();

    if (today_refreshed) {
        today_state_load_file(TODAY_STATE_PATH, &s_today_state);
        time_t now_t = time(NULL);
        if (now_t >= 1700000000) {
            nvs_handle_t h;
            if (nvs_open(NVS_STATE_NS, NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_i64(h, NVS_KEY_LAST_SYNC, (int64_t)now_t);
                nvs_commit(h);
                nvs_close(h);
            }
        }
    }
    if (psum.pushed_count > 0) {
        refresh_file_list();
    }

    char banner[160] = {0};
    if (psum.pushed_count > 0 && psum.error_count == 0) {
        snprintf(banner, sizeof(banner), "Sent %d #TODO item(s) to Tasks", psum.pushed_count);
    } else if (psum.pushed_count > 0) {
        snprintf(banner, sizeof(banner), "Sent %d/%d #TODO (err:%d)",
                 psum.pushed_count, psum.found_count, psum.error_count);
    } else {
        snprintf(banner, sizeof(banner), "#TODO send failed: %.80s",
                 psum.error_msg[0] ? psum.error_msg : "Network error");
    }

    todo_push_status_notify(banner, 4000000LL);
    s_suppress_auto_full = false;
    render_ui(s_view != APP_VIEW_EDITOR);
}

static void run_push_todos(void)
{
    run_on_net_worker(run_push_todos_impl, NULL);
}

/* ---------- Session Persistence & Sleep Splash Screen ---------- */

static void save_session_state(app_view_t restore_view)
{
    deck_session_state_t st;
    memset(&st, 0, sizeof(st));
    st.view = (uint8_t)restore_view;
    st.rotation = (uint8_t)epd_gfx_get_rotation();
    strncpy(st.filename, s_editor.filename, sizeof(st.filename) - 1);
    strncpy(st.full_path, s_editor.full_path, sizeof(st.full_path) - 1);

    nvs_handle_t h;
    if (nvs_open(NVS_STATE_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, NVS_KEY_SESSION, &st, sizeof(st));
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool load_session_state(deck_session_state_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    nvs_handle_t h;
    if (nvs_open(NVS_STATE_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t sz = sizeof(*out);
    esp_err_t err = nvs_get_blob(h, NVS_KEY_SESSION, out, &sz);
    nvs_close(h);
    return (err == ESP_OK && sz == sizeof(*out));
}

static int64_t load_last_sync_epoch(void)
{
    int64_t ts = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_STATE_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i64(h, NVS_KEY_LAST_SYNC, &ts);
        nvs_close(h);
    }
    return ts;
}

static bool has_doc_ext(const char *name)
{
    if (!name || name[0] == '.') return false;
    size_t n = strlen(name);
    return (n > 3 && strcasecmp(name + n - 3, ".md") == 0) ||
           (n > 4 && strcasecmp(name + n - 4, ".txt") == 0);
}

static void scan_notes_summary_rec(const char *dir_path, int depth,
                                   size_t *io_count, time_t *io_latest_mtime)
{
    if (depth > 4) return;
    DIR *dir = opendir(dir_path);
    if (!dir) return;

    struct dirent *ent;
    char full[512];
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            scan_notes_summary_rec(full, depth + 1, io_count, io_latest_mtime);
        } else if (S_ISREG(st.st_mode) && has_doc_ext(ent->d_name)) {
            (*io_count)++;
            if (st.st_mtime > *io_latest_mtime) {
                *io_latest_mtime = st.st_mtime;
            }
        }
    }
    closedir(dir);
}

static void format_local_datetime(time_t epoch, const char *empty_str, char *out, size_t cap)
{
    if (epoch >= 1700000000) {
        struct tm tm;
        localtime_r(&epoch, &tm);
        snprintf(out, cap, "%04d/%02d/%02d %02d:%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min);
    } else {
        snprintf(out, cap, "%s", empty_str);
    }
}

static void render_sleep_splash_screen(void)
{
    epd_gfx_clear(s_draw_fb, EPD_GFX_WHITE);

    const epd_font_t *f32b = epd_jp_font_get("jp_32_bold");
    const epd_font_t *f20b = epd_jp_font_get("jp_20_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");

    int w = epd_gfx_width();
    int h = epd_gfx_height();

    size_t doc_count = 0;
    time_t latest_mtime = 0;
    bool sd_ok = sd_storage_is_mounted();
    if (sd_ok) {
        scan_notes_summary_rec(SD_NOTES_DIR, 0, &doc_count, &latest_mtime);
    }

    int64_t last_sync = load_last_sync_epoch();
    int bat_pct = pmic_get_battery_percentage();
    bool charging = pmic_is_charging();

    char doc_val[48];
    if (sd_ok) snprintf(doc_val, sizeof(doc_val), "%u files", (unsigned)doc_count);
    else snprintf(doc_val, sizeof(doc_val), "SD not mounted");

    char upd_val[48];
    format_local_datetime(latest_mtime, "--", upd_val, sizeof(upd_val));

    char sync_val[48];
    format_local_datetime((time_t)last_sync, "Not synced", sync_val, sizeof(sync_val));

    char bat_val[48];
    if (bat_pct >= 0) {
        snprintf(bat_val, sizeof(bat_val), charging ? "%d%% (Charging)" : "%d%%", bat_pct);
    } else {
        snprintf(bat_val, sizeof(bat_val), "--");
    }

    /* Centered vertical layout adapting to both 800x480 landscape & 480x800 portrait */
    int card_w = (w > 540) ? 500 : (w - 48);
    int card_h = 168;
    int block_h = 56 + 24 + 22 + card_h + 44;
    int top_y = (h - block_h) / 2;
    if (top_y < 24) top_y = 24;

    if (f32b) {
        const char *title = "ESPresso-Deck";
        int tw = epd_gfx_measure_text(f32b, title);
        epd_gfx_draw_text(s_draw_fb, (w - tw) / 2, top_y, title, f32b, EPD_GFX_BLACK);
    }
    int sub_y = top_y + 46;
    if (f16) {
        const char *sub = "Japanese Writer's Deck";
        int sw = epd_gfx_measure_text(f16, sub);
        epd_gfx_draw_text(s_draw_fb, (w - sw) / 2, sub_y, sub, f16, EPD_GFX_BLACK);
    }

    int card_x = (w - card_w) / 2;
    int card_y = sub_y + 34;
    epd_gfx_rounded_rect(s_draw_fb, card_x, card_y, card_w, card_h, 8, EPD_GFX_BLACK);
    epd_gfx_rounded_rect(s_draw_fb, card_x + 1, card_y + 1, card_w - 2, card_h - 2, 7, EPD_GFX_BLACK);

    const char *labels[4] = { "Documents", "Last Modified", "Last Synced", "Battery" };
    const char *values[4] = { doc_val, upd_val, sync_val, bat_val };
    int row_h = 38;
    int ry = card_y + 12;

    for (int i = 0; i < 4; i++) {
        if (f20b) {
            epd_gfx_draw_text(s_draw_fb, card_x + 22, ry, labels[i], f20b, EPD_GFX_BLACK);
        }
        if (f20) {
            int vw = epd_gfx_measure_text(f20, values[i]);
            epd_gfx_draw_text(s_draw_fb, card_x + card_w - 22 - vw, ry, values[i], f20, EPD_GFX_BLACK);
        }
        if (i < 3) {
            epd_gfx_hline(s_draw_fb, card_x + 18, ry + row_h - 6, card_w - 36, EPD_GFX_BLACK);
        }
        ry += row_h;
    }

    if (f16) {
        char now_str[48];
        time_t now_t = time(NULL);
        char footer[96];
        if (now_t >= 1700000000) {
            format_local_datetime(now_t, "", now_str, sizeof(now_str));
            snprintf(footer, sizeof(footer), "SLEEP  |  %s  |  Press BOOT to wake", now_str);
        } else {
            snprintf(footer, sizeof(footer), "SLEEP  |  Press BOOT to wake");
        }
        int fw = epd_gfx_measure_text(f16, footer);
        epd_gfx_draw_text(s_draw_fb, (w - fw) / 2, card_y + card_h + 24, footer, f16, EPD_GFX_BLACK);
    }
}

static void wifi_portal_worker_fn(void *arg)
{
    (void)arg;
    wifi_portal_start(300);
}

static void launch_setup_portal(void)
{
    if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
    ble_hid_kbd_disconnect();

    epd_gfx_clear(s_draw_fb, EPD_GFX_WHITE);
    const epd_font_t *f24b = epd_jp_font_get("jp_24_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    if (f24b) epd_gfx_draw_text(s_draw_fb, 20, 24, "ESPresso-Deck Setup Portal", f24b, EPD_GFX_BLACK);
    if (f20) {
        epd_gfx_draw_text_wrapped(
            s_draw_fb, 20, 72, epd_gfx_width() - 40, epd_gfx_height() - 40,
            f20->line_height + 6, 0,
            "Connect from a phone or PC to the Wi-Fi below and open the URL.\n\n"
            "SSID : ESPresso-Deck-Setup\n"
            "URL  : http://192.168.4.1\n\n"
            "Configure Wi-Fi, Gemini API key, model (e.g. gemini-3.8-flash),\n"
            "Google Drive Folder ID, and token.json. Device reboots on save.\n"
            "(Times out in 5 minutes)",
            f20, EPD_GFX_BLACK, false);
    }
    epd_3in97_display_frame(s_draw_fb, false);

    run_on_net_worker(wifi_portal_worker_fn, NULL);
    esp_restart();
}

static void configure_deep_sleep_wakeup_and_start(void)
{
    rtc_gpio_isolate(GPIO_ROTARY_UP);
    rtc_gpio_isolate(GPIO_ROTARY_PUSH);
    rtc_gpio_isolate(GPIO_ROTARY_DOWN);

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    rtc_gpio_init(GPIO_BOOT_BUTTON);
    rtc_gpio_set_direction(GPIO_BOOT_BUTTON, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(GPIO_BOOT_BUTTON);
    rtc_gpio_pulldown_dis(GPIO_BOOT_BUTTON);
    esp_sleep_enable_ext0_wakeup(GPIO_BOOT_BUTTON, 0);

    uint64_t sec_to_3am = today_seconds_until_next_3am(time(NULL));
    if (sec_to_3am > 0) {
        esp_sleep_enable_timer_wakeup(sec_to_3am * 1000000ULL);
        ESP_LOGI(TAG, "Armed daily 03:00 AM wakeup timer (%llu sec)",
                 (unsigned long long)sec_to_3am);
    }

    esp_deep_sleep_start();
}

typedef struct {
    bool drive_ok;
    bool today_ok;
} scheduled_3am_sync_result_t;

static void scheduled_3am_sync_worker_fn(void *arg)
{
    scheduled_3am_sync_result_t *res = (scheduled_3am_sync_result_t *)arg;
    if (!res) return;
    res->drive_ok = false;
    res->today_ok = false;

    if (wifi_manager_connect(15000) != ESP_OK) {
        ESP_LOGW(TAG, "03:00 AM auto-sync: Wi-Fi connect failed");
        wifi_manager_deinit();
        return;
    }

    sntp_sync_init();

    gdrive_sync_stats_t dstats;
    memset(&dstats, 0, sizeof(dstats));
    char derr[64] = {0};
    esp_err_t d_err = gdrive_sync_run(NULL, NULL, NULL, &dstats, derr, sizeof(derr));
    res->drive_ok = (d_err == ESP_OK);

    char tlist[64] = {0}, caln[64] = {0};
    get_task_list_name(tlist, sizeof(tlist));
    get_cal_name(caln, sizeof(caln));

    today_sync_summary_t tsum;
    memset(&tsum, 0, sizeof(tsum));
    res->today_ok = today_sync_run(tlist, caln, NULL, NULL, &tsum);

    google_http_close_client();
    wifi_manager_deinit();

    if (res->drive_ok || res->today_ok) {
        time_t now_t = time(NULL);
        if (now_t >= 1700000000) {
            nvs_handle_t h;
            if (nvs_open(NVS_STATE_NS, NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_i64(h, NVS_KEY_LAST_SYNC, (int64_t)now_t);
                nvs_commit(h);
                nvs_close(h);
            }
        }
    }
    sd_storage_auto_purge_trash_if_needed(NULL);
    ESP_LOGI(TAG, "03:00 AM auto-sync complete: drive=%s today=%s (tasks=%d events=%d)",
             res->drive_ok ? "OK" : "FAIL",
             res->today_ok ? "OK" : "FAIL",
             tsum.task_count, tsum.event_count);
}

static void run_scheduled_3am_sleep_sync(void)
{
    ESP_LOGI(TAG, "=== Scheduled 03:00 AM Wakeup: Running Full Sync ===");

    pmic_init_only(s_i2c_bus, s_i2c_mutex);
    sd_storage_init();

    deck_session_state_t saved_sess;
    bool has_saved_sess = load_session_state(&saved_sess);
    bool is_today_shown = (has_saved_sess &&
                           saved_sess.view == APP_VIEW_READER &&
                           (strcmp(saved_sess.full_path, TODAY_DOC_PATH) == 0 ||
                            strcmp(saved_sess.filename, TODAY_DOC_NAME) == 0));

    scheduled_3am_sync_result_t res = {0};
    if (sd_storage_is_mounted() && has_google_token_json()) {
        google_auth_init();
        wifi_manager_load_credentials_from_nvs();
        run_on_net_worker(scheduled_3am_sync_worker_fn, &res);
    } else {
        ESP_LOGW(TAG, "03:00 AM auto-sync skipped (SD=%d OAuth=%d)",
                 (int)sd_storage_is_mounted(), (int)has_google_token_json());
    }

    /* Re-render EPD ONLY when TODAY.md was displayed before sleeping */
    if (is_today_shown && res.today_ok) {
        ESP_LOGI(TAG, "TODAY.md is displayed during sleep -> refreshing EPD...");
        if (epd_3in97_init() == ESP_OK) {
            epd_jp_font_init();
            uint8_t *fb = alloc_psram_fb();
            if (fb) {
                if (saved_sess.rotation <= EPD_ROT_PORTRAIT_180) {
                    epd_gfx_set_rotation((epd_rotation_t)saved_sess.rotation);
                } else {
                    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
                }

                int font_idx = 1;
                bool raw_mode = false;
                reader_bookmark_t bm;
                if (bookmarks_load(TODAY_DOC_NAME, &bm)) {
                    font_idx = bm.font_size_idx;
                    raw_mode = bm.raw_text;
                }

                size_t md_len = 0;
                char *md = today_load_markdown_or_placeholder(TODAY_DOC_PATH, &md_len);
                if (md) {
                    reader_doc_t rd;
                    reader_doc_init(&rd);
                    reader_doc_layout(&rd, md, md_len, !raw_mode, font_idx);
                    reader_doc_render_page(&rd, 0, fb, TODAY_DOC_NAME, "[SLEEP]",
                                           pmic_get_battery_percentage(), pmic_is_charging());
                    epd_3in97_display_frame(fb, false);
                    vTaskDelay(pdMS_TO_TICKS(300));
                    reader_doc_free(&rd);
                    free(md);
                }
                free(fb);
            }
            epd_3in97_power_down();
        }
    }

    board_audio_pa_force_off(true);
    sd_storage_deinit();
    pmic_prepare_deep_sleep();
    configure_deep_sleep_wakeup_and_start();
}

static void enter_deep_sleep(void)
{
    ESP_LOGI(TAG, "Entering Deep Sleep (view=%d)...", (int)s_view);
    clear_kanji_rollback();

    app_view_t sleep_view = s_view;
    if (sleep_view == APP_VIEW_EDITOR) {
        /* Flush pending romaji, save document, then switch to Reader view before sleeping */
        char tail[32];
        size_t tn = jp_input_flush(&s_editor.jp, false, tail, sizeof(tail));
        if (tn > 0) doc_buf_insert(&s_editor.doc, tail, tn);
        if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

        size_t dlen = doc_buf_length(&s_editor.doc);
        size_t cur = doc_buf_cursor(&s_editor.doc);
        int cursor_permille = (dlen > 0) ? (int)((cur * 1000ULL) / dlen) : 0;
        if (cursor_permille > 1000) cursor_permille = 1000;

        /* Preserve previous reader font/raw preference if a bookmark exists, jump near cursor */
        reader_bookmark_t bm;
        if (bookmarks_load(s_editor.filename, &bm)) {
            s_reader_font_idx = bm.font_size_idx;
            s_reader_raw_mode = bm.raw_text;
        } else {
            s_reader_raw_mode = false;
        }
        relayout_reader(cursor_permille);
        s_view = APP_VIEW_READER;
        sleep_view = APP_VIEW_READER;
        save_reader_bookmark();
        save_session_state(APP_VIEW_READER);
    } else if (sleep_view == APP_VIEW_READER && !s_in_trash_view) {
        save_reader_bookmark();
        save_session_state(APP_VIEW_READER);
    } else {
        /* Sleeping from File List or Trash -> restore File List on wakeup, show Splash Screen */
        sleep_view = APP_VIEW_FILE_LIST;
        save_session_state(APP_VIEW_FILE_LIST);
    }

    s_epd_task_stop = true;
    if (s_epd_task_handle) {
        xTaskNotifyGive(s_epd_task_handle);
        vTaskDelay(pdMS_TO_TICKS(150));
    }

    if (sleep_view == APP_VIEW_FILE_LIST) {
        render_sleep_splash_screen();
    } else {
        reader_doc_render_page(&s_reader, s_reader_page, s_draw_fb,
                               s_editor.filename, "[SLEEP]",
                               pmic_get_battery_percentage(), pmic_is_charging());
    }
    epd_3in97_display_frame(s_draw_fb, false);
    vTaskDelay(pdMS_TO_TICKS(300));

    input_driver_suspend();
    google_http_close_client();
    wifi_manager_deinit();
    ble_hid_kbd_power_down();
    board_audio_pa_force_off(true);
    epd_3in97_power_down();
    sd_storage_deinit();
    pmic_prepare_deep_sleep();

    configure_deep_sleep_wakeup_and_start();
}

/* ---------- File Manager Actions (Rename, Folder Create/Move/Delete, Trash) ---------- */

static void sync_editor_path_after_rename_file(const char *old_full,
                                               const char *new_name,
                                               const char *new_full)
{
    if (strcmp(s_editor.full_path, old_full) == 0) {
        editor_set_file(&s_editor, new_name, new_full);
    }
}

static void sync_editor_path_after_rename_dir(const char *old_dir_full,
                                              const char *new_dir_full)
{
    size_t old_len = strlen(old_dir_full);
    if (strncmp(s_editor.full_path, old_dir_full, old_len) == 0 &&
        s_editor.full_path[old_len] == '/') {
        char updated[512];
        int n = snprintf(updated, sizeof(updated), "%s%s",
                         new_dir_full, s_editor.full_path + old_len);
        if (n > 0 && (size_t)n < sizeof(s_editor.full_path)) {
            char fname_copy[SD_FILENAME_MAX];
            strncpy(fname_copy, s_editor.filename, sizeof(fname_copy) - 1);
            fname_copy[sizeof(fname_copy) - 1] = '\0';
            editor_set_file(&s_editor, fname_copy, updated);
        }
    }
}

static void open_name_input_modal(name_op_t op, const char *orig_name)
{
    if (s_in_trash_view) return;
    if (!sd_storage_is_mounted()) {
        show_banner("File Operation", "SD card is not mounted", 2500000LL);
        return;
    }
    if (op == NAME_OP_NEW_DIR && sd_storage_path_depth(s_current_rel_dir) >= SD_MAX_DIR_DEPTH) {
        show_banner("Folder Limit", "Max folder depth is 4", 2800000LL);
        return;
    }

    s_name_op = op;
    s_name_orig[0] = '\0';
    if (orig_name && orig_name[0] != '\0') {
        strncpy(s_name_orig, orig_name, sizeof(s_name_orig) - 1);
        s_name_orig[sizeof(s_name_orig) - 1] = '\0';
    }

    if (op == NAME_OP_NEW_DIR) {
        s_name_input[0] = '\0';
        s_name_len = 0;
    } else {
        snprintf(s_name_input, sizeof(s_name_input), "%.*s",
                 (int)(sizeof(s_name_input) - 1), s_name_orig);
        s_name_len = strlen(s_name_input);
    }
    s_overlay = OVERLAY_NAME_INPUT;
}

static void commit_name_input_modal(void)
{
    s_overlay = OVERLAY_NONE;

    if (s_name_op == NAME_OP_NEW_DIR) {
        if (!sd_storage_validate_ascii_name(s_name_input, false)) {
            show_banner("Invalid Folder Name", "Use ASCII letters, digits, - or _ only", 3000000LL);
            return;
        }
        char full[448];
        build_current_item_path(s_name_input, full, sizeof(full));
        esp_err_t err = sd_storage_create_dir(full);
        if (err == ESP_OK) {
            refresh_file_list();
            select_entry_by_name(s_name_input);
            show_banner("New Folder", "Folder created", 2000000LL);
        } else if (err == ESP_ERR_INVALID_STATE) {
            show_banner("New Folder", "Name already exists", 3000000LL);
        } else {
            show_banner("New Folder", "Failed to create folder", 3000000LL);
        }
        return;
    }

    if (s_name_op == NAME_OP_RENAME_FILE) {
        char norm[SD_FILENAME_MAX];
        if (!sd_storage_normalize_doc_name(s_name_input, s_name_orig, norm, sizeof(norm))) {
            show_banner("Invalid File Name", "Use ASCII letters, digits, -, _, or .", 3000000LL);
            return;
        }
        if (strcmp(norm, s_name_orig) == 0) return;

        char old_full[448];
        char new_full[448];
        build_current_item_path(s_name_orig, old_full, sizeof(old_full));
        build_current_item_path(norm, new_full, sizeof(new_full));

        esp_err_t err = sd_storage_rename_entry(old_full, new_full);
        if (err == ESP_OK) {
            sync_editor_path_after_rename_file(old_full, norm, new_full);
            refresh_file_list();
            select_entry_by_name(norm);
            show_banner("Rename File", "File renamed", 2000000LL);
        } else if (err == ESP_ERR_INVALID_STATE) {
            show_banner("Rename File", "File already exists", 3000000LL);
        } else {
            show_banner("Rename File", "Failed to rename file", 3000000LL);
        }
        return;
    }

    if (s_name_op == NAME_OP_RENAME_DIR) {
        if (!sd_storage_validate_ascii_name(s_name_input, false)) {
            show_banner("Invalid Folder Name", "Use ASCII letters, digits, - or _ only", 3000000LL);
            return;
        }
        if (strcmp(s_name_input, s_name_orig) == 0) return;

        char old_full[448];
        char new_full[448];
        build_current_item_path(s_name_orig, old_full, sizeof(old_full));
        build_current_item_path(s_name_input, new_full, sizeof(new_full));

        esp_err_t err = sd_storage_rename_entry(old_full, new_full);
        if (err == ESP_OK) {
            sync_editor_path_after_rename_dir(old_full, new_full);
            refresh_file_list();
            select_entry_by_name(s_name_input);
            show_banner("Rename Folder", "Folder renamed", 2000000LL);
        } else if (err == ESP_ERR_INVALID_STATE) {
            show_banner("Rename Folder", "Folder already exists", 3000000LL);
        } else {
            show_banner("Rename Folder", "Failed to rename folder", 3000000LL);
        }
    }
}

static void open_move_folder_modal(const sd_file_entry_t *ent)
{
    if (s_in_trash_view || !ent || ent->is_dir) return;
    if (!sd_storage_is_mounted()) {
        show_banner("Move to Folder", "SD card is not mounted", 2500000LL);
        return;
    }

    s_move_dir_count = 0;
    if (sd_storage_list_all_dirs(SD_NOTES_DIR, s_move_dirs, 32, &s_move_dir_count) != ESP_OK ||
        s_move_dir_count <= 1) {
        show_banner("Move to Folder", "No target folders (press f to create)", 3000000LL);
        return;
    }

    strncpy(s_move_file_name, ent->name, sizeof(s_move_file_name) - 1);
    s_move_file_name[sizeof(s_move_file_name) - 1] = '\0';

    s_move_dir_cursor = 0;
    for (size_t i = 0; i < s_move_dir_count; i++) {
        if (strcmp(s_move_dirs[i], s_current_rel_dir) == 0) {
            s_move_dir_cursor = (int)i;
            break;
        }
    }
    s_overlay = OVERLAY_MOVE_FOLDER;
}

static void commit_move_folder_modal(void)
{
    s_overlay = OVERLAY_NONE;
    if (s_move_dir_cursor < 0 || (size_t)s_move_dir_cursor >= s_move_dir_count) return;

    const char *dst_rel = s_move_dirs[s_move_dir_cursor];
    if (strcmp(dst_rel, s_current_rel_dir) == 0) {
        show_banner("Move to Folder", "Already in this folder", 1800000LL);
        return;
    }

    char old_full[448];
    char new_full[448];
    build_current_item_path(s_move_file_name, old_full, sizeof(old_full));
    if (dst_rel[0] != '\0') {
        snprintf(new_full, sizeof(new_full), "%s/%s/%s", SD_NOTES_DIR, dst_rel, s_move_file_name);
    } else {
        snprintf(new_full, sizeof(new_full), "%s/%s", SD_NOTES_DIR, s_move_file_name);
    }

    esp_err_t err = sd_storage_rename_entry(old_full, new_full);
    if (err == ESP_OK) {
        sync_editor_path_after_rename_file(old_full, s_move_file_name, new_full);
        refresh_file_list();
        show_banner("Move to Folder", "Document moved", 2000000LL);
    } else if (err == ESP_ERR_INVALID_STATE) {
        show_banner("Move to Folder", "File exists in destination", 3000000LL);
    } else {
        show_banner("Move to Folder", "Failed to move file", 3000000LL);
    }
}

static void open_delete_modal(const sd_file_entry_t *ent)
{
    if (s_in_trash_view || !ent) return;
    if (!sd_storage_is_mounted()) {
        show_banner("Delete Error", "SD card is not mounted", 2500000LL);
        return;
    }

    if (ent->is_dir) {
        char dir_full[448];
        build_current_item_path(ent->name, dir_full, sizeof(dir_full));
        if (!sd_storage_is_dir_empty(dir_full)) {
            show_banner("Cannot Delete Folder", "Only empty folders can be deleted", 2800000LL);
            return;
        }
        s_del_is_file = false;
    } else {
        s_del_is_file = true;
    }

    strncpy(s_del_target_name, ent->name, sizeof(s_del_target_name) - 1);
    s_del_target_name[sizeof(s_del_target_name) - 1] = '\0';
    s_del_confirm_yes = false;
    s_overlay = OVERLAY_DELETE_CONFIRM;
}

static void commit_delete_modal(void)
{
    s_overlay = OVERLAY_NONE;

    char full[448];
    build_current_item_path(s_del_target_name, full, sizeof(full));

    if (s_del_is_file) {
        char trash_name[SD_FILENAME_MAX] = {0};
        esp_err_t err = sd_storage_move_to_trash(full, SD_TRASH_DIR, trash_name, sizeof(trash_name));
        if (err == ESP_OK) {
            if (strcmp(s_editor.full_path, full) == 0) {
                doc_buf_clear(&s_editor.doc);
                s_editor.filename[0] = '\0';
                s_editor.full_path[0] = '\0';
            }
            size_t purged = 0;
            sd_storage_auto_purge_trash_if_needed(&purged);
            refresh_file_list();
            if (purged > 0) {
                show_banner("Move to Trash", "Moved to Trash (auto-purged old trash >90%)", 3000000LL);
            } else {
                show_banner("Move to Trash", "Moved to Trash (restore from menu)", 2500000LL);
            }
        } else {
            show_banner("Trash Error", "Failed to move to Trash", 3000000LL);
        }
        return;
    }

    esp_err_t err = sd_storage_remove_empty_dir(full);
    if (err == ESP_OK) {
        refresh_file_list();
        show_banner("Delete Folder", "Empty folder deleted", 2000000LL);
    } else if (err == ESP_ERR_INVALID_STATE) {
        show_banner("Cannot Delete Folder", "Only empty folders can be deleted", 2800000LL);
    } else {
        show_banner("Delete Folder", "Failed to delete folder", 3000000LL);
    }
}

/* ---------- Global Search & In-Document Search ---------- */

static void open_search_input_modal(bool is_global)
{
    if (!has_kbd()) return;
    if (is_global && !sd_storage_is_mounted()) {
        show_banner("Search All Notes", "SD not mounted: cannot search", 2500000LL);
        return;
    }
    s_search_is_global = is_global;
    jp_input_init(&s_search_jp, jp_input_get_mode(&s_editor.jp));
    s_search_input_buf[0] = '\0';
    s_search_input_len = 0;
    s_overlay = OVERLAY_SEARCH_INPUT;
}

static void run_doc_search(bool forward, bool from_cursor)
{
    if (s_last_search_query[0] == '\0') {
        open_search_input_modal(false);
        return;
    }

    size_t dlen = doc_buf_length(&s_editor.doc);
    size_t qlen = strlen(s_last_search_query);
    if (dlen == 0 || qlen == 0) {
        if (s_view == APP_VIEW_EDITOR) {
            editor_set_toast(&s_editor, "Document is empty", esp_timer_get_time(), 2200000LL);
        } else {
            show_banner("Find in Document", "Document is empty", 2200000LL);
        }
        return;
    }

    if (s_view == APP_VIEW_EDITOR) {
        size_t sel_s = 0, sel_e = 0;
        bool has_sel = editor_get_selection_range(&s_editor, &sel_s, &sel_e);
        size_t cur = doc_buf_cursor(&s_editor.doc);
        size_t start_pos = cur;

        if (forward) {
            if (from_cursor) {
                start_pos = has_sel ? sel_s : cur;
            } else {
                start_pos = has_sel ? (sel_s + 1) : (cur + 1);
            }
            if (start_pos > dlen) start_pos = 0;
        } else {
            size_t base = has_sel ? sel_s : cur;
            start_pos = (base > 0) ? (base - 1) : dlen;
        }

        size_t found = 0;
        if (doc_buf_find(&s_editor.doc, s_last_search_query, start_pos, forward, true, &found)) {
            editor_set_selection(&s_editor, found, found + qlen);
            editor_set_toast(&s_editor, "Found (F3:Next / Shift+F3:Prev)",
                             esp_timer_get_time(), 2500000LL);
        } else {
            editor_set_toast(&s_editor, "Not found", esp_timer_get_time(), 2500000LL);
        }
        return;
    }

    /* APP_VIEW_READER */
    size_t start_pos = 0;
    if (forward) {
        start_pos = (!from_cursor && s_reader_has_match) ? (s_reader_last_match_pos + 1) : 0;
        if (start_pos > dlen) start_pos = 0;
    } else {
        start_pos = (s_reader_has_match && s_reader_last_match_pos > 0)
                        ? (s_reader_last_match_pos - 1)
                        : dlen;
    }

    size_t found = 0;
    if (doc_buf_find(&s_editor.doc, s_last_search_query, start_pos, forward, true, &found)) {
        s_reader_last_match_pos = found;
        s_reader_has_match = true;
        int pm = (dlen > 0) ? (int)((found * 1000ULL) / dlen) : 0;
        if (pm > 1000) pm = 1000;
        s_reader_page = reader_doc_page_for_permille(&s_reader, pm);
        s_reader_task_cursor = -1;
        char msg[80];
        snprintf(msg, sizeof(msg), "Found (P.%u/%u)  n:Next / N:Prev",
                 (unsigned)(s_reader_page + 1), (unsigned)reader_doc_page_count(&s_reader));
        show_banner("Find in Document", msg, 2500000LL);
    } else {
        show_banner("Find in Document", "Not found", 2500000LL);
    }
}

static void commit_search_input_modal(void)
{
    char tail[32];
    size_t tn = jp_input_flush(&s_search_jp, false, tail, sizeof(tail));
    if (tn > 0 && s_search_input_len + tn < sizeof(s_search_input_buf) - 1) {
        memcpy(s_search_input_buf + s_search_input_len, tail, tn);
        s_search_input_len += tn;
        s_search_input_buf[s_search_input_len] = '\0';
    }

    s_overlay = OVERLAY_NONE;

    if (s_search_input_len > 0) {
        memcpy(s_last_search_query, s_search_input_buf, s_search_input_len + 1);
    }
    if (s_last_search_query[0] == '\0') {
        return;
    }

    if (s_search_is_global) {
        s_search_hit_count = 0;
        sd_storage_global_search(SD_NOTES_DIR, s_last_search_query,
                                 s_search_hits, SD_SEARCH_MAX_RESULTS, &s_search_hit_count);
        if (s_search_hit_count == 0) {
            show_banner("Search All Notes", "No matching notes found", 2500000LL);
        } else {
            s_search_hit_cursor = 0;
            s_overlay = OVERLAY_SEARCH_RESULTS;
        }
    } else {
        s_reader_has_match = false;
        run_doc_search(true, true);
    }
}

static void open_search_hit(const sd_search_hit_t *hit, bool force_reader)
{
    if (!hit || hit->rel_path[0] == '\0') return;
    s_overlay = OVERLAY_NONE;
    s_in_trash_view = false;
    s_is_today_doc = false;
    clear_kanji_rollback();
    if (s_view == APP_VIEW_READER) save_reader_bookmark();
    if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

    /* Split rel_path into folder (s_current_rel_dir) and filename */
    const char *slash = strrchr(hit->rel_path, '/');
    const char *fname = slash ? (slash + 1) : hit->rel_path;
    if (slash && slash > hit->rel_path) {
        size_t dlen = (size_t)(slash - hit->rel_path);
        if (dlen >= sizeof(s_current_rel_dir)) dlen = sizeof(s_current_rel_dir) - 1;
        memcpy(s_current_rel_dir, hit->rel_path, dlen);
        s_current_rel_dir[dlen] = '\0';
    } else {
        s_current_rel_dir[0] = '\0';
    }
    refresh_file_list();
    select_entry_by_name(fname);

    char full[448];
    build_current_item_path(fname, full, sizeof(full));

    char *buf = NULL;
    size_t len = 0;
    if (sd_storage_read_file(full, &buf, &len, DOC_BUF_MAX_CAPACITY - 4096) != ESP_OK || !buf) {
        show_banner("Read Error", "Failed to open search result", 2500000LL);
        return;
    }

    doc_buf_load(&s_editor.doc, buf, len);
    free(buf);
    editor_set_file(&s_editor, fname, full);

    size_t qlen = strlen(s_last_search_query);
    if (force_reader || !has_kbd()) {
        s_reader_raw_mode = false;
        int pm = (len > 0) ? (int)((hit->byte_offset * 1000ULL) / len) : 0;
        if (pm > 1000) pm = 1000;
        relayout_reader(pm);
        s_reader_last_match_pos = hit->byte_offset;
        s_reader_has_match = true;
        s_view = APP_VIEW_READER;
    } else {
        if (qlen > 0 && hit->byte_offset + qlen <= len) {
            size_t verify_pos = 0;
            if (doc_buf_find(&s_editor.doc, s_last_search_query, hit->byte_offset, true, false, &verify_pos) &&
                verify_pos == hit->byte_offset) {
                editor_set_selection(&s_editor, hit->byte_offset, hit->byte_offset + qlen);
            } else {
                doc_buf_move_to(&s_editor.doc, hit->byte_offset);
            }
        } else {
            doc_buf_move_to(&s_editor.doc, hit->byte_offset);
        }
        s_view = APP_VIEW_EDITOR;
    }
}

/* ---------- Manual BLE Keyboard Disconnect ---------- */

static bool disconnect_ble_keyboard(void)
{
    bool left_editor = false;
    clear_kanji_rollback();
    if (s_view == APP_VIEW_EDITOR) {
        char tail[32];
        size_t tn = jp_input_flush(&s_editor.jp, false, tail, sizeof(tail));
        if (tn > 0) doc_buf_insert(&s_editor.doc, tail, tn);
        if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
        if (s_editor.filename[0] != '\0') {
            size_t dlen = doc_buf_length(&s_editor.doc);
            size_t cur = doc_buf_cursor(&s_editor.doc);
            int pm = (dlen > 0) ? (int)((cur * 1000ULL) / dlen) : 0;
            if (pm > 1000) pm = 1000;
            reader_bookmark_t bm;
            if (bookmarks_load(s_editor.filename, &bm)) {
                s_reader_font_idx = bm.font_size_idx;
                s_reader_raw_mode = bm.raw_text;
            } else {
                s_reader_raw_mode = false;
            }
            relayout_reader(pm);
            s_view = APP_VIEW_READER;
        } else {
            return_to_file_list(NULL);
        }
        left_editor = true;
    }
    ble_hid_kbd_disconnect();
    clamp_file_cursor();
    show_banner("BLE Keyboard",
                left_editor ? "Saved, switched to Reader, BLE disconnected" : "BLE keyboard disconnected",
                2500000LL);
    return left_editor;
}

/* ---------- Context Submenu (Opened via BOOT Short Press) ---------- */

static void open_submenu(void)
{
    submenu_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));

    if (s_view == APP_VIEW_FILE_LIST) ctx.view = SUBMENU_VIEW_FILE_LIST;
    else if (s_view == APP_VIEW_READER) ctx.view = SUBMENU_VIEW_READER;
    else ctx.view = SUBMENU_VIEW_EDITOR;

    ctx.ble_connected = has_kbd();
    ctx.sd_mounted = sd_storage_is_mounted();
    ctx.in_subfolder = (!s_in_trash_view) && (s_current_rel_dir[0] != '\0');
    ctx.in_trash = s_in_trash_view;
    ctx.can_create_dir = (!s_in_trash_view) && (sd_storage_path_depth(s_current_rel_dir) < SD_MAX_DIR_DEPTH);

    if (s_view == APP_VIEW_FILE_LIST) {
        int today_row = file_list_today_row();
        if (today_row >= 0 && s_file_cursor == today_row) {
            ctx.has_selection = true;
            ctx.is_today_doc = true;
        } else {
            const sd_file_entry_t *sel = file_list_selected_entry();
            if (sel) {
                ctx.has_selection = true;
                ctx.sel_is_dir = sel->is_dir;
                if (sel->is_dir && ctx.sd_mounted && !s_in_trash_view) {
                    char dir_full[448];
                    build_current_item_path(sel->name, dir_full, sizeof(dir_full));
                    ctx.sel_dir_is_empty = sd_storage_is_dir_empty(dir_full);
                }
            }
        }
    } else if (s_view == APP_VIEW_READER || s_view == APP_VIEW_EDITOR) {
        ctx.is_today_doc = s_is_today_doc;
        if (ctx.sd_mounted && !s_in_trash_view && !s_is_today_doc) {
            size_t dlen = 0;
            char *all = doc_buf_extract_all(&s_editor.doc, &dlen);
            if (all) {
                ctx.has_todo_items =
                    (today_extract_todos_from_markdown(all, dlen, time(NULL), NULL, 0) > 0);
                free(all);
            }
        }
    }

    s_submenu_count = submenu_build(&ctx, s_submenu_items, SUBMENU_MAX_ITEMS);
    s_submenu_cursor = 0;
    if (s_submenu_count > 0) {
        s_overlay = OVERLAY_SUBMENU;
    }
}

static void execute_submenu_action(void)
{
    if (s_submenu_count == 0 || s_submenu_cursor < 0 || (size_t)s_submenu_cursor >= s_submenu_count) {
        s_overlay = OVERLAY_NONE;
        render_ui(false);
        return;
    }

    submenu_action_t act = s_submenu_items[s_submenu_cursor].action;
    s_overlay = OVERLAY_NONE;

    const sd_file_entry_t *sel = (s_view == APP_VIEW_FILE_LIST) ? file_list_selected_entry() : NULL;
    bool today_selected = (s_view == APP_VIEW_FILE_LIST &&
                           file_list_today_row() >= 0 &&
                           s_file_cursor == file_list_today_row());
    bool force_full = false;

    switch (act) {
        case SUB_ACT_OPEN_READER:
            if (today_selected) open_today_document();
            else if (sel && !sel->is_dir) open_note_entry(sel, true);
            break;
        case SUB_ACT_OPEN_EDITOR:
            if (has_kbd() && !s_in_trash_view && sel && !sel->is_dir) open_note_entry(sel, false);
            break;
        case SUB_ACT_ENTER_DIR:
            if (sel && sel->is_dir) navigate_into_dir(sel->name);
            break;
        case SUB_ACT_PARENT_DIR:
            navigate_parent_dir();
            break;
        case SUB_ACT_MOVE_FILE:
            if (sel && !sel->is_dir) open_move_folder_modal(sel);
            break;
        case SUB_ACT_RENAME_ENTRY:
            if (has_kbd() && sel) {
                open_name_input_modal(sel->is_dir ? NAME_OP_RENAME_DIR : NAME_OP_RENAME_FILE, sel->name);
            }
            break;
        case SUB_ACT_DELETE_FILE:
            if (sel && !sel->is_dir) open_delete_modal(sel);
            break;
        case SUB_ACT_DELETE_EMPTY_DIR:
            if (sel && sel->is_dir) open_delete_modal(sel);
            break;
        case SUB_ACT_NEW_DIR:
            if (has_kbd()) open_name_input_modal(NAME_OP_NEW_DIR, "");
            break;
        case SUB_ACT_NEW_NOTE:
            if (has_kbd()) create_new_note();
            break;
        case SUB_ACT_SEARCH_GLOBAL:
            if (has_kbd()) open_search_input_modal(true);
            break;
        case SUB_ACT_SEARCH_DOC:
            if (has_kbd()) open_search_input_modal(false);
            break;
        case SUB_ACT_OPEN_TRASH:
            if (sd_storage_is_mounted()) {
                s_in_trash_view = true;
                s_file_cursor = 0;
                refresh_file_list();
            }
            break;
        case SUB_ACT_RESTORE_TRASH_FILE:
            if (s_in_trash_view && sel && !sel->is_dir) {
                char restored_name[SD_FILENAME_MAX] = {0};
                if (sd_storage_restore_from_trash(SD_TRASH_DIR, sel->name, SD_NOTES_DIR,
                                                  restored_name, sizeof(restored_name)) == ESP_OK) {
                    refresh_file_list();
                    char msg[192];
                    snprintf(msg, sizeof(msg), "Restored '%s' to Notes", restored_name);
                    show_banner("Restore from Trash", msg, 2500000LL);
                } else {
                    show_banner("Restore Error", "Failed to restore file", 2500000LL);
                }
            }
            break;
        case SUB_ACT_CLOSE_TRASH:
            s_in_trash_view = false;
            s_file_cursor = 0;
            refresh_file_list();
            break;
        case SUB_ACT_GOTO_FILE_LIST:
            if (s_view == APP_VIEW_READER) save_reader_bookmark();
            else if (s_view == APP_VIEW_EDITOR && doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
            return_to_file_list(s_editor.filename);
            break;
        case SUB_ACT_GOTO_EDITOR:
            if (has_kbd() && !s_in_trash_view && !s_is_today_doc) {
                leave_reader_to_editor();
                force_full = true;
            }
            break;
        case SUB_ACT_GOTO_READER:
            enter_reader_view(true);
            force_full = true;
            break;
        case SUB_ACT_EDITOR_SAVE:
            if (has_kbd() && s_view == APP_VIEW_EDITOR) save_current_document(true);
            break;
        case SUB_ACT_GEMINI_PARA:
            if (has_kbd() && s_view == APP_VIEW_EDITOR) {
                run_gemini_conversion(false);
                return;
            }
            break;
        case SUB_ACT_GEMINI_ALL:
            if (!s_in_trash_view && !s_is_today_doc &&
                (s_view == APP_VIEW_EDITOR || s_view == APP_VIEW_READER)) {
                run_gemini_conversion(true);
                return;
            }
            break;
        case SUB_ACT_PUSH_TODOS:
            if (!s_in_trash_view && !s_is_today_doc &&
                (s_view == APP_VIEW_EDITOR || s_view == APP_VIEW_READER)) {
                run_push_todos();
                return;
            }
            break;
        case SUB_ACT_READER_TOGGLE_MD:
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_raw_mode = !s_reader_raw_mode;
                relayout_reader(pm);
            }
            break;
        case SUB_ACT_CYCLE_FONT:
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_font_idx = (s_reader_font_idx + 1) % 3;
                relayout_reader(pm);
            } else if (s_view == APP_VIEW_EDITOR) {
                editor_set_font_size(&s_editor, (s_editor.font_size_idx + 1) % 3);
            }
            break;
        case SUB_ACT_DRIVE_SYNC:
            if (s_view == APP_VIEW_FILE_LIST) run_all_sync();
            else run_gdrive_sync();
            return;
        case SUB_ACT_TODAY_SYNC:
            run_today_sync();
            return;
        case SUB_ACT_TOGGLE_ROTATION: {
            epd_rotation_t cur = epd_gfx_get_rotation();
            epd_rotation_t next = (cur == EPD_ROT_LANDSCAPE_90) ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90;
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                epd_gfx_set_rotation(next);
                relayout_reader(pm);
            } else {
                epd_gfx_set_rotation(next);
            }
            force_full = true;
            break;
        }
        case SUB_ACT_FULL_REFRESH:
            force_full = true;
            break;
        case SUB_ACT_BLE_SCAN:
            ble_hid_kbd_start_scan(20);
            if (s_view == APP_VIEW_EDITOR) {
                editor_set_toast(&s_editor, "Scanning BLE keyboard...", esp_timer_get_time(), 3000000LL);
            } else {
                show_banner("BLE Keyboard", "Scanning BLE keyboard (20s)...", 3000000LL);
            }
            break;
        case SUB_ACT_BLE_DISCONNECT:
            if (disconnect_ble_keyboard()) {
                force_full = true;
            }
            break;
        case SUB_ACT_WIFI_PORTAL:
            launch_setup_portal();
            return;
        case SUB_ACT_SLEEP:
            enter_deep_sleep();
            return;
        case SUB_ACT_NONE:
        default:
            break;
    }

    render_ui(force_full);
}

static void handle_file_list_select(bool force_reader)
{
    int new_row = file_list_new_note_row();
    int today_row = file_list_today_row();
    int parent_row = file_list_parent_row();

    if (new_row >= 0 && s_file_cursor == new_row) {
        create_new_note();
    } else if (today_row >= 0 && s_file_cursor == today_row) {
        open_today_document();
    } else if (parent_row >= 0 && s_file_cursor == parent_row) {
        navigate_parent_dir();
    } else {
        const sd_file_entry_t *ent = file_list_selected_entry();
        if (ent) {
            if (ent->is_dir) {
                navigate_into_dir(ent->name);
            } else {
                bool open_reader = force_reader || s_in_trash_view || (!has_kbd());
                open_note_entry(ent, open_reader);
            }
        }
    }
    render_ui(false);
}

static void handle_reader_kbd(const kbd_event_t *evt, bool *out_need_render, bool *out_force_full)
{
    bool ctrl = (evt->modifiers & KBD_MOD_CTRL) != 0;
    bool shift = (evt->modifiers & KBD_MOD_SHIFT) != 0;
    size_t pages = reader_doc_page_count(&s_reader);

    if (evt->key == KBD_KEY_F3) {
        run_doc_search(!shift, false);
        *out_need_render = true;
        return;
    }

    if (ctrl && evt->key == KBD_KEY_CHAR) {
        char lc = (evt->ascii >= 'A' && evt->ascii <= 'Z') ? (char)(evt->ascii + 32) : evt->ascii;
        switch (lc) {
            case 'm':
                if (has_kbd() && !s_in_trash_view && !s_is_today_doc) {
                    leave_reader_to_editor();
                    *out_need_render = true;
                    *out_force_full = true;
                }
                return;
            case 'o':
                save_reader_bookmark();
                return_to_file_list(s_editor.filename);
                *out_need_render = true;
                return;
            case 'f':
                if (shift) run_doc_search(true, false);
                else open_search_input_modal(false);
                *out_need_render = true;
                return;
            case 'k':
                if (!s_in_trash_view && !s_is_today_doc) run_gemini_conversion(true);
                return;
            case 'r': {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                epd_rotation_t cur = epd_gfx_get_rotation();
                epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
                relayout_reader(pm);
                *out_need_render = true;
                *out_force_full = true;
                return;
            }
            case 'l':
                *out_need_render = true;
                *out_force_full = true;
                return;
            case 'g':
                if (!s_in_trash_view) {
                    if (s_is_today_doc) run_today_sync();
                    else run_gdrive_sync();
                }
                return;
            case '1': case '2': case '3': {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_font_idx = lc - '1';
                relayout_reader(pm);
                *out_need_render = true;
                return;
            }
            default:
                break;
        }
    }

    switch (evt->key) {
        case KBD_KEY_DOWN:
            if (reader_step_next()) *out_need_render = true;
            break;
        case KBD_KEY_UP:
            if (reader_step_prev()) *out_need_render = true;
            break;
        case KBD_KEY_RIGHT: case KBD_KEY_PAGE_DOWN:
            if (s_reader_page + 1 < pages) { s_reader_page++; s_reader_task_cursor = -1; *out_need_render = true; }
            break;
        case KBD_KEY_LEFT: case KBD_KEY_PAGE_UP: case KBD_KEY_BACKSPACE:
            if (s_reader_page > 0) { s_reader_page--; s_reader_task_cursor = -1; *out_need_render = true; }
            break;
        case KBD_KEY_HOME:
            s_reader_page = 0; s_reader_task_cursor = -1; *out_need_render = true;
            break;
        case KBD_KEY_END:
            s_reader_page = (pages > 0) ? (pages - 1) : 0; s_reader_task_cursor = -1; *out_need_render = true;
            break;
        case KBD_KEY_ENTER:
            if (reader_focused_task_line() >= 0 && toggle_focused_reader_checkbox()) {
                *out_need_render = true;
            }
            break;
        case KBD_KEY_ESC:
            if (s_reader_task_cursor >= 0) {
                s_reader_task_cursor = -1;
                *out_need_render = true;
            } else {
                save_reader_bookmark();
                return_to_file_list(s_editor.filename);
                *out_need_render = true;
            }
            break;
        case KBD_KEY_CHAR:
            if (evt->ascii == ' ') {
                if (reader_focused_task_line() >= 0) {
                    if (toggle_focused_reader_checkbox()) *out_need_render = true;
                } else if (s_reader_page + 1 < pages) {
                    s_reader_page++;
                    s_reader_task_cursor = -1;
                    *out_need_render = true;
                }
            } else if (evt->ascii == 'x' || evt->ascii == 'X') {
                if (reader_focused_task_line() >= 0 && toggle_focused_reader_checkbox()) {
                    *out_need_render = true;
                }
            } else if (evt->ascii == 'j') {
                if (reader_step_next()) *out_need_render = true;
            } else if (evt->ascii == 'k') {
                if (reader_step_prev()) *out_need_render = true;
            } else if (evt->ascii == '/') {
                open_search_input_modal(false);
                *out_need_render = true;
            } else if (evt->ascii == 'n') {
                run_doc_search(true, false);
                *out_need_render = true;
            } else if (evt->ascii == 'N') {
                run_doc_search(false, false);
                *out_need_render = true;
            } else if (evt->ascii == 'g') {
                s_reader_page = 0; s_reader_task_cursor = -1; *out_need_render = true;
            } else if (evt->ascii == 'G') {
                s_reader_page = (pages > 0) ? (pages - 1) : 0; s_reader_task_cursor = -1; *out_need_render = true;
            } else if (evt->ascii == 'e') {
                if (has_kbd() && !s_in_trash_view && !s_is_today_doc) {
                    leave_reader_to_editor();
                    *out_need_render = true;
                    *out_force_full = true;
                }
            } else if (evt->ascii == 'm') {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_raw_mode = !s_reader_raw_mode;
                relayout_reader(pm);
                *out_need_render = true;
            } else if (evt->ascii == 'r') {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                epd_rotation_t cur = epd_gfx_get_rotation();
                epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
                relayout_reader(pm);
                *out_need_render = true;
                *out_force_full = true;
            } else if (evt->ascii >= '1' && evt->ascii <= '3') {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_font_idx = evt->ascii - '1';
                relayout_reader(pm);
                *out_need_render = true;
            }
            break;
        default:
            break;
    }
}

static void search_input_append(const char *utf8, size_t n)
{
    if (!utf8 || n == 0) return;
    if (s_search_input_len + n < sizeof(s_search_input_buf) - 1) {
        memcpy(s_search_input_buf + s_search_input_len, utf8, n);
        s_search_input_len += n;
        s_search_input_buf[s_search_input_len] = '\0';
    }
}

static void handle_kbd_event(const kbd_event_t *evt, bool *out_need_render, bool *out_force_full)
{
    s_last_activity_us = esp_timer_get_time();

    if (evt->key == KBD_EVT_DISCONNECTED) {
        /* Keyboard disconnected: auto-exit Editor into Reader and close text-entry modals */
        if (s_overlay == OVERLAY_NAME_INPUT || s_overlay == OVERLAY_SEARCH_INPUT ||
            s_overlay == OVERLAY_GEMINI_MENU || s_overlay == OVERLAY_SUBMENU ||
            (s_overlay == OVERLAY_GEMINI_CONFIRM && s_view == APP_VIEW_EDITOR)) {
            clear_kanji_rollback();
            s_overlay = OVERLAY_NONE;
        }
        if (s_view == APP_VIEW_EDITOR) {
            char tail[32];
            size_t tn = jp_input_flush(&s_editor.jp, false, tail, sizeof(tail));
            if (tn > 0) doc_buf_insert(&s_editor.doc, tail, tn);
            if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
            if (s_editor.filename[0] != '\0') {
                size_t dlen = doc_buf_length(&s_editor.doc);
                size_t cur = doc_buf_cursor(&s_editor.doc);
                int pm = (dlen > 0) ? (int)((cur * 1000ULL) / dlen) : 0;
                if (pm > 1000) pm = 1000;
                relayout_reader(pm);
                s_view = APP_VIEW_READER;
            } else {
                return_to_file_list(NULL);
            }
        }
        clamp_file_cursor();
        *out_need_render = true;
        return;
    }

    if (evt->key == KBD_EVT_CONNECTED) {
        if (s_overlay == OVERLAY_SUBMENU) {
            open_submenu(); /* Rebuild submenu to expose newly available keyboard actions */
        }
        clamp_file_cursor();
        *out_need_render = true;
        return;
    }

    if (evt->key == KBD_EVT_SCANNING) {
        *out_need_render = true;
        return;
    }

    /* Dismiss transient status banner on any interactive key press */
    if (s_sync_banner[0] != '\0') {
        s_sync_banner[0] = '\0';
        s_sync_banner_until_us = 0;
        *out_need_render = true;
    }

    /* Handle active Context Submenu overlay */
    if (s_overlay == OVERLAY_SUBMENU) {
        if (evt->key == KBD_KEY_ESC) {
            s_overlay = OVERLAY_NONE;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER) {
            execute_submenu_action();
            return;
        }
        if (s_submenu_count > 0) {
            if (evt->key == KBD_KEY_UP || (evt->key == KBD_KEY_CHAR && evt->ascii == 'k')) {
                s_submenu_cursor = (s_submenu_cursor + (int)s_submenu_count - 1) % (int)s_submenu_count;
                *out_need_render = true;
            } else if (evt->key == KBD_KEY_DOWN || (evt->key == KBD_KEY_CHAR && evt->ascii == 'j')) {
                s_submenu_cursor = (s_submenu_cursor + 1) % (int)s_submenu_count;
                *out_need_render = true;
            }
        }
        return;
    }

    /* Handle active Search Input overlay (supports EN / かな / カナ) */
    if (s_overlay == OVERLAY_SEARCH_INPUT) {
        bool ctrl = (evt->modifiers & KBD_MOD_CTRL) != 0;
        if (evt->key == KBD_KEY_ESC) {
            if (jp_input_has_preedit(&s_search_jp)) {
                char dummy[16];
                jp_input_flush(&s_search_jp, false, dummy, sizeof(dummy));
            } else {
                s_overlay = OVERLAY_NONE;
            }
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER) {
            commit_search_input_modal();
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_LANG1) {
            char committed[32];
            jp_input_mode_t next = (s_search_jp.mode == JP_MODE_HIRAGANA)
                                       ? JP_MODE_KATAKANA
                                       : JP_MODE_HIRAGANA;
            jp_input_set_mode(&s_search_jp, next, committed, sizeof(committed));
            if (committed[0]) search_input_append(committed, strlen(committed));
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_LANG2) {
            char committed[32];
            jp_input_set_mode(&s_search_jp, JP_MODE_ASCII, committed, sizeof(committed));
            if (committed[0]) search_input_append(committed, strlen(committed));
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_CAPS_LOCK ||
            (ctrl && evt->key == KBD_KEY_CHAR && evt->ascii == ' ')) {
            char committed[32];
            jp_input_cycle_mode(&s_search_jp, committed, sizeof(committed));
            if (committed[0]) search_input_append(committed, strlen(committed));
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_BACKSPACE) {
            if (jp_input_backspace(&s_search_jp)) {
                *out_need_render = true;
            } else if (s_search_input_len > 0) {
                while (s_search_input_len > 0) {
                    uint8_t prev = (uint8_t)s_search_input_buf[--s_search_input_len];
                    s_search_input_buf[s_search_input_len] = '\0';
                    if ((prev & 0xC0U) != 0x80U) break;
                }
                *out_need_render = true;
            }
            return;
        }
        if (evt->key == KBD_KEY_CHAR &&
            (evt->modifiers & (KBD_MOD_CTRL | KBD_MOD_ALT | KBD_MOD_GUI)) == 0) {
            char committed[32];
            size_t n = jp_input_feed_char(&s_search_jp, evt->ascii, committed, sizeof(committed));
            if (n > 0) search_input_append(committed, n);
            *out_need_render = true;
        }
        return;
    }

    /* Handle active Global Search Results overlay */
    if (s_overlay == OVERLAY_SEARCH_RESULTS) {
        if (evt->key == KBD_KEY_ESC) {
            s_overlay = OVERLAY_NONE;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER && s_search_hit_count > 0) {
            open_search_hit(&s_search_hits[s_search_hit_cursor], false);
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_CHAR && evt->ascii == 'r' && s_search_hit_count > 0) {
            open_search_hit(&s_search_hits[s_search_hit_cursor], true);
            *out_need_render = true;
            return;
        }
        if (s_search_hit_count > 0) {
            if (evt->key == KBD_KEY_UP || (evt->key == KBD_KEY_CHAR && evt->ascii == 'k')) {
                s_search_hit_cursor = (s_search_hit_cursor + (int)s_search_hit_count - 1) % (int)s_search_hit_count;
                *out_need_render = true;
            } else if (evt->key == KBD_KEY_DOWN || (evt->key == KBD_KEY_CHAR && evt->ascii == 'j')) {
                s_search_hit_cursor = (s_search_hit_cursor + 1) % (int)s_search_hit_count;
                *out_need_render = true;
            }
        }
        return;
    }

    /* Handle active File Manager modal overlays */
    if (s_overlay == OVERLAY_NAME_INPUT) {
        if (evt->key == KBD_KEY_ESC) {
            s_overlay = OVERLAY_NONE;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER) {
            commit_name_input_modal();
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_BACKSPACE) {
            if (s_name_len > 0) {
                s_name_input[--s_name_len] = '\0';
                *out_need_render = true;
            }
            return;
        }
        if (evt->key == KBD_KEY_CHAR &&
            (evt->modifiers & (KBD_MOD_CTRL | KBD_MOD_ALT | KBD_MOD_GUI)) == 0) {
            char c = evt->ascii;
            bool allow_dot = (s_name_op == NAME_OP_RENAME_FILE);
            bool ok = (c >= 'A' && c <= 'Z') ||
                      (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') ||
                      (c == '_') || (c == '-') ||
                      (allow_dot && c == '.');
            if (ok && s_name_len < 80) {
                s_name_input[s_name_len++] = c;
                s_name_input[s_name_len] = '\0';
                *out_need_render = true;
            }
        }
        return;
    }

    if (s_overlay == OVERLAY_MOVE_FOLDER) {
        if (evt->key == KBD_KEY_ESC) {
            s_overlay = OVERLAY_NONE;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER) {
            commit_move_folder_modal();
            *out_need_render = true;
            return;
        }
        if (s_move_dir_count > 0) {
            if (evt->key == KBD_KEY_UP || (evt->key == KBD_KEY_CHAR && evt->ascii == 'k')) {
                s_move_dir_cursor = (s_move_dir_cursor + (int)s_move_dir_count - 1) % (int)s_move_dir_count;
                *out_need_render = true;
            } else if (evt->key == KBD_KEY_DOWN || (evt->key == KBD_KEY_CHAR && evt->ascii == 'j')) {
                s_move_dir_cursor = (s_move_dir_cursor + 1) % (int)s_move_dir_count;
                *out_need_render = true;
            }
        }
        return;
    }

    if (s_overlay == OVERLAY_DELETE_CONFIRM) {
        if (evt->key == KBD_KEY_ESC) {
            s_overlay = OVERLAY_NONE;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_LEFT || evt->key == KBD_KEY_RIGHT ||
            evt->key == KBD_KEY_UP || evt->key == KBD_KEY_DOWN ||
            (evt->key == KBD_KEY_CHAR &&
             (evt->ascii == 'h' || evt->ascii == 'l' || evt->ascii == 'j' || evt->ascii == 'k'))) {
            s_del_confirm_yes = !s_del_confirm_yes;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER) {
            if (s_del_confirm_yes) {
                commit_delete_modal();
            } else {
                s_overlay = OVERLAY_NONE;
            }
            *out_need_render = true;
            return;
        }
        return;
    }

    /* Handle active Gemini modal overlays */
    if (s_overlay == OVERLAY_GEMINI_MENU) {
        if (evt->key == KBD_KEY_ESC) {
            s_overlay = OVERLAY_NONE;
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_CHAR && evt->ascii == '1') {
            run_gemini_conversion(false);
            return;
        }
        if (evt->key == KBD_KEY_CHAR && evt->ascii == '2') {
            run_gemini_conversion(true);
            return;
        }
        return;
    }

    if (s_overlay == OVERLAY_GEMINI_CONFIRM) {
        bool is_ctrl_z = ((evt->modifiers & KBD_MOD_CTRL) != 0 && evt->key == KBD_KEY_CHAR &&
                          (evt->ascii == 'z' || evt->ascii == 'Z'));
        if (evt->key == KBD_KEY_ESC || is_ctrl_z) {
            rollback_gemini_conversion();
            *out_need_render = true;
            return;
        }
        if (evt->key == KBD_KEY_ENTER) {
            confirm_gemini_conversion();
            *out_need_render = true;
            return;
        }
        /* In Reader view, allow flipping pages while previewing the converted Kanji result */
        if (s_view == APP_VIEW_READER) {
            size_t pages = reader_doc_page_count(&s_reader);
            if (evt->key == KBD_KEY_RIGHT || evt->key == KBD_KEY_DOWN || evt->key == KBD_KEY_PAGE_DOWN ||
                (evt->key == KBD_KEY_CHAR && (evt->ascii == ' ' || evt->ascii == 'j'))) {
                if (s_reader_page + 1 < pages) { s_reader_page++; *out_need_render = true; }
                return;
            }
            if (evt->key == KBD_KEY_LEFT || evt->key == KBD_KEY_UP || evt->key == KBD_KEY_PAGE_UP ||
                evt->key == KBD_KEY_BACKSPACE || (evt->key == KBD_KEY_CHAR && evt->ascii == 'k')) {
                if (s_reader_page > 0) { s_reader_page--; *out_need_render = true; }
                return;
            }
            return;
        }
        /* Any other key in Editor implicitly confirms conversion and continues normal editing */
        clear_kanji_rollback();
    }

    if (s_view == APP_VIEW_FILE_LIST) {
        bool ctrl = (evt->modifiers & KBD_MOD_CTRL) != 0;
        if (ctrl && evt->key == KBD_KEY_CHAR) {
            char lc = (evt->ascii >= 'A' && evt->ascii <= 'Z') ? (char)(evt->ascii + 32) : evt->ascii;
            if (lc == 'r') {
                epd_rotation_t cur = epd_gfx_get_rotation();
                epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
                *out_need_render = true;
                *out_force_full = true;
                return;
            } else if (lc == 'l') {
                *out_need_render = true;
                *out_force_full = true;
                return;
            } else if (lc == 'g' && !s_in_trash_view) {
                run_all_sync();
                return;
            } else if (lc == 'n' && !s_in_trash_view) {
                create_new_note();
                *out_need_render = true;
                return;
            } else if (lc == 'f' && !s_in_trash_view) {
                open_search_input_modal(true);
                *out_need_render = true;
                return;
            }
        }

        int total = file_list_total_rows();
        const sd_file_entry_t *sel = file_list_selected_entry();

        if (total > 0 && (evt->key == KBD_KEY_UP || (evt->key == KBD_KEY_CHAR && evt->ascii == 'k'))) {
            s_file_cursor = (s_file_cursor + total - 1) % total;
            *out_need_render = true;
        } else if (total > 0 && (evt->key == KBD_KEY_DOWN || (evt->key == KBD_KEY_CHAR && evt->ascii == 'j'))) {
            s_file_cursor = (s_file_cursor + 1) % total;
            *out_need_render = true;
        } else if (evt->key == KBD_KEY_ENTER) {
            handle_file_list_select(false);
        } else if (evt->key == KBD_KEY_BACKSPACE || evt->key == KBD_KEY_LEFT ||
                   (evt->key == KBD_KEY_CHAR && evt->ascii == 'h')) {
            if (s_in_trash_view || s_current_rel_dir[0] != '\0') {
                navigate_parent_dir();
                *out_need_render = true;
            }
        } else if (evt->key == KBD_KEY_RIGHT || (evt->key == KBD_KEY_CHAR && evt->ascii == 'l')) {
            if (!s_in_trash_view && sel && sel->is_dir) {
                navigate_into_dir(sel->name);
                *out_need_render = true;
            }
        } else if (evt->key == KBD_KEY_CHAR && evt->ascii == 'r') {
            handle_file_list_select(true);
        } else if (evt->key == KBD_KEY_CHAR && evt->ascii == '/') {
            if (!s_in_trash_view && has_kbd()) {
                open_search_input_modal(true);
                *out_need_render = true;
            }
        } else if (evt->key == KBD_KEY_F2 || (evt->key == KBD_KEY_CHAR && evt->ascii == 'n')) {
            if (!s_in_trash_view && sel && has_kbd()) {
                open_name_input_modal(sel->is_dir ? NAME_OP_RENAME_DIR : NAME_OP_RENAME_FILE, sel->name);
                *out_need_render = true;
            }
        } else if (evt->key == KBD_KEY_CHAR && evt->ascii == 'f') {
            if (!s_in_trash_view && has_kbd()) {
                open_name_input_modal(NAME_OP_NEW_DIR, "");
                *out_need_render = true;
            }
        } else if (evt->key == KBD_KEY_CHAR && evt->ascii == 'm') {
            if (!s_in_trash_view) {
                if (sel && !sel->is_dir) {
                    open_move_folder_modal(sel);
                    *out_need_render = true;
                } else if (sel && sel->is_dir) {
                    show_banner("Move to Folder", "Only documents can be moved", 2500000LL);
                    *out_need_render = true;
                }
            }
        } else if (evt->key == KBD_KEY_CHAR && evt->ascii == 'd') {
            if (!s_in_trash_view) {
                if (sel && sel->is_dir) {
                    open_delete_modal(sel);
                    *out_need_render = true;
                } else if (sel) {
                    show_banner("Delete", "Use the menu to move files to Trash", 2500000LL);
                    *out_need_render = true;
                }
            }
        } else if (evt->key == KBD_KEY_CHAR && (evt->ascii == 'g' || evt->ascii == 'G')) {
            if (!s_in_trash_view) run_all_sync();
        } else if (evt->key == KBD_KEY_ESC) {
            if (s_in_trash_view) {
                navigate_parent_dir();
                *out_need_render = true;
            } else if (has_kbd() && !s_is_today_doc && s_editor.filename[0] != '\0') {
                s_view = APP_VIEW_EDITOR;
                *out_need_render = true;
            } else if (s_editor.filename[0] != '\0') {
                enter_reader_view(true);
                *out_need_render = true;
            }
        }
        return;
    }

    if (s_view == APP_VIEW_READER) {
        handle_reader_kbd(evt, out_need_render, out_force_full);
        return;
    }

    bool needs_redraw = false;
    bool was_dirty = doc_buf_is_dirty(&s_editor.doc);
    editor_action_t act = editor_handle_key(&s_editor, evt, &needs_redraw);
    if (doc_buf_is_dirty(&s_editor.doc) && (!was_dirty || needs_redraw)) {
        s_last_edit_us = s_last_activity_us;
    }

    switch (act) {
        case EDITOR_ACTION_SAVE:
            save_current_document(true);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_NEW_FILE:
            create_new_note();
            *out_need_render = true;
            return;
        case EDITOR_ACTION_OPEN_FILE_LIST:
            if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
            return_to_file_list(s_editor.filename);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_TOGGLE_READER:
            enter_reader_view(true);
            *out_need_render = true;
            *out_force_full = true;
            return;
        case EDITOR_ACTION_GEMINI_MENU:
            s_overlay = OVERLAY_GEMINI_MENU;
            *out_need_render = true;
            return;
        case EDITOR_ACTION_GEMINI_PARAGRAPH:
            run_gemini_conversion(false);
            return;
        case EDITOR_ACTION_DRIVE_SYNC:
            run_gdrive_sync();
            return;
        case EDITOR_ACTION_WIFI_PORTAL:
            launch_setup_portal();
            return;
        case EDITOR_ACTION_TOGGLE_ROTATION: {
            epd_rotation_t cur = epd_gfx_get_rotation();
            epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
            *out_need_render = true;
            *out_force_full = true;
            return;
        }
        case EDITOR_ACTION_FULL_REFRESH:
            *out_need_render = true;
            *out_force_full = true;
            return;
        case EDITOR_ACTION_BLE_SCAN:
            ble_hid_kbd_start_scan(20);
            editor_set_toast(&s_editor, "Scanning BLE keyboard...", esp_timer_get_time(), 3000000LL);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_BLE_CLEAR_BONDS:
            ble_hid_kbd_clear_bonds();
            ble_hid_kbd_start_scan(20);
            editor_set_toast(&s_editor, "Cleared BLE bonds; rescanning...", esp_timer_get_time(), 3000000LL);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_SEARCH:
            open_search_input_modal(false);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_SEARCH_NEXT:
            run_doc_search(true, false);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_SEARCH_PREV:
            run_doc_search(false, false);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_NONE:
        default:
            if (needs_redraw) *out_need_render = true;
            break;
    }
}

static void handle_button_event(const input_event_t *evt)
{
    s_last_activity_us = esp_timer_get_time();

    /* Dismiss transient status banner on rotary/boot interaction */
    if (s_sync_banner[0] != '\0' && evt->type != INPUT_EVENT_POWER_STATUS_CHANGED) {
        s_sync_banner[0] = '\0';
        s_sync_banner_until_us = 0;
    }

    switch (evt->type) {
        case INPUT_EVENT_ROTARY_UP:
            if (s_overlay == OVERLAY_SUBMENU) {
                if (s_submenu_count > 0) {
                    s_submenu_cursor = (s_submenu_cursor + (int)s_submenu_count - 1) % (int)s_submenu_count;
                    render_ui(false);
                }
            } else if (s_overlay == OVERLAY_SEARCH_RESULTS) {
                if (s_search_hit_count > 0) {
                    s_search_hit_cursor = (s_search_hit_cursor + (int)s_search_hit_count - 1) % (int)s_search_hit_count;
                    render_ui(false);
                }
            } else if (s_overlay == OVERLAY_DELETE_CONFIRM) {
                s_del_confirm_yes = !s_del_confirm_yes;
                render_ui(false);
            } else if (s_view == APP_VIEW_FILE_LIST && s_overlay == OVERLAY_MOVE_FOLDER) {
                if (s_move_dir_count > 0) {
                    s_move_dir_cursor = (s_move_dir_cursor + (int)s_move_dir_count - 1) % (int)s_move_dir_count;
                    render_ui(false);
                }
            } else if (s_view == APP_VIEW_FILE_LIST && s_overlay == OVERLAY_NONE) {
                int total = file_list_total_rows();
                if (total > 0) {
                    s_file_cursor = (s_file_cursor + total - 1) % total;
                    render_ui(false);
                }
            } else if (s_view == APP_VIEW_READER &&
                       (s_overlay == OVERLAY_NONE || s_overlay == OVERLAY_GEMINI_CONFIRM)) {
                if (reader_step_prev()) render_ui(false);
            } else if (s_view == APP_VIEW_EDITOR && s_overlay == OVERLAY_NONE) {
                editor_move_visual_lines(&s_editor, -4, false);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_DOWN:
            if (s_overlay == OVERLAY_SUBMENU) {
                if (s_submenu_count > 0) {
                    s_submenu_cursor = (s_submenu_cursor + 1) % (int)s_submenu_count;
                    render_ui(false);
                }
            } else if (s_overlay == OVERLAY_SEARCH_RESULTS) {
                if (s_search_hit_count > 0) {
                    s_search_hit_cursor = (s_search_hit_cursor + 1) % (int)s_search_hit_count;
                    render_ui(false);
                }
            } else if (s_overlay == OVERLAY_DELETE_CONFIRM) {
                s_del_confirm_yes = !s_del_confirm_yes;
                render_ui(false);
            } else if (s_view == APP_VIEW_FILE_LIST && s_overlay == OVERLAY_MOVE_FOLDER) {
                if (s_move_dir_count > 0) {
                    s_move_dir_cursor = (s_move_dir_cursor + 1) % (int)s_move_dir_count;
                    render_ui(false);
                }
            } else if (s_view == APP_VIEW_FILE_LIST && s_overlay == OVERLAY_NONE) {
                int total = file_list_total_rows();
                if (total > 0) {
                    s_file_cursor = (s_file_cursor + 1) % total;
                    render_ui(false);
                }
            } else if (s_view == APP_VIEW_READER &&
                       (s_overlay == OVERLAY_NONE || s_overlay == OVERLAY_GEMINI_CONFIRM)) {
                if (reader_step_next()) render_ui(false);
            } else if (s_view == APP_VIEW_EDITOR && s_overlay == OVERLAY_NONE) {
                editor_move_visual_lines(&s_editor, +4, false);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_UP_LONG:
            if (s_overlay != OVERLAY_NONE) break;
            if (s_view == APP_VIEW_FILE_LIST && !s_in_trash_view) {
                run_all_sync();
            } else if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_font_idx = (s_reader_font_idx + 1) % 3;
                relayout_reader(pm);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_DOWN_LONG:
            if (s_overlay != OVERLAY_NONE) break;
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_raw_mode = !s_reader_raw_mode;
                relayout_reader(pm);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_PUSH_TAP:
            if (s_overlay == OVERLAY_SUBMENU) {
                execute_submenu_action();
            } else if (s_overlay == OVERLAY_GEMINI_CONFIRM) {
                confirm_gemini_conversion();
                render_ui(false);
            } else if (s_overlay == OVERLAY_SEARCH_RESULTS) {
                if (s_search_hit_count > 0) {
                    open_search_hit(&s_search_hits[s_search_hit_cursor], false);
                } else {
                    s_overlay = OVERLAY_NONE;
                }
                render_ui(false);
            } else if (s_overlay == OVERLAY_DELETE_CONFIRM) {
                if (s_del_confirm_yes) {
                    commit_delete_modal();
                } else {
                    s_overlay = OVERLAY_NONE;
                }
                render_ui(false);
            } else if (s_view == APP_VIEW_FILE_LIST) {
                if (s_overlay == OVERLAY_MOVE_FOLDER) {
                    commit_move_folder_modal();
                    render_ui(false);
                } else if (s_overlay != OVERLAY_NONE) {
                    s_overlay = OVERLAY_NONE;
                    render_ui(false);
                } else {
                    handle_file_list_select(false);
                }
            } else if (s_overlay != OVERLAY_NONE) {
                s_overlay = OVERLAY_NONE;
                render_ui(false);
            } else if (s_view == APP_VIEW_READER) {
                if (reader_focused_task_line() >= 0) {
                    if (toggle_focused_reader_checkbox()) render_ui(false);
                } else {
                    save_reader_bookmark();
                    return_to_file_list(s_editor.filename);
                    render_ui(false);
                }
            } else {
                if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
                return_to_file_list(s_editor.filename);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_PUSH_LONG:
            if (s_overlay == OVERLAY_GEMINI_CONFIRM) {
                rollback_gemini_conversion();
                render_ui(false);
                break;
            }
            if (s_overlay != OVERLAY_NONE) {
                s_overlay = OVERLAY_NONE;
                render_ui(false);
                break;
            }
            if (s_view == APP_VIEW_FILE_LIST) {
                if (has_kbd()) {
                    disconnect_ble_keyboard();
                } else {
                    ble_hid_kbd_start_scan(20);
                    show_banner("BLE Keyboard", "Scanning BLE keyboard (20s)...", 3000000LL);
                }
                render_ui(false);
            } else if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                epd_rotation_t cur = epd_gfx_get_rotation();
                epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
                relayout_reader(pm);
                render_ui(true);
            } else {
                epd_rotation_t cur = epd_gfx_get_rotation();
                epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
                render_ui(true);
            }
            break;

        case INPUT_EVENT_BOOT_TAP:
            if (s_overlay == OVERLAY_GEMINI_CONFIRM) {
                rollback_gemini_conversion();
                render_ui(false);
            } else if (s_overlay != OVERLAY_NONE) {
                s_overlay = OVERLAY_NONE;
                render_ui(false);
            } else {
                open_submenu();
                render_ui(false);
            }
            break;

        case INPUT_EVENT_BOOT_LONG:
            render_ui(true);
            break;

        case INPUT_EVENT_POWER_STATUS_CHANGED:
            render_ui(false);
            break;

        case INPUT_EVENT_PWR_TAP:
        case INPUT_EVENT_PWR_HOLD_5S:
            enter_deep_sleep();
            break;

        default:
            break;
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== ESPresso-Deck Phase 5 Boot ===");

    gpio_deep_sleep_hold_dis();
    rtc_gpio_hold_dis(GPIO_ROTARY_UP);
    rtc_gpio_hold_dis(GPIO_ROTARY_PUSH);
    rtc_gpio_hold_dis(GPIO_ROTARY_DOWN);
    rtc_gpio_deinit(GPIO_ROTARY_UP);
    rtc_gpio_deinit(GPIO_ROTARY_PUSH);
    rtc_gpio_deinit(GPIO_ROTARY_DOWN);
    rtc_gpio_deinit(GPIO_BOOT_BUTTON);
    board_audio_pa_force_off(false);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Apply saved timezone & sleep timeout from NVS */
    char tz[48] = {0};
    get_timezone(tz, sizeof(tz));
    setenv("TZ", tz[0] ? tz : "JST-9", 1);
    tzset();
    get_sleep_timeout_min(&s_sleep_timeout_min);

    ESP_ERROR_CHECK(init_i2c_bus());
    rtc_pcf85063_init(s_i2c_bus, s_i2c_mutex);
    rtc_sync_system_time();

    /* Daily 03:00 AM scheduled wakeup from Deep Sleep: run headless full sync,
     * refresh EPD ONLY if TODAY.md was displayed, then return directly to Deep Sleep. */
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {
        run_scheduled_3am_sleep_sync();
    }

    s_input_queue = xQueueCreate(16, sizeof(input_event_t));
    s_kbd_queue = xQueueCreate(64, sizeof(kbd_event_t));
    ESP_ERROR_CHECK(input_driver_init(s_input_queue, s_i2c_bus, s_i2c_mutex));

    sd_storage_init();
    if (sd_storage_is_mounted()) {
        sd_storage_auto_purge_trash_if_needed(NULL);
    }
    ESP_ERROR_CHECK(epd_3in97_init());
    epd_jp_font_init();

    s_draw_fb = alloc_psram_fb();
    s_shared_fb = alloc_psram_fb();
    s_tx_fb = alloc_psram_fb();
    s_fb_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK((s_draw_fb && s_shared_fb && s_tx_fb && s_fb_mutex) ? ESP_OK : ESP_ERR_NO_MEM);
    deck_session_state_t saved_sess;
    bool has_saved_sess = load_session_state(&saved_sess);
    if (has_saved_sess && saved_sess.rotation <= EPD_ROT_PORTRAIT_180) {
        epd_gfx_set_rotation((epd_rotation_t)saved_sess.rotation);
    } else {
        epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    }

    /* Hold Rotary UP on boot -> launch SoftAP Setup Portal (ESPresso convention) */
    if (gpio_get_level(GPIO_ROTARY_UP) == 0) {
        ESP_LOGI(TAG, "Rotary UP held at boot -> launching SoftAP Setup Portal");
        launch_setup_portal();
    }

    google_auth_init();
    wifi_manager_load_credentials_from_nvs();

    ESP_ERROR_CHECK(editor_init(&s_editor) ? ESP_OK : ESP_ERR_NO_MEM);
    reader_doc_init(&s_reader);
    ESP_ERROR_CHECK(today_state_init(&s_today_state) ? ESP_OK : ESP_ERR_NO_MEM);
    if (sd_storage_is_mounted()) {
        today_state_load_file(TODAY_STATE_PATH, &s_today_state);
    }

    if (has_saved_sess && saved_sess.full_path[0] != '\0') {
        size_t notes_len = strlen(SD_NOTES_DIR);
        if (strncmp(saved_sess.full_path, SD_NOTES_DIR "/", notes_len + 1) == 0) {
            const char *rel = saved_sess.full_path + notes_len + 1;
            const char *last_slash = strrchr(rel, '/');
            if (last_slash && last_slash > rel) {
                size_t dlen = (size_t)(last_slash - rel);
                if (dlen < sizeof(s_current_rel_dir)) {
                    memcpy(s_current_rel_dir, rel, dlen);
                    s_current_rel_dir[dlen] = '\0';
                }
            }
        }
    }

    refresh_file_list();
    bool doc_loaded = false;
    if (has_saved_sess && saved_sess.full_path[0] != '\0' && sd_storage_is_mounted()) {
        if (strcmp(saved_sess.full_path, TODAY_DOC_PATH) == 0 ||
            strcmp(saved_sess.filename, TODAY_DOC_NAME) == 0) {
            size_t len = 0;
            char *md = today_load_markdown_or_placeholder(TODAY_DOC_PATH, &len);
            if (md) {
                doc_buf_load(&s_editor.doc, md, len);
                free(md);
                editor_set_file(&s_editor, TODAY_DOC_NAME, TODAY_DOC_PATH);
                s_is_today_doc = true;
                doc_loaded = true;
                select_entry_by_name(TODAY_DOC_NAME);
                ESP_LOGI(TAG, "Restored session doc 'TODAY.md' (saved view=%u)",
                         (unsigned)saved_sess.view);
            }
        } else {
            char *buf = NULL;
            size_t len = 0;
            if (sd_storage_read_file(saved_sess.full_path, &buf, &len, DOC_BUF_MAX_CAPACITY - 4096) == ESP_OK && buf) {
                doc_buf_load(&s_editor.doc, buf, len);
                free(buf);
                editor_set_file(&s_editor, saved_sess.filename, saved_sess.full_path);
                s_is_today_doc = false;
                doc_loaded = true;
                select_entry_by_name(saved_sess.filename);
                ESP_LOGI(TAG, "Restored session doc '%s' (saved view=%u)",
                         saved_sess.filename, (unsigned)saved_sess.view);
            }
        }
    }
    if (!doc_loaded) {
        for (size_t i = 0; i < s_file_count; i++) {
            if (!s_files[i].is_dir) {
                open_note_entry(&s_files[i], true);
                doc_loaded = true;
                break;
            }
        }
    }
    /* Restore exact view: File List stays in File List; documents resume in Reader view;
     * if no documents exist yet, stay in File List (Editor requires BLE keyboard). */
    if (!doc_loaded || (has_saved_sess && saved_sess.view == APP_VIEW_FILE_LIST)) {
        s_view = APP_VIEW_FILE_LIST;
    } else {
        enter_reader_view(true);
    }

    xTaskCreatePinnedToCore(epd_render_task, "epd_render", 4096, NULL, 4, &s_epd_task_handle, 1);
    render_ui(true);

    esp_err_t ble_err = ble_hid_kbd_init(s_kbd_queue);
    if (ble_err != ESP_OK) {
        ESP_LOGE(TAG, "BLE HID init failed: %s", esp_err_to_name(ble_err));
        editor_set_toast(&s_editor, "BLE init failed", esp_timer_get_time(), 4000000LL);
        render_ui(false);
    }

    s_last_activity_us = esp_timer_get_time();

    /* Track daily 03:00 AM awake full sync (do not fire spuriously if booted at/after 03:00) */
    int last_auto_sync_yyyymmdd = 0;
    int64_t last_3am_check_us = s_last_activity_us;
    {
        time_t boot_now = time(NULL);
        if (boot_now >= 1700000000) {
            struct tm btm = {0};
            localtime_r(&boot_now, &btm);
            if (btm.tm_hour >= 3) {
                last_auto_sync_yyyymmdd = (btm.tm_year + 1900) * 10000 +
                                          (btm.tm_mon + 1) * 100 + btm.tm_mday;
            }
        }
    }

    for (;;) {
        bool drained_any = false;
        bool kbd_need_render = false;
        bool kbd_force_full = false;
        kbd_event_t kevt;
        while (xQueueReceive(s_kbd_queue, &kevt, 0) == pdTRUE) {
            handle_kbd_event(&kevt, &kbd_need_render, &kbd_force_full);
            drained_any = true;
        }
        if (kbd_need_render) {
            render_ui(kbd_force_full);
        }

        input_event_t ievt;
        while (xQueueReceive(s_input_queue, &ievt, 0) == pdTRUE) {
            handle_button_event(&ievt);
            drained_any = true;
        }

        if (!drained_any) {
            vTaskDelay(pdMS_TO_TICKS(15));
        }

        int64_t now = esp_timer_get_time();

        if (s_view == APP_VIEW_EDITOR &&
            s_overlay == OVERLAY_NONE &&
            doc_buf_is_dirty(&s_editor.doc) &&
            s_last_edit_us > 0 &&
            (now - s_last_edit_us) >= AUTO_SAVE_DELAY_US) {
            if (save_current_document(false)) {
                render_ui(false);
            }
        }

        /* Awake at 03:00 AM -> run full sync only (stay awake on current view) */
        if (s_overlay == OVERLAY_NONE && (now - last_3am_check_us) >= 1000000LL) {
            last_3am_check_us = now;
            time_t now_t = time(NULL);
            if (now_t >= 1700000000) {
                struct tm ltm = {0};
                localtime_r(&now_t, &ltm);
                int cur_ymd = (ltm.tm_year + 1900) * 10000 +
                              (ltm.tm_mon + 1) * 100 + ltm.tm_mday;
                if (ltm.tm_hour == 3 && cur_ymd != last_auto_sync_yyyymmdd) {
                    last_auto_sync_yyyymmdd = cur_ymd;
                    ESP_LOGI(TAG, "03:00 AM reached while awake -> running daily full sync...");
                    run_all_sync();
                }
            }
        }

        if (s_sleep_timeout_min > 0 &&
            (now - s_last_activity_us) / 1000LL >= (int64_t)s_sleep_timeout_min * 60000LL) {
            enter_deep_sleep();
        }
    }
}
