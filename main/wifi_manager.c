#include "wifi_manager.h"

#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "WIFI_MGR";

#define WIFI_CONNECTED_BIT    BIT0
#define WIFI_FAIL_BIT         BIT1
#define WIFI_DISCONNECTED_BIT BIT2
#define MAX_RETRY_PER_SSID    2
#define NVS_NAMESPACE         "wifi_store"
#define NVS_KEY_CREDS         "creds_blob"
#define NVS_KEY_FAST_CONN     "fast_conn"

typedef struct {
    int count;
    wifi_credential_t list[WIFI_MAX_CREDENTIALS];
} wifi_nvs_storage_t;

typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t valid;
} wifi_fast_conn_info_t;

static EventGroupHandle_t s_wifi_event_group = NULL;
static esp_netif_t *s_sta_netif = NULL;
static esp_event_handler_instance_t s_wifi_evt_instance = NULL;
static esp_event_handler_instance_t s_ip_evt_instance = NULL;
static bool s_is_initialized = false;
static bool s_is_connected = false;
static bool s_disconnect_requested = false;
static bool s_candidate_active = false;
static int s_retry_count = 0;

static wifi_credential_t s_credentials[WIFI_MAX_CREDENTIALS];
static int s_num_credentials = 0;
static wifi_fast_conn_info_t s_fast_conn = {0};

static void load_fast_conn_from_nvs(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        size_t size = sizeof(s_fast_conn);
        if (nvs_get_blob(handle, NVS_KEY_FAST_CONN, &s_fast_conn, &size) != ESP_OK || !s_fast_conn.valid) {
            memset(&s_fast_conn, 0, sizeof(s_fast_conn));
        }
        nvs_close(handle);
    }
}

static void save_fast_conn_to_nvs(const char *ssid, uint8_t channel, const uint8_t *bssid)
{
    if (!ssid || !bssid || channel == 0) return;
    if (s_fast_conn.valid && strcmp(s_fast_conn.ssid, ssid) == 0 &&
        s_fast_conn.channel == channel && memcmp(s_fast_conn.bssid, bssid, 6) == 0) {
        return;
    }
    memset(&s_fast_conn, 0, sizeof(s_fast_conn));
    strncpy(s_fast_conn.ssid, ssid, sizeof(s_fast_conn.ssid) - 1);
    s_fast_conn.channel = channel;
    memcpy(s_fast_conn.bssid, bssid, 6);
    s_fast_conn.valid = 1;

    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_blob(handle, NVS_KEY_FAST_CONN, &s_fast_conn, sizeof(s_fast_conn));
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void disconnect_and_wait(void)
{
    s_candidate_active = false;
    xEventGroupClearBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT);
    if (esp_wifi_disconnect() == ESP_OK) {
        xEventGroupWaitBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(1000));
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        s_is_connected = false;
        if (s_disconnect_requested || !s_candidate_active) {
            xEventGroupSetBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT);
            return;
        }
        if (s_retry_count < MAX_RETRY_PER_SSID) {
            s_retry_count++;
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT | WIFI_DISCONNECTED_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Connected! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;
        s_is_connected = true;
        s_candidate_active = false;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            save_fast_conn_to_nvs((char *)ap_info.ssid, ap_info.primary, ap_info.bssid);
        }
    }
}

esp_err_t wifi_manager_load_credentials_from_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        s_num_credentials = 0;
        return ESP_OK;
    }

    wifi_nvs_storage_t storage;
    size_t required_size = sizeof(storage);
    err = nvs_get_blob(handle, NVS_KEY_CREDS, &storage, &required_size);
    nvs_close(handle);

    if (err == ESP_OK && storage.count >= 0 && storage.count <= WIFI_MAX_CREDENTIALS) {
        s_num_credentials = storage.count;
        memcpy(s_credentials, storage.list, sizeof(wifi_credential_t) * s_num_credentials);
    } else {
        s_num_credentials = 0;
    }
    return ESP_OK;
}

esp_err_t wifi_manager_save_credentials_to_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;

    wifi_nvs_storage_t storage;
    memset(&storage, 0, sizeof(storage));
    storage.count = s_num_credentials;
    memcpy(storage.list, s_credentials, sizeof(wifi_credential_t) * s_num_credentials);

    err = nvs_set_blob(handle, NVS_KEY_CREDS, &storage, sizeof(storage));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t wifi_manager_delete_credential(int index)
{
    if (index < 0 || index >= s_num_credentials) return ESP_ERR_INVALID_ARG;
    for (int i = index; i < s_num_credentials - 1; i++) {
        s_credentials[i] = s_credentials[i + 1];
    }
    memset(&s_credentials[s_num_credentials - 1], 0, sizeof(wifi_credential_t));
    s_num_credentials--;
    return wifi_manager_save_credentials_to_nvs();
}

