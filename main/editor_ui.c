#include "editor_ui.h"
#include "epd_gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DECK_HOST_TEST
#include "esp_heap_caps.h"
static void *ed_alloc(size_t sz)
{
    void *p = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(sz);
}
#else
static void *ed_alloc(size_t sz)
{
    return malloc(sz);
}
#endif

#define EDITOR_MARGIN_X     16
#define EDITOR_TOP_H        26
#define EDITOR_MARGIN_TOP   (EDITOR_TOP_H + 6)
#define EDITOR_STATUS_H     28
#define EDITOR_LINE_GAP     4
#define EDITOR_MAX_VLINES   2048

typedef struct {
    size_t byte_start;
    size_t byte_end;
} visual_line_t;

static visual_line_t s_vlines[EDITOR_MAX_VLINES];

static const char *s_font_names[3] = { "jp_16_reg", "jp_20_reg", "jp_24_reg" };

/* Read one UTF-8 codepoint from doc_buffer starting at byte pos */
static uint32_t doc_utf8_at(const doc_buffer_t *doc, size_t *pos, size_t total_len)
{
    if (*pos >= total_len) return 0;
    uint8_t c0 = (uint8_t)doc_buf_char_at(doc, *pos);
    if (c0 < 0x80) {
        *pos += 1;
        return c0;
    }
    if ((c0 & 0xE0) == 0xC0 && *pos + 1 < total_len) {
        uint8_t c1 = (uint8_t)doc_buf_char_at(doc, *pos + 1);
        *pos += 2;
        return ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(c1 & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && *pos + 2 < total_len) {
        uint8_t c1 = (uint8_t)doc_buf_char_at(doc, *pos + 1);
        uint8_t c2 = (uint8_t)doc_buf_char_at(doc, *pos + 2);
        *pos += 3;
        return ((uint32_t)(c0 & 0x0F) << 12) |
               ((uint32_t)(c1 & 0x3F) << 6) |
               (uint32_t)(c2 & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && *pos + 3 < total_len) {
        uint8_t c1 = (uint8_t)doc_buf_char_at(doc, *pos + 1);
        uint8_t c2 = (uint8_t)doc_buf_char_at(doc, *pos + 2);
        uint8_t c3 = (uint8_t)doc_buf_char_at(doc, *pos + 3);
        *pos += 4;
        return ((uint32_t)(c0 & 0x07) << 18) |
               ((uint32_t)(c1 & 0x3F) << 12) |
               ((uint32_t)(c2 & 0x3F) << 6) |
               (uint32_t)(c3 & 0x3F);
    }
    *pos += 1;
    return '?';
}

/* Compute wrapped visual lines using active display width & font */
static int compute_visual_lines(const editor_state_t *ed,
                                const epd_font_t *font,
                                visual_line_t *vlines,
                                int max_vlines,
                                int *out_cursor_vline,
                                int *out_cursor_x)
{
    if (out_cursor_vline) *out_cursor_vline = 0;
    if (out_cursor_x) *out_cursor_x = 0;
    if (!ed || !font || !vlines || max_vlines <= 0) return 0;

    int cw = epd_gfx_width();
    int max_w = cw - (EDITOR_MARGIN_X * 2);
    if (max_w < 32) max_w = 32;

    size_t total_len = doc_buf_length(&ed->doc);
    size_t cursor_pos = doc_buf_cursor(&ed->doc);
    const char *preedit = jp_input_preedit(&ed->jp);
    int preedit_w = (preedit[0] != '\0') ? epd_gfx_measure_text(font, preedit) : 0;

    int vline_count = 0;
    int cursor_vline = 0;
    int cursor_x = 0;
    size_t pos = 0;

    while (vline_count < max_vlines) {
        size_t line_start = pos;
        int cur_w = 0;
        bool ended_by_nl = false;
        bool cursor_on_this_line = false;
        int line_cursor_x = 0;

        if (cursor_pos == pos) {
            cursor_on_this_line = true;
            line_cursor_x = 0;
        }

        while (pos < total_len) {
            if (pos == cursor_pos) {
                if (preedit_w > 0 && cur_w + preedit_w > max_w && pos > line_start) {
                    cursor_on_this_line = false;
                    break;
                }
                cursor_on_this_line = true;
                line_cursor_x = cur_w;
                cur_w += preedit_w;
            }
            size_t next_pos = pos;
            uint32_t cp = doc_utf8_at(&ed->doc, &next_pos, total_len);
            if (cp == '\n') {
                ended_by_nl = true;
                pos = next_pos;
                break;
            }
            int adv = epd_gfx_char_advance(font, cp);
            if (cur_w + adv > max_w && pos > line_start) {
                /* If cursor was at this exact byte that wraps to next line,
                 * let the next line claim cursor_vline at x=0. */
                if (pos == cursor_pos) {
                    cursor_on_this_line = false;
                }
                break;
            }
            cur_w += adv;
            pos = next_pos;
        }

        if (!ended_by_nl && pos == total_len && cursor_pos == total_len) {
            cursor_on_this_line = true;
            line_cursor_x = cur_w;
        }

        vlines[vline_count].byte_start = line_start;
        vlines[vline_count].byte_end = ended_by_nl ? (pos - 1) : pos;
        if (cursor_on_this_line) {
            cursor_vline = vline_count;
            cursor_x = line_cursor_x;
        }
        vline_count++;

        if (pos >= total_len) {
            if (ended_by_nl && vline_count < max_vlines) {
                vlines[vline_count].byte_start = total_len;
                vlines[vline_count].byte_end = total_len;
                if (cursor_pos == total_len) {
                    cursor_vline = vline_count;
                    cursor_x = 0;
                }
                vline_count++;
            }
            break;
        }
    }

    if (out_cursor_vline) *out_cursor_vline = cursor_vline;
    if (out_cursor_x) *out_cursor_x = cursor_x;
    return vline_count;
}

bool editor_init(editor_state_t *ed)
{
    if (!ed) return false;
    memset(ed, 0, sizeof(*ed));
    if (!doc_buf_init(&ed->doc, 32768)) {
        return false;
    }
    jp_input_init(&ed->jp, JP_MODE_HIRAGANA);
    ed->font_size_idx = 2; /* 24px default */
    ed->preferred_x = -1;
    editor_set_font_size(ed, 2);
    strcpy(ed->filename, "untitled.md");
    strcpy(ed->full_path, "/sdcard/notes/untitled.md");
    return true;
}

void editor_deinit(editor_state_t *ed)
{
    if (!ed) return;
    doc_buf_free(&ed->doc);
    free(ed->clipboard);
    ed->clipboard = NULL;
    ed->clipboard_len = 0;
}

void editor_set_font_size(editor_state_t *ed, int size_idx)
{
    if (!ed) return;
    if (size_idx < 0) size_idx = 0;
    if (size_idx > 2) size_idx = 2;
    ed->font_size_idx = size_idx;
    ed->preferred_x = -1;
    ed->font = epd_jp_font_get(s_font_names[size_idx]);
    if (!ed->font) {
        ed->font = epd_jp_font_get("jp_24_reg");
    }
    if (ed->font) {
        /* Keep active typing font's ASCII/Kana/Punctuation hot in Internal SRAM L1 */
        epd_jp_font_set_hot_font(ed->font);
    }
}

void editor_set_file(editor_state_t *ed, const char *filename, const char *full_path)
{
    if (!ed) return;
    if (filename) {
        strncpy(ed->filename, filename, sizeof(ed->filename) - 1);
        ed->filename[sizeof(ed->filename) - 1] = '\0';
    }
    if (full_path) {
        strncpy(ed->full_path, full_path, sizeof(ed->full_path) - 1);
        ed->full_path[sizeof(ed->full_path) - 1] = '\0';
    }
    ed->scroll_visual_line = 0;
    ed->has_selection = false;
    ed->sel_anchor = 0;
    ed->preferred_x = -1;
}

void editor_set_toast(editor_state_t *ed, const char *msg, int64_t now_us, int64_t duration_us)
{
    if (!ed) return;
    if (msg) {
        strncpy(ed->toast, msg, sizeof(ed->toast) - 1);
        ed->toast[sizeof(ed->toast) - 1] = '\0';
        ed->toast_until_us = now_us + duration_us;
    } else {
        ed->toast[0] = '\0';
        ed->toast_until_us = 0;
    }
}

static void queue_deferred_toast(editor_state_t *ed, const char *msg)
{
    if (!ed || !msg) return;
    strncpy(ed->toast, msg, sizeof(ed->toast) - 1);
    ed->toast[sizeof(ed->toast) - 1] = '\0';
    ed->toast_until_us = -1; /* Resolved on next editor_render() */
}

bool editor_has_selection(const editor_state_t *ed)
{
    if (!ed || !ed->has_selection) return false;
    size_t len = doc_buf_length(&ed->doc);
    size_t anc = (ed->sel_anchor <= len) ? ed->sel_anchor : len;
    return anc != doc_buf_cursor(&ed->doc);
}

bool editor_get_selection_range(const editor_state_t *ed, size_t *out_start, size_t *out_end)
{
    if (!editor_has_selection(ed)) return false;
    size_t len = doc_buf_length(&ed->doc);
    size_t a = (ed->sel_anchor <= len) ? ed->sel_anchor : len;
    size_t b = doc_buf_cursor(&ed->doc);
    if (a > b) {
        size_t tmp = a;
        a = b;
        b = tmp;
    }
    if (a >= b) return false;
    if (out_start) *out_start = a;
    if (out_end) *out_end = b;
    return true;
}

void editor_set_selection(editor_state_t *ed, size_t start, size_t end)
{
    if (!ed) return;
    size_t len = doc_buf_length(&ed->doc);
    if (start > len) start = len;
    if (end > len) end = len;
    doc_buf_move_to(&ed->doc, end);
    ed->sel_anchor = start;
    ed->has_selection = (start != doc_buf_cursor(&ed->doc));
    ed->preferred_x = -1;
}

void editor_clear_selection(editor_state_t *ed)
{
    if (!ed) return;
    ed->has_selection = false;
    ed->sel_anchor = 0;
}

static void begin_or_clear_selection(editor_state_t *ed, bool extend_sel)
{
    if (!ed) return;
    if (extend_sel) {
        if (!ed->has_selection) {
            ed->sel_anchor = doc_buf_cursor(&ed->doc);
            ed->has_selection = true;
        }
    } else {
        editor_clear_selection(ed);
    }
}

static bool delete_active_selection(editor_state_t *ed)
{
    size_t s = 0, e = 0;
    if (!editor_get_selection_range(ed, &s, &e)) {
        editor_clear_selection(ed);
        return false;
    }
    bool ok = doc_buf_delete_range(&ed->doc, s, e);
    editor_clear_selection(ed);
    ed->preferred_x = -1;
    return ok;
}

static bool copy_selection_to_clipboard(editor_state_t *ed)
{
    size_t s = 0, e = 0;
    if (!editor_get_selection_range(ed, &s, &e)) return false;
    size_t slen = e - s;
    char *buf = (char *)ed_alloc(slen + 1);
    if (!buf) return false;
    size_t n = doc_buf_copy_range(&ed->doc, s, slen, buf, slen + 1);
    free(ed->clipboard);
    ed->clipboard = buf;
    ed->clipboard_len = n;
    return true;
}

bool editor_move_visual_lines(editor_state_t *ed, int delta_lines, bool extend_sel)
{
    if (!ed || delta_lines == 0) return false;

    const epd_font_t *font = ed->font ? ed->font : epd_jp_font_get("jp_24_reg");
    if (!font) {
        begin_or_clear_selection(ed, extend_sel);
        int steps = (delta_lines < 0) ? -delta_lines : delta_lines;
        for (int i = 0; i < steps; i++) {
            if (delta_lines < 0) doc_buf_move_up(&ed->doc);
            else doc_buf_move_down(&ed->doc);
        }
        return true;
    }

    int cursor_vline = 0;
    int cursor_x = 0;
    int vline_count = compute_visual_lines(ed, font, s_vlines, EDITOR_MAX_VLINES,
                                           &cursor_vline, &cursor_x);
    if (vline_count <= 0) return false;

    if (ed->preferred_x < 0) {
        ed->preferred_x = cursor_x;
    }

    int target_vl = cursor_vline + delta_lines;
    size_t total_len = doc_buf_length(&ed->doc);
    size_t new_pos = doc_buf_cursor(&ed->doc);

    if (target_vl < 0) {
        target_vl = 0;
        if (cursor_vline == 0) {
            new_pos = 0;
            begin_or_clear_selection(ed, extend_sel);
            doc_buf_move_to(&ed->doc, new_pos);
            return true;
        }
    } else if (target_vl >= vline_count) {
        target_vl = vline_count - 1;
        if (cursor_vline == vline_count - 1) {
            new_pos = total_len;
            begin_or_clear_selection(ed, extend_sel);
            doc_buf_move_to(&ed->doc, new_pos);
            return true;
        }
    }

    size_t line_start = s_vlines[target_vl].byte_start;
    size_t line_end = s_vlines[target_vl].byte_end;
    bool is_wrapped_line = (target_vl + 1 < vline_count) &&
                           (line_end == s_vlines[target_vl + 1].byte_start);

    size_t best_pos = line_start;
    int best_diff = abs(ed->preferred_x);
    int x = 0;
    size_t p = line_start;

    while (p < line_end) {
        size_t next_p = p;
        uint32_t cp = doc_utf8_at(&ed->doc, &next_p, line_end);
        int adv = epd_gfx_char_advance(font, cp);
        x += adv;
        if (is_wrapped_line && next_p >= line_end) {
            /* On a soft-wrapped line, byte_end belongs to the next visual line (x=0). */
            break;
        }
        int diff = abs(x - ed->preferred_x);
        if (diff <= best_diff) {
            best_diff = diff;
            best_pos = next_p;
        }
        p = next_p;
    }

    begin_or_clear_selection(ed, extend_sel);
    doc_buf_move_to(&ed->doc, best_pos);
    return true;
}

static void flush_preedit_to_doc(editor_state_t *ed, bool commit_raw)
{
    char committed[32];
    size_t n = jp_input_flush(&ed->jp, commit_raw, committed, sizeof(committed));
    if (n > 0) {
        doc_buf_insert(&ed->doc, committed, n);
        ed->preferred_x = -1;
    }
}

editor_action_t editor_handle_key(editor_state_t *ed,
                                  const kbd_event_t *evt,
                                  bool *out_needs_redraw)
{
    if (out_needs_redraw) *out_needs_redraw = false;
    if (!ed || !evt) return EDITOR_ACTION_NONE;

    bool ctrl = (evt->modifiers & KBD_MOD_CTRL) != 0;
    bool shift = (evt->modifiers & KBD_MOD_SHIFT) != 0;
    bool extend_sel = ctrl || shift;

    /* Dedicated Japanese IME keys (ZMK Extended NKRO LANG1 / LANG2) & CapsLock */
    if (evt->key == KBD_KEY_LANG1) {
        char committed[32];
        jp_input_mode_t next_mode = (ed->jp.mode == JP_MODE_HIRAGANA)
                                        ? JP_MODE_KATAKANA
                                        : JP_MODE_HIRAGANA;
        jp_input_set_mode(&ed->jp, next_mode, committed, sizeof(committed));
        if (committed[0]) {
            delete_active_selection(ed);
            doc_buf_insert(&ed->doc, committed, strlen(committed));
            ed->preferred_x = -1;
        }
        if (out_needs_redraw) *out_needs_redraw = true;
        return EDITOR_ACTION_NONE;
    }
    if (evt->key == KBD_KEY_LANG2) {
        char committed[32];
        jp_input_set_mode(&ed->jp, JP_MODE_ASCII, committed, sizeof(committed));
        if (committed[0]) {
            delete_active_selection(ed);
            doc_buf_insert(&ed->doc, committed, strlen(committed));
            ed->preferred_x = -1;
        }
        if (out_needs_redraw) *out_needs_redraw = true;
        return EDITOR_ACTION_NONE;
    }
    if (evt->key == KBD_KEY_CAPS_LOCK) {
        char committed[32];
        jp_input_cycle_mode(&ed->jp, committed, sizeof(committed));
        if (committed[0]) {
            delete_active_selection(ed);
            doc_buf_insert(&ed->doc, committed, strlen(committed));
            ed->preferred_x = -1;
        }
        if (out_needs_redraw) *out_needs_redraw = true;
        return EDITOR_ACTION_NONE;
    }

    /* Function keys: F3 / Shift+F3 for next/prev in-document search match */
    if (evt->key == KBD_KEY_F3) {
        flush_preedit_to_doc(ed, false);
        return shift ? EDITOR_ACTION_SEARCH_PREV : EDITOR_ACTION_SEARCH_NEXT;
    }

    /* Ctrl shortcuts */
    if (ctrl && evt->key == KBD_KEY_CHAR) {
        char lower = (evt->ascii >= 'A' && evt->ascii <= 'Z') ? (char)(evt->ascii + 32) : evt->ascii;
        if (evt->ascii == ' ') {
            char committed[32];
            jp_input_cycle_mode(&ed->jp, committed, sizeof(committed));
            if (committed[0]) {
                delete_active_selection(ed);
                doc_buf_insert(&ed->doc, committed, strlen(committed));
                ed->preferred_x = -1;
            }
            if (out_needs_redraw) *out_needs_redraw = true;
            return EDITOR_ACTION_NONE;
        }
        switch (lower) {
            case 's':
                flush_preedit_to_doc(ed, false);
                if (out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_SAVE;
            case 'n':
                flush_preedit_to_doc(ed, false);
                return EDITOR_ACTION_NEW_FILE;
            case 'o':
                flush_preedit_to_doc(ed, false);
                return EDITOR_ACTION_OPEN_FILE_LIST;
            case 'm':
                flush_preedit_to_doc(ed, false);
                return EDITOR_ACTION_TOGGLE_READER;
            case 'k':
                flush_preedit_to_doc(ed, false);
                return shift ? EDITOR_ACTION_GEMINI_PARAGRAPH : EDITOR_ACTION_GEMINI_MENU;
            case 'g':
                flush_preedit_to_doc(ed, false);
                return EDITOR_ACTION_DRIVE_SYNC;
            case 'w':
                if (shift) {
                    flush_preedit_to_doc(ed, false);
                    return EDITOR_ACTION_WIFI_PORTAL;
                }
                return EDITOR_ACTION_NONE;
            case 'r':
                return EDITOR_ACTION_TOGGLE_ROTATION;
            case 'l':
                return EDITOR_ACTION_FULL_REFRESH;
            case 'b':
                return shift ? EDITOR_ACTION_BLE_CLEAR_BONDS : EDITOR_ACTION_BLE_SCAN;
            case 'f':
                flush_preedit_to_doc(ed, false);
                return shift ? EDITOR_ACTION_SEARCH_NEXT : EDITOR_ACTION_SEARCH;
            case 'a':
                flush_preedit_to_doc(ed, false);
                if (doc_buf_length(&ed->doc) > 0) {
                    editor_set_selection(ed, 0, doc_buf_length(&ed->doc));
                    if (out_needs_redraw) *out_needs_redraw = true;
                }
                return EDITOR_ACTION_NONE;
            case 'c':
                flush_preedit_to_doc(ed, false);
                if (copy_selection_to_clipboard(ed)) {
                    queue_deferred_toast(ed, "Copied");
                    if (out_needs_redraw) *out_needs_redraw = true;
                }
                return EDITOR_ACTION_NONE;
            case 'x':
                flush_preedit_to_doc(ed, false);
                if (copy_selection_to_clipboard(ed) && delete_active_selection(ed)) {
                    queue_deferred_toast(ed, "Cut");
                    if (out_needs_redraw) *out_needs_redraw = true;
                }
                return EDITOR_ACTION_NONE;
            case 'v':
                flush_preedit_to_doc(ed, false);
                if (ed->clipboard && ed->clipboard_len > 0) {
                    delete_active_selection(ed);
                    if (doc_buf_insert(&ed->doc, ed->clipboard, ed->clipboard_len)) {
                        ed->preferred_x = -1;
                        queue_deferred_toast(ed, "Pasted");
                        if (out_needs_redraw) *out_needs_redraw = true;
                    }
                }
                return EDITOR_ACTION_NONE;
            case 'z':
                flush_preedit_to_doc(ed, false);
                editor_clear_selection(ed);
                ed->preferred_x = -1;
                if (doc_buf_undo(&ed->doc) && out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            case 'y':
                flush_preedit_to_doc(ed, false);
                editor_clear_selection(ed);
                ed->preferred_x = -1;
                if (doc_buf_redo(&ed->doc) && out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            /* Non-conflicting Emacs-style navigation / delete */
            case 'p':
                flush_preedit_to_doc(ed, false);
                editor_move_visual_lines(ed, -1, shift);
                if (out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            case 'e':
                flush_preedit_to_doc(ed, false);
                begin_or_clear_selection(ed, shift);
                doc_buf_move_line_end(&ed->doc);
                ed->preferred_x = -1;
                if (out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            case 'h':
                if (jp_input_backspace(&ed->jp)) {
                    if (out_needs_redraw) *out_needs_redraw = true;
                } else if (delete_active_selection(ed) || doc_buf_delete_prev_char(&ed->doc)) {
                    ed->preferred_x = -1;
                    if (out_needs_redraw) *out_needs_redraw = true;
                }
                return EDITOR_ACTION_NONE;
            case 'd':
                flush_preedit_to_doc(ed, false);
                if (delete_active_selection(ed) || doc_buf_delete_next_char(&ed->doc)) {
                    ed->preferred_x = -1;
                    if (out_needs_redraw) *out_needs_redraw = true;
                }
                return EDITOR_ACTION_NONE;
            /* Font sizes Ctrl+1/2/3 */
            case '1': editor_set_font_size(ed, 0); if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            case '2': editor_set_font_size(ed, 1); if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            case '3': editor_set_font_size(ed, 2); if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            default:
                return EDITOR_ACTION_NONE;
        }
    }

    switch (evt->key) {
        case KBD_KEY_CHAR: {
            if (editor_has_selection(ed)) {
                delete_active_selection(ed);
            }
            char committed[32];
            size_t n = jp_input_feed_char(&ed->jp, evt->ascii, committed, sizeof(committed));
            if (n > 0) {
                doc_buf_insert(&ed->doc, committed, n);
            }
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        }
        case KBD_KEY_ENTER:
            flush_preedit_to_doc(ed, false);
            delete_active_selection(ed);
            doc_buf_insert(&ed->doc, "\n", 1);
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_TAB:
            flush_preedit_to_doc(ed, false);
            delete_active_selection(ed);
            doc_buf_insert(&ed->doc, "    ", 4);
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_BACKSPACE:
            if (jp_input_backspace(&ed->jp)) {
                if (out_needs_redraw) *out_needs_redraw = true;
            } else if (delete_active_selection(ed) || doc_buf_delete_prev_char(&ed->doc)) {
                ed->preferred_x = -1;
                if (out_needs_redraw) *out_needs_redraw = true;
            }
            break;
        case KBD_KEY_DELETE:
            flush_preedit_to_doc(ed, false);
            if (delete_active_selection(ed) || doc_buf_delete_next_char(&ed->doc)) {
                ed->preferred_x = -1;
                if (out_needs_redraw) *out_needs_redraw = true;
            }
            break;
        case KBD_KEY_LEFT: {
            flush_preedit_to_doc(ed, false);
            size_t s = 0, e = 0;
            if (!extend_sel && editor_get_selection_range(ed, &s, &e)) {
                doc_buf_move_to(&ed->doc, s);
                editor_clear_selection(ed);
            } else {
                begin_or_clear_selection(ed, extend_sel);
                doc_buf_move_left(&ed->doc);
            }
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        }
        case KBD_KEY_RIGHT: {
            flush_preedit_to_doc(ed, false);
            size_t s = 0, e = 0;
            if (!extend_sel && editor_get_selection_range(ed, &s, &e)) {
                doc_buf_move_to(&ed->doc, e);
                editor_clear_selection(ed);
            } else {
                begin_or_clear_selection(ed, extend_sel);
                doc_buf_move_right(&ed->doc);
            }
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        }
        case KBD_KEY_UP:
            flush_preedit_to_doc(ed, false);
            editor_move_visual_lines(ed, -1, extend_sel);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_DOWN:
            flush_preedit_to_doc(ed, false);
            editor_move_visual_lines(ed, +1, extend_sel);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_HOME:
            flush_preedit_to_doc(ed, false);
            begin_or_clear_selection(ed, extend_sel);
            doc_buf_move_line_start(&ed->doc);
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_END:
            flush_preedit_to_doc(ed, false);
            begin_or_clear_selection(ed, extend_sel);
            doc_buf_move_line_end(&ed->doc);
            ed->preferred_x = -1;
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_PAGE_UP:
            flush_preedit_to_doc(ed, false);
            editor_move_visual_lines(ed, -8, extend_sel);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_PAGE_DOWN:
            flush_preedit_to_doc(ed, false);
            editor_move_visual_lines(ed, +8, extend_sel);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_ESC:
            if (jp_input_has_preedit(&ed->jp)) {
                char dummy[16];
                jp_input_flush(&ed->jp, false, dummy, sizeof(dummy));
                if (out_needs_redraw) *out_needs_redraw = true;
            } else if (editor_has_selection(ed)) {
                editor_clear_selection(ed);
                if (out_needs_redraw) *out_needs_redraw = true;
            } else {
                return EDITOR_ACTION_OPEN_FILE_LIST;
            }
            break;
        default:
            break;
    }

    return EDITOR_ACTION_NONE;
}

static void render_top_header(const editor_state_t *ed,
                              uint8_t *fb,
                              const char *ble_status,
                              int bat_pct,
                              bool is_charging)
{
    const epd_font_t *f16 = epd_jp_font_get("jp_16_reg");
    if (!f16) return;

    int w = epd_gfx_width();
    epd_gfx_fill_rect(fb, 0, 0, w, EDITOR_TOP_H, EPD_GFX_WHITE);
    epd_gfx_hline(fb, 0, EDITOR_TOP_H, w, EPD_GFX_BLACK);

    int right_edge = epd_gfx_draw_top_status(fb, 0, EDITOR_TOP_H, ble_status, bat_pct, is_charging);

    char title[144];
    snprintf(title, sizeof(title), "%s%s",
             ed->filename, doc_buf_is_dirty(&ed->doc) ? "*" : "");
    int avail_w = right_edge - 10;
    if (avail_w > 20) {
        epd_gfx_draw_text_truncated(fb, 10, 2, avail_w, title, f16, EPD_GFX_BLACK);
    }
}

static void render_status_bar(const editor_state_t *ed,
                              uint8_t *fb,
                              int64_t now_us,
                              const char *ble_status,
                              int bat_pct,
                              bool is_charging)
{
    render_top_header(ed, fb, ble_status, bat_pct, is_charging);

    const epd_font_t *f16 = epd_jp_font_get("jp_16_reg");
    if (!f16) return;

    int w = epd_gfx_width();
    int h = epd_gfx_height();
    int bar_y = h - EDITOR_STATUS_H;

    epd_gfx_fill_rect(fb, 0, bar_y, w, EDITOR_STATUS_H, EPD_GFX_WHITE);
    epd_gfx_hline(fb, 0, bar_y, w, EPD_GFX_BLACK);

    /* Mode pill badge (EN / かな / カナ) */
    const char *mlabel = jp_input_mode_label(jp_input_get_mode(&ed->jp));
    int pill_w = epd_gfx_measure_text(f16, mlabel) + 12;
    epd_gfx_fill_rounded_rect(fb, 8, bar_y + 3, pill_w, EDITOR_STATUS_H - 6, 4, EPD_GFX_BLACK);
    epd_gfx_draw_text(fb, 14, bar_y + 5, mlabel, f16, EPD_GFX_WHITE);

    int left_x = 8 + pill_w + 8;

    /* Right side: Font size (+ compact shortcuts on landscape) */
    static const int k_font_px[3] = { 16, 20, 24 };
    int fpx = (ed->font_size_idx >= 0 && ed->font_size_idx < 3) ? k_font_px[ed->font_size_idx] : 24;
    char rbuf[72];
    if (w >= 640) {
        snprintf(rbuf, sizeof(rbuf), "^F:Find ^K:Conv ^G:Sync  %dpx", fpx);
    } else {
        snprintf(rbuf, sizeof(rbuf), "%dpx", fpx);
    }
    int rw = epd_gfx_measure_text(f16, rbuf);
    int right_edge = w - rw - 10;
    epd_gfx_draw_text(fb, right_edge, bar_y + 5, rbuf, f16, EPD_GFX_BLACK);
    right_edge -= 10;

    /* Center/Left info: Toast or Selection or Line/Col/CharCount */
    char info[128];
    size_t sel_s = 0, sel_e = 0;
    if (ed->toast[0] != '\0' && now_us < ed->toast_until_us) {
        snprintf(info, sizeof(info), "%s", ed->toast);
    } else if (editor_get_selection_range(ed, &sel_s, &sel_e)) {
        size_t line = 1, col = 1;
        doc_buf_cursor_line_col(&ed->doc, &line, &col);
        snprintf(info, sizeof(info), "Sel:%uB  L%u:C%u",
                 (unsigned)(sel_e - sel_s), (unsigned)line, (unsigned)col);
    } else {
        size_t line = 1, col = 1;
        doc_buf_cursor_line_col(&ed->doc, &line, &col);
        size_t chars = doc_buf_utf8_char_count(&ed->doc);
        snprintf(info, sizeof(info), "L%u:C%u (%uch)",
                 (unsigned)line, (unsigned)col, (unsigned)chars);
    }
    int avail_w = right_edge - left_x;
    if (avail_w > 20) {
        epd_gfx_draw_text_truncated(fb, left_x, bar_y + 5, avail_w, info, f16, EPD_GFX_BLACK);
    }
}

void editor_render(editor_state_t *ed,
                   uint8_t *fb,
                   int64_t now_us,
                   const char *ble_status,
                   int bat_pct,
                   bool is_charging)
{
    if (!ed || !fb) return;
    if (ed->toast[0] != '\0' && ed->toast_until_us < 0) {
        ed->toast_until_us = now_us + 2000000LL;
    }

    epd_gfx_clear(fb, EPD_GFX_WHITE);

    const epd_font_t *font = ed->font ? ed->font : epd_jp_font_get("jp_24_reg");
    if (!font) {
        render_status_bar(ed, fb, now_us, ble_status, bat_pct, is_charging);
        return;
    }

    int ch = epd_gfx_height();
    int view_h = ch - EDITOR_STATUS_H - EDITOR_MARGIN_TOP - 4;
    int pitch = font->line_height + EDITOR_LINE_GAP;
    if (pitch < 16) pitch = 16;
    int visible_lines = view_h / pitch;
    if (visible_lines < 1) visible_lines = 1;

    int cursor_vline = 0;
    int vline_count = compute_visual_lines(ed, font, s_vlines, EDITOR_MAX_VLINES,
                                           &cursor_vline, NULL);

    /* Keep cursor visual line inside viewport */
    if (cursor_vline < ed->scroll_visual_line) {
        ed->scroll_visual_line = cursor_vline;
    } else if (cursor_vline >= ed->scroll_visual_line + visible_lines) {
        ed->scroll_visual_line = cursor_vline - visible_lines + 1;
    }
    if (ed->scroll_visual_line < 0) ed->scroll_visual_line = 0;

    size_t cursor_pos = doc_buf_cursor(&ed->doc);
    const char *preedit = jp_input_preedit(&ed->jp);
    int preedit_w = (preedit[0] != '\0') ? epd_gfx_measure_text(font, preedit) : 0;

    size_t sel_start = 0, sel_end = 0;
    bool has_sel = editor_get_selection_range(ed, &sel_start, &sel_end);

    /* Draw visible lines */
    int pen_y = EDITOR_MARGIN_TOP;
    for (int vl = ed->scroll_visual_line; vl < vline_count && vl < ed->scroll_visual_line + visible_lines; vl++) {
        int pen_x = EDITOR_MARGIN_X;
        size_t p = s_vlines[vl].byte_start;
        size_t end = s_vlines[vl].byte_end;
        bool drew_cursor = false;

        while (p < end) {
            if (vl == cursor_vline && p == cursor_pos && !drew_cursor) {
                if (preedit[0] != '\0') {
                    epd_gfx_draw_text(fb, pen_x, pen_y, preedit, font, EPD_GFX_BLACK);
                    epd_gfx_hline(fb, pen_x, pen_y + font->line_height - 1, preedit_w, EPD_GFX_BLACK);
                    pen_x += preedit_w;
                }
                epd_gfx_fill_rect(fb, pen_x, pen_y + 1, 2, font->line_height - 2, EPD_GFX_BLACK);
                drew_cursor = true;
            }
            size_t char_pos = p;
            uint32_t cp = doc_utf8_at(&ed->doc, &p, end);
            int adv = epd_gfx_char_advance(font, cp);
            if (has_sel && char_pos >= sel_start && char_pos < sel_end) {
                epd_gfx_fill_rect(fb, pen_x, pen_y, adv, font->line_height, EPD_GFX_BLACK);
                epd_gfx_draw_char(fb, pen_x, pen_y, cp, font, EPD_GFX_WHITE);
            } else {
                epd_gfx_draw_char(fb, pen_x, pen_y, cp, font, EPD_GFX_BLACK);
            }
            pen_x += adv;
        }

        /* Show newline selection marker on selected empty/trailing lines */
        if (has_sel && end >= sel_start && end < sel_end) {
            epd_gfx_fill_rect(fb, pen_x, pen_y, 8, font->line_height, EPD_GFX_BLACK);
        }

        if (vl == cursor_vline && !drew_cursor) {
            if (preedit[0] != '\0') {
                epd_gfx_draw_text(fb, pen_x, pen_y, preedit, font, EPD_GFX_BLACK);
                epd_gfx_hline(fb, pen_x, pen_y + font->line_height - 1, preedit_w, EPD_GFX_BLACK);
                pen_x += preedit_w;
            }
            epd_gfx_fill_rect(fb, pen_x, pen_y + 1, 2, font->line_height - 2, EPD_GFX_BLACK);
        }

        pen_y += pitch;
    }

    render_status_bar(ed, fb, now_us, ble_status, bat_pct, is_charging);
}
