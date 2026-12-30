#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ble_hid_kbd.h"
#include "doc_buffer.h"
#include "epd_jp_font.h"
#include "jp_input.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EDITOR_ACTION_NONE = 0,
    EDITOR_ACTION_SAVE,
    EDITOR_ACTION_NEW_FILE,
    EDITOR_ACTION_OPEN_FILE_LIST,
    EDITOR_ACTION_TOGGLE_ROTATION,
    EDITOR_ACTION_TOGGLE_READER,
    EDITOR_ACTION_GEMINI_MENU,
    EDITOR_ACTION_GEMINI_PARAGRAPH,
    EDITOR_ACTION_DRIVE_SYNC,
    EDITOR_ACTION_WIFI_PORTAL,
    EDITOR_ACTION_FULL_REFRESH,
    EDITOR_ACTION_BLE_SCAN,
    EDITOR_ACTION_BLE_CLEAR_BONDS,
    EDITOR_ACTION_SEARCH,
    EDITOR_ACTION_SEARCH_NEXT,
    EDITOR_ACTION_SEARCH_PREV,
} editor_action_t;

typedef struct {
    doc_buffer_t doc;
    jp_input_t jp;
    char filename[128];
    char full_path[256];
    const epd_font_t *font;
    int font_size_idx;      /* 0=16px, 1=20px, 2=24px (default) */
    int scroll_visual_line; /* First visible wrapped line */
    char toast[96];
    int64_t toast_until_us;

    /* Text range selection, visual-line column memory, and PSRAM clipboard */
    bool has_selection;
    size_t sel_anchor;
    int preferred_x;        /* Pixel X preserved across visual-line Up/Down (-1=unset) */
    char *clipboard;
    size_t clipboard_len;
} editor_state_t;

bool editor_init(editor_state_t *ed);
void editor_deinit(editor_state_t *ed);

void editor_set_font_size(editor_state_t *ed, int size_idx);
void editor_set_file(editor_state_t *ed, const char *filename, const char *full_path);
void editor_set_toast(editor_state_t *ed, const char *msg, int64_t now_us, int64_t duration_us);

/* Selection & visual-line navigation helpers */
bool editor_has_selection(const editor_state_t *ed);
bool editor_get_selection_range(const editor_state_t *ed, size_t *out_start, size_t *out_end);
void editor_set_selection(editor_state_t *ed, size_t start, size_t end);
void editor_clear_selection(editor_state_t *ed);
bool editor_move_visual_lines(editor_state_t *ed, int delta_lines, bool extend_sel);

/**
 * @brief Process one logical keyboard event in the editor.
 * @param out_needs_redraw Set true if framebuffer should be redrawn.
 * @return Optional high-level app action requested by a shortcut.
 */
editor_action_t editor_handle_key(editor_state_t *ed,
                                  const kbd_event_t *evt,
                                  bool *out_needs_redraw);

/**
 * @brief Render the editor text viewport + selection + preedit underline + cursor + status bar
 *        into the provided 1bpp framebuffer (48,000 bytes).
 */
void editor_render(editor_state_t *ed,
                   uint8_t *fb,
                   int64_t now_us,
                   const char *ble_status,
                   int bat_pct,
                   bool is_charging);

#ifdef __cplusplus
}
#endif
