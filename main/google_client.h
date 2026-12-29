#pragma once

#include <stddef.h>
#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_client.h"

#ifdef __cplusplus
extern "C" {
#endif

void *google_psram_malloc(size_t size);
void *google_psram_calloc(size_t n, size_t size);
void *google_psram_realloc(void *ptr, size_t size);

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
                                 int *out_status);

esp_err_t google_http_request(esp_http_client_method_t method,
                              const char *url,
                              const char *access_token,
                              const char *api_key,
                              const char *json_body,
                              int timeout_ms,
                              char **out_buf,
                              size_t *out_len,
                              int *out_status);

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
                                      size_t err_len);

esp_err_t google_http_request_auth(esp_http_client_method_t method,
                                   const char *url,
                                   const char *json_body,
                                   int timeout_ms,
                                   char **out_buf,
                                   size_t *out_len,
                                   int *out_status,
                                   char *out_err,
                                   size_t err_len);

esp_err_t google_http_json_auth(esp_http_client_method_t method,
                                const char *url,
                                const char *json_body,
                                cJSON **out_json,
                                int *out_status,
                                char *out_err,
                                size_t err_len);

void google_http_close_client(void);

#ifdef __cplusplus
}
#endif
