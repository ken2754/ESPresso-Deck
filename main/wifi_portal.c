#include "wifi_portal.h"
#include "wifi_manager.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "WIFI_PORTAL";

#define PORTAL_AP_SSID          "ESPresso-Deck-Setup"
#define NVS_NAMESPACE           "wifi_store"
#define NVS_KEY_TIMEZONE        "timezone"
#define NVS_KEY_SLEEP_TIMEOUT   "sleep_min"
#define NVS_KEY_GEMINI_KEY      "gemini_key"
#define NVS_KEY_GEMINI_MODEL    "gemini_mdl"
#define NVS_KEY_GOOGLE_TOKEN    "g_token"
#define NVS_KEY_GDRIVE_FOLDER   "gdrive_dir"
#define NVS_KEY_TASK_LIST       "task_list"
#define NVS_KEY_CAL_NAME        "cal_name"

static httpd_handle_t s_server = NULL;
static esp_netif_t *s_ap_netif = NULL;
static volatile bool s_portal_active = false;
static volatile bool s_saved_and_reboot = false;

/* ---------- Generic NVS String Helpers ---------- */

static esp_err_t nvs_get_string_def(const char *key, const char *def_val, char *buf, size_t max_len)
{
    if (!buf || max_len == 0) return ESP_ERR_INVALID_ARG;
    buf[0] = '\0';

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t sz = max_len;
        err = nvs_get_str(h, key, buf, &sz);
        nvs_close(h);
        if (err == ESP_OK && buf[0] != '\0') return ESP_OK;
    }

    if (def_val) {
        strncpy(buf, def_val, max_len - 1);
        buf[max_len - 1] = '\0';
        return ESP_OK;
    }
    return (err == ESP_OK) ? ESP_ERR_NOT_FOUND : err;
}

static esp_err_t nvs_set_string_opt(const char *key, const char *val)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    if (val && val[0] != '\0') {
        err = nvs_set_str(h, key, val);
    } else {
        err = nvs_erase_key(h, key);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t get_timezone(char *buf, size_t max_len)       { return nvs_get_string_def(NVS_KEY_TIMEZONE, "JST-9", buf, max_len); }
esp_err_t set_timezone(const char *tz)                  { return nvs_set_string_opt(NVS_KEY_TIMEZONE, tz); }
esp_err_t get_gemini_api_key(char *buf, size_t max_len) { return nvs_get_string_def(NVS_KEY_GEMINI_KEY, NULL, buf, max_len); }
esp_err_t set_gemini_api_key(const char *key_str)       { return nvs_set_string_opt(NVS_KEY_GEMINI_KEY, key_str); }
esp_err_t get_gemini_model(char *buf, size_t max_len)   { return nvs_get_string_def(NVS_KEY_GEMINI_MODEL, GEMINI_DEFAULT_MODEL, buf, max_len); }
esp_err_t set_gemini_model(const char *model_str)       { return nvs_set_string_opt(NVS_KEY_GEMINI_MODEL, model_str); }
esp_err_t get_google_token_json(char *buf, size_t max_len) { return nvs_get_string_def(NVS_KEY_GOOGLE_TOKEN, NULL, buf, max_len); }
esp_err_t set_google_token_json(const char *json_str)   { return nvs_set_string_opt(NVS_KEY_GOOGLE_TOKEN, json_str); }
esp_err_t get_gdrive_folder(char *buf, size_t max_len)  { return nvs_get_string_def(NVS_KEY_GDRIVE_FOLDER, "", buf, max_len); }
esp_err_t set_gdrive_folder(const char *folder_str)     { return nvs_set_string_opt(NVS_KEY_GDRIVE_FOLDER, folder_str); }
esp_err_t get_task_list_name(char *buf, size_t max_len) { return nvs_get_string_def(NVS_KEY_TASK_LIST, "", buf, max_len); }
esp_err_t set_task_list_name(const char *name_str)      { return nvs_set_string_opt(NVS_KEY_TASK_LIST, name_str); }
esp_err_t get_cal_name(char *buf, size_t max_len)       { return nvs_get_string_def(NVS_KEY_CAL_NAME, "", buf, max_len); }
esp_err_t set_cal_name(const char *name_str)            { return nvs_set_string_opt(NVS_KEY_CAL_NAME, name_str); }

bool has_google_token_json(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;
    size_t sz = 0;
    esp_err_t err = nvs_get_str(h, NVS_KEY_GOOGLE_TOKEN, NULL, &sz);
    nvs_close(h);
    return (err == ESP_OK && sz > 1);
}

esp_err_t get_sleep_timeout_min(int *timeout_min)
{
    if (!timeout_min) return ESP_ERR_INVALID_ARG;
    *timeout_min = 15;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        int32_t v = 15;
        if (nvs_get_i32(h, NVS_KEY_SLEEP_TIMEOUT, &v) == ESP_OK) *timeout_min = (int)v;
        nvs_close(h);
    }
    return ESP_OK;
}

