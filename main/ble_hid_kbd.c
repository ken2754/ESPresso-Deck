#include "ble_hid_kbd.h"

#include <string.h>

static inline uint8_t normalize_mods(uint8_t raw_mods)
{
    uint8_t m = 0;
    if (raw_mods & (HID_MOD_LCTRL | HID_MOD_RCTRL))   m |= KBD_MOD_CTRL;
    if (raw_mods & (HID_MOD_LSHIFT | HID_MOD_RSHIFT)) m |= KBD_MOD_SHIFT;
    if (raw_mods & (HID_MOD_LALT | HID_MOD_RALT))     m |= KBD_MOD_ALT;
    if (raw_mods & (HID_MOD_LGUI | HID_MOD_RGUI))     m |= KBD_MOD_GUI;
    return m;
}

void ble_hid_kbd_parser_reset(ble_hid_kbd_parser_t *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

bool ble_hid_kbd_translate_us(uint8_t usage, uint8_t raw_mods, kbd_event_t *out_evt)
{
    if (!out_evt || usage == 0) return false;

    uint8_t mods = normalize_mods(raw_mods);
    bool shift = (mods & KBD_MOD_SHIFT) != 0;

    memset(out_evt, 0, sizeof(*out_evt));
    out_evt->usage = usage;
    out_evt->modifiers = mods;

    /* Letters A..Z (0x04..0x1D) */
    if (usage >= HID_KEY_A && usage <= HID_KEY_Z) {
        out_evt->key = KBD_KEY_CHAR;
        out_evt->ascii = (char)((shift ? 'A' : 'a') + (usage - HID_KEY_A));
        return true;
    }

    /* Digits 1..9, 0 (0x1E..0x27) */
    if (usage >= HID_KEY_1 && usage <= HID_KEY_0) {
        static const char normal_digits[10] = {'1','2','3','4','5','6','7','8','9','0'};
        static const char shift_digits[10]  = {'!','@','#','$','%','^','&','*','(',')'};
        out_evt->key = KBD_KEY_CHAR;
        out_evt->ascii = shift ? shift_digits[usage - HID_KEY_1] : normal_digits[usage - HID_KEY_1];
        return true;
    }

    /* Punctuation & space (US physical layout) */
    switch (usage) {
        case HID_KEY_SPACE:      out_evt->key = KBD_KEY_CHAR; out_evt->ascii = ' '; return true;
        case HID_KEY_MINUS:      out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '_' : '-'; return true;
        case HID_KEY_EQUAL:      out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '+' : '='; return true;
        case HID_KEY_LBRACKET:   out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '{' : '['; return true;
        case HID_KEY_RBRACKET:   out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '}' : ']'; return true;
        case HID_KEY_BACKSLASH:  out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '|' : '\\'; return true;
        case HID_KEY_SEMICOLON:  out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? ':' : ';'; return true;
        case HID_KEY_APOSTROPHE: out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '"' : '\''; return true;
        case HID_KEY_GRAVE:      out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '~' : '`'; return true;
        case HID_KEY_COMMA:      out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '<' : ','; return true;
        case HID_KEY_DOT:        out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '>' : '.'; return true;
        case HID_KEY_SLASH:      out_evt->key = KBD_KEY_CHAR; out_evt->ascii = shift ? '?' : '/'; return true;

        /* Control / Navigation / Function keys */
        case HID_KEY_ENTER:
        case HID_KEY_KP_ENTER:   out_evt->key = KBD_KEY_ENTER;     return true;
        case HID_KEY_ESC:        out_evt->key = KBD_KEY_ESC;       return true;
        case HID_KEY_BACKSPACE:  out_evt->key = KBD_KEY_BACKSPACE; return true;
        case HID_KEY_TAB:        out_evt->key = KBD_KEY_TAB;       return true;
        case HID_KEY_CAPS_LOCK:  out_evt->key = KBD_KEY_CAPS_LOCK; return true;
        case HID_KEY_HOME:       out_evt->key = KBD_KEY_HOME;      return true;
        case HID_KEY_PAGE_UP:    out_evt->key = KBD_KEY_PAGE_UP;   return true;
        case HID_KEY_DELETE:     out_evt->key = KBD_KEY_DELETE;    return true;
        case HID_KEY_END:        out_evt->key = KBD_KEY_END;       return true;
        case HID_KEY_PAGE_DOWN:  out_evt->key = KBD_KEY_PAGE_DOWN; return true;
        case HID_KEY_RIGHT:      out_evt->key = KBD_KEY_RIGHT;     return true;
        case HID_KEY_LEFT:       out_evt->key = KBD_KEY_LEFT;      return true;
        case HID_KEY_DOWN:       out_evt->key = KBD_KEY_DOWN;      return true;
        case HID_KEY_UP:         out_evt->key = KBD_KEY_UP;        return true;
        case HID_KEY_LANG1:      out_evt->key = KBD_KEY_LANG1;     return true;
        case HID_KEY_LANG2:      out_evt->key = KBD_KEY_LANG2;     return true;
        default: break;
    }

    if (usage >= HID_KEY_F1 && usage <= HID_KEY_F12) {
        out_evt->key = (kbd_key_t)(KBD_KEY_F1 + (usage - HID_KEY_F1));
        return true;
    }

    return false;
}

static inline void bitmap_set(uint8_t *bm, uint8_t usage)
{
    if (usage < BLE_HID_MAX_USAGE_BITS) {
        bm[usage >> 3] |= (uint8_t)(1U << (usage & 7U));
    }
}

static inline bool bitmap_get(const uint8_t *bm, uint8_t usage)
{
    if (usage >= BLE_HID_MAX_USAGE_BITS) return false;
    return (bm[usage >> 3] & (uint8_t)(1U << (usage & 7U))) != 0;
}

size_t ble_hid_kbd_parse_report(ble_hid_kbd_parser_t *p,
                                const uint8_t *report,
                                size_t len,
                                ble_hid_key_cb_t cb,
                                void *user_ctx)
{
    if (!p || !report || len < 3) return 0;

    uint8_t raw_mods = report[0];
    uint8_t cur_bitmap[BLE_HID_BITMAP_BYTES];
    memset(cur_bitmap, 0, sizeof(cur_bitmap));

    /*
     * Auto-detect keyboard report layout:
     *   - Boot / 6KRO (len == 8):
     *       Byte 0 = Modifiers, Byte 1 = Reserved, Bytes 2..7 = up to 6 HID Usage IDs.
     *   - ZMK NKRO Standard (len == 15) / ZMK Extended NKRO (len == 21) / generic NKRO (len >= 13):
     *       ZMK defines Byte 0 = Modifiers, Byte 1 = 8-bit CONST padding, Bytes 2..N = keycode bitmap
     *       starting at Usage 0x00 (bit 0 of Byte 2 = usage 0x00, bit 4 of Byte 2 = usage 0x04 'A').
     *       (Non-ZMK compact 14-byte NKRO without reserved byte would have Byte 1..13 as bitmap;
     *        ZMK standard is 15 bytes = 1 + 1 + 13, ZMK extended is 21 bytes = 1 + 1 + 19.)
     */
    if (len >= 13) {
        size_t bm_offset = (len == 14) ? 1 : 2; /* ZMK 15B / 21B always has 1-byte reserved pad at Byte 1 */
        size_t bm_bytes = len - bm_offset;
        if (bm_bytes > BLE_HID_BITMAP_BYTES) {
            bm_bytes = BLE_HID_BITMAP_BYTES;
        }
        memcpy(cur_bitmap, report + bm_offset, bm_bytes);
        /* Usage 0..3 are reserved/rollover error flags; clear them */
        cur_bitmap[0] &= 0xF0U;
    } else {
        /* 6KRO / HKRO array report: Bytes 2..(len-1) contain Usage IDs */
        for (size_t i = 2; i < len; i++) {
            uint8_t u = report[i];
            if (u >= 0x04 && u < BLE_HID_MAX_USAGE_BITS) {
                bitmap_set(cur_bitmap, u);
            }
        }
    }

    size_t emitted = 0;
    uint8_t last_new_usage = 0;

    for (size_t byte_i = 0; byte_i < BLE_HID_BITMAP_BYTES; byte_i++) {
        uint8_t newly_pressed = (uint8_t)(cur_bitmap[byte_i] & (uint8_t)(~p->prev_bitmap[byte_i]));
        if (newly_pressed == 0) continue;

        for (uint8_t bit = 0; bit < 8; bit++) {
            if ((newly_pressed & (1U << bit)) == 0) continue;
            uint8_t usage = (uint8_t)((byte_i << 3) | bit);
            kbd_event_t evt;
            if (ble_hid_kbd_translate_us(usage, raw_mods, &evt)) {
                last_new_usage = usage;
                emitted++;
                if (cb) cb(&evt, user_ctx);
            }
        }
    }

    /* Update key-repeat tracking */
    if (last_new_usage != 0) {
        p->active_repeat_usage = last_new_usage;
        p->active_repeat_mods = raw_mods;
    } else if (p->active_repeat_usage != 0 && !bitmap_get(cur_bitmap, p->active_repeat_usage)) {
        p->active_repeat_usage = 0;
    }

    p->prev_raw_mods = raw_mods;
    memcpy(p->prev_bitmap, cur_bitmap, sizeof(cur_bitmap));
    return emitted;
}

#ifndef DECK_HOST_TEST

#include <stdio.h>
#include "esp_bt.h"
#include "esp_hidh.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_hs_adv.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "nimble/ble.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

void ble_store_config_init(void);

static const char *TAG = "BLE_HID_KBD";

#define BLE_HID_SVC_UUID            0x1812
#define BLE_APPEARANCE_HID_KEYBOARD 0x03C1
#define BLE_NVS_NS                  "deck_ble"
#define BLE_NVS_KEY_PEER            "last_peer"

#define KEY_REPEAT_DELAY_US         (420 * 1000LL)
#define KEY_REPEAT_INTERVAL_US      (65 * 1000LL)

typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    char name[32];
} saved_peer_t;

