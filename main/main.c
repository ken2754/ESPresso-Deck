#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
#include "nvs_flash.h"

#include "ble_hid_kbd.h"
#include "board_pins.h"
#include "bookmarks.h"
#include "doc_buffer.h"
#include "editor_ui.h"
#include "epd_3in97.h"
#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "input_driver.h"
#include "reader_engine.h"
#include "rtc_pcf85063.h"
#include "sd_storage.h"

static const char *TAG = "DECK_MAIN";

#define IDLE_SLEEP_TIMEOUT_MS   (15 * 60 * 1000)
#define AUTO_SAVE_DELAY_US      (5 * 1000 * 1000LL)
#define FILE_LIST_MAX_ITEMS     32

typedef enum {
    APP_VIEW_EDITOR = 0,
    APP_VIEW_READER,
    APP_VIEW_FILE_LIST,
} app_view_t;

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
static volatile bool s_epd_task_stop = false;

static editor_state_t s_editor;
static reader_doc_t s_reader;
static size_t s_reader_page = 0;
static int s_reader_font_idx = 1; /* 20px default for reader */
static bool s_reader_raw_mode = false;

static app_view_t s_view = APP_VIEW_EDITOR;
static sd_file_entry_t s_files[FILE_LIST_MAX_ITEMS];
static size_t s_file_count = 0;
static int s_file_cursor = 0; /* 0 = [+ New Note], 1..s_file_count = files */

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
        if (xSemaphoreTake(s_fb_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            memcpy(s_tx_fb, s_shared_fb, EPD_3IN97_FRAME_BUFFER_SIZE);
            force_full = s_frame_force_full;
            s_frame_pending = false;
            s_frame_force_full = false;
            xSemaphoreGive(s_fb_mutex);
        } else {
            continue;
        }

        epd_3in97_display_frame(s_tx_fb, !force_full);
    }
    vTaskDelete(NULL);
}

static void submit_frame(bool force_full)
{
    if (xSemaphoreTake(s_fb_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        memcpy(s_shared_fb, s_draw_fb, EPD_3IN97_FRAME_BUFFER_SIZE);
        s_frame_pending = true;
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
            editor_set_toast(&s_editor, "SD未マウント: 保存失敗", esp_timer_get_time(), 2500000LL);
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
            editor_set_toast(&s_editor, "保存しました", esp_timer_get_time(), 1800000LL);
        }
        return true;
    }
    if (show_toast) {
        editor_set_toast(&s_editor, "保存エラー", esp_timer_get_time(), 2500000LL);
    }
    return false;
}

static void save_reader_bookmark(void)
{
    if (s_editor.filename[0] == '\0') return;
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
}

static void enter_reader_view(bool load_saved_bookmark)
{
    if (doc_buf_is_dirty(&s_editor.doc)) {
        save_current_document(false);
    }

    int target_permille = 0;
    if (load_saved_bookmark) {
        reader_bookmark_t bm;
        if (bookmarks_load(s_editor.filename, &bm)) {
            target_permille = bm.permille;
            s_reader_font_idx = bm.font_size_idx;
            s_reader_raw_mode = bm.raw_text;
        } else {
            s_reader_raw_mode = false;
        }
    }

    relayout_reader(target_permille);
    s_view = APP_VIEW_READER;
}

static void leave_reader_to_editor(void)
{
    save_reader_bookmark();
    editor_set_font_size(&s_editor, s_editor.font_size_idx); /* Restore editor SRAM L1 font */
    s_view = APP_VIEW_EDITOR;
}

static void create_new_note(void)
{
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

    char full[256];
    snprintf(full, sizeof(full), "%s/%s", SD_NOTES_DIR, fname);

    doc_buf_clear(&s_editor.doc);
    editor_set_file(&s_editor, fname, full);
    editor_set_toast(&s_editor, "新規ノート作成", esp_timer_get_time(), 2000000LL);
    s_view = APP_VIEW_EDITOR;
}

