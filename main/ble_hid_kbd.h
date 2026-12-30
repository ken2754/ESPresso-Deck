#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef DECK_HOST_TEST
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#else
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Normalized modifier flags (combining Left and Right) */
#define KBD_MOD_CTRL    (1U << 0)
#define KBD_MOD_SHIFT   (1U << 1)
#define KBD_MOD_ALT     (1U << 2)
#define KBD_MOD_GUI     (1U << 3)

/* Raw HID modifier byte bitmasks */
#define HID_MOD_LCTRL   (1U << 0)
#define HID_MOD_LSHIFT  (1U << 1)
#define HID_MOD_LALT    (1U << 2)
#define HID_MOD_LGUI    (1U << 3)
#define HID_MOD_RCTRL   (1U << 4)
#define HID_MOD_RSHIFT  (1U << 5)
#define HID_MOD_RALT    (1U << 6)
#define HID_MOD_RGUI    (1U << 7)

/* Standard USB HID Usage IDs (Page 0x07) */
#define HID_KEY_A           0x04
#define HID_KEY_Z           0x1D
#define HID_KEY_1           0x1E
#define HID_KEY_0           0x27
#define HID_KEY_ENTER       0x28
#define HID_KEY_ESC         0x29
#define HID_KEY_BACKSPACE   0x2A
#define HID_KEY_TAB         0x2B
#define HID_KEY_SPACE       0x2C
#define HID_KEY_MINUS       0x2D
#define HID_KEY_EQUAL       0x2E
#define HID_KEY_LBRACKET    0x2F
#define HID_KEY_RBRACKET    0x30
#define HID_KEY_BACKSLASH   0x31
#define HID_KEY_SEMICOLON   0x33
#define HID_KEY_APOSTROPHE  0x34
#define HID_KEY_GRAVE       0x35
#define HID_KEY_COMMA       0x36
#define HID_KEY_DOT         0x37
#define HID_KEY_SLASH       0x38
#define HID_KEY_CAPS_LOCK   0x39
#define HID_KEY_F1          0x3A
#define HID_KEY_F12         0x45
#define HID_KEY_HOME        0x4A
#define HID_KEY_PAGE_UP     0x4B
#define HID_KEY_DELETE      0x4C
#define HID_KEY_END         0x4D
#define HID_KEY_PAGE_DOWN   0x4E
#define HID_KEY_RIGHT       0x4F
#define HID_KEY_LEFT        0x50
#define HID_KEY_DOWN        0x51
#define HID_KEY_UP          0x52
#define HID_KEY_KP_ENTER    0x58
#define HID_KEY_LANG1       0x90  /* Kana / IME On (ZMK Extended NKRO) */
#define HID_KEY_LANG2       0x91  /* Eisu / IME Off (ZMK Extended NKRO) */

typedef enum {
    KBD_KEY_NONE = 0,
    KBD_KEY_CHAR,
    KBD_KEY_ENTER,
    KBD_KEY_BACKSPACE,
    KBD_KEY_DELETE,
    KBD_KEY_TAB,
    KBD_KEY_ESC,
    KBD_KEY_UP,
    KBD_KEY_DOWN,
    KBD_KEY_LEFT,
    KBD_KEY_RIGHT,
    KBD_KEY_HOME,
    KBD_KEY_END,
    KBD_KEY_PAGE_UP,
    KBD_KEY_PAGE_DOWN,
    KBD_KEY_CAPS_LOCK,
    KBD_KEY_LANG1,
    KBD_KEY_LANG2,
    KBD_KEY_F1,
    KBD_KEY_F2,
    KBD_KEY_F3,
    KBD_KEY_F4,
    KBD_KEY_F5,
    KBD_KEY_F6,
    KBD_KEY_F7,
    KBD_KEY_F8,
    KBD_KEY_F9,
    KBD_KEY_F10,
    KBD_KEY_F11,
    KBD_KEY_F12,
    KBD_EVT_CONNECTED,
    KBD_EVT_DISCONNECTED,
    KBD_EVT_SCANNING,
} kbd_key_t;

typedef struct {
    kbd_key_t key;
    uint8_t usage;
    uint8_t modifiers;  /* KBD_MOD_* bitmask */
    char ascii;         /* Printable US ASCII char when key == KBD_KEY_CHAR, else 0 */
    bool is_repeat;
} kbd_event_t;

/* Stateful HID report parser supporting both ZMK NKRO (15B/21B) and Boot 6KRO (8B) */
#define BLE_HID_MAX_USAGE_BITS 160 /* Covers Usage 0x00..0x9F (ZMK Extended NKRO = 0x97) */
#define BLE_HID_BITMAP_BYTES   (BLE_HID_MAX_USAGE_BITS / 8)

typedef struct {
    uint8_t prev_raw_mods;
    uint8_t prev_bitmap[BLE_HID_BITMAP_BYTES];
    uint8_t active_repeat_usage;
    uint8_t active_repeat_mods;
} ble_hid_kbd_parser_t;

typedef void (*ble_hid_key_cb_t)(const kbd_event_t *evt, void *user_ctx);

void ble_hid_kbd_parser_reset(ble_hid_kbd_parser_t *p);

/**
 * @brief Translate a HID Usage ID + raw modifier byte using US physical keyboard layout.
 */
bool ble_hid_kbd_translate_us(uint8_t usage, uint8_t raw_mods, kbd_event_t *out_evt);

/**
 * @brief Parse a raw HID Keyboard input report (auto-detecting 6KRO 8B vs ZMK NKRO 15B/21B)
 *        and invoke `cb` for every newly pressed key.
 * @return Number of new key-down events emitted.
 */
size_t ble_hid_kbd_parse_report(ble_hid_kbd_parser_t *p,
                                const uint8_t *report,
                                size_t len,
                                ble_hid_key_cb_t cb,
                                void *user_ctx);

/**
 * @brief Parse a USB/BLE HID Report Map descriptor and return a bitmask of Report IDs
 *        (bits 1..31, or bit 0 if un-ID'd) belonging to Keyboard (Usage Page 0x01, Usage 0x06).
 */
uint32_t ble_hid_parse_report_map_kbd_ids(const uint8_t *map, size_t len);

#ifndef DECK_HOST_TEST
esp_err_t ble_hid_kbd_init(QueueHandle_t key_event_queue);
esp_err_t ble_hid_kbd_start_scan(uint32_t duration_sec);
esp_err_t ble_hid_kbd_disconnect(void);
esp_err_t ble_hid_kbd_clear_bonds(void);
void ble_hid_kbd_power_down(void);

bool ble_hid_kbd_is_connected(void);
bool ble_hid_kbd_is_scanning(void);
const char *ble_hid_kbd_peer_name(void);
int ble_hid_kbd_battery_level(void); /* 0..100 or -1 if unknown */
#endif

#ifdef __cplusplus
}
#endif