int wifi_manager_get_credentials(const wifi_credential_t **out_creds)
{
    if (out_creds) *out_creds = s_credentials;
    return s_num_credentials;
}

esp_err_t wifi_manager_set_all_credentials(const wifi_credential_t *creds, int count)
{
    if (count < 0 || count > WIFI_MAX_CREDENTIALS) return ESP_ERR_INVALID_ARG;
    memset(s_credentials, 0, sizeof(s_credentials));
    if (count > 0 && creds) {
        memcpy(s_credentials, creds, sizeof(wifi_credential_t) * count);
    }
    s_num_credentials = count;
    return wifi_manager_save_credentials_to_nvs();
}

esp_err_t wifi_manager_init(void)
{
    if (s_is_initialized) return ESP_OK;

    wifi_manager_load_credentials_from_nvs();
    load_fast_conn_from_nvs();

    s_wifi_event_group = xEventGroupCreate();
    if (!s_wifi_event_group) return ESP_ERR_NO_MEM;

    esp_netif_init();
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        return loop_err;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, &s_wifi_evt_instance));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, &s_ip_evt_instance));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    s_is_initialized = true;
    ESP_LOGI(TAG, "Wi-Fi manager initialized.");
    return ESP_OK;
}

esp_err_t wifi_manager_add_credential(const char *ssid, const char *password)
{
    if (!ssid || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < s_num_credentials; i++) {
        if (strcmp(s_credentials[i].ssid, ssid) == 0) {
            strncpy(s_credentials[i].password, password ? password : "", sizeof(s_credentials[i].password) - 1);
            s_credentials[i].password[sizeof(s_credentials[i].password) - 1] = '\0';
            return wifi_manager_save_credentials_to_nvs();
        }
    }
    if (s_num_credentials >= WIFI_MAX_CREDENTIALS) return ESP_ERR_NO_MEM;
    strncpy(s_credentials[s_num_credentials].ssid, ssid, sizeof(s_credentials[s_num_credentials].ssid) - 1);
    strncpy(s_credentials[s_num_credentials].password, password ? password : "", sizeof(s_credentials[s_num_credentials].password) - 1);
    s_num_credentials++;
    return wifi_manager_save_credentials_to_nvs();
}

typedef struct {
    int cred_idx;
    int8_t rssi;
} matched_candidate_t;

static esp_err_t connect_to_candidate(int idx, uint32_t timeout_ms, bool use_fast, uint8_t fast_ch, const uint8_t *fast_bssid)
{
    if (idx < 0 || idx >= s_num_credentials) return ESP_ERR_INVALID_ARG;
    disconnect_and_wait();

    wifi_config_t wifi_config;
    memset(&wifi_config, 0, sizeof(wifi_config));
    strncpy((char *)wifi_config.sta.ssid, s_credentials[idx].ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, s_credentials[idx].password, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = (s_credentials[idx].password[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi_config.sta.scan_method = WIFI_FAST_SCAN;

    if (use_fast && fast_ch > 0 && fast_bssid) {
        wifi_config.sta.channel = fast_ch;
        wifi_config.sta.bssid_set = 1;
        memcpy(wifi_config.sta.bssid, fast_bssid, 6);
    }

    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT | WIFI_DISCONNECTED_BIT);
    s_retry_count = 0;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) return err;

    s_candidate_active = true;
    err = esp_wifi_connect();
    if (err != ESP_OK) {
        s_candidate_active = false;
        disconnect_and_wait();
        return err;
    }

    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));

    if (bits & WIFI_CONNECTED_BIT) {
        s_candidate_active = false;
        return ESP_OK;
    }
    disconnect_and_wait();
    return (bits & WIFI_FAIL_BIT) ? ESP_FAIL : ESP_ERR_TIMEOUT;
}