static QueueHandle_t s_key_queue = NULL;
static ble_hid_kbd_parser_t s_parser;
static esp_hidh_dev_t *s_dev = NULL;
static esp_timer_handle_t s_repeat_timer = NULL;
static bool s_initialized = false;
static bool s_synced = false;
static bool s_scanning = false;
static bool s_connecting = false;
static bool s_connected = false;
static int s_battery_pct = -1;
static char s_peer_name[32] = {0};
static saved_peer_t s_saved_peer;
static bool s_has_saved_peer = false;
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;

static void emit_key_event(const kbd_event_t *evt, void *user_ctx)
{
    (void)user_ctx;
    if (!s_key_queue || !evt) return;
    xQueueSend(s_key_queue, evt, 0);
}

static void emit_status_event(kbd_key_t status_key)
{
    kbd_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.key = status_key;
    emit_key_event(&evt, NULL);
}

static void repeat_timer_cb(void *arg)
{
    (void)arg;
    if (!s_connected || s_parser.active_repeat_usage == 0) return;

    kbd_event_t evt;
    if (ble_hid_kbd_translate_us(s_parser.active_repeat_usage, s_parser.active_repeat_mods, &evt)) {
        evt.is_repeat = true;
        emit_key_event(&evt, NULL);
        esp_timer_start_once(s_repeat_timer, KEY_REPEAT_INTERVAL_US);
    }
}

