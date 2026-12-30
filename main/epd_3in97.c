#include <string.h>
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "board_pins.h"
#include "epd_3in97.h"

#define CHECK_ERR(x) do { \
    esp_err_t __err = (x); \
    if (__err != ESP_OK) return __err; \
} while (0)

static const char *TAG = "EPD_3IN97";

static SemaphoreHandle_t s_epd_mutex = NULL;
static spi_device_handle_t s_spi = NULL;
static bool s_spi_initialized = false;
static bool s_epd_is_sleeping = false;
static int s_refresh_count = 0;
static int s_full_refresh_interval = EPD_DEFAULT_FULL_REFRESH_INTERVAL;

// SSD1677 Commands
#define SSD1677_CMD_DEEP_SLEEP           0x10
#define SSD1677_CMD_SW_RESET             0x12
#define SSD1677_CMD_MASTER_ACTIVATION    0x20
#define SSD1677_CMD_DISPLAY_UPDATE_CTRL2 0x22
#define SSD1677_CMD_WRITE_RAM_BW         0x24 // Current RAM
#define SSD1677_CMD_WRITE_RAM_RED        0x26 // Previous RAM (for Mode 2 differential)
#define SSD1677_CMD_BORDER_WAVEFORM      0x3C
#define SSD1677_CMD_SET_RAM_X_COUNT      0x4E
#define SSD1677_CMD_SET_RAM_Y_COUNT      0x4F

static esp_err_t epd_wait_busy(void)
{
    // Short settle wait so SSD1677 asserts BUSY high
    vTaskDelay(pdMS_TO_TICKS(10));

    const uint32_t timeout_ms = 8000;
    uint32_t start_time = xTaskGetTickCount() * portTICK_PERIOD_MS;
    uint32_t last_log_time = start_time;

    while (gpio_get_level(EPD_BUSY_GPIO) == 1) {
        vTaskDelay(pdMS_TO_TICKS(5));
        uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if (now - last_log_time >= 1000) {
            ESP_LOGD(TAG, "EPD busy... elapsed: %lu ms", (unsigned long)(now - start_time));
            last_log_time = now;
        }
        if ((now - start_time) > timeout_ms) {
            ESP_LOGE(TAG, "EPD busy timeout! Pin level = %d", gpio_get_level(EPD_BUSY_GPIO));
            return ESP_ERR_TIMEOUT;
        }
    }
    return ESP_OK;
}

