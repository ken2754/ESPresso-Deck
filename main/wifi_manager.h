#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#ifndef DECK_HOST_TEST
#include "esp_err.h"
#else
#ifndef ESP_OK
typedef int esp_err_t;
#define ESP_OK                  0
#define ESP_FAIL               -1
#define ESP_ERR_NO_MEM          0x101
#define ESP_ERR_INVALID_ARG     0x102
#define ESP_ERR_INVALID_STATE   0x103
#define ESP_ERR_NOT_FOUND       0x105
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_MAX_CREDENTIALS 5

typedef struct {
    char ssid[33];
    char password[65];
} wifi_credential_t;

typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
    int8_t rssi;
} wifi_scan_ap_t;

typedef struct {
    int cred_idx;
    int8_t rssi;
    uint8_t channel;
    uint8_t bssid[6];
} wifi_matched_ap_t;

/**
 * @brief Match visible scanned APs against up to WIFI_MAX_CREDENTIALS saved entries,
 *        keeping the strongest-RSSI BSSID/channel for each registered SSID,
 *        and sort the result in descending RSSI order.
 */
int wifi_manager_select_strongest_aps(const wifi_credential_t *creds,
                                      int cred_count,
                                      const wifi_scan_ap_t *scanned,
                                      int scanned_count,
                                      wifi_matched_ap_t *out_matched,
                                      int max_matched);

#ifndef DECK_HOST_TEST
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
#endif

#ifdef __cplusplus
}
#endif

#endif // WIFI_MANAGER_H
