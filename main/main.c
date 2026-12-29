#include <stdio.h>
#include <string.h>
#include <time.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/rtc_io.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "board_pins.h"
#include "epd_3in97.h"
#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "input_driver.h"
#include "rtc_pcf85063.h"
#include "sd_storage.h"

static const char *TAG = "DECK_MAIN";

#define IDLE_SLEEP_TIMEOUT_MS (15 * 60 * 1000)

typedef enum {
    DEMO_PAGE_TYPOGRAPHY = 0,
    DEMO_PAGE_FONT_CACHE,
    DEMO_PAGE_SD_FILES,
    DEMO_PAGE_COUNT,
} demo_page_t;

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;
static QueueHandle_t s_input_queue = NULL;
static uint8_t *s_fb = NULL;
static demo_page_t s_page = DEMO_PAGE_TYPOGRAPHY;
static int64_t s_last_activity_us = 0;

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

static void draw_status_bar(const char *badge)
{
    const epd_font_t *f16 = epd_jp_font_get("jp_16_reg");
    if (!f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int bar_h = 28;
    int bar_y = h - bar_h;

    epd_gfx_fill_rect(s_fb, 0, bar_y, w, bar_h, EPD_GFX_WHITE);
    epd_gfx_hline(s_fb, 0, bar_y, w, EPD_GFX_BLACK);

    if (badge && badge[0] != '\0') {
        epd_gfx_draw_text(s_fb, 12, bar_y + 5, badge, f16, EPD_GFX_BLACK);
    } else {
        const char *rot_str = (epd_gfx_get_rotation() == EPD_ROT_PORTRAIT_0 ||
                               epd_gfx_get_rotation() == EPD_ROT_PORTRAIT_180)
                                  ? "PORTRAIT" : "LANDSCAPE";
        char left[64];
        snprintf(left, sizeof(left), "Phase1 [%d/%d] %s | SD:%s",
                 (int)s_page + 1, (int)DEMO_PAGE_COUNT, rot_str,
                 sd_storage_is_mounted() ? "OK" : "NONE");
        epd_gfx_draw_text(s_fb, 12, bar_y + 5, left, f16, EPD_GFX_BLACK);
    }

    int pct = pmic_get_battery_percentage();
    bool chg = pmic_is_charging();
    char bat[32];
    if (pct >= 0) {
        snprintf(bat, sizeof(bat), "BAT:%d%%", pct);
    } else {
        snprintf(bat, sizeof(bat), "BAT:--");
    }
    int bw = epd_gfx_measure_text(f16, bat) + 12;
    int bx = w - bw - 10;
    if (chg) {
        epd_gfx_fill_rounded_rect(s_fb, bx, bar_y + 3, bw, bar_h - 6, 4, EPD_GFX_BLACK);
        epd_gfx_draw_text(s_fb, bx + 6, bar_y + 5, bat, f16, EPD_GFX_WHITE);
    } else {
        epd_gfx_draw_text(s_fb, bx + 6, bar_y + 5, bat, f16, EPD_GFX_BLACK);
    }
}

static void render_page_typography(void)
{
    const epd_font_t *f32b = epd_jp_font_get("jp_32_bold");
    const epd_font_t *f24b = epd_jp_font_get("jp_24_bold");
    const epd_font_t *f24  = epd_jp_font_get("jp_24_reg");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16m = epd_jp_font_get("jp_16_mono");
    const epd_font_t *f16  = epd_jp_font_get("jp_16_reg");

    int w = epd_gfx_width();
    int y = 16;

    if (f32b) {
        epd_gfx_draw_text(s_fb, 20, y, "ESPresso-Deck 見出し H1", f32b, EPD_GFX_BLACK);
        y += f32b->line_height + 4;
        epd_gfx_hline(s_fb, 20, y, w - 40, EPD_GFX_BLACK);
        y += 10;
    }
    if (f24b) {
        epd_gfx_draw_text(s_fb, 20, y, "Markdown プレビュー & 執筆テスト (H2)", f24b, EPD_GFX_BLACK);
        y += f24b->line_height + 8;
    }
    if (f24) {
        y = epd_gfx_draw_text_wrapped(
            s_fb, 20, y, w - 40, epd_gfx_height() - 160, f24->line_height + 4, 0,
            "日本語ライターズデック Phase 1 起動確認。ひらがな・カタカナ・漢字・ASCII を "
            "Flash mmap + SRAM L1 / PSRAM L2 の2層キャッシュで高速描画します。",
            f24, EPD_GFX_BLACK, true);
        y += 10;
    }

    // Quote block preview
    if (f20) {
        int qy = y;
        int qh = f20->line_height + 12;
        epd_gfx_fill_rect(s_fb, 20, qy, 5, qh, EPD_GFX_BLACK);
        epd_gfx_draw_text_truncated(s_fb, 34, qy + 6, w - 54,
                                    "引用ブロック: 画面の縦横切替はロータリー長押し。", f20, EPD_GFX_BLACK);
        y += qh + 12;
    }

    // Dithered code block preview (1bpp 25% halftone + border)
    if (f16m) {
        int ch = f16m->line_height * 2 + 16;
        if (y + ch < epd_gfx_height() - 40) {
            epd_gfx_fill_rect_dither(s_fb, 20, y, w - 40, ch, EPD_DITHER_25);
            epd_gfx_rect(s_fb, 20, y, w - 40, ch, EPD_GFX_BLACK);
            epd_gfx_fill_rect(s_fb, 28, y + 6, w - 56, f16m->line_height * 2 + 4, EPD_GFX_WHITE);
            epd_gfx_draw_text(s_fb, 32, y + 8,
                              "const epd_font_t *f = epd_jp_font_get(\"jp_24_reg\");\n"
                              "// Rotary UP/DOWN: page | PUSH: rotate | BOOT: refresh",
                              f16m, EPD_GFX_BLACK);
            y += ch + 8;
        }
    }

    if (f16 && y + 20 < epd_gfx_height() - 32) {
        epd_gfx_draw_text(s_fb, 20, y, "☐ タスクリスト未完了   ☑ Phase 1 基盤構築", f16, EPD_GFX_BLACK);
    }
}

static void render_page_font_cache(void)
{
    const epd_font_t *f24b = epd_jp_font_get("jp_24_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    const epd_font_t *f16m = epd_jp_font_get("jp_16_mono");
    int w = epd_gfx_width();
    int y = 18;

    if (f24b) {
        epd_gfx_draw_text(s_fb, 20, y, "Font Partition & 2-Tier Cache Stats", f24b, EPD_GFX_BLACK);
        y += f24b->line_height + 6;
        epd_gfx_hline(s_fb, 20, y, w - 40, EPD_GFX_BLACK);
        y += 12;
    }

    epd_jp_font_stats_t st;
    epd_jp_font_get_stats(&st);

    char buf[512];
    snprintf(buf, sizeof(buf),
             "Loaded Fonts : %u slots\n"
             "L1 SRAM Hits : %lu  (arena: %lu B / 32768 B)\n"
             "L2 PSRAM Hits: %lu  (entries: %lu / 4096, arena: %lu B)\n"
             "Flash mmap   : %lu  (misses: %lu, L2 resets: %lu)\n"
             "Free Internal: %u KB | Free PSRAM: %u KB",
             (unsigned)epd_jp_font_count(),
             (unsigned long)st.l1_hits, (unsigned long)st.l1_bytes_used,
             (unsigned long)st.l2_hits, (unsigned long)st.l2_entries_used,
             (unsigned long)st.l2_bytes_used,
             (unsigned long)st.flash_hits, (unsigned long)st.misses,
             (unsigned long)st.l2_resets,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    if (f16m) {
        y = epd_gfx_draw_text_wrapped(s_fb, 20, y, w - 40, epd_gfx_height() - 120,
                                      f16m->line_height + 6, 0, buf, f16m, EPD_GFX_BLACK, false);
        y += 12;
    }

    if (f20) {
        char list[256] = "Slots: ";
        for (size_t i = 0; i < epd_jp_font_count(); i++) {
            const char *nm = epd_jp_font_name_at(i);
            if (nm && strlen(list) + strlen(nm) + 3 < sizeof(list)) {
                if (i > 0) strcat(list, ", ");
                strcat(list, nm);
            }
        }
        epd_gfx_draw_text_wrapped(s_fb, 20, y, w - 40, epd_gfx_height() - 36,
                                  f20->line_height + 4, 0, list, f20, EPD_GFX_BLACK, true);
    }
}

static void render_page_sd_files(void)
{
    const epd_font_t *f24b = epd_jp_font_get("jp_24_bold");
    const epd_font_t *f20  = epd_jp_font_get("jp_20_reg");
    int w = epd_gfx_width();
    int y = 18;

    if (f24b) {
        epd_gfx_draw_text(s_fb, 20, y, "SD Card (/sdcard/notes)", f24b, EPD_GFX_BLACK);
        y += f24b->line_height + 6;
        epd_gfx_hline(s_fb, 20, y, w - 40, EPD_GFX_BLACK);
        y += 12;
    }

    if (!f20) return;

    if (!sd_storage_is_mounted()) {
        epd_gfx_draw_text(s_fb, 20, y, "SDカードが未挿入またはマウント失敗です。", f20, EPD_GFX_BLACK);
        return;
    }

    sd_file_entry_t entries[16];
    size_t count = 0;
    if (sd_storage_list_notes(SD_NOTES_DIR, entries, 16, &count) != ESP_OK || count == 0) {
        epd_gfx_draw_text(s_fb, 20, y, "notes フォルダに .md / .txt ファイルがありません。", f20, EPD_GFX_BLACK);
        return;
    }

    for (size_t i = 0; i < count && y + f20->line_height < epd_gfx_height() - 36; i++) {
        char line[192];
        if (entries[i].is_dir) {
            snprintf(line, sizeof(line), "[DIR] %s", entries[i].name);
        } else {
            snprintf(line, sizeof(line), "%s  (%u B)", entries[i].name, (unsigned)entries[i].size);
        }
        epd_gfx_draw_text_truncated(s_fb, 20, y, w - 40, line, f20, EPD_GFX_BLACK);
        y += f20->line_height + 6;
    }
}

static void render_current_page(bool partial)
{
    epd_gfx_clear(s_fb, EPD_GFX_WHITE);
    switch (s_page) {
        case DEMO_PAGE_TYPOGRAPHY: render_page_typography(); break;
        case DEMO_PAGE_FONT_CACHE: render_page_font_cache(); break;
        case DEMO_PAGE_SD_FILES:   render_page_sd_files(); break;
        default: break;
    }
    draw_status_bar(NULL);
    epd_3in97_display_frame(s_fb, partial);
}

static void enter_deep_sleep(void)
{
    ESP_LOGI(TAG, "Entering Deep Sleep...");
    draw_status_bar("[OFF] Press BOOT to wake");
    epd_3in97_display_frame(s_fb, false);
    vTaskDelay(pdMS_TO_TICKS(300));

    input_driver_suspend();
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

void app_main(void)
{
    ESP_LOGI(TAG, "=== ESPresso-Deck Phase 1 Boot ===");

    /* Release deep sleep GPIO holds and keep speaker PA strictly OFF */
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
    ESP_ERROR_CHECK(input_driver_init(s_input_queue, s_i2c_bus, s_i2c_mutex));

    sd_storage_init();
    ESP_ERROR_CHECK(epd_3in97_init());
    epd_jp_font_init();

    s_fb = (uint8_t *)heap_caps_malloc(EPD_3IN97_FRAME_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fb) {
        s_fb = (uint8_t *)malloc(EPD_3IN97_FRAME_BUFFER_SIZE);
    }
    ESP_ERROR_CHECK(s_fb ? ESP_OK : ESP_ERR_NO_MEM);

    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    render_current_page(false);
    s_last_activity_us = esp_timer_get_time();

    input_event_t evt;
    for (;;) {
        if (xQueueReceive(s_input_queue, &evt, pdMS_TO_TICKS(1000)) == pdTRUE) {
            s_last_activity_us = esp_timer_get_time();
            switch (evt.type) {
                case INPUT_EVENT_ROTARY_UP:
                    s_page = (demo_page_t)((s_page + DEMO_PAGE_COUNT - 1) % DEMO_PAGE_COUNT);
                    render_current_page(true);
                    break;
                case INPUT_EVENT_ROTARY_DOWN:
                    s_page = (demo_page_t)((s_page + 1) % DEMO_PAGE_COUNT);
                    render_current_page(true);
                    break;
                case INPUT_EVENT_ROTARY_PUSH_TAP:
                case INPUT_EVENT_ROTARY_PUSH_LONG: {
                    epd_rotation_t cur = epd_gfx_get_rotation();
                    epd_gfx_set_rotation(cur == EPD_ROT_LANDSCAPE_90 ? EPD_ROT_PORTRAIT_0 : EPD_ROT_LANDSCAPE_90);
                    render_current_page(false);
                    break;
                }
                case INPUT_EVENT_BOOT_TAP:
                    render_current_page(false);
                    break;
                case INPUT_EVENT_POWER_STATUS_CHANGED:
                    draw_status_bar(NULL);
                    epd_3in97_display_frame(s_fb, true);
                    break;
                case INPUT_EVENT_PWR_TAP:
                case INPUT_EVENT_PWR_HOLD_5S:
                    enter_deep_sleep();
                    break;
                default:
                    break;
            }
        } else {
            int64_t idle_ms = (esp_timer_get_time() - s_last_activity_us) / 1000LL;
            if (idle_ms >= IDLE_SLEEP_TIMEOUT_MS) {
                enter_deep_sleep();
            }
        }
    }
}
