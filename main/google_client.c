#include "google_client.h"
#include "google_auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "google_client";

#define GOOGLE_HTTP_DEFAULT_TIMEOUT_MS  20000
#define GOOGLE_HTTP_INIT_BUF            16384
#define GOOGLE_HTTP_MAX_BUF             (1024 * 1024) /* 1MB max in PSRAM */

void *google_psram_malloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

void *google_psram_calloc(size_t n, size_t size)
{
    void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : calloc(n, size);
}

void *google_psram_realloc(void *ptr, size_t size)
{
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : realloc(ptr, size);
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} dyn_http_buf_t;

static esp_err_t dyn_http_event_handler(esp_http_client_event_t *evt)
{
    dyn_http_buf_t *resp = (dyn_http_buf_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp && evt->data_len > 0) {
        if (resp->oom) return ESP_FAIL;
        size_t needed = resp->len + (size_t)evt->data_len + 1;
        if (needed > resp->cap) {
            if (needed > GOOGLE_HTTP_MAX_BUF) {
                resp->oom = true;
                ESP_LOGE(TAG, "HTTP response exceeds max buffer (%d bytes)", GOOGLE_HTTP_MAX_BUF);
                return ESP_FAIL;
            }
            size_t new_cap = resp->cap * 2;
            while (new_cap < needed && new_cap < GOOGLE_HTTP_MAX_BUF) new_cap *= 2;
            if (new_cap > GOOGLE_HTTP_MAX_BUF) new_cap = GOOGLE_HTTP_MAX_BUF;
            char *nb = (char *)google_psram_realloc(resp->buf, new_cap);
            if (!nb) {
                resp->oom = true;
                return ESP_FAIL;
            }
            resp->buf = nb;
            resp->cap = new_cap;
        }
        memcpy(resp->buf + resp->len, evt->data, (size_t)evt->data_len);
        resp->len += (size_t)evt->data_len;
        resp->buf[resp->len] = '\0';
    }
    return ESP_OK;
}

static esp_http_client_handle_t s_shared_client = NULL;
static char s_shared_host[96] = {0};
static dyn_http_buf_t s_shared_resp = {0};

static void extract_url_host(const char *url, char *host_out, size_t host_cap)
{
    if (!host_out || host_cap == 0) return;
    host_out[0] = '\0';
    if (!url) return;
    const char *p = strstr(url, "://");
    p = p ? (p + 3) : url;
    const char *slash = strchr(p, '/');
    size_t len = slash ? (size_t)(slash - p) : strlen(p);
    if (len >= host_cap) len = host_cap - 1;
    memcpy(host_out, p, len);
    host_out[len] = '\0';
}

void google_http_close_client(void)
{
    if (s_shared_client) {
        esp_http_client_cleanup(s_shared_client);
        s_shared_client = NULL;
    }
    s_shared_host[0] = '\0';
}