static void save_peer_to_nvs(const uint8_t bda[6], uint8_t addr_type, const char *name)
{
    saved_peer_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.bda, bda, 6);
    peer.addr_type = addr_type;
    if (name) {
        strncpy(peer.name, name, sizeof(peer.name) - 1);
    }

    nvs_handle_t h;
    if (nvs_open(BLE_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, BLE_NVS_KEY_PEER, &peer, sizeof(peer));
        nvs_commit(h);
        nvs_close(h);
    }
    s_saved_peer = peer;
    s_has_saved_peer = true;
}

static void load_peer_from_nvs(void)
{
    s_has_saved_peer = false;
    nvs_handle_t h;
    if (nvs_open(BLE_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(saved_peer_t);
        if (nvs_get_blob(h, BLE_NVS_KEY_PEER, &s_saved_peer, &sz) == ESP_OK && sz == sizeof(saved_peer_t)) {
            s_has_saved_peer = true;
            ESP_LOGI(TAG, "Loaded saved keyboard '%s' (%02x:%02x:%02x:%02x:%02x:%02x, type=%u)",
                     s_saved_peer.name,
                     s_saved_peer.bda[0], s_saved_peer.bda[1], s_saved_peer.bda[2],
                     s_saved_peer.bda[3], s_saved_peer.bda[4], s_saved_peer.bda[5],
                     (unsigned)s_saved_peer.addr_type);
        }
        nvs_close(h);
    }
}

typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    char name[32];
} connect_req_t;

