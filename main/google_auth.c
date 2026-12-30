#include "google_auth.h"
#include "wifi_portal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "google_auth";

#define GOOGLE_OAUTH_TOKEN_URL      "https://oauth2.googleapis.com/token"
#define GOOGLE_AUTH_EXPIRY_MARGIN_S 120
#define GOOGLE_AUTH_DEFAULT_EXP_S   3600
#define GOOGLE_AUTH_HTTP_TIMEOUT_MS 12000
#define GOOGLE_AUTH_RECV_BUF_SIZE   4096
#define GOOGLE_TOKEN_JSON_MAX_LEN   2048

static SemaphoreHandle_t s_auth_mutex = NULL;
static char s_client_id[256] = {0};
static char s_client_secret[256] = {0};
static char s_refresh_token[1024] = {0};
static char s_access_token[2048] = {0};
static int64_t s_expires_at_mono_s = 0;
static uint32_t s_cred_hash = 0;

static uint32_t fnv1a_str(uint32_t h, const char *s)
{
    if (!s) return h;
    while (*s) {
        h ^= (uint8_t)(*s++);
        h *= 16777619u;
    }
    h ^= 0xFFu;
    h *= 16777619u;
    return h;
}

static uint32_t compute_cred_hash(void)
{
    uint32_t h = 2166136261u;
    h = fnv1a_str(h, s_client_id);
    h = fnv1a_str(h, s_client_secret);
    h = fnv1a_str(h, s_refresh_token);
    return h;
}

static void url_encode(char *dst, size_t dst_len, const char *src)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t d = 0;
    if (!dst || dst_len == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    for (size_t s = 0; src[s] != '\0' && d + 4 < dst_len; s++) {
        unsigned char c = (unsigned char)src[s];
        if (isalnum((int)c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[d++] = (char)c;
        } else {
            dst[d++] = '%';
            dst[d++] = hex[c >> 4];
            dst[d++] = hex[c & 0x0F];
        }
    }
    dst[d] = '\0';
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} auth_http_buf_t;

static esp_err_t auth_http_event_handler(esp_http_client_event_t *evt)
{
    auth_http_buf_t *resp = (auth_http_buf_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp && resp->buf && evt->data_len > 0) {
        size_t avail = (resp->cap > resp->len + 1) ? (resp->cap - resp->len - 1) : 0;
        size_t copy_len = ((size_t)evt->data_len < avail) ? (size_t)evt->data_len : avail;
        if (copy_len > 0) {
            memcpy(resp->buf + resp->len, evt->data, copy_len);
            resp->len += copy_len;
            resp->buf[resp->len] = '\0';
        }
    }
    return ESP_OK;
}

static void copy_json_str(cJSON *obj, const char *key, char *dst, size_t dst_len)
{
    if (!obj || !key || !dst || dst_len == 0) return;
    cJSON *item = cJSON_GetObjectItem(obj, key);
    if (item && cJSON_IsString(item) && item->valuestring) {
        strncpy(dst, item->valuestring, dst_len - 1);
        dst[dst_len - 1] = '\0';
    }
}

static esp_err_t load_creds_from_nvs_locked(void)
{
    char *json_buf = (char *)calloc(1, GOOGLE_TOKEN_JSON_MAX_LEN);
    if (!json_buf) return ESP_ERR_NO_MEM;

    esp_err_t err = get_google_token_json(json_buf, GOOGLE_TOKEN_JSON_MAX_LEN);
    if (err != ESP_OK || json_buf[0] == '\0') {
        free(json_buf);
        return (err == ESP_OK) ? ESP_ERR_NOT_FOUND : err;
    }

    cJSON *root = cJSON_Parse(json_buf);
    free(json_buf);
    if (!root) return ESP_ERR_INVALID_RESPONSE;

    typedef struct {
        char new_cid[256];
        char new_csec[256];
        char new_rtok[1024];
        char new_atok[2048];
    } parsed_creds_t;

    parsed_creds_t *tmp = (parsed_creds_t *)calloc(1, sizeof(*tmp));
    if (!tmp) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }

    copy_json_str(root, "client_id", tmp->new_cid, sizeof(tmp->new_cid));
    copy_json_str(root, "client_secret", tmp->new_csec, sizeof(tmp->new_csec));
    copy_json_str(root, "refresh_token", tmp->new_rtok, sizeof(tmp->new_rtok));
    copy_json_str(root, "token", tmp->new_atok, sizeof(tmp->new_atok));
    if (tmp->new_atok[0] == '\0') copy_json_str(root, "access_token", tmp->new_atok, sizeof(tmp->new_atok));
    cJSON_Delete(root);

    if (tmp->new_rtok[0] == '\0' && tmp->new_atok[0] == '\0') {
        free(tmp);
        return ESP_ERR_INVALID_STATE;
    }

    strncpy(s_client_id, tmp->new_cid, sizeof(s_client_id) - 1);
    strncpy(s_client_secret, tmp->new_csec, sizeof(s_client_secret) - 1);
    strncpy(s_refresh_token, tmp->new_rtok, sizeof(s_refresh_token) - 1);

    uint32_t new_hash = compute_cred_hash();
    if (new_hash != s_cred_hash) {
        s_cred_hash = new_hash;
        s_access_token[0] = '\0';
        s_expires_at_mono_s = 0;
        if (tmp->new_atok[0] != '\0' && s_refresh_token[0] == '\0') {
            strncpy(s_access_token, tmp->new_atok, sizeof(s_access_token) - 1);
            s_expires_at_mono_s = (esp_timer_get_time() / 1000000LL) + 1800;
        }
    }
    free(tmp);
    return ESP_OK;
}