static void open_note_entry(const sd_file_entry_t *ent, bool open_in_reader)
{
    if (!ent || ent->is_dir) return;
    if (s_view == APP_VIEW_READER) save_reader_bookmark();
    if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);

    char full[256];
    snprintf(full, sizeof(full), "%s/%s", SD_NOTES_DIR, ent->name);

    char *buf = NULL;
    size_t len = 0;
    esp_err_t err = sd_storage_read_file(full, &buf, &len, DOC_BUF_MAX_CAPACITY - 4096);
    if (err == ESP_OK && buf) {
        doc_buf_load(&s_editor.doc, buf, len);
        free(buf);
        editor_set_file(&s_editor, ent->name, full);
        if (open_in_reader) {
            enter_reader_view(true);
        } else {
            s_view = APP_VIEW_EDITOR;
        }
    } else {
        editor_set_toast(&s_editor, "ファイル読込失敗", esp_timer_get_time(), 2500000LL);
    }
}

static void refresh_file_list(void)
{
    s_file_count = 0;
    if (sd_storage_is_mounted()) {
        sd_storage_list_notes(SD_NOTES_DIR, s_files, FILE_LIST_MAX_ITEMS, &s_file_count);
    }
    if (s_file_cursor > (int)s_file_count) {
        s_file_cursor = (int)s_file_count;
    }
}

static void render_file_list_view(void)
{
    epd_gfx_clear(s_draw_fb, EPD_GFX_WHITE);

    const epd_font_t *f24b = epd_jp_font_get("jp_24_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");
    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int y = 14;

    if (f24b) {
        epd_gfx_draw_text(s_draw_fb, 16, y, "ESPresso-Deck  ノート一覧", f24b, EPD_GFX_BLACK);
        y += f24b->line_height + 6;
        epd_gfx_hline(s_draw_fb, 16, y, w - 32, EPD_GFX_BLACK);
        y += 8;
    }

    if (f20) {
        int row_h = f20->line_height + 10;
        int max_rows = (h - y - 34) / row_h;
        if (max_rows < 1) max_rows = 1;

        int total_items = (int)s_file_count + 1;
        int start = 0;
        if (s_file_cursor >= max_rows) {
            start = s_file_cursor - max_rows + 1;
        }

        for (int i = start; i < total_items && i < start + max_rows; i++) {
            bool selected = (i == s_file_cursor);
            if (selected) {
                epd_gfx_fill_rounded_rect(s_draw_fb, 14, y, w - 28, row_h - 2, 4, EPD_GFX_BLACK);
            }

            char label[192];
            if (i == 0) {
                snprintf(label, sizeof(label), "[+] 新規ノート作成");
            } else {
                const sd_file_entry_t *e = &s_files[i - 1];
                if (e->is_dir) {
                    snprintf(label, sizeof(label), "[DIR] %s", e->name);
                } else {
                    snprintf(label, sizeof(label), "%s  (%u B)", e->name, (unsigned)e->size);
                }
            }

            epd_gfx_draw_text_truncated(s_draw_fb, 24, y + 4, w - 48, label, f20,
                                        selected ? EPD_GFX_WHITE : EPD_GFX_BLACK);
            y += row_h;
        }
    }

    if (f16) {
        int bar_y = h - 28;
        epd_gfx_fill_rect(s_draw_fb, 0, bar_y, w, 28, EPD_GFX_WHITE);
        epd_gfx_hline(s_draw_fb, 0, bar_y, w, EPD_GFX_BLACK);
        char ble[48];
        format_ble_status(ble, sizeof(ble));
        char left[112];
        snprintf(left, sizeof(left), "Enter:編集 r:リーダー PUSH:開く 長押:BLE | %s", ble);
        epd_gfx_draw_text_truncated(s_draw_fb, 10, bar_y + 5, w - 110, left, f16, EPD_GFX_BLACK);

        int pct = pmic_get_battery_percentage();
        char bat[24];
        snprintf(bat, sizeof(bat), (pct >= 0) ? "BAT:%d%%" : "BAT:--", pct);
        int bw = epd_gfx_measure_text(f16, bat) + 10;
        epd_gfx_draw_text(s_draw_fb, w - bw - 8, bar_y + 5, bat, f16, EPD_GFX_BLACK);
    }
}