static void connect_task(void *arg)
{
    connect_req_t *req = (connect_req_t *)arg;
    if (req) {
        ESP_LOGI(TAG, "Opening BLE HID keyboard '%s' (%02x:%02x:%02x:%02x:%02x:%02x, type=%u)...",
                 req->name,
                 req->bda[0], req->bda[1], req->bda[2],
                 req->bda[3], req->bda[4], req->bda[5],
                 (unsigned)req->addr_type);
        esp_hidh_dev_t *dev = esp_hidh_dev_open(req->bda, ESP_HID_TRANSPORT_BLE, req->addr_type);
        if (!dev) {
            ESP_LOGW(TAG, "esp_hidh_dev_open returned NULL");
            s_connecting = false;
        } else {
            save_peer_to_nvs(req->bda, req->addr_type, req->name);
        }
        free(req);
    }
    vTaskDelete(NULL);
}

static bool is_hid_keyboard_adv(const struct ble_hs_adv_fields *fields)
{
    if (fields->appearance_is_present && fields->appearance == BLE_APPEARANCE_HID_KEYBOARD) {
        return true;
    }
    for (int i = 0; i < fields->num_uuids16; i++) {
        if (ble_uuid_u16(&fields->uuids16[i].u) == BLE_HID_SVC_UUID) {
            return true;
        }
    }
    return false;
}

static int nimble_scan_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
        case BLE_GAP_EVENT_DISC: {
            if (s_connected || s_connecting) return 0;

            const struct ble_gap_disc_desc *disc = &event->disc;
            struct ble_hs_adv_fields fields;
            if (ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data) != 0) {
                return 0;
            }

            bool is_saved = s_has_saved_peer && (memcmp(disc->addr.val, s_saved_peer.bda, 6) == 0);
            if (!is_saved && !is_hid_keyboard_adv(&fields)) {
                return 0;
            }

            char name[32] = "BLE-KBD";
            if (fields.name && fields.name_len > 0) {
                size_t n = (fields.name_len < sizeof(name) - 1) ? fields.name_len : (sizeof(name) - 1);
                memcpy(name, fields.name, n);
                name[n] = '\0';
            } else if (is_saved && s_saved_peer.name[0] != '\0') {
                strncpy(name, s_saved_peer.name, sizeof(name) - 1);
            }

            ESP_LOGI(TAG, "Found HID keyboard '%s' RSSI=%d saved=%d", name, disc->rssi, is_saved);
            ble_gap_disc_cancel();
            s_scanning = false;
            s_connecting = true;

            connect_req_t *req = (connect_req_t *)calloc(1, sizeof(connect_req_t));
            if (req) {
                memcpy(req->bda, disc->addr.val, 6);
                req->addr_type = disc->addr.type;
                strncpy(req->name, name, sizeof(req->name) - 1);
                if (xTaskCreate(connect_task, "ble_hid_conn", 4096, req, 5, NULL) != pdPASS) {
                    free(req);
                    s_connecting = false;
                }
            } else {
                s_connecting = false;
            }
            return 0;
        }
        case BLE_GAP_EVENT_DISC_COMPLETE:
            ESP_LOGI(TAG, "BLE scan complete (reason=%d)", event->disc_complete.reason);
            s_scanning = false;
            return 0;
        default:
            return 0;
    }
}

