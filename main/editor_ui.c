#include "editor_ui.h"
#include "epd_gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static const char *s_font_names[3] = { "jp_16_reg", "jp_20_reg", "jp_24_reg" };

bool editor_init(editor_state_t *ed)
{
    if (!ed) return false;
    memset(ed, 0, sizeof(*ed));
    if (!doc_buf_init(&ed->doc, 32768)) {
        return false;
    }
    jp_input_init(&ed->jp, JP_MODE_HIRAGANA);
    ed->font_size_idx = 2; /* 24px default */
    editor_set_font_size(ed, 2);
    strcpy(ed->filename, "untitled.md");
    strcpy(ed->full_path, "/sdcard/notes/untitled.md");
    return true;
}

void editor_deinit(editor_state_t *ed)
{
    if (!ed) return;
    doc_buf_free(&ed->doc);
}

void editor_set_font_size(editor_state_t *ed, int size_idx)
{
    if (!ed) return;
    if (size_idx < 0) size_idx = 0;
    if (size_idx > 2) size_idx = 2;
    ed->font_size_idx = size_idx;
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

static void flush_preedit_to_doc(editor_state_t *ed, bool commit_raw)
{
    char committed[32];
    size_t n = jp_input_flush(&ed->jp, commit_raw, committed, sizeof(committed));
    if (n > 0) {
        doc_buf_insert(&ed->doc, committed, n);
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

    /* Dedicated Japanese IME keys (ZMK Extended NKRO LANG1 / LANG2) & CapsLock */
    if (evt->key == KBD_KEY_LANG1) {
        char committed[32];
        jp_input_mode_t next_mode = (ed->jp.mode == JP_MODE_HIRAGANA)
                                        ? JP_MODE_KATAKANA
                                        : JP_MODE_HIRAGANA;
        jp_input_set_mode(&ed->jp, next_mode, committed, sizeof(committed));
        if (committed[0]) doc_buf_insert(&ed->doc, committed, strlen(committed));
        if (out_needs_redraw) *out_needs_redraw = true;
        return EDITOR_ACTION_NONE;
    }
    if (evt->key == KBD_KEY_LANG2) {
        char committed[32];
        jp_input_set_mode(&ed->jp, JP_MODE_ASCII, committed, sizeof(committed));
        if (committed[0]) doc_buf_insert(&ed->doc, committed, strlen(committed));
        if (out_needs_redraw) *out_needs_redraw = true;
        return EDITOR_ACTION_NONE;
    }
    if (evt->key == KBD_KEY_CAPS_LOCK) {
        char committed[32];
        jp_input_cycle_mode(&ed->jp, committed, sizeof(committed));
        if (committed[0]) doc_buf_insert(&ed->doc, committed, strlen(committed));
        if (out_needs_redraw) *out_needs_redraw = true;
        return EDITOR_ACTION_NONE;
    }

    /* Ctrl shortcuts */
    if (ctrl && evt->key == KBD_KEY_CHAR) {
        char lower = (evt->ascii >= 'A' && evt->ascii <= 'Z') ? (char)(evt->ascii + 32) : evt->ascii;
        if (evt->ascii == ' ') {
            char committed[32];
            jp_input_cycle_mode(&ed->jp, committed, sizeof(committed));
            if (committed[0]) doc_buf_insert(&ed->doc, committed, strlen(committed));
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
            case 'z':
                flush_preedit_to_doc(ed, false);
                if (doc_buf_undo(&ed->doc) && out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            case 'y':
                flush_preedit_to_doc(ed, false);
                if (doc_buf_redo(&ed->doc) && out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            /* Emacs-style navigation */
            case 'p': flush_preedit_to_doc(ed, false); doc_buf_move_up(&ed->doc);         if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            case 'f': flush_preedit_to_doc(ed, false); doc_buf_move_right(&ed->doc);      if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            case 'a': flush_preedit_to_doc(ed, false); doc_buf_move_line_start(&ed->doc); if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            case 'e': flush_preedit_to_doc(ed, false); doc_buf_move_line_end(&ed->doc);   if (out_needs_redraw) *out_needs_redraw = true; return EDITOR_ACTION_NONE;
            case 'h':
                if (!jp_input_backspace(&ed->jp)) doc_buf_delete_prev_char(&ed->doc);
                if (out_needs_redraw) *out_needs_redraw = true;
                return EDITOR_ACTION_NONE;
            case 'd':
                flush_preedit_to_doc(ed, false);
                doc_buf_delete_next_char(&ed->doc);
                if (out_needs_redraw) *out_needs_redraw = true;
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
            char committed[32];
            size_t n = jp_input_feed_char(&ed->jp, evt->ascii, committed, sizeof(committed));
            if (n > 0) {
                doc_buf_insert(&ed->doc, committed, n);
            }
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        }
        case KBD_KEY_ENTER:
            flush_preedit_to_doc(ed, false);
            doc_buf_insert(&ed->doc, "\n", 1);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_TAB:
            flush_preedit_to_doc(ed, false);
            doc_buf_insert(&ed->doc, "    ", 4);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_BACKSPACE:
            if (jp_input_backspace(&ed->jp)) {
                if (out_needs_redraw) *out_needs_redraw = true;
            } else if (doc_buf_delete_prev_char(&ed->doc)) {
                if (out_needs_redraw) *out_needs_redraw = true;
            }
            break;
        case KBD_KEY_DELETE:
            flush_preedit_to_doc(ed, false);
            if (doc_buf_delete_next_char(&ed->doc) && out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_LEFT:
            flush_preedit_to_doc(ed, false);
            doc_buf_move_left(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_RIGHT:
            flush_preedit_to_doc(ed, false);
            doc_buf_move_right(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_UP:
            flush_preedit_to_doc(ed, false);
            doc_buf_move_up(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_DOWN:
            flush_preedit_to_doc(ed, false);
            doc_buf_move_down(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_HOME:
            flush_preedit_to_doc(ed, false);
            doc_buf_move_line_start(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_END:
            flush_preedit_to_doc(ed, false);
            doc_buf_move_line_end(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_PAGE_UP:
            flush_preedit_to_doc(ed, false);
            for (int i = 0; i < 8; i++) doc_buf_move_up(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_PAGE_DOWN:
            flush_preedit_to_doc(ed, false);
            for (int i = 0; i < 8; i++) doc_buf_move_down(&ed->doc);
            if (out_needs_redraw) *out_needs_redraw = true;
            break;
        case KBD_KEY_ESC:
            if (jp_input_has_preedit(&ed->jp)) {
                char dummy[16];
                jp_input_flush(&ed->jp, false, dummy, sizeof(dummy));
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
    char rbuf[64];
    if (w >= 640) {
        snprintf(rbuf, sizeof(rbuf), "^K:変換 ^G:同期 ^M:読  %dpx", fpx);
    } else {
        snprintf(rbuf, sizeof(rbuf), "%dpx", fpx);
    }
    int rw = epd_gfx_measure_text(f16, rbuf);
    int right_edge = w - rw - 10;
    epd_gfx_draw_text(fb, right_edge, bar_y + 5, rbuf, f16, EPD_GFX_BLACK);
    right_edge -= 10;

    /* Center/Left info: Toast or Line/Col/CharCount */
    char info[128];
    if (ed->toast[0] != '\0' && now_us < ed->toast_until_us) {
        snprintf(info, sizeof(info), "%s", ed->toast);
    } else {
        size_t line = 1, col = 1;
        doc_buf_cursor_line_col(&ed->doc, &line, &col);
        size_t chars = doc_buf_utf8_char_count(&ed->doc);
        snprintf(info, sizeof(info), "L%u:C%u (%u字)",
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
    epd_gfx_clear(fb, EPD_GFX_WHITE);

    const epd_font_t *font = ed->font ? ed->font : epd_jp_font_get("jp_24_reg");
    if (!font) {
        render_status_bar(ed, fb, now_us, ble_status, bat_pct, is_charging);
        return;
    }

    int cw = epd_gfx_width();
    int ch = epd_gfx_height();
    int max_w = cw - (EDITOR_MARGIN_X * 2);
    int view_h = ch - EDITOR_STATUS_H - EDITOR_MARGIN_TOP - 4;
    int pitch = font->line_height + EDITOR_LINE_GAP;
    if (pitch < 16) pitch = 16;
    int visible_lines = view_h / pitch;
    if (visible_lines < 1) visible_lines = 1;

    /* Compute wrapped visual lines & locate cursor's visual line */
    static visual_line_t vlines[EDITOR_MAX_VLINES];
    int vline_count = 0;

    size_t total_len = doc_buf_length(&ed->doc);
    size_t cursor_pos = doc_buf_cursor(&ed->doc);
    const char *preedit = jp_input_preedit(&ed->jp);
    int preedit_w = (preedit[0] != '\0') ? epd_gfx_measure_text(font, preedit) : 0;

    int cursor_vline = 0;
    size_t pos = 0;

    while (vline_count < EDITOR_MAX_VLINES) {
        size_t line_start = pos;
        int cur_w = 0;
        bool ended_by_nl = false;
        bool cursor_on_this_line = (cursor_pos == pos);

        while (pos < total_len) {
            if (pos == cursor_pos) {
                cursor_on_this_line = true;
                if (preedit_w > 0 && cur_w + preedit_w > max_w && pos > line_start) {
                    break;
                }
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
                break;
            }
            cur_w += adv;
            pos = next_pos;
        }

        if (!ended_by_nl && pos == total_len && cursor_pos == total_len) {
            cursor_on_this_line = true;
        }

        vlines[vline_count].byte_start = line_start;
        vlines[vline_count].byte_end = ended_by_nl ? (pos - 1) : pos;
        if (cursor_on_this_line) {
            cursor_vline = vline_count;
        }
        vline_count++;

        if (pos >= total_len) {
            /* If document ends with '\n', append empty trailing visual line for cursor */
            if (ended_by_nl && vline_count < EDITOR_MAX_VLINES) {
                vlines[vline_count].byte_start = total_len;
                vlines[vline_count].byte_end = total_len;
                if (cursor_pos == total_len) {
                    cursor_vline = vline_count;
                }
                vline_count++;
            }
            break;
        }
    }

    /* Keep cursor visual line inside viewport */
    if (cursor_vline < ed->scroll_visual_line) {
        ed->scroll_visual_line = cursor_vline;
    } else if (cursor_vline >= ed->scroll_visual_line + visible_lines) {
        ed->scroll_visual_line = cursor_vline - visible_lines + 1;
    }
    if (ed->scroll_visual_line < 0) ed->scroll_visual_line = 0;

    /* Draw visible lines */
    int pen_y = EDITOR_MARGIN_TOP;
    for (int vl = ed->scroll_visual_line; vl < vline_count && vl < ed->scroll_visual_line + visible_lines; vl++) {
        int pen_x = EDITOR_MARGIN_X;
        size_t p = vlines[vl].byte_start;
        size_t end = vlines[vl].byte_end;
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
            uint32_t cp = doc_utf8_at(&ed->doc, &p, end);
            pen_x += epd_gfx_draw_char(fb, pen_x, pen_y, cp, font, EPD_GFX_BLACK);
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