static esp_err_t epd_write_command(uint8_t command)
{
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 8;
    t.tx_buffer = &command;

    gpio_set_level(EPD_DC_GPIO, 0);
    gpio_set_level(EPD_CS_GPIO, 0);
    esp_err_t ret = spi_device_polling_transmit(s_spi, &t);
    gpio_set_level(EPD_CS_GPIO, 1);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to send command 0x%02X: %s", command, esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t epd_write_data(const uint8_t *data, size_t len)
{
    if (len == 0) return ESP_OK;
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len * 8;
    t.tx_buffer = data;

    gpio_set_level(EPD_DC_GPIO, 1);
    gpio_set_level(EPD_CS_GPIO, 0);
    esp_err_t ret = spi_device_polling_transmit(s_spi, &t);
    gpio_set_level(EPD_CS_GPIO, 1);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to send %zu bytes of data: %s", len, esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t epd_reset_ram_origin(void)
{
    CHECK_ERR(epd_write_command(SSD1677_CMD_SET_RAM_X_COUNT));
    CHECK_ERR(epd_write_data((const uint8_t[]){0x00, 0x00}, 2));
    CHECK_ERR(epd_write_command(SSD1677_CMD_SET_RAM_Y_COUNT));
    CHECK_ERR(epd_write_data((const uint8_t[]){0x00, 0x00}, 2));
    return ESP_OK;
}

static esp_err_t epd_write_full_ram(uint8_t ram_cmd, const uint8_t *buffer)
{
    const size_t chunk_size = 4096;
    const size_t total_len = EPD_3IN97_FRAME_BUFFER_SIZE;

    CHECK_ERR(epd_reset_ram_origin());
    CHECK_ERR(epd_write_command(ram_cmd));
    for (size_t i = 0; i < total_len; i += chunk_size) {
        size_t len = (total_len - i > chunk_size) ? chunk_size : (total_len - i);
        CHECK_ERR(epd_write_data(buffer + i, len));
    }
    return ESP_OK;
}

static void epd_reset(void)
{
    gpio_set_level(EPD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(EPD_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(EPD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
}

static esp_err_t epd_setup_panel(void)
{
    epd_reset();
    CHECK_ERR(epd_wait_busy());

    // Software Reset loads OTP waveform & native 800x480 mapping
    CHECK_ERR(epd_write_command(SSD1677_CMD_SW_RESET));
    CHECK_ERR(epd_wait_busy());

    s_epd_is_sleeping = false;
    ESP_LOGI(TAG, "EPD setup complete.");
    return ESP_OK;
}

esp_err_t epd_3in97_init(void)
{
    if (s_epd_mutex == NULL) {
        s_epd_mutex = xSemaphoreCreateMutex();
        if (s_epd_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (xSemaphoreTake(s_epd_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    gpio_config_t out_conf = {
        .pin_bit_mask = (1ULL << EPD_CS_GPIO) | (1ULL << EPD_DC_GPIO) | (1ULL << EPD_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out_conf);
    gpio_set_level(EPD_CS_GPIO, 1);
    gpio_set_level(EPD_RST_GPIO, 1);

    gpio_config_t in_conf = {
        .pin_bit_mask = (1ULL << EPD_BUSY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in_conf);

    esp_err_t ret = ESP_OK;
    if (!s_spi_initialized) {
        spi_bus_config_t buscfg = {
            .mosi_io_num = EPD_DIN_MOSI_GPIO,
            .miso_io_num = -1,
            .sclk_io_num = EPD_SCK_GPIO,
            .quadwp_io_num = -1,
            .quadhd_io_num = -1,
            .max_transfer_sz = EPD_3IN97_FRAME_BUFFER_SIZE + 8,
        };
        ret = spi_bus_initialize(EPD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize SPI bus: %s", esp_err_to_name(ret));
            xSemaphoreGive(s_epd_mutex);
            return ret;
        }

        spi_device_interface_config_t devcfg = {
            .mode = 0,
            .clock_speed_hz = 16 * 1000 * 1000, // 16 MHz -> ~24ms full 48KB transfer
            .spics_io_num = -1,
            .queue_size = 7,
        };
        ret = spi_bus_add_device(EPD_SPI_HOST, &devcfg, &s_spi);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to add EPD SPI device: %s", esp_err_to_name(ret));
            spi_bus_free(EPD_SPI_HOST);
            xSemaphoreGive(s_epd_mutex);
            return ret;
        }
        s_spi_initialized = true;
    }

    ret = epd_setup_panel();
    xSemaphoreGive(s_epd_mutex);
    return ret;
}

void epd_3in97_sleep(void)
{
    if (!s_spi_initialized || s_spi == NULL) return;

    if (s_epd_mutex) xSemaphoreTake(s_epd_mutex, portMAX_DELAY);
    if (!s_epd_is_sleeping && s_spi != NULL) {
        ESP_LOGI(TAG, "EPD entering deep sleep...");
        epd_write_command(SSD1677_CMD_DEEP_SLEEP);
        epd_write_data((const uint8_t[]){0x01}, 1);
        s_epd_is_sleeping = true;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (s_epd_mutex) xSemaphoreGive(s_epd_mutex);
}

void epd_3in97_power_down(void)
{
    if (!s_spi_initialized && s_spi == NULL) return;

    epd_3in97_sleep();

    if (s_epd_mutex) xSemaphoreTake(s_epd_mutex, portMAX_DELAY);
    if (s_spi != NULL) {
        spi_bus_remove_device(s_spi);
        s_spi = NULL;
    }
    if (s_spi_initialized) {
        spi_bus_free(EPD_SPI_HOST);
        s_spi_initialized = false;
    }

    // Low-leakage high-Z without pulsing RST LOW
    gpio_config_t sleep_conf = {
        .pin_bit_mask = (1ULL << EPD_CS_GPIO) |
                        (1ULL << EPD_DC_GPIO) |
                        (1ULL << EPD_SCK_GPIO) |
                        (1ULL << EPD_DIN_MOSI_GPIO) |
                        (1ULL << EPD_BUSY_GPIO) |
                        (1ULL << EPD_RST_GPIO),
        .mode = GPIO_MODE_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&sleep_conf);
    if (s_epd_mutex) xSemaphoreGive(s_epd_mutex);
    ESP_LOGI(TAG, "EPD powered down and SPI2 freed.");
}

void epd_3in97_wakeup(void)
{
    if (s_epd_mutex) xSemaphoreTake(s_epd_mutex, portMAX_DELAY);
    esp_err_t err = epd_setup_panel();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "EPD wakeup failed: %s", esp_err_to_name(err));
    }
    if (s_epd_mutex) xSemaphoreGive(s_epd_mutex);
}

void epd_3in97_reset_refresh_count(void)
{
    if (s_epd_mutex) xSemaphoreTake(s_epd_mutex, portMAX_DELAY);
    s_refresh_count = 0;
    if (s_epd_mutex) xSemaphoreGive(s_epd_mutex);
}

void epd_3in97_set_full_refresh_interval(int interval)
{
    if (interval < 1) interval = 1;
    if (s_epd_mutex) xSemaphoreTake(s_epd_mutex, portMAX_DELAY);
    s_full_refresh_interval = interval;
    if (s_epd_mutex) xSemaphoreGive(s_epd_mutex);
}

int epd_3in97_get_refresh_count(void)
{
    return s_refresh_count;
}

void epd_3in97_clear(uint8_t color, uint8_t *frame_buffer)
{
    if (!frame_buffer) return;
    // 1bpp polarity: 1 = White (0xFF), 0 = Black (0x00)
    uint8_t fill_byte = (color == EPD_COLOR_BLACK) ? 0x00 : 0xFF;
    memset(frame_buffer, fill_byte, EPD_3IN97_FRAME_BUFFER_SIZE);
    epd_3in97_display_frame(frame_buffer, false);
}

static esp_err_t epd_3in97_display_frame_unlocked(const uint8_t *buffer, bool is_partial, bool increment_count)
{
    if (s_epd_is_sleeping) {
        CHECK_ERR(epd_setup_panel());
    }

    bool is_full = (!is_partial) ||
                   (increment_count && s_full_refresh_interval > 0 && s_refresh_count >= s_full_refresh_interval);

    if (is_full) {
        ESP_LOGI(TAG, "EPD Full Refresh (prev_count=%d -> 0)", s_refresh_count);
        s_refresh_count = 0;
        CHECK_ERR(epd_write_command(SSD1677_CMD_SW_RESET));
        CHECK_ERR(epd_wait_busy());

        CHECK_ERR(epd_write_full_ram(SSD1677_CMD_WRITE_RAM_BW, buffer));
        CHECK_ERR(epd_write_full_ram(SSD1677_CMD_WRITE_RAM_RED, buffer));

        CHECK_ERR(epd_write_command(SSD1677_CMD_DISPLAY_UPDATE_CTRL2));
        CHECK_ERR(epd_write_data((const uint8_t[]){0xF7}, 1)); // Full Refresh (Mode 1)
        CHECK_ERR(epd_write_command(SSD1677_CMD_MASTER_ACTIVATION));
        CHECK_ERR(epd_wait_busy());
    } else {
        if (increment_count) {
            s_refresh_count++;
        }
        ESP_LOGD(TAG, "EPD Partial Refresh (count=%d/%d)", s_refresh_count, s_full_refresh_interval);

        // Prevent border flicker during partial refresh
        CHECK_ERR(epd_write_command(SSD1677_CMD_BORDER_WAVEFORM));
        CHECK_ERR(epd_write_data((const uint8_t[]){0x80}, 1));

        CHECK_ERR(epd_write_full_ram(SSD1677_CMD_WRITE_RAM_BW, buffer));

        CHECK_ERR(epd_write_command(SSD1677_CMD_DISPLAY_UPDATE_CTRL2));
        CHECK_ERR(epd_write_data((const uint8_t[]){0xFF}, 1)); // Partial Refresh (Mode 2)
        CHECK_ERR(epd_write_command(SSD1677_CMD_MASTER_ACTIVATION));
        CHECK_ERR(epd_wait_busy());

        // Sync Previous RAM (0x26) for next differential partial update
        CHECK_ERR(epd_write_full_ram(SSD1677_CMD_WRITE_RAM_RED, buffer));
    }

    s_epd_is_sleeping = false;
    return ESP_OK;
}

esp_err_t epd_3in97_display_frame_ex(const uint8_t *buffer, bool is_partial, bool increment_count)
{
    if (!buffer) return ESP_ERR_INVALID_ARG;
    if (s_epd_mutex && xSemaphoreTake(s_epd_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t ret = epd_3in97_display_frame_unlocked(buffer, is_partial, increment_count);
    if (s_epd_mutex) xSemaphoreGive(s_epd_mutex);
    return ret;
}

esp_err_t epd_3in97_display_frame(const uint8_t *buffer, bool is_partial)
{
    return epd_3in97_display_frame_ex(buffer, is_partial, true);
}