esp_err_t set_sleep_timeout_min(int timeout_min)
{
    if (timeout_min != 0 && timeout_min < 5) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_i32(h, NVS_KEY_SLEEP_TIMEOUT, (int32_t)timeout_min);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* ---------- SoftAP HTTP Portal ---------- */

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode_inplace(char *s)
{
    char *r = s, *w = s;
    while (*r) {
        if (*r == '+') {
            *w++ = ' ';
            r++;
        } else if (*r == '%' && r[1] && r[2]) {
            int hi = hex_val(r[1]);
            int lo = hex_val(r[2]);
            if (hi >= 0 && lo >= 0) {
                *w++ = (char)((hi << 4) | lo);
                r += 3;
            } else {
                *w++ = *r++;
            }
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static bool extract_form_field(const char *body, const char *key, char *out, size_t out_cap)
{
    if (!body || !key || !out || out_cap == 0) return false;
    out[0] = '\0';
    size_t klen = strlen(key);
    const char *p = body;

    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        if (seg_len > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *val = p + klen + 1;
            size_t vlen = seg_len - klen - 1;
            if (vlen >= out_cap) vlen = out_cap - 1;
            memcpy(out, val, vlen);
            out[vlen] = '\0';
            url_decode_inplace(out);
            return true;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

static void html_escape(const char *src, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t d = 0;
    for (size_t i = 0; src[i] != '\0'; i++) {
        const char *rep = NULL;
        switch (src[i]) {
            case '&':  rep = "&amp;";  break;
            case '<':  rep = "&lt;";   break;
            case '>':  rep = "&gt;";   break;
            case '"':  rep = "&quot;"; break;
            case '\'': rep = "&#39;";  break;
            default:   break;
        }
        if (rep) {
            size_t rlen = strlen(rep);
            if (d + rlen >= dst_cap) break;
            memcpy(dst + d, rep, rlen);
            d += rlen;
        } else {
            if (d + 1 >= dst_cap) break;
            dst[d++] = src[i];
        }
    }
    dst[d] = '\0';
}

static esp_err_t portal_get_handler(httpd_req_t *req)
{
    char tz[48] = {0}, gmodel[64] = {0}, gdir[128] = {0}, gkey[128] = {0};
    char tlist[64] = {0}, caln[64] = {0};
    char tz_esc[96], gmodel_esc[128], gdir_esc[256], tlist_esc[128], caln_esc[128];
    int sleep_min = 15;
    get_timezone(tz, sizeof(tz));
    get_gemini_model(gmodel, sizeof(gmodel));
    get_gdrive_folder(gdir, sizeof(gdir));
    get_task_list_name(tlist, sizeof(tlist));
    get_cal_name(caln, sizeof(caln));
    get_sleep_timeout_min(&sleep_min);
    bool has_gkey = (get_gemini_api_key(gkey, sizeof(gkey)) == ESP_OK && gkey[0] != '\0');
    bool has_tok = has_google_token_json();

    html_escape(tz, tz_esc, sizeof(tz_esc));
    html_escape(gmodel, gmodel_esc, sizeof(gmodel_esc));
    html_escape(gdir, gdir_esc, sizeof(gdir_esc));
    html_escape(tlist, tlist_esc, sizeof(tlist_esc));
    html_escape(caln, caln_esc, sizeof(caln_esc));

    const wifi_credential_t *creds = NULL;
    int ncreds = wifi_manager_get_credentials(&creds);

    const size_t html_cap = 8192;
    char *html = (char *)calloc(1, html_cap);
    if (!html) return ESP_ERR_NO_MEM;

    size_t pos = 0;
    int wr = snprintf(
        html + pos, html_cap - pos,
        "<!doctype html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ESPresso-Deck Setup</title>"
        "<style>body{font-family:sans-serif;max-width:560px;margin:20px auto;padding:0 14px}"
        "label{display:block;margin-top:12px;font-weight:bold}"
        ".hint{font-size:12px;color:#555;margin:4px 0 8px}"
        ".ap-row{display:flex;gap:8px;margin-top:6px}.ap-row input{flex:1}"
        "input,textarea,select{width:100%%;padding:8px;box-sizing:border-box;margin-top:4px}"
        "button{margin-top:18px;padding:12px;width:100%%;font-size:16px;background:#111;color:#fff;border:0}</style>"
        "</head><body><h2>ESPresso-Deck Setup</h2>"
        "<form method='POST' action='/save'>"
        "<label>Wi-Fi APs (up to %d; auto-selects strongest RSSI)</label>"
        "<div class='hint'>Clear SSID to remove a slot. Leave password blank to keep saved password.</div>",
        WIFI_MAX_CREDENTIALS);
    if (wr > 0) pos += ((size_t)wr < html_cap - pos) ? (size_t)wr : (html_cap - pos - 1);

    for (int i = 0; i < WIFI_MAX_CREDENTIALS && pos + 256 < html_cap; i++) {
        char ssid_esc[128] = {0};
        bool has_saved = (i < ncreds && creds && creds[i].ssid[0] != '\0');
        if (has_saved) {
            html_escape(creds[i].ssid, ssid_esc, sizeof(ssid_esc));
        }
        const char *pw_ph = (has_saved && creds[i].password[0] != '\0')
                                ? "Saved (blank to keep)"
                                : "Password";
        wr = snprintf(
            html + pos, html_cap - pos,
            "<div class='ap-row'>"
            "<input name='ssid_%d' value='%s' placeholder='SSID #%d'>"
            "<input name='pass_%d' type='password' placeholder='%s'>"
            "</div>",
            i, ssid_esc, i + 1, i, pw_ph);
        if (wr > 0) pos += ((size_t)wr < html_cap - pos) ? (size_t)wr : (html_cap - pos - 1);
    }

    snprintf(
        html + pos, html_cap - pos,
        "<label>Gemini API Key (%s)</label><input name='gemini_key' type='password' placeholder='Leave blank to keep'>"
        "<label>Gemini Model</label>"
        "<input name='gemini_model' value='%s' placeholder='gemini-3.8-flash / gemini-helium'>"
        "<label>Google Drive Folder (ID / URL / Name)</label><input name='gdrive_dir' value='%s' placeholder='Folder ID, Drive URL, or folder name'>"
        "<label>Google Tasks List Name (blank = all lists)</label><input name='task_list' value='%s' placeholder='Leave blank to fetch all task lists'>"
        "<label>Google Calendar Name (blank = primary)</label><input name='cal_name' value='%s' placeholder='primary'>"
        "<label>Google OAuth token.json (%s)</label>"
        "<textarea name='g_token' rows='4' placeholder='Paste token.json from tools/generate_token.py (leave blank to keep)'></textarea>"
        "<label>Timezone</label><input name='tz' value='%s'>"
        "<label>Auto Sleep (min, 0=off)</label><input name='sleep_min' type='number' value='%d'>"
        "<button type='submit'>Save &amp; Reboot</button>"
        "</form></body></html>",
        has_gkey ? "Configured" : "Not Set",
        gmodel_esc,
        gdir_esc,
        tlist_esc,
        caln_esc,
        has_tok ? "Configured" : "Not Set",
        tz_esc,
        sleep_min);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    free(html);
    return err;
}

static esp_err_t portal_post_save_handler(httpd_req_t *req)
{
    int total_len = req->content_len;
    if (total_len <= 0 || total_len > 8192) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body length");
        return ESP_FAIL;
    }

    char *body = (char *)calloc(1, (size_t)total_len + 1);
    if (!body) return ESP_ERR_NO_MEM;

    int received = 0;
    while (received < total_len) {
        int r = httpd_req_recv(req, body + received, total_len - received);
        if (r <= 0) {
            free(body);
            return ESP_FAIL;
        }
        received += r;
    }
    body[received] = '\0';

    /* Snapshot current Wi-Fi credentials so blank passwords keep existing values */
    wifi_credential_t old_creds[WIFI_MAX_CREDENTIALS];
    memset(old_creds, 0, sizeof(old_creds));
    const wifi_credential_t *cur_ptr = NULL;
    int old_count = wifi_manager_get_credentials(&cur_ptr);
    if (old_count > WIFI_MAX_CREDENTIALS) old_count = WIFI_MAX_CREDENTIALS;
    if (old_count > 0 && cur_ptr) {
        memcpy(old_creds, cur_ptr, (size_t)old_count * sizeof(wifi_credential_t));
    }

    wifi_credential_t new_creds[WIFI_MAX_CREDENTIALS];
    memset(new_creds, 0, sizeof(new_creds));
    int new_count = 0;
    bool has_slot_fields = false;

    for (int i = 0; i < WIFI_MAX_CREDENTIALS; i++) {
        char skey[16], pkey[16];
        char ssid_v[33] = {0}, pass_v[65] = {0};
        snprintf(skey, sizeof(skey), "ssid_%d", i);
        snprintf(pkey, sizeof(pkey), "pass_%d", i);

        bool got_s = extract_form_field(body, skey, ssid_v, sizeof(ssid_v));
        if (got_s) has_slot_fields = true;
        extract_form_field(body, pkey, pass_v, sizeof(pass_v));

        if (!got_s || ssid_v[0] == '\0') continue;

        /* Deduplicate identical SSIDs */
        bool dup = false;
        for (int j = 0; j < new_count; j++) {
            if (strcmp(new_creds[j].ssid, ssid_v) == 0) {
                dup = true;
                break;
            }
        }
        if (dup || new_count >= WIFI_MAX_CREDENTIALS) continue;

        /* Preserve previous password if password input left blank for an existing SSID */
        if (pass_v[0] == '\0') {
            for (int k = 0; k < old_count; k++) {
                if (strcmp(old_creds[k].ssid, ssid_v) == 0) {
                    memcpy(pass_v, old_creds[k].password, sizeof(pass_v));
                    break;
                }
            }
        }

        memcpy(new_creds[new_count].ssid, ssid_v, sizeof(new_creds[new_count].ssid));
        memcpy(new_creds[new_count].password, pass_v, sizeof(new_creds[new_count].password));
        new_count++;
    }

    if (has_slot_fields) {
        wifi_manager_set_all_credentials(new_creds, new_count);
    } else {
        /* Fallback for legacy single-SSID submission */
        char ssid[64] = {0}, pass[65] = {0};
        if (extract_form_field(body, "ssid", ssid, sizeof(ssid)) && ssid[0] != '\0') {
            extract_form_field(body, "pass", pass, sizeof(pass));
            wifi_manager_add_credential(ssid, pass);
        }
    }

    char gkey[128], gmodel[64], gdir[128], tlist[64], caln[64], tz[48], sleep_s[16];
    char *gtok = (char *)calloc(1, 2560);

    if (extract_form_field(body, "gemini_key", gkey, sizeof(gkey)) && gkey[0] != '\0') {
        set_gemini_api_key(gkey);
    }
    if (extract_form_field(body, "gemini_model", gmodel, sizeof(gmodel)) && gmodel[0] != '\0') {
        set_gemini_model(gmodel);
    }
    if (extract_form_field(body, "gdrive_dir", gdir, sizeof(gdir))) {
        set_gdrive_folder(gdir);
    }
    if (extract_form_field(body, "task_list", tlist, sizeof(tlist))) {
        set_task_list_name(tlist);
    }
    if (extract_form_field(body, "cal_name", caln, sizeof(caln))) {
        set_cal_name(caln);
    }
    if (gtok && extract_form_field(body, "g_token", gtok, 2560) && gtok[0] != '\0') {
        set_google_token_json(gtok);
    }
    if (extract_form_field(body, "tz", tz, sizeof(tz)) && tz[0] != '\0') {
        set_timezone(tz);
    }
    if (extract_form_field(body, "sleep_min", sleep_s, sizeof(sleep_s)) && sleep_s[0] != '\0') {
        set_sleep_timeout_min(atoi(sleep_s));
    }

    free(gtok);
    free(body);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, "<html><body><h3>Saved! Rebooting ESPresso-Deck...</h3></body></html>",
                    HTTPD_RESP_USE_STRLEN);
    s_saved_and_reboot = true;
    return ESP_OK;
}

bool wifi_portal_is_active(void) { return s_portal_active; }

esp_err_t wifi_portal_start(int timeout_sec)
{
    if (s_portal_active) return ESP_OK;
    s_portal_active = true;
    s_saved_and_reboot = false;

    wifi_manager_load_credentials_from_nvs();
    esp_netif_init();
    esp_err_t le = esp_event_loop_create_default();
    if (le != ESP_OK && le != ESP_ERR_INVALID_STATE) {
        s_portal_active = false;
        return le;
    }

    if (!s_ap_netif) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        s_portal_active = false;
        return err;
    }

    wifi_config_t ap_cfg;
    memset(&ap_cfg, 0, sizeof(ap_cfg));
    strncpy((char *)ap_cfg.ap.ssid, PORTAL_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
    ap_cfg.ap.ssid_len = (uint8_t)strlen(PORTAL_AP_SSID);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    hcfg.stack_size = 8192;
    if (httpd_start(&s_server, &hcfg) == ESP_OK) {
        httpd_uri_t get_u = { .uri = "/", .method = HTTP_GET, .handler = portal_get_handler };
        httpd_uri_t post_u = { .uri = "/save", .method = HTTP_POST, .handler = portal_post_save_handler };
        httpd_register_uri_handler(s_server, &get_u);
        httpd_register_uri_handler(s_server, &post_u);
    }

    ESP_LOGI(TAG, "Setup portal active: SSID='%s', URL=http://192.168.4.1 (timeout=%ds)",
             PORTAL_AP_SSID, timeout_sec);

    int elapsed = 0;
    while (elapsed < timeout_sec * 10) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (s_saved_and_reboot) {
            vTaskDelay(pdMS_TO_TICKS(800));
            esp_restart();
        }
        elapsed++;
    }

    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    esp_wifi_stop();
    s_portal_active = false;
    return ESP_OK;
}
