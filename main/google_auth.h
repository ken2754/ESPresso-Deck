#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t google_auth_init(void);
esp_err_t google_auth_reload_from_nvs(void);
bool google_auth_is_configured(void);
esp_err_t google_auth_get_access_token(char *out_token, size_t out_len,
                                       char *out_err, size_t err_len);
void google_auth_invalidate(void);

#ifdef __cplusplus
}
#endif
