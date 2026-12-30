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

uint32_t ble_hid_parse_report_map_kbd_ids(const uint8_t *map, size_t len)
{
    if (!map || len == 0) return 0;

    uint32_t kbd_mask = 0;
    uint16_t usage_page = 0;
    uint16_t last_usage = 0;
    uint8_t cur_report_id = 0;
    int col_depth = 0;
    bool in_kbd_app = false;

    size_t i = 0;
    while (i < len) {
        uint8_t b = map[i++];
        if (b == 0xFE) {
            /* Long item: next byte is data size, followed by 1-byte tag + data */
            if (i >= len) break;
            uint8_t dsz = map[i];
            i += (size_t)dsz + 2;
            continue;
        }

        uint8_t size_code = b & 0x03U;
        uint8_t item_len = (size_code == 3U) ? 4U : size_code;
        uint8_t type = (b >> 2) & 0x03U;
        uint8_t tag = (b >> 4) & 0x0FU;

        if (i + item_len > len) break;
        uint32_t val = 0;
        for (uint8_t k = 0; k < item_len; k++) {
            val |= ((uint32_t)map[i + k]) << (8U * k);
        }
        i += item_len;

        if (type == 1U) {
            /* Global item */
            if (tag == 0x0U) {
                usage_page = (uint16_t)val;
            } else if (tag == 0x8U) {
                cur_report_id = (uint8_t)val;
            }
        } else if (type == 2U) {
            /* Local item */
            if (tag == 0x0U) {
                last_usage = (uint16_t)val;
            }
        } else if (type == 0U) {
            /* Main item */
            if (tag == 0xAU) {
                /* Collection */
                if (col_depth == 0) {
                    /* Application Collection (0x01) for Generic Desktop (0x01) Keyboard (0x06) */
                    in_kbd_app = (val == 0x01U && usage_page == 0x0001U && last_usage == 0x0006U);
                }
                col_depth++;
            } else if (tag == 0xCU) {
                /* End Collection */
                if (col_depth > 0) col_depth--;
                if (col_depth == 0) in_kbd_app = false;
            } else if (tag == 0x8U) {
                /* Input item */
                if (in_kbd_app || usage_page == 0x0007U) {
                    if (cur_report_id < 32U) {
                        kbd_mask |= (1UL << cur_report_id);
                    }
                }
            }
            last_usage = 0;
        }
    }

    return kbd_mask;
}

#ifndef DECK_HOST_TEST

#include <stdio.h>
#include "esp_bt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

#include "host/ble_gap.h"
#include "host/ble_gatt.h"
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
#define BLE_BAS_SVC_UUID            0x180F
#define BLE_CHR_HID_REPORT_MAP      0x2A4B
#define BLE_CHR_HID_REPORT          0x2A4D
#define BLE_CHR_HID_PROTOCOL_MODE   0x2A4E
#define BLE_CHR_BATTERY_LEVEL       0x2A19
#define BLE_DSC_CCCD                0x2902
#define BLE_DSC_REPORT_REF          0x2908
#define BLE_APPEARANCE_HID_KEYBOARD 0x03C1

#define BLE_NVS_NS                  "deck_ble"
#define BLE_NVS_KEY_PEER            "last_peer"

#define KEY_REPEAT_DELAY_US         (420 * 1000LL)
#define KEY_REPEAT_INTERVAL_US      (65 * 1000LL)

#define HOGP_MAX_CHRS               24
#define HOGP_MAX_REPORTS            8
#define HOGP_REPORT_MAP_MAX         1024

typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    char name[32];
} saved_peer_t;

typedef struct {
    uint16_t def_handle;
    uint16_t val_handle;
    uint16_t end_handle;
    uint16_t ccc_handle;
    uint16_t rpt_ref_handle;
    uint8_t properties;
    uint8_t report_id;
    uint8_t report_type; /* 1=Input, 2=Output, 3=Feature */
    bool is_kbd;
} hogp_report_t;

