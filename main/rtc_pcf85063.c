#include "sdkconfig.h"
#include "rtc_pcf85063.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_sntp.h"
#include "ff.h"

static const char *TAG = "RTC_PCF85063";

#define REG_CONTROL_1   0x00
#define REG_SECONDS     0x04

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;
static i2c_master_dev_handle_t s_rtc_dev = NULL;

static time_t custom_timegm(const struct tm *tm)
{
    static const int days_before_month[] = {
        0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
    };
    int year = tm->tm_year + 1900;
    int month = tm->tm_mon;
    if (month < 0 || month > 11) return (time_t)-1;

    int y = year - 1;
    int leap_days = (y / 4 - 1970 / 4) - (y / 100 - 1970 / 100) + (y / 400 - 1970 / 400);
    long days = (long)(year - 1970) * 365 + leap_days + days_before_month[month];
    bool is_leap = ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0));
    if (month > 1 && is_leap) {
        days++;
    }
    days += (tm->tm_mday - 1);

    long seconds = days * 86400L + tm->tm_hour * 3600L + tm->tm_min * 60L + tm->tm_sec;
    return (time_t)seconds;
}

static uint8_t bcd_to_dec(uint8_t val) { return (uint8_t)(((val >> 4) * 10) + (val & 0x0F)); }
static uint8_t dec_to_bcd(uint8_t val) { return (uint8_t)(((val / 10) << 4) | (val % 10)); }

static esp_err_t rtc_read_regs(uint8_t reg, uint8_t *data, size_t len)
{
    if (!s_rtc_dev) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_FAIL;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        err = i2c_master_transmit_receive(s_rtc_dev, &reg, 1, data, len, 100);
        xSemaphoreGive(s_i2c_mutex);
    }
    return err;
}

static esp_err_t rtc_write_regs(uint8_t reg, const uint8_t *data, size_t len)
{
    if (!s_rtc_dev) return ESP_ERR_INVALID_STATE;
    uint8_t buf[16];
    if (len + 1 > sizeof(buf)) return ESP_ERR_INVALID_ARG;
    buf[0] = reg;
    memcpy(&buf[1], data, len);
    esp_err_t err = ESP_FAIL;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        err = i2c_master_transmit(s_rtc_dev, buf, len + 1, 100);
        xSemaphoreGive(s_i2c_mutex);
    }
    return err;
}

esp_err_t rtc_pcf85063_init(i2c_master_bus_handle_t bus, SemaphoreHandle_t mutex)
{
    s_i2c_bus = bus;
    s_i2c_mutex = mutex;

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PCF85063_I2C_ADDR,
        .scl_speed_hz = 100000,
    };

    esp_err_t err = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_rtc_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add PCF85063: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t ctrl1 = 0x00;
    err = rtc_write_regs(REG_CONTROL_1, &ctrl1, 1);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init PCF85063: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "PCF85063 RTC initialized.");
    return ESP_OK;
}

esp_err_t rtc_pcf85063_get_time(struct tm *timeinfo)
{
    if (!timeinfo) return ESP_ERR_INVALID_ARG;
    uint8_t buf[7];
    esp_err_t err = rtc_read_regs(REG_SECONDS, buf, sizeof(buf));
    if (err != ESP_OK) return err;

    timeinfo->tm_sec = bcd_to_dec(buf[0] & 0x7F);
    timeinfo->tm_min = bcd_to_dec(buf[1] & 0x7F);
    timeinfo->tm_hour = bcd_to_dec(buf[2] & 0x3F);
    timeinfo->tm_mday = bcd_to_dec(buf[3] & 0x3F);
    timeinfo->tm_wday = bcd_to_dec(buf[4] & 0x07);
    timeinfo->tm_mon = bcd_to_dec(buf[5] & 0x1F) - 1;
    timeinfo->tm_year = bcd_to_dec(buf[6]) + 2000 - 1900;
    timeinfo->tm_isdst = -1;
    return ESP_OK;
}

esp_err_t rtc_pcf85063_set_time(const struct tm *timeinfo)
{
    if (!timeinfo) return ESP_ERR_INVALID_ARG;
    uint8_t buf[7];
    buf[0] = dec_to_bcd((uint8_t)timeinfo->tm_sec) & 0x7F;
    buf[1] = dec_to_bcd((uint8_t)timeinfo->tm_min) & 0x7F;
    buf[2] = dec_to_bcd((uint8_t)timeinfo->tm_hour) & 0x3F;
    buf[3] = dec_to_bcd((uint8_t)timeinfo->tm_mday) & 0x3F;
    buf[4] = dec_to_bcd((uint8_t)timeinfo->tm_wday) & 0x07;
    buf[5] = dec_to_bcd((uint8_t)(timeinfo->tm_mon + 1)) & 0x1F;
    buf[6] = dec_to_bcd((uint8_t)((timeinfo->tm_year + 1900) % 100));
    return rtc_write_regs(REG_SECONDS, buf, sizeof(buf));
}

void rtc_sync_system_time(void)
{
    if (getenv("TZ") == NULL) {
        setenv("TZ", "JST-9", 1);
    }
    tzset();

    struct tm tm;
    if (rtc_pcf85063_get_time(&tm) == ESP_OK) {
        time_t t = custom_timegm(&tm);
        if (t != (time_t)-1 && tm.tm_year >= (2000 - 1900)) {
            struct timeval tv = {.tv_sec = t, .tv_usec = 0};
            if (settimeofday(&tv, NULL) == 0) {
                ESP_LOGI(TAG, "System time synced from RTC (UTC): %04d-%02d-%02d %02d:%02d:%02d",
                         tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                         tm.tm_hour, tm.tm_min, tm.tm_sec);
                return;
            }
        }
    }
    ESP_LOGW(TAG, "RTC time invalid or unavailable.");
}

static void sntp_sync_notification_cb(struct timeval *tv)
{
    (void)tv;
    time_t now;
    struct tm timeinfo;
    time(&now);
    gmtime_r(&now, &timeinfo);
    if (rtc_pcf85063_set_time(&timeinfo) == ESP_OK) {
        ESP_LOGI(TAG, "RTC updated from SNTP (UTC): %04d-%02d-%02d %02d:%02d:%02d",
                 timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
                 timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    }
}

void sntp_sync_init(void)
{
    static bool s_sntp_initialized = false;
    if (s_sntp_initialized) return;

    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.nict.jp");
    esp_sntp_setservername(1, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(sntp_sync_notification_cb);
    esp_sntp_init();
    s_sntp_initialized = true;
}

#if defined(CONFIG_FATFS_TIME_INPUT_CUSTOM)
uint32_t get_fattime(void)
{
    time_t now;
    time(&now);
    struct tm tm;

    if (now >= 946684800) {
        gmtime_r(&now, &tm);
    } else if (rtc_pcf85063_get_time(&tm) != ESP_OK) {
        return ((uint32_t)(1980 - 1980) << 25) | (1U << 21) | (1U << 16);
    }

    int year = tm.tm_year + 1900;
    if (year < 1980) year = 1980;

    return ((uint32_t)(year - 1980) << 25)
         | ((uint32_t)(tm.tm_mon + 1) << 21)
         | ((uint32_t)(tm.tm_mday) << 16)
         | ((uint32_t)(tm.tm_hour) << 11)
         | ((uint32_t)(tm.tm_min) << 5)
         | ((uint32_t)(tm.tm_sec >> 1));
}
#endif
