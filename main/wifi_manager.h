#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_MAX_CREDENTIALS 5

typedef struct {
    char ssid[33];
    char password[65];
} wifi_credential_t;

esp_err_t wifi_manager_init(void);
esp_err_t wifi_manager_load_credentials_from_nvs(void);
esp_err_t wifi_manager_save_credentials_to_nvs(void);
esp_err_t wifi_manager_add_credential(const char *ssid, const char *password);
esp_err_t wifi_manager_delete_credential(int index);
esp_err_t wifi_manager_set_all_credentials(const wifi_credential_t *creds, int count);
int wifi_manager_get_credentials(const wifi_credential_t **out_creds);
esp_err_t wifi_manager_connect(uint32_t timeout_ms);
bool wifi_manager_connect_strongest(int timeout_ms);
esp_err_t wifi_manager_disconnect(void);
void wifi_manager_deinit(void);
bool wifi_manager_is_connected(void);

#ifdef __cplusplus
}
#endif

#endif // WIFI_MANAGER_H