typedef struct {
    bool discovery_started;
    uint16_t hid_start;
    uint16_t hid_end;
    uint16_t report_map_handle;
    uint16_t protocol_mode_handle;

    uint16_t all_chr_defs[HOGP_MAX_CHRS];
    uint8_t all_chr_count;

    hogp_report_t reports[HOGP_MAX_REPORTS];
    uint8_t report_count;
    uint8_t cur_idx;

    uint8_t report_map[HOGP_REPORT_MAP_MAX];
    size_t report_map_len;
    uint32_t kbd_report_id_mask;

    /* Optional Battery Service handles */
    uint16_t bas_start;
    uint16_t bas_end;
    uint16_t battery_val_handle;
    uint16_t battery_ccc_handle;

    uint32_t rx_log_count;
} hogp_state_t;

static QueueHandle_t s_key_queue = NULL;
static ble_hid_kbd_parser_t s_parser;
static esp_timer_handle_t s_repeat_timer = NULL;

static bool s_initialized = false;
static bool s_synced = false;
static bool s_scanning = false;
static bool s_connecting = false;
static bool s_connected = false;
static bool s_shutting_down = false;
static bool s_manual_disconnect = false;

static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static int s_battery_pct = -1;
static char s_peer_name[32] = {0};
static saved_peer_t s_saved_peer;
static saved_peer_t s_pending_peer;
static bool s_has_saved_peer = false;
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
static hogp_state_t s_hogp;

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

/* ==========================================================================
 * Asynchronous Direct NimBLE HOGP GATT Client Pipeline
 * ========================================================================== */

static void hogp_disc_next_report_dscs(uint16_t conn_handle, uint8_t idx);
static void hogp_subscribe_next_report(uint16_t conn_handle, uint8_t idx);
static void hogp_start_battery_discovery(uint16_t conn_handle);

static int on_bas_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                       struct ble_gatt_attr *attr, void *arg)
{
    (void)conn_handle;
    (void)arg;
    if (error->status == 0 && attr && attr->om && OS_MBUF_PKTLEN(attr->om) >= 1) {
        uint8_t lvl = 0;
        os_mbuf_copydata(attr->om, 0, 1, &lvl);
        s_battery_pct = (int)lvl;
        ESP_LOGI(TAG, "Keyboard battery: %d%%", s_battery_pct);
    }
    return 0;
}

static int on_bas_chr_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;
    if (error->status == 0 && chr) {
        if (ble_uuid_u16(&chr->uuid.u) == BLE_CHR_BATTERY_LEVEL) {
            s_hogp.battery_val_handle = chr->val_handle;
        }
        return 0;
    }
    if (s_hogp.battery_val_handle != 0) {
        ble_gattc_read(conn_handle, s_hogp.battery_val_handle, on_bas_read, NULL);
    }
    return 0;
}

static int on_bas_svc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_svc *svc, void *arg)
{
    (void)arg;
    if (error->status == 0 && svc) {
        s_hogp.bas_start = svc->start_handle;
        s_hogp.bas_end = svc->end_handle;
        return 0;
    }
    if (s_hogp.bas_start != 0 && s_hogp.bas_end >= s_hogp.bas_start) {
        ble_gattc_disc_all_chrs(conn_handle, s_hogp.bas_start, s_hogp.bas_end, on_bas_chr_disc, NULL);
    }
    return 0;
}

static void hogp_start_battery_discovery(uint16_t conn_handle)
{
    ble_gattc_disc_svc_by_uuid(conn_handle, BLE_UUID16_DECLARE(BLE_BAS_SVC_UUID), on_bas_svc_disc, NULL);
}

static void hogp_finish_ready(uint16_t conn_handle)
{
    s_connecting = false;
    s_connected = true;
    ble_hid_kbd_parser_reset(&s_parser);
    if (s_pending_peer.name[0] != '\0') {
        strncpy(s_peer_name, s_pending_peer.name, sizeof(s_peer_name) - 1);
        s_peer_name[sizeof(s_peer_name) - 1] = '\0';
    } else if (s_has_saved_peer && s_saved_peer.name[0] != '\0') {
        strncpy(s_peer_name, s_saved_peer.name, sizeof(s_peer_name) - 1);
        s_peer_name[sizeof(s_peer_name) - 1] = '\0';
    } else {
        strcpy(s_peer_name, "ZMK-KBD");
    }
    save_peer_to_nvs(s_pending_peer.bda, s_pending_peer.addr_type, s_peer_name);

    int kbd_cnt = 0;
    for (uint8_t i = 0; i < s_hogp.report_count; i++) {
        if (s_hogp.reports[i].is_kbd) kbd_cnt++;
    }
    ESP_LOGI(TAG, "HID keyboard ready: %s (subscribed %d keyboard report(s))", s_peer_name, kbd_cnt);
    emit_status_event(KBD_EVT_CONNECTED);

    /* Non-critical: read battery level AFTER keyboard input is already live */
    hogp_start_battery_discovery(conn_handle);
}