static void hidh_event_cb(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_hidh_event_t event = (esp_hidh_event_t)id;
    esp_hidh_event_data_t *param = (esp_hidh_event_data_t *)event_data;

    switch (event) {
        case ESP_HIDH_OPEN_EVENT:
            s_connecting = false;
            if (param->open.status == ESP_OK) {
                s_dev = param->open.dev;
                s_connected = true;
                ble_hid_kbd_parser_reset(&s_parser);
                const char *nm = esp_hidh_dev_name_get(s_dev);
                if (nm && nm[0] != '\0') {
                    strncpy(s_peer_name, nm, sizeof(s_peer_name) - 1);
                    s_peer_name[sizeof(s_peer_name) - 1] = '\0';
                } else if (s_has_saved_peer && s_saved_peer.name[0] != '\0') {
                    strncpy(s_peer_name, s_saved_peer.name, sizeof(s_peer_name) - 1);
                } else {
                    strcpy(s_peer_name, "ZMK-KBD");
                }
                ESP_LOGI(TAG, "HID keyboard connected: %s", s_peer_name);
                emit_status_event(KBD_EVT_CONNECTED);
            } else {
                ESP_LOGW(TAG, "HID open failed (status=%d)", param->open.status);
                s_connected = false;
                s_dev = NULL;
                emit_status_event(KBD_EVT_DISCONNECTED);
            }
            break;

        case ESP_HIDH_BATTERY_EVENT:
            s_battery_pct = param->battery.level;
            ESP_LOGD(TAG, "Keyboard battery: %d%%", s_battery_pct);
            break;

        case ESP_HIDH_INPUT_EVENT:
            if (param->input.usage == ESP_HID_USAGE_KEYBOARD && param->input.data && param->input.length > 0) {
                size_t emitted = ble_hid_kbd_parse_report(&s_parser,
                                                          param->input.data,
                                                          param->input.length,
                                                          emit_key_event,
                                                          NULL);
                if (s_repeat_timer) {
                    esp_timer_stop(s_repeat_timer);
                    if (emitted > 0 && s_parser.active_repeat_usage != 0) {
                        esp_timer_start_once(s_repeat_timer, KEY_REPEAT_DELAY_US);
                    }
                }
            }
            break;

        case ESP_HIDH_CLOSE_EVENT:
            ESP_LOGI(TAG, "HID keyboard disconnected (reason=%d)", param->close.reason);
            if (s_repeat_timer) esp_timer_stop(s_repeat_timer);
            ble_hid_kbd_parser_reset(&s_parser);
            s_connected = false;
            s_connecting = false;
            s_dev = NULL;
            s_battery_pct = -1;
            emit_status_event(KBD_EVT_DISCONNECTED);
            break;

        default:
            break;
    }
}

static void ble_on_sync(void)
{
    int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_hs_id_infer_auto failed: %d", rc);
        s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
    }
    s_synced = true;
    ESP_LOGI(TAG, "NimBLE synced (own_addr_type=%u). Starting initial keyboard scan...", (unsigned)s_own_addr_type);
    ble_hid_kbd_start_scan(15);
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset (reason=%d)", reason);
    s_synced = false;
    s_scanning = false;
}