esp_err_t google_auth_init(void)
{
    if (!s_auth_mutex) {
        s_auth_mutex = xSemaphoreCreateMutex();
        if (!s_auth_mutex) return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t google_auth_reload_from_nvs(void)
{
    if (!s_auth_mutex && google_auth_init() != ESP_OK) return ESP_ERR_NO_MEM;
    if (xSemaphoreTake(s_auth_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = load_creds_from_nvs_locked();
    xSemaphoreGive(s_auth_mutex);
    return err;
}

bool google_auth_is_configured(void)
{
    return (s_refresh_token[0] != '\0' || s_access_token[0] != '\0' || has_google_token_json());
}

void google_auth_invalidate(void)
{
    if (s_auth_mutex && xSemaphoreTake(s_auth_mutex, pdMS_TO_TICKS(5000)) == pdTRUE) {
        s_access_token[0] = '\0';
        s_expires_at_mono_s = 0;
        xSemaphoreGive(s_auth_mutex);
    } else {
        s_access_token[0] = '\0';
        s_expires_at_mono_s = 0;
    }
}

esp_err_t google_auth_get_access_token(char *out_token, size_t out_len,
                                       char *out_err, size_t err_len)
{
    if (!out_token || out_len == 0) return ESP_ERR_INVALID_ARG;
    out_token[0] = '\0';
    if (out_err && err_len > 0) out_err[0] = '\0';

    if (!s_auth_mutex && google_auth_init() != ESP_OK) return ESP_ERR_NO_MEM;
    if (xSemaphoreTake(s_auth_mutex, pdMS_TO_TICKS(15000)) != pdTRUE) {
        if (out_err && err_len > 0) snprintf(out_err, err_len, "OAuth Mutex Timeout");
        return ESP_ERR_TIMEOUT;
    }

    if (s_refresh_token[0] == '\0' && s_access_token[0] == '\0') {
        esp_err_t load_err = load_creds_from_nvs_locked();
        if (load_err != ESP_OK) {
            if (out_err && err_len > 0) snprintf(out_err, err_len, "Google OAuth Not Configured");
            xSemaphoreGive(s_auth_mutex);
            return load_err;
        }
    }

    int64_t now_s = esp_timer_get_time() / 1000000LL;
    if (s_access_token[0] != '\0' && now_s < (s_expires_at_mono_s - GOOGLE_AUTH_EXPIRY_MARGIN_S)) {
        strncpy(out_token, s_access_token, out_len - 1);
        out_token[out_len - 1] = '\0';
        xSemaphoreGive(s_auth_mutex);
        return ESP_OK;
    }

    if (s_refresh_token[0] == '\0' || s_client_id[0] == '\0' || s_client_secret[0] == '\0') {
        if (s_access_token[0] != '\0') {
            strncpy(out_token, s_access_token, out_len - 1);
            out_token[out_len - 1] = '\0';
            xSemaphoreGive(s_auth_mutex);
            return ESP_OK;
        }
        if (out_err && err_len > 0) snprintf(out_err, err_len, "OAuth Refresh Creds Missing");
        xSemaphoreGive(s_auth_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    s_access_token[0] = '\0';
    s_expires_at_mono_s = 0;

    char *enc_cid = (char *)calloc(1, 512);
    char *enc_csec = (char *)calloc(1, 512);
    char *enc_rtok = (char *)calloc(1, 2048);
    char *post_body = (char *)calloc(1, 3200);
    char *recv_buf = (char *)calloc(1, GOOGLE_AUTH_RECV_BUF_SIZE);
    if (!enc_cid || !enc_csec || !enc_rtok || !post_body || !recv_buf) {
        free(enc_cid); free(enc_csec); free(enc_rtok); free(post_body); free(recv_buf);
        xSemaphoreGive(s_auth_mutex);
        return ESP_ERR_NO_MEM;
    }

    url_encode(enc_cid, 512, s_client_id);
    url_encode(enc_csec, 512, s_client_secret);
    url_encode(enc_rtok, 2048, s_refresh_token);
    snprintf(post_body, 3200,
             "client_id=%s&client_secret=%s&refresh_token=%s&grant_type=refresh_token",
             enc_cid, enc_csec, enc_rtok);
    free(enc_cid); free(enc_csec); free(enc_rtok);

    auth_http_buf_t resp = { .buf = recv_buf, .len = 0, .cap = GOOGLE_AUTH_RECV_BUF_SIZE };
    esp_http_client_config_t http_cfg = {
        .url = GOOGLE_OAUTH_TOKEN_URL,
        .method = HTTP_METHOD_POST,
        .event_handler = auth_http_event_handler,
        .user_data = &resp,
        .timeout_ms = GOOGLE_AUTH_HTTP_TIMEOUT_MS,
        .buffer_size = 2048,
        .buffer_size_tx = 2048,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        free(post_body); free(recv_buf);
        xSemaphoreGive(s_auth_mutex);
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
    esp_http_client_set_post_field(client, post_body, (int)strlen(post_body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(post_body);

    esp_err_t ret = ESP_FAIL;
    if (err != ESP_OK) {
        if (out_err && err_len > 0) snprintf(out_err, err_len, "OAuth Network Error");
        ret = err;
    } else if (status != 200) {
        ESP_LOGE(TAG, "OAuth HTTP %d: %.200s", status, recv_buf);
        if (out_err && err_len > 0) snprintf(out_err, err_len, "OAuth HTTP %d", status);
        ret = ESP_FAIL;
    } else {
        cJSON *root = cJSON_Parse(recv_buf);
        if (root) {
            cJSON *tok = cJSON_GetObjectItem(root, "access_token");
            cJSON *exp = cJSON_GetObjectItem(root, "expires_in");
            if (tok && cJSON_IsString(tok) && tok->valuestring && tok->valuestring[0] != '\0') {
                int64_t expires_in = (exp && cJSON_IsNumber(exp) && exp->valueint > 0)
                                         ? (int64_t)exp->valueint : GOOGLE_AUTH_DEFAULT_EXP_S;
                strncpy(s_access_token, tok->valuestring, sizeof(s_access_token) - 1);
                s_expires_at_mono_s = (esp_timer_get_time() / 1000000LL) + expires_in;
                strncpy(out_token, s_access_token, out_len - 1);
                out_token[out_len - 1] = '\0';
                ret = ESP_OK;
            }
            cJSON_Delete(root);
        }
    }

    free(recv_buf);
    xSemaphoreGive(s_auth_mutex);
    return ret;
}