static int on_cccd_write(uint16_t conn_handle, const struct ble_gatt_error *error,
                         struct ble_gatt_attr *attr, void *arg)
{
    (void)arg;
    uint8_t idx = s_hogp.cur_idx;
    if (idx < s_hogp.report_count) {
        ESP_LOGI(TAG, "HID report[%u] notify enabled: val=%u ccc=%u id=%u (status=%d)",
                 (unsigned)idx,
                 (unsigned)s_hogp.reports[idx].val_handle,
                 (unsigned)(attr ? attr->handle : s_hogp.reports[idx].ccc_handle),
                 (unsigned)s_hogp.reports[idx].report_id,
                 error ? error->status : -1);
    }
    hogp_subscribe_next_report(conn_handle, (uint8_t)(idx + 1));
    return 0;
}

static void hogp_subscribe_next_report(uint16_t conn_handle, uint8_t idx)
{
    while (idx < s_hogp.report_count) {
        hogp_report_t *r = &s_hogp.reports[idx];
        if (r->is_kbd && r->ccc_handle != 0) {
            s_hogp.cur_idx = idx;
            uint8_t cccd_val[2] = {0x01, 0x00}; /* Enable GATT Notifications */
            int rc = ble_gattc_write_flat(conn_handle, r->ccc_handle, cccd_val, sizeof(cccd_val),
                                          on_cccd_write, NULL);
            if (rc == 0) {
                return;
            }
            ESP_LOGW(TAG, "ble_gattc_write_flat ccc=%u failed rc=%d", (unsigned)r->ccc_handle, rc);
        }
        idx++;
    }
    hogp_finish_ready(conn_handle);
}

static void hogp_select_and_subscribe(uint16_t conn_handle)
{
    int selected = 0;
    for (uint8_t i = 0; i < s_hogp.report_count; i++) {
        hogp_report_t *r = &s_hogp.reports[i];
        bool is_input = (r->report_type == 0 || r->report_type == 1);
        if (!is_input || r->ccc_handle == 0) {
            r->is_kbd = false;
            continue;
        }
        if (s_hogp.kbd_report_id_mask != 0) {
            bool id_match = (r->report_id < 32U) && (((s_hogp.kbd_report_id_mask >> r->report_id) & 1UL) != 0);
            r->is_kbd = id_match;
        } else {
            r->is_kbd = true;
        }
        if (r->is_kbd) selected++;
    }

    /* Safety fallback: if Report Map mask matched 0 handles, subscribe to all Input reports */
    if (selected == 0) {
        for (uint8_t i = 0; i < s_hogp.report_count; i++) {
            hogp_report_t *r = &s_hogp.reports[i];
            if ((r->report_type == 0 || r->report_type == 1) && r->ccc_handle != 0) {
                r->is_kbd = true;
                selected++;
            }
        }
    }

    ESP_LOGI(TAG, "Selecting %d/%u HID Input report(s) to subscribe (kbd_mask=0x%08lx)",
             selected, (unsigned)s_hogp.report_count, (unsigned long)s_hogp.kbd_report_id_mask);
    hogp_subscribe_next_report(conn_handle, 0);
}

static int on_rpt_ref_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                           struct ble_gatt_attr *attr, void *arg)
{
    (void)arg;
    uint8_t idx = s_hogp.cur_idx;
    if (idx < s_hogp.report_count && error && error->status == 0 && attr && attr->om) {
        uint8_t ref[2] = {0, 0};
        uint16_t n = OS_MBUF_PKTLEN(attr->om);
        if (n >= 2) {
            os_mbuf_copydata(attr->om, 0, 2, ref);
            s_hogp.reports[idx].report_id = ref[0];
            s_hogp.reports[idx].report_type = ref[1];
            ESP_LOGI(TAG, "HID report[%u]: val=%u ccc=%u ref=(id=%u, type=%u)",
                     (unsigned)idx,
                     (unsigned)s_hogp.reports[idx].val_handle,
                     (unsigned)s_hogp.reports[idx].ccc_handle,
                     (unsigned)ref[0], (unsigned)ref[1]);
        }
    }
    hogp_disc_next_report_dscs(conn_handle, (uint8_t)(idx + 1));
    return 0;
}