esp_err_t google_http_request_ex(esp_http_client_method_t method,
                                 const char *url,
                                 const char *access_token,
                                 const char *api_key,
                                 const char *content_type,
                                 const char *body,
                                 size_t body_len,
                                 int timeout_ms,
                                 char **out_buf,
                                 size_t *out_len,
                                 int *out_status)
{
    if (!url || !out_buf) return ESP_ERR_INVALID_ARG;
    *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (out_status) *out_status = 0;

    char host[96] = {0};
    extract_url_host(url, host, sizeof(host));
    int eff_timeout = (timeout_ms > 0) ? timeout_ms : GOOGLE_HTTP_DEFAULT_TIMEOUT_MS;

    for (int attempt = 0; attempt < 2; attempt++) {
        char *buf = (char *)google_psram_malloc(GOOGLE_HTTP_INIT_BUF);
        if (!buf) return ESP_ERR_NO_MEM;
        buf[0] = '\0';

        s_shared_resp.buf = buf;
        s_shared_resp.len = 0;
        s_shared_resp.cap = GOOGLE_HTTP_INIT_BUF;
        s_shared_resp.oom = false;

        bool was_reused = false;
        if (s_shared_client && host[0] != '\0' && strcmp(s_shared_host, host) == 0) {
            esp_http_client_set_url(s_shared_client, url);
            esp_http_client_set_method(s_shared_client, method);
            esp_http_client_set_timeout_ms(s_shared_client, eff_timeout);
            was_reused = true;
        } else {
            google_http_close_client();
            esp_http_client_config_t cfg = {
                .url = url,
                .method = method,
                .event_handler = dyn_http_event_handler,
                .user_data = &s_shared_resp,
                .timeout_ms = eff_timeout,
                .buffer_size = 2048,
                .buffer_size_tx = 2048,
                .keep_alive_enable = true,
                .crt_bundle_attach = esp_crt_bundle_attach,
            };
            s_shared_client = esp_http_client_init(&cfg);
            if (!s_shared_client) {
                free(s_shared_resp.buf);
                s_shared_resp.buf = NULL;
                return ESP_FAIL;
            }
            strncpy(s_shared_host, host, sizeof(s_shared_host) - 1);
            s_shared_host[sizeof(s_shared_host) - 1] = '\0';
        }

        if (access_token && access_token[0] != '\0') {
            size_t hdr_cap = strlen(access_token) + 16;
            char *auth_hdr = (char *)google_psram_malloc(hdr_cap);
            if (!auth_hdr) {
                free(s_shared_resp.buf);
                s_shared_resp.buf = NULL;
                return ESP_ERR_NO_MEM;
            }
            snprintf(auth_hdr, hdr_cap, "Bearer %s", access_token);
            esp_http_client_set_header(s_shared_client, "Authorization", auth_hdr);
            free(auth_hdr);
        } else {
            esp_http_client_delete_header(s_shared_client, "Authorization");
        }

        if (api_key && api_key[0] != '\0') {
            esp_http_client_set_header(s_shared_client, "x-goog-api-key", api_key);
        } else {
            esp_http_client_delete_header(s_shared_client, "x-goog-api-key");
        }

        if (body) {
            esp_http_client_set_header(s_shared_client, "Content-Type",
                                       (content_type && content_type[0]) ? content_type : "application/json");
            esp_http_client_set_post_field(s_shared_client, body, (int)body_len);
        } else {
            esp_http_client_delete_header(s_shared_client, "Content-Type");
            esp_http_client_set_post_field(s_shared_client, NULL, 0);
        }

        esp_err_t err = esp_http_client_perform(s_shared_client);
        int status = esp_http_client_get_status_code(s_shared_client);
        if (out_status) *out_status = status;

        if (err != ESP_OK || s_shared_resp.oom) {
            free(s_shared_resp.buf);
            s_shared_resp.buf = NULL;
            google_http_close_client();
            if (was_reused && !s_shared_resp.oom && attempt == 0) {
                ESP_LOGW(TAG, "Keep-Alive peer closed, retrying...");
                continue;
            }
            return s_shared_resp.oom ? ESP_ERR_NO_MEM : err;
        }

        *out_buf = s_shared_resp.buf;
        if (out_len) *out_len = s_shared_resp.len;
        s_shared_resp.buf = NULL;
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t google_http_request(esp_http_client_method_t method,
                              const char *url,
                              const char *access_token,
                              const char *api_key,
                              const char *json_body,
                              int timeout_ms,
                              char **out_buf,
                              size_t *out_len,
                              int *out_status)
{
    return google_http_request_ex(method, url, access_token, api_key,
                                  "application/json",
                                  json_body, json_body ? strlen(json_body) : 0,
                                  timeout_ms, out_buf, out_len, out_status);
}

esp_err_t google_http_request_auth_ex(esp_http_client_method_t method,
                                      const char *url,
                                      const char *content_type,
                                      const char *body,
                                      size_t body_len,
                                      int timeout_ms,
                                      char **out_buf,
                                      size_t *out_len,
                                      int *out_status,
                                      char *out_err,
                                      size_t err_len)
{
    if (!url || !out_buf) return ESP_ERR_INVALID_ARG;
    *out_buf = NULL;
    if (out_status) *out_status = 0;
    if (out_err && err_len > 0) out_err[0] = '\0';

    char *token = (char *)google_psram_malloc(2048);
    if (!token) return ESP_ERR_NO_MEM;

    esp_err_t err = google_auth_get_access_token(token, 2048, out_err, err_len);
    if (err != ESP_OK) {
        free(token);
        return err;
    }

    int status = 0;
    err = google_http_request_ex(method, url, token, NULL, content_type, body, body_len,
                                 timeout_ms, out_buf, out_len, &status);
    if (err == ESP_OK && status == 401) {
        free(*out_buf);
        *out_buf = NULL;
        google_auth_invalidate();
        if (google_auth_get_access_token(token, 2048, out_err, err_len) == ESP_OK) {
            err = google_http_request_ex(method, url, token, NULL, content_type, body, body_len,
                                         timeout_ms, out_buf, out_len, &status);
        }
    }

    free(token);
    if (out_status) *out_status = status;
    return err;
}

esp_err_t google_http_request_auth(esp_http_client_method_t method,
                                   const char *url,
                                   const char *json_body,
                                   int timeout_ms,
                                   char **out_buf,
                                   size_t *out_len,
                                   int *out_status,
                                   char *out_err,
                                   size_t err_len)
{
    return google_http_request_auth_ex(method, url, "application/json",
                                       json_body, json_body ? strlen(json_body) : 0,
                                       timeout_ms, out_buf, out_len, out_status, out_err, err_len);
}

esp_err_t google_http_json_auth(esp_http_client_method_t method,
                                const char *url,
                                const char *json_body,
                                cJSON **out_json,
                                int *out_status,
                                char *out_err,
                                size_t err_len)
{
    if (out_json) *out_json = NULL;
    char *raw = NULL;
    size_t raw_len = 0;
    int status = 0;

    esp_err_t err = google_http_request_auth(method, url, json_body, 0, &raw, &raw_len, &status, out_err, err_len);
    if (out_status) *out_status = status;
    if (err != ESP_OK) {
        free(raw);
        if (out_err && err_len > 0 && out_err[0] == '\0') {
            snprintf(out_err, err_len, "HTTP error: %s", esp_err_to_name(err));
        }
        return err;
    }

    if (status < 200 || status >= 300) {
        ESP_LOGE(TAG, "HTTP %d from %s: %.200s", status, url, raw ? raw : "");
        if (out_err && err_len > 0) snprintf(out_err, err_len, "HTTP %d", status);
        free(raw);
        return ESP_FAIL;
    }

    if (out_json && raw && raw_len > 0) {
        *out_json = cJSON_Parse(raw);
        if (!*out_json) {
            if (out_err && err_len > 0) snprintf(out_err, err_len, "JSON Parse Error");
            free(raw);
            return ESP_ERR_INVALID_RESPONSE;
        }
    }

    free(raw);
    return ESP_OK;
}