static void nimble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t ble_hid_kbd_init(QueueHandle_t key_event_queue)
{
    if (s_initialized) return ESP_OK;
    if (!key_event_queue) return ESP_ERR_INVALID_ARG;

    s_key_queue = key_event_queue;
    ble_hid_kbd_parser_reset(&s_parser);
    load_peer_from_nvs();

    esp_timer_create_args_t targs = {
        .callback = repeat_timer_cb,
        .name = "kbd_repeat",
    };
    esp_err_t err = esp_timer_create(&targs, &s_repeat_timer);
    if (err != ESP_OK) return err;

    /* Release Classic BT memory on S3 if applicable */
    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    err = esp_bt_controller_init(&bt_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_bt_controller_init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_bt_controller_enable failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_nimble_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_nimble_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Must run esp_hidh_init() BEFORE setting ble_hs_cfg.sync_cb/reset_cb,
     * because ESP-IDF v5.3 nimble_hidh.c overwrites both callbacks with stubs. */
    esp_hidh_config_t hidh_cfg = {
        .callback = hidh_event_cb,
        .event_stack_size = 4096,
        .callback_arg = NULL,
    };
    err = esp_hidh_init(&hidh_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hidh_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Configure NimBLE security for ZMK Just-Works Secure Connections + Bonding */
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_store_config_init();

    nimble_port_freertos_init(nimble_host_task);
    s_initialized = true;
    ESP_LOGI(TAG, "BLE HID Host initialized.");
    return ESP_OK;
}

esp_err_t ble_hid_kbd_start_scan(uint32_t duration_sec)
{
    if (!s_initialized || !s_synced) return ESP_ERR_INVALID_STATE;
    if (s_connected || s_connecting) return ESP_OK;
    if (s_scanning) ble_gap_disc_cancel();

    struct ble_gap_disc_params params;
    memset(&params, 0, sizeof(params));
    params.filter_duplicates = 1;
    params.passive = 0; /* Active scan to receive Scan Response device name & UUIDs */
    params.itvl = 0x50;
    params.window = 0x30;

    int32_t dur_ms = (duration_sec == 0) ? BLE_HS_FOREVER : (int32_t)(duration_sec * 1000U);
    int rc = ble_gap_disc(s_own_addr_type, dur_ms, &params, nimble_scan_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_gap_disc failed: rc=%d", rc);
        return ESP_FAIL;
    }
    s_scanning = true;
    emit_status_event(KBD_EVT_SCANNING);
    return ESP_OK;
}

esp_err_t ble_hid_kbd_disconnect(void)
{
    if (s_scanning) {
        ble_gap_disc_cancel();
        s_scanning = false;
    }
    if (s_dev) {
        esp_hidh_dev_close(s_dev);
        s_dev = NULL;
    }
    s_connected = false;
    s_connecting = false;
    return ESP_OK;
}

esp_err_t ble_hid_kbd_clear_bonds(void)
{
    ble_hid_kbd_disconnect();
    ble_store_clear();
    nvs_handle_t h;
    if (nvs_open(BLE_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, BLE_NVS_KEY_PEER);
        nvs_commit(h);
        nvs_close(h);
    }
    s_has_saved_peer = false;
    s_peer_name[0] = '\0';
    ESP_LOGI(TAG, "Cleared all BLE bonds and saved peer.");
    return ESP_OK;
}

void ble_hid_kbd_power_down(void)
{
    if (!s_initialized) return;
    if (s_repeat_timer) {
        esp_timer_stop(s_repeat_timer);
        esp_timer_delete(s_repeat_timer);
        s_repeat_timer = NULL;
    }
    ble_hid_kbd_disconnect();
    nimble_port_stop();
    esp_nimble_deinit();
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
    s_initialized = false;
    s_synced = false;
    ESP_LOGI(TAG, "BLE HID Host powered down.");
}

bool ble_hid_kbd_is_connected(void) { return s_connected; }
bool ble_hid_kbd_is_scanning(void)  { return s_scanning; }
const char *ble_hid_kbd_peer_name(void) { return s_peer_name; }
int ble_hid_kbd_battery_level(void) { return s_battery_pct; }

#endif /* !DECK_HOST_TEST */