static int on_hid_dsc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                           uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc, void *arg)
{
    (void)chr_val_handle;
    (void)arg;
    uint8_t idx = s_hogp.cur_idx;
    if (idx >= s_hogp.report_count) return 0;

    if (error->status == 0 && dsc) {
        uint16_t u = ble_uuid_u16(&dsc->uuid.u);
        if (u == BLE_DSC_CCCD) {
            s_hogp.reports[idx].ccc_handle = dsc->handle;
        } else if (u == BLE_DSC_REPORT_REF) {
            s_hogp.reports[idx].rpt_ref_handle = dsc->handle;
        }
        return 0;
    }

    /* Descriptor discovery finished for reports[idx] -> read Report Reference (0x2908) if present */
    if (s_hogp.reports[idx].rpt_ref_handle != 0) {
        int rc = ble_gattc_read(conn_handle, s_hogp.reports[idx].rpt_ref_handle, on_rpt_ref_read, NULL);
        if (rc == 0) return 0;
        ESP_LOGW(TAG, "ble_gattc_read rpt_ref=%u failed rc=%d",
                 (unsigned)s_hogp.reports[idx].rpt_ref_handle, rc);
    }
    hogp_disc_next_report_dscs(conn_handle, (uint8_t)(idx + 1));
    return 0;
}

static void hogp_disc_next_report_dscs(uint16_t conn_handle, uint8_t idx)
{
    while (idx < s_hogp.report_count) {
        hogp_report_t *r = &s_hogp.reports[idx];
        s_hogp.cur_idx = idx;
        if (r->val_handle < r->end_handle) {
            int rc = ble_gattc_disc_all_dscs(conn_handle, r->val_handle, r->end_handle,
                                             on_hid_dsc_disc, NULL);
            if (rc == 0) return;
            ESP_LOGW(TAG, "ble_gattc_disc_all_dscs(%u..%u) failed rc=%d",
                     (unsigned)r->val_handle, (unsigned)r->end_handle, rc);
        }
        idx++;
    }
    hogp_select_and_subscribe(conn_handle);
}

static int on_report_map_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                              struct ble_gatt_attr *attr, void *arg)
{
    (void)arg;
    if (error->status == 0 && attr && attr->om) {
        uint16_t chunk_len = OS_MBUF_PKTLEN(attr->om);
        size_t off = attr->offset;
        if (off < HOGP_REPORT_MAP_MAX) {
            size_t avail = HOGP_REPORT_MAP_MAX - off;
            size_t cp = (chunk_len < avail) ? chunk_len : avail;
            os_mbuf_copydata(attr->om, 0, (int)cp, s_hogp.report_map + off);
            if (off + cp > s_hogp.report_map_len) {
                s_hogp.report_map_len = off + cp;
            }
        }
        return 0;
    }

    s_hogp.kbd_report_id_mask = ble_hid_parse_report_map_kbd_ids(s_hogp.report_map, s_hogp.report_map_len);
    ESP_LOGI(TAG, "HID Report Map read (%u bytes, status=%d) -> kbd_report_id_mask=0x%08lx",
             (unsigned)s_hogp.report_map_len, error ? error->status : -1,
             (unsigned long)s_hogp.kbd_report_id_mask);
    hogp_disc_next_report_dscs(conn_handle, 0);
    return 0;
}

