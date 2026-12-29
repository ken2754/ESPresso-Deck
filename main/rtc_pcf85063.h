#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PCF85063_I2C_ADDR 0x51

esp_err_t rtc_pcf85063_init(i2c_master_bus_handle_t bus, SemaphoreHandle_t mutex);
esp_err_t rtc_pcf85063_get_time(struct tm *timeinfo);
esp_err_t rtc_pcf85063_set_time(const struct tm *timeinfo);
void rtc_sync_system_time(void);
void sntp_sync_init(void);

#ifdef __cplusplus
}
#endif
