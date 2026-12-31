#include "submenu_model.h"

static void push_item(submenu_item_t *out, size_t max_items, size_t *io_cnt,
                      submenu_action_t act, const char *label)
{
    if (!out || !io_cnt || *io_cnt >= max_items) return;
    out[*io_cnt].action = act;
    out[*io_cnt].label = label;
    (*io_cnt)++;
}

static void push_ble_item(submenu_item_t *out, size_t max_items, size_t *io_cnt, bool ble_connected)
{
    if (ble_connected) {
        push_item(out, max_items, io_cnt, SUB_ACT_BLE_DISCONNECT, "Disconnect BLE Keyboard");
    } else {
        push_item(out, max_items, io_cnt, SUB_ACT_BLE_SCAN, "Scan BLE Keyboard");
    }
}

size_t submenu_build(const submenu_ctx_t *ctx, submenu_item_t *out_items, size_t max_items)
{
    if (!ctx || !out_items || max_items == 0) return 0;

    size_t n = 0;

    if (ctx->view == SUBMENU_VIEW_FILE_LIST) {
        if (ctx->in_trash) {
            if (ctx->has_selection && !ctx->sel_is_dir) {
                push_item(out_items, max_items, &n, SUB_ACT_OPEN_READER, "Open in Reader");
                if (ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_RESTORE_TRASH_FILE, "Restore to Notes");
                }
            }
            push_item(out_items, max_items, &n, SUB_ACT_CLOSE_TRASH, "Close Trash");
            push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "Rotate Display (L/P)");
            push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "Full Refresh");
            push_ble_item(out_items, max_items, &n, ctx->ble_connected);
            push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "Sleep");
            return n;
        }

        if (ctx->has_selection) {
            if (ctx->is_today_doc) {
                push_item(out_items, max_items, &n, SUB_ACT_OPEN_READER, "Open TODAY.md");
                if (ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_TODAY_SYNC, "Sync Calendar/Tasks");
                }
            } else if (ctx->sel_is_dir) {
                push_item(out_items, max_items, &n, SUB_ACT_ENTER_DIR, "Open Folder");
                if (ctx->ble_connected && ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_RENAME_ENTRY, "Rename Folder (ASCII)");
                }
                if (ctx->sd_mounted && ctx->sel_dir_is_empty) {
                    push_item(out_items, max_items, &n, SUB_ACT_DELETE_EMPTY_DIR, "Delete Empty Folder");
                }
            } else {
                push_item(out_items, max_items, &n, SUB_ACT_OPEN_READER, "Open in Reader");
                if (ctx->ble_connected) {
                    push_item(out_items, max_items, &n, SUB_ACT_OPEN_EDITOR, "Open in Editor");
                    push_item(out_items, max_items, &n, SUB_ACT_RENAME_ENTRY, "Rename File (ASCII)");
                }
                if (ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_MOVE_FILE, "Move to Folder");
                    push_item(out_items, max_items, &n, SUB_ACT_DELETE_FILE, "Move to Trash");
                }
            }
        }

        if (ctx->in_subfolder) {
            push_item(out_items, max_items, &n, SUB_ACT_PARENT_DIR, "Parent Folder");
        }
        if (ctx->ble_connected && ctx->sd_mounted && ctx->can_create_dir) {
            push_item(out_items, max_items, &n, SUB_ACT_NEW_DIR, "New Folder");
        }
        if (ctx->ble_connected) {
            push_item(out_items, max_items, &n, SUB_ACT_NEW_NOTE, "New Note");
        }
        if (ctx->ble_connected && ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_SEARCH_GLOBAL, "Search All Notes");
        }
        if (ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_OPEN_TRASH, "Open Trash");
            push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Sync All (Drive+Cal/Tasks)");
        }
        push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "Rotate Display (L/P)");
        push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "Full Refresh");
        push_ble_item(out_items, max_items, &n, ctx->ble_connected);
        push_item(out_items, max_items, &n, SUB_ACT_WIFI_PORTAL, "Setup Portal (Wi-Fi/Drive)");
        push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "Sleep");
        return n;
    }

    if (ctx->view == SUBMENU_VIEW_READER) {
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_FILE_LIST,
                  ctx->in_trash ? "Back to Trash" : "Back to Notes");
        if (ctx->ble_connected && !ctx->in_trash && !ctx->is_today_doc) {
            push_item(out_items, max_items, &n, SUB_ACT_GOTO_EDITOR, "Switch to Editor");
        }
        if (ctx->ble_connected) {
            push_item(out_items, max_items, &n, SUB_ACT_SEARCH_DOC, "Find in Document");
        }
        if (ctx->sd_mounted && !ctx->in_trash && !ctx->is_today_doc && ctx->has_todo_items) {
            push_item(out_items, max_items, &n, SUB_ACT_PUSH_TODOS, "Send #TODO to Tasks");
        }
        if (ctx->sd_mounted && !ctx->in_trash && !ctx->is_today_doc) {
            push_item(out_items, max_items, &n, SUB_ACT_GEMINI_ALL, "Gemini Kanji Convert (All)");
        }
        push_item(out_items, max_items, &n, SUB_ACT_READER_TOGGLE_MD, "Toggle View (MD/TXT)");
        push_item(out_items, max_items, &n, SUB_ACT_CYCLE_FONT, "Font Size (16/20/24px)");
        if (ctx->sd_mounted && !ctx->in_trash) {
            if (ctx->is_today_doc) {
                push_item(out_items, max_items, &n, SUB_ACT_TODAY_SYNC, "Sync Calendar/Tasks");
            } else {
                push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Sync Google Drive");
            }
        }
        push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "Rotate Display (L/P)");
        push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "Full Refresh");
        push_ble_item(out_items, max_items, &n, ctx->ble_connected);
        push_item(out_items, max_items, &n, SUB_ACT_WIFI_PORTAL, "Setup Portal (Wi-Fi/Drive)");
        push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "Sleep");
        return n;
    }

    /* SUBMENU_VIEW_EDITOR */
    if (ctx->ble_connected) {
        push_item(out_items, max_items, &n, SUB_ACT_EDITOR_SAVE, "Save");
        push_item(out_items, max_items, &n, SUB_ACT_SEARCH_DOC, "Find in Document");
        if (ctx->sd_mounted && !ctx->in_trash && !ctx->is_today_doc && ctx->has_todo_items) {
            push_item(out_items, max_items, &n, SUB_ACT_PUSH_TODOS, "Send #TODO to Tasks");
        }
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_READER, "Switch to Reader");
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_FILE_LIST, "Back to Notes");
        push_item(out_items, max_items, &n, SUB_ACT_GEMINI_PARA, "Gemini Convert (Paragraph)");
        push_item(out_items, max_items, &n, SUB_ACT_GEMINI_ALL, "Gemini Convert (All)");
        if (ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Sync Google Drive");
        }
        push_item(out_items, max_items, &n, SUB_ACT_CYCLE_FONT, "Font Size (16/20/24px)");
    } else {
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_READER, "Switch to Reader");
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_FILE_LIST, "Back to Notes");
        if (ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Sync Google Drive");
        }
    }
    push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "Rotate Display (L/P)");
    push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "Full Refresh");
    push_ble_item(out_items, max_items, &n, ctx->ble_connected);
    push_item(out_items, max_items, &n, SUB_ACT_WIFI_PORTAL, "Setup Portal (Wi-Fi/Drive)");
    push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "Sleep");
    return n;
}