static int on_hid_chr_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;
    if (error->status == 0 && chr) {
        if (s_hogp.all_chr_count < HOGP_MAX_CHRS) {
            s_hogp.all_chr_defs[s_hogp.all_chr_count++] = chr->def_handle;
        }
        uint16_t u = ble_uuid_u16(&chr->uuid.u);
        if (u == BLE_CHR_HID_REPORT_MAP) {
            s_hogp.report_map_handle = chr->val_handle;
        } else if (u == BLE_CHR_HID_PROTOCOL_MODE) {
            s_hogp.protocol_mode_handle = chr->val_handle;
        } else if (u == BLE_CHR_HID_REPORT && (chr->properties & BLE_GATT_CHR_PROP_NOTIFY)) {
            if (s_hogp.report_count < HOGP_MAX_REPORTS) {
                hogp_report_t *r = &s_hogp.reports[s_hogp.report_count++];
                memset(r, 0, sizeof(*r));
                r->def_handle = chr->def_handle;
                r->val_handle = chr->val_handle;
                r->properties = chr->properties;
            }
        }
        return 0;
    }

    /* Compute accurate end_handle for each NOTIFY Report characteristic */
    for (uint8_t i = 0; i < s_hogp.report_count; i++) {
        uint16_t end_h = s_hogp.hid_end;
        for (uint8_t c = 0; c < s_hogp.all_chr_count; c++) {
            if (s_hogp.all_chr_defs[c] > s_hogp.reports[i].val_handle) {
                end_h = (uint16_t)(s_hogp.all_chr_defs[c] - 1U);
                break;
            }
        }
        s_hogp.reports[i].end_handle = end_h;
    }

    ESP_LOGI(TAG, "HID Service chrs: total=%u notify_reports=%u report_map_h=%u",
             (unsigned)s_hogp.all_chr_count, (unsigned)s_hogp.report_count,
             (unsigned)s_hogp.report_map_handle);

    if (s_hogp.report_count == 0) {
        ESP_LOGW(TAG, "No HID NOTIFY report characteristics found!");
        s_connecting = false;
        return 0;
    }

    if (s_hogp.report_map_handle != 0) {
        int rc = ble_gattc_read_long(conn_handle, s_hogp.report_map_handle, 0, on_report_map_read, NULL);
        if (rc == 0) return 0;
        ESP_LOGW(TAG, "ble_gattc_read_long(report_map) failed rc=%d; continuing without map", rc);
    }
    hogp_disc_next_report_dscs(conn_handle, 0);
    return 0;
}

static int on_hid_svc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_svc *svc, void *arg)
{
    (void)arg;
    if (error->status == 0 && svc) {
        s_hogp.hid_start = svc->start_handle;
        s_hogp.hid_end = svc->end_handle;
        return 0;
    }

    if (s_hogp.hid_start == 0 || s_hogp.hid_end < s_hogp.hid_start) {
        ESP_LOGW(TAG, "HID Service (0x1812) not found (status=%d)", error ? error->status : -1);
        s_connecting = false;
        return 0;
    }

    ESP_LOGI(TAG, "Found HID Service: handles %u..%u", (unsigned)s_hogp.hid_start, (unsigned)s_hogp.hid_end);
    int rc = ble_gattc_disc_all_chrs(conn_handle, s_hogp.hid_start, s_hogp.hid_end, on_hid_chr_disc, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gattc_disc_all_chrs failed rc=%d", rc);
        s_connecting = false;
    }
    return 0;
}

static void hogp_start_discovery(uint16_t conn_handle)
{
    if (s_hogp.discovery_started) return;
    s_hogp.discovery_started = true;
    ESP_LOGI(TAG, "Starting HOGP GATT discovery (conn_handle=%u)...", (unsigned)conn_handle);
    int rc = ble_gattc_disc_svc_by_uuid(conn_handle, BLE_UUID16_DECLARE(BLE_HID_SVC_UUID),
                                        on_hid_svc_disc, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gattc_disc_svc_by_uuid(0x1812) failed rc=%d", rc);
        s_connecting = false;
    }
}

/* ==========================================================================
 * NimBLE GAP Event Handler (Scan + Connect + Security + Notify)
 * ========================================================================== */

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

