#ifndef WIFI_PORTAL_H
#define WIFI_PORTAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GEMINI_DEFAULT_MODEL "gemini-3.8-flash"

/**
 * @brief Start SoftAP ("ESPresso-Deck-Setup", 192.168.4.1) + HTTP configuration portal
 *        for up to timeout_sec seconds. Saves to NVS and restarts on form submission.
 */
esp_err_t wifi_portal_start(int timeout_sec);
bool wifi_portal_is_active(void);

esp_err_t get_timezone(char *buf, size_t max_len);
esp_err_t set_timezone(const char *tz);

esp_err_t get_sleep_timeout_min(int *timeout_min);
esp_err_t set_sleep_timeout_min(int timeout_min);

esp_err_t get_gemini_api_key(char *buf, size_t max_len);
esp_err_t set_gemini_api_key(const char *key_str);

esp_err_t get_gemini_model(char *buf, size_t max_len);
esp_err_t set_gemini_model(const char *model_str);

bool has_google_token_json(void);
esp_err_t get_google_token_json(char *buf, size_t max_len);
esp_err_t set_google_token_json(const char *json_str);

esp_err_t get_gdrive_folder(char *buf, size_t max_len);
esp_err_t set_gdrive_folder(const char *folder_str);

esp_err_t get_task_list_name(char *buf, size_t max_len);
esp_err_t set_task_list_name(const char *name_str);

esp_err_t get_cal_name(char *buf, size_t max_len);
esp_err_t set_cal_name(const char *name_str);

#ifdef __cplusplus
}
#endif

#endif // WIFI_PORTAL_H