static esp_err_t wifi_manager_connect_internal(uint32_t timeout_ms, bool allow_fast_connect)
{
    if (!s_is_initialized) {
        esp_err_t init_err = wifi_manager_init();
        if (init_err != ESP_OK) return init_err;
    }
    if (s_num_credentials == 0) {
        ESP_LOGW(TAG, "No Wi-Fi credentials configured.");
        return ESP_ERR_NOT_FOUND;
    }
    if (s_is_connected) return ESP_OK;

    s_disconnect_requested = false;
    esp_err_t err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    if (allow_fast_connect && s_fast_conn.valid) {
        int fast_idx = -1;
        for (int i = 0; i < s_num_credentials; i++) {
            if (strcmp(s_credentials[i].ssid, s_fast_conn.ssid) == 0) {
                fast_idx = i;
                break;
            }
        }
        if (fast_idx >= 0) {
            uint32_t fast_tmo = (timeout_ms < 3500) ? timeout_ms : 3500;
            if (connect_to_candidate(fast_idx, fast_tmo, true, s_fast_conn.channel, s_fast_conn.bssid) == ESP_OK) {
                return ESP_OK;
            }
            s_fast_conn.valid = 0;
        }
    }

    uint16_t ap_count = 0;
    if (esp_wifi_scan_start(NULL, true) != ESP_OK) {
        wifi_manager_disconnect();
        return ESP_FAIL;
    }
    esp_wifi_scan_get_ap_num(&ap_count);
    if (ap_count == 0) {
        wifi_manager_disconnect();
        return ESP_FAIL;
    }

    wifi_ap_record_t *ap_records = (wifi_ap_record_t *)malloc(sizeof(wifi_ap_record_t) * ap_count);
    if (!ap_records) {
        wifi_manager_disconnect();
        return ESP_ERR_NO_MEM;
    }
    esp_wifi_scan_get_ap_records(&ap_count, ap_records);

    matched_candidate_t matched[WIFI_MAX_CREDENTIALS];
    int matched_count = 0;
    for (int c = 0; c < s_num_credentials; c++) {
        int best_rssi = -128;
        bool found = false;
        for (uint16_t a = 0; a < ap_count; a++) {
            if (strcmp((char *)ap_records[a].ssid, s_credentials[c].ssid) == 0) {
                if (!found || ap_records[a].rssi > best_rssi) {
                    best_rssi = ap_records[a].rssi;
                    found = true;
                }
            }
        }
        if (found) {
            matched[matched_count].cred_idx = c;
            matched[matched_count].rssi = (int8_t)best_rssi;
            matched_count++;
        }
    }
    free(ap_records);

    if (matched_count == 0) {
        wifi_manager_disconnect();
        return ESP_FAIL;
    }

    for (int i = 0; i < matched_count - 1; i++) {
        for (int j = i + 1; j < matched_count; j++) {
            if (matched[j].rssi > matched[i].rssi) {
                matched_candidate_t tmp = matched[i];
                matched[i] = matched[j];
                matched[j] = tmp;
            }
        }
    }

    for (int m = 0; m < matched_count; m++) {
        if (connect_to_candidate(matched[m].cred_idx, timeout_ms, false, 0, NULL) == ESP_OK) {
            return ESP_OK;
        }
    }

    wifi_manager_disconnect();
    return ESP_FAIL;
}

esp_err_t wifi_manager_connect(uint32_t timeout_ms)
{
    return wifi_manager_connect_internal(timeout_ms, true);
}

bool wifi_manager_connect_strongest(int timeout_ms)
{
    uint32_t tmo = (timeout_ms > 0) ? (uint32_t)timeout_ms : 6000;
    return (wifi_manager_connect_internal(tmo, false) == ESP_OK);
}

esp_err_t wifi_manager_disconnect(void)
{
    if (!s_is_initialized) return ESP_OK;
    s_disconnect_requested = true;
    s_is_connected = false;
    disconnect_and_wait();
    esp_err_t err = esp_wifi_stop();
    ESP_LOGI(TAG, "Wi-Fi stopped for power saving.");
    return err;
}

void wifi_manager_deinit(void)
{
    if (!s_is_initialized) return;
    wifi_manager_disconnect();

    if (s_wifi_evt_instance) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifi_evt_instance);
        s_wifi_evt_instance = NULL;
    }
    if (s_ip_evt_instance) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, s_ip_evt_instance);
        s_ip_evt_instance = NULL;
    }

    esp_wifi_deinit();
    if (s_sta_netif) {
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    if (s_wifi_event_group) {
        vEventGroupDelete(s_wifi_event_group);
        s_wifi_event_group = NULL;
    }
    s_is_initialized = false;
    s_is_connected = false;
}

bool wifi_manager_is_connected(void)
{
    return s_is_connected;
}