static int nimble_gap_event_cb(struct ble_gap_event *event, void *arg)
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

            memset(&s_pending_peer, 0, sizeof(s_pending_peer));
            memcpy(s_pending_peer.bda, disc->addr.val, 6);
            s_pending_peer.addr_type = disc->addr.type;
            strncpy(s_pending_peer.name, name, sizeof(s_pending_peer.name) - 1);

            int rc = ble_gap_connect(s_own_addr_type, &disc->addr, 15000, NULL, nimble_gap_event_cb, NULL);
            if (rc != 0) {
                ESP_LOGW(TAG, "ble_gap_connect failed rc=%d", rc);
                s_connecting = false;
            }
            return 0;
        }

        case BLE_GAP_EVENT_DISC_COMPLETE:
            ESP_LOGI(TAG, "BLE scan complete (reason=%d)", event->disc_complete.reason);
            s_scanning = false;
            return 0;

        case BLE_GAP_EVENT_CONNECT: {
            if (event->connect.status != 0) {
                ESP_LOGW(TAG, "BLE connect failed (status=%d)", event->connect.status);
                s_connecting = false;
                s_connected = false;
                s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
                emit_status_event(KBD_EVT_DISCONNECTED);
                return 0;
            }

            s_conn_handle = event->connect.conn_handle;
            memset(&s_hogp, 0, sizeof(s_hogp));
            ESP_LOGI(TAG, "Connected to '%s' (conn_handle=%u). Negotiating MTU & security...",
                     s_pending_peer.name, (unsigned)s_conn_handle);

            ble_att_set_preferred_mtu(BLE_ATT_MTU_MAX);
            ble_gattc_exchange_mtu(s_conn_handle, NULL, NULL);

            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(s_conn_handle, &desc) == 0 && desc.sec_state.encrypted) {
                hogp_start_discovery(s_conn_handle);
            } else {
                int rc = ble_gap_security_initiate(s_conn_handle);
                if (rc == BLE_HS_EALREADY) {
                    hogp_start_discovery(s_conn_handle);
                } else if (rc != 0) {
                    ESP_LOGW(TAG, "ble_gap_security_initiate rc=%d; attempting discovery anyway", rc);
                    hogp_start_discovery(s_conn_handle);
                }
            }
            return 0;
        }

        case BLE_GAP_EVENT_ENC_CHANGE: {
            struct ble_gap_conn_desc desc;
            int encrypted = 0, bonded = 0;
            if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0) {
                encrypted = desc.sec_state.encrypted;
                bonded = desc.sec_state.bonded;
            }
            ESP_LOGI(TAG, "ENC_CHANGE status=%d encrypted=%d bonded=%d",
                     event->enc_change.status, encrypted, bonded);
            if (event->enc_change.status == 0) {
                hogp_start_discovery(event->enc_change.conn_handle);
            } else {
                ESP_LOGW(TAG, "Encryption failed (status=%d); check keyboard bond or Ctrl+Shift+B",
                         event->enc_change.status);
            }
            return 0;
        }

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
                ble_store_util_delete_peer(&desc.peer_id_addr);
            }
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        case BLE_GAP_EVENT_NOTIFY_RX: {
            if (event->notify_rx.conn_handle != s_conn_handle || !event->notify_rx.om) return 0;
            uint16_t h = event->notify_rx.attr_handle;
            uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);

            if (h == s_hogp.battery_val_handle && len >= 1) {
                uint8_t lvl = 0;
                os_mbuf_copydata(event->notify_rx.om, 0, 1, &lvl);
                s_battery_pct = (int)lvl;
                return 0;
            }

            bool matched = false;
            for (uint8_t i = 0; i < s_hogp.report_count; i++) {
                if (s_hogp.reports[i].val_handle == h && s_hogp.reports[i].is_kbd) {
                    matched = true;
                    break;
                }
            }
            if (!matched || len == 0) return 0;

            uint8_t buf[64];
            size_t cp = (len < sizeof(buf)) ? len : sizeof(buf);
            os_mbuf_copydata(event->notify_rx.om, 0, (int)cp, buf);

            if (s_hogp.rx_log_count < 6) {
                s_hogp.rx_log_count++;
                ESP_LOGI(TAG, "HID RX handle=%u len=%u [0..3]=%02x %02x %02x %02x",
                         (unsigned)h, (unsigned)cp,
                         cp > 0 ? buf[0] : 0, cp > 1 ? buf[1] : 0,
                         cp > 2 ? buf[2] : 0, cp > 3 ? buf[3] : 0);
            }

            size_t emitted = ble_hid_kbd_parse_report(&s_parser, buf, cp, emit_key_event, NULL);
            if (s_repeat_timer) {
                esp_timer_stop(s_repeat_timer);
                if (emitted > 0 && s_parser.active_repeat_usage != 0) {
                    esp_timer_start_once(s_repeat_timer, KEY_REPEAT_DELAY_US);
                }
            }
            return 0;
        }

        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "HID keyboard disconnected (reason=%d)", event->disconnect.reason);
            if (s_repeat_timer) esp_timer_stop(s_repeat_timer);
            ble_hid_kbd_parser_reset(&s_parser);
            memset(&s_hogp, 0, sizeof(s_hogp));
            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            s_connected = false;
            s_connecting = false;
            s_battery_pct = -1;
            emit_status_event(KBD_EVT_DISCONNECTED);
            if (!s_shutting_down && !s_manual_disconnect && s_synced) {
                ble_hid_kbd_start_scan(20);
            }
            return 0;

        default:
            return 0;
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
    esp_err_t serr = ble_hid_kbd_start_scan(20);
    ESP_LOGI(TAG, "NimBLE synced (own_addr_type=%u). Initial/wakeup scan: %s",
             (unsigned)s_own_addr_type, esp_err_to_name(serr));
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset (reason=%d)", reason);
    s_synced = false;
    s_scanning = false;
    s_connecting = false;
    s_connected = false;
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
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
    s_shutting_down = false;
    s_manual_disconnect = false;
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    memset(&s_hogp, 0, sizeof(s_hogp));
    ble_hid_kbd_parser_reset(&s_parser);
    load_peer_from_nvs();

    esp_timer_create_args_t targs = {
        .callback = repeat_timer_cb,
        .name = "kbd_repeat",
    };
    esp_err_t err = esp_timer_create(&targs, &s_repeat_timer);
    if (err != ESP_OK) return err;

    /* Release Classic BT memory on ESP32-S3 before NimBLE init */
    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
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

    /* Mark initialized BEFORE starting NimBLE host task so ble_on_sync() can
     * immediately trigger the initial/wakeup BLE scan without racing. */
    s_initialized = true;
    nimble_port_freertos_init(nimble_host_task);
    ESP_LOGI(TAG, "Direct NimBLE HOGP Host initialized.");
    return ESP_OK;
}