static void render_ui(bool force_full)
{
    char ble[48];
    format_ble_status(ble, sizeof(ble));
    int bat = pmic_get_battery_percentage();
    bool chg = pmic_is_charging();

    if (s_view == APP_VIEW_FILE_LIST) {
        render_file_list_view();
    } else if (s_view == APP_VIEW_READER) {
        reader_doc_render_page(&s_reader, s_reader_page, s_draw_fb,
                               s_editor.filename, ble, bat, chg);
    } else {
        editor_render(&s_editor, s_draw_fb, esp_timer_get_time(), ble, bat, chg);
    }
    submit_frame(force_full);
}

static void enter_deep_sleep(void)
{
    ESP_LOGI(TAG, "Entering Deep Sleep...");
    if (s_view == APP_VIEW_READER) {
        save_reader_bookmark();
    } else if (doc_buf_is_dirty(&s_editor.doc)) {
        save_current_document(false);
    }

    s_epd_task_stop = true;
    if (s_epd_task_handle) {
        xTaskNotifyGive(s_epd_task_handle);
        vTaskDelay(pdMS_TO_TICKS(150));
    }

    if (s_view == APP_VIEW_READER) {
        reader_doc_render_page(&s_reader, s_reader_page, s_draw_fb,
                               s_editor.filename, "[OFF]",
                               pmic_get_battery_percentage(), pmic_is_charging());
    } else {
        editor_set_toast(&s_editor, "[OFF] BOOTボタンで復帰", esp_timer_get_time(), 60000000LL);
        editor_render(&s_editor, s_draw_fb, esp_timer_get_time(),
                      "BLE:OFF", pmic_get_battery_percentage(), pmic_is_charging());
    }
    epd_3in97_display_frame(s_draw_fb, false);
    vTaskDelay(pdMS_TO_TICKS(300));

    input_driver_suspend();
    ble_hid_kbd_power_down();
    board_audio_pa_force_off(true);
    epd_3in97_power_down();
    sd_storage_deinit();
    pmic_prepare_deep_sleep();

    rtc_gpio_isolate(GPIO_ROTARY_UP);
    rtc_gpio_isolate(GPIO_ROTARY_PUSH);
    rtc_gpio_isolate(GPIO_ROTARY_DOWN);

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    rtc_gpio_init(GPIO_BOOT_BUTTON);
    rtc_gpio_set_direction(GPIO_BOOT_BUTTON, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(GPIO_BOOT_BUTTON);
    rtc_gpio_pulldown_dis(GPIO_BOOT_BUTTON);
    esp_sleep_enable_ext0_wakeup(GPIO_BOOT_BUTTON, 0);

    esp_deep_sleep_start();
}

static void handle_file_list_select(bool force_reader)
{
    if (s_file_cursor == 0) {
        create_new_note();
    } else if (s_file_cursor - 1 < (int)s_file_count) {
        /* Standalone handheld (no BLE keyboard) defaults to Reader mode */
        bool open_reader = force_reader || (!ble_hid_kbd_is_connected());
        open_note_entry(&s_files[s_file_cursor - 1], open_reader);
    }
    render_ui(false);
}

static void handle_reader_kbd(const kbd_event_t *evt, bool *out_need_render, bool *out_force_full)
{
    bool ctrl = (evt->modifiers & KBD_MOD_CTRL) != 0;
    size_t pages = reader_doc_page_count(&s_reader);

    if (ctrl && evt->key == KBD_KEY_CHAR) {
        char lc = (evt->ascii >= 'A' && evt->ascii <= 'Z') ? (char)(evt->ascii + 32) : evt->ascii;
        switch (lc) {
            case 'm':
                leave_reader_to_editor();
                *out_need_render = true;
                *out_force_full = true;
                return;
            case 'o':
                save_reader_bookmark();
                refresh_file_list();
                s_view = APP_VIEW_FILE_LIST;
                *out_need_render = true;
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
        case KBD_KEY_RIGHT:
        case KBD_KEY_DOWN:
        case KBD_KEY_PAGE_DOWN:
            if (s_reader_page + 1 < pages) {
                s_reader_page++;
                *out_need_render = true;
            }
            break;
        case KBD_KEY_LEFT:
        case KBD_KEY_UP:
        case KBD_KEY_PAGE_UP:
        case KBD_KEY_BACKSPACE:
            if (s_reader_page > 0) {
                s_reader_page--;
                *out_need_render = true;
            }
            break;
        case KBD_KEY_HOME:
            s_reader_page = 0;
            *out_need_render = true;
            break;
        case KBD_KEY_END:
            s_reader_page = (pages > 0) ? (pages - 1) : 0;
            *out_need_render = true;
            break;
        case KBD_KEY_ESC:
            save_reader_bookmark();
            refresh_file_list();
            s_view = APP_VIEW_FILE_LIST;
            *out_need_render = true;
            break;
        case KBD_KEY_CHAR:
            if (evt->ascii == ' ' || evt->ascii == 'j') {
                if (s_reader_page + 1 < pages) { s_reader_page++; *out_need_render = true; }
            } else if (evt->ascii == 'k') {
                if (s_reader_page > 0) { s_reader_page--; *out_need_render = true; }
            } else if (evt->ascii == 'g') {
                s_reader_page = 0; *out_need_render = true;
            } else if (evt->ascii == 'G') {
                s_reader_page = (pages > 0) ? (pages - 1) : 0; *out_need_render = true;
            } else if (evt->ascii == 'e') {
                leave_reader_to_editor();
                *out_need_render = true;
                *out_force_full = true;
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

static void handle_kbd_event(const kbd_event_t *evt, bool *out_need_render, bool *out_force_full)
{
    s_last_activity_us = esp_timer_get_time();

    if (evt->key == KBD_EVT_CONNECTED || evt->key == KBD_EVT_DISCONNECTED || evt->key == KBD_EVT_SCANNING) {
        *out_need_render = true;
        return;
    }

    if (s_view == APP_VIEW_FILE_LIST) {
        int total = (int)s_file_count + 1;
        if (evt->key == KBD_KEY_UP || (evt->key == KBD_KEY_CHAR && evt->ascii == 'k')) {
            s_file_cursor = (s_file_cursor + total - 1) % total;
            *out_need_render = true;
        } else if (evt->key == KBD_KEY_DOWN || (evt->key == KBD_KEY_CHAR && evt->ascii == 'j')) {
            s_file_cursor = (s_file_cursor + 1) % total;
            *out_need_render = true;
        } else if (evt->key == KBD_KEY_ENTER) {
            handle_file_list_select(false);
        } else if (evt->key == KBD_KEY_CHAR && evt->ascii == 'r') {
            handle_file_list_select(true);
        } else if (evt->key == KBD_KEY_ESC) {
            s_view = APP_VIEW_EDITOR;
            *out_need_render = true;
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
            refresh_file_list();
            s_view = APP_VIEW_FILE_LIST;
            *out_need_render = true;
            return;
        case EDITOR_ACTION_TOGGLE_READER:
            enter_reader_view(true);
            *out_need_render = true;
            *out_force_full = true;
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
            editor_set_toast(&s_editor, "BLEキーボードをスキャン中...", esp_timer_get_time(), 3000000LL);
            *out_need_render = true;
            return;
        case EDITOR_ACTION_BLE_CLEAR_BONDS:
            ble_hid_kbd_clear_bonds();
            ble_hid_kbd_start_scan(20);
            editor_set_toast(&s_editor, "BLEボンド消去・再スキャン中", esp_timer_get_time(), 3000000LL);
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

    switch (evt->type) {
        case INPUT_EVENT_ROTARY_UP:
            if (s_view == APP_VIEW_FILE_LIST) {
                int total = (int)s_file_count + 1;
                s_file_cursor = (s_file_cursor + total - 1) % total;
                render_ui(false);
            } else if (s_view == APP_VIEW_READER) {
                if (s_reader_page > 0) {
                    s_reader_page--;
                    render_ui(false);
                }
            } else {
                for (int i = 0; i < 4; i++) doc_buf_move_up(&s_editor.doc);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_DOWN:
            if (s_view == APP_VIEW_FILE_LIST) {
                int total = (int)s_file_count + 1;
                s_file_cursor = (s_file_cursor + 1) % total;
                render_ui(false);
            } else if (s_view == APP_VIEW_READER) {
                if (s_reader_page + 1 < reader_doc_page_count(&s_reader)) {
                    s_reader_page++;
                    render_ui(false);
                }
            } else {
                for (int i = 0; i < 4; i++) doc_buf_move_down(&s_editor.doc);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_UP_LONG:
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_font_idx = (s_reader_font_idx + 1) % 3;
                relayout_reader(pm);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_DOWN_LONG:
            if (s_view == APP_VIEW_READER) {
                int pm = reader_doc_permille_for_page(&s_reader, s_reader_page);
                s_reader_raw_mode = !s_reader_raw_mode;
                relayout_reader(pm);
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_PUSH_TAP:
            if (s_view == APP_VIEW_FILE_LIST) {
                handle_file_list_select(false);
            } else if (s_view == APP_VIEW_READER) {
                save_reader_bookmark();
                refresh_file_list();
                s_view = APP_VIEW_FILE_LIST;
                render_ui(false);
            } else {
                if (doc_buf_is_dirty(&s_editor.doc)) save_current_document(false);
                refresh_file_list();
                s_view = APP_VIEW_FILE_LIST;
                render_ui(false);
            }
            break;

        case INPUT_EVENT_ROTARY_PUSH_LONG:
            if (s_view == APP_VIEW_FILE_LIST) {
                ble_hid_kbd_start_scan(20);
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
    ESP_LOGI(TAG, "=== ESPresso-Deck Phase 3 Boot ===");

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

    ESP_ERROR_CHECK(init_i2c_bus());
    rtc_pcf85063_init(s_i2c_bus, s_i2c_mutex);
    rtc_sync_system_time();

    s_input_queue = xQueueCreate(16, sizeof(input_event_t));
    s_kbd_queue = xQueueCreate(64, sizeof(kbd_event_t));
    ESP_ERROR_CHECK(input_driver_init(s_input_queue, s_i2c_bus, s_i2c_mutex));

    sd_storage_init();
    ESP_ERROR_CHECK(epd_3in97_init());
    epd_jp_font_init();

    s_draw_fb = alloc_psram_fb();
    s_shared_fb = alloc_psram_fb();
    s_tx_fb = alloc_psram_fb();
    s_fb_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK((s_draw_fb && s_shared_fb && s_tx_fb && s_fb_mutex) ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_ERROR_CHECK(editor_init(&s_editor) ? ESP_OK : ESP_ERR_NO_MEM);
    reader_doc_init(&s_reader);
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);

    refresh_file_list();
    bool opened = false;
    for (size_t i = 0; i < s_file_count; i++) {
        if (!s_files[i].is_dir) {
            open_note_entry(&s_files[i], false);
            opened = true;
            break;
        }
    }
    if (!opened) {
        create_new_note();
    }

    xTaskCreatePinnedToCore(epd_render_task, "epd_render", 4096, NULL, 4, &s_epd_task_handle, 1);
    render_ui(true);

    esp_err_t ble_err = ble_hid_kbd_init(s_kbd_queue);
    if (ble_err != ESP_OK) {
        ESP_LOGE(TAG, "BLE HID init failed: %s", esp_err_to_name(ble_err));
        editor_set_toast(&s_editor, "BLE初期化失敗", esp_timer_get_time(), 4000000LL);
        render_ui(false);
    }

    s_last_activity_us = esp_timer_get_time();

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
            doc_buf_is_dirty(&s_editor.doc) &&
            s_last_edit_us > 0 &&
            (now - s_last_edit_us) >= AUTO_SAVE_DELAY_US) {
            if (save_current_document(false)) {
                render_ui(false);
            }
        }

        if ((now - s_last_activity_us) / 1000LL >= IDLE_SLEEP_TIMEOUT_MS) {
            enter_deep_sleep();
        }
    }
}