esp_err_t ble_hid_kbd_start_scan(uint32_t duration_sec)
{
    if (!s_initialized || !s_synced || s_shutting_down) return ESP_ERR_INVALID_STATE;
    if (s_connected || s_connecting) return ESP_OK;
    s_manual_disconnect = false;
    if (s_scanning) ble_gap_disc_cancel();

    struct ble_gap_disc_params params;
    memset(&params, 0, sizeof(params));
    params.filter_duplicates = 1;
    params.passive = 0; /* Active scan to receive Scan Response device name & UUIDs */
    params.itvl = 0x50;
    params.window = 0x30;

    int32_t dur_ms = (duration_sec == 0) ? BLE_HS_FOREVER : (int32_t)(duration_sec * 1000U);
    int rc = ble_gap_disc(s_own_addr_type, dur_ms, &params, nimble_gap_event_cb, NULL);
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
    s_manual_disconnect = true;
    if (s_scanning) {
        ble_gap_disc_cancel();
        s_scanning = false;
    }
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    }
    s_connected = false;
    s_connecting = false;
    s_battery_pct = -1;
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
    s_shutting_down = true;
    if (s_repeat_timer) {
        esp_timer_stop(s_repeat_timer);
        esp_timer_delete(s_repeat_timer);
        s_repeat_timer = NULL;
    }
    ble_hid_kbd_disconnect();
    nimble_port_stop();
    nimble_port_deinit();
    s_initialized = false;
    s_synced = false;
    ESP_LOGI(TAG, "BLE HID Host powered down.");
}

bool ble_hid_kbd_is_connected(void) { return s_connected; }
bool ble_hid_kbd_is_scanning(void)  { return s_scanning; }
const char *ble_hid_kbd_peer_name(void) { return s_peer_name; }
int ble_hid_kbd_battery_level(void) { return s_battery_pct; }

#endif /* !DECK_HOST_TEST */
