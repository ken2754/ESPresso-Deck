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
        push_item(out, max_items, io_cnt, SUB_ACT_BLE_DISCONNECT, "BLE キーボード切断");
    } else {
        push_item(out, max_items, io_cnt, SUB_ACT_BLE_SCAN, "BLE キーボード再スキャン");
    }
}

size_t submenu_build(const submenu_ctx_t *ctx, submenu_item_t *out_items, size_t max_items)
{
    if (!ctx || !out_items || max_items == 0) return 0;

    size_t n = 0;

    if (ctx->view == SUBMENU_VIEW_FILE_LIST) {
        if (ctx->in_trash) {
            if (ctx->has_selection && !ctx->sel_is_dir) {
                push_item(out_items, max_items, &n, SUB_ACT_OPEN_READER, "リーダーで開く");
                if (ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_RESTORE_TRASH_FILE, "ノート一覧へ復元");
                }
            }
            push_item(out_items, max_items, &n, SUB_ACT_CLOSE_TRASH, "ゴミ箱を閉じる");
            push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "画面回転 (横 ↔ 縦)");
            push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "画面フルリフレッシュ");
            push_ble_item(out_items, max_items, &n, ctx->ble_connected);
            push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "スリープ");
            return n;
        }

        if (ctx->has_selection) {
            if (ctx->is_today_doc) {
                push_item(out_items, max_items, &n, SUB_ACT_OPEN_READER, "TODAY.md を開く");
                if (ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_TODAY_SYNC, "Calendar/Tasks 同期");
                }
            } else if (ctx->sel_is_dir) {
                push_item(out_items, max_items, &n, SUB_ACT_ENTER_DIR, "フォルダを開く");
                if (ctx->ble_connected) {
                    push_item(out_items, max_items, &n, SUB_ACT_RENAME_ENTRY, "フォルダ名変更 (英数)");
                }
                if (ctx->sd_mounted && ctx->sel_dir_is_empty) {
                    push_item(out_items, max_items, &n, SUB_ACT_DELETE_EMPTY_DIR, "空フォルダを削除");
                }
            } else {
                push_item(out_items, max_items, &n, SUB_ACT_OPEN_READER, "リーダーで開く");
                if (ctx->ble_connected) {
                    push_item(out_items, max_items, &n, SUB_ACT_OPEN_EDITOR, "編集モードで開く");
                    push_item(out_items, max_items, &n, SUB_ACT_RENAME_ENTRY, "文書名変更 (英数)");
                }
                if (ctx->sd_mounted) {
                    push_item(out_items, max_items, &n, SUB_ACT_MOVE_FILE, "フォルダ移動");
                    push_item(out_items, max_items, &n, SUB_ACT_DELETE_FILE, "ゴミ箱へ移動");
                }
            }
        }

        if (ctx->in_subfolder) {
            push_item(out_items, max_items, &n, SUB_ACT_PARENT_DIR, "上のフォルダへ");
        }
        if (ctx->ble_connected && ctx->sd_mounted && ctx->can_create_dir) {
            push_item(out_items, max_items, &n, SUB_ACT_NEW_DIR, "新規フォルダ作成");
        }
        if (ctx->ble_connected) {
            push_item(out_items, max_items, &n, SUB_ACT_NEW_NOTE, "新規ノート作成");
        }
        if (ctx->ble_connected && ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_SEARCH_GLOBAL, "全ノート検索");
        }
        if (ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_OPEN_TRASH, "ゴミ箱を開く");
            push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "全同期 (Drive + Cal/Tasks)");
        }
        push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "画面回転 (横 ↔ 縦)");
        push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "画面フルリフレッシュ");
        push_ble_item(out_items, max_items, &n, ctx->ble_connected);
        push_item(out_items, max_items, &n, SUB_ACT_WIFI_PORTAL, "設定ポータル (Wi-Fi/Drive)");
        push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "スリープ");
        return n;
    }

    if (ctx->view == SUBMENU_VIEW_READER) {
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_FILE_LIST,
                  ctx->in_trash ? "ゴミ箱へ戻る" : "ノート一覧へ戻る");
        if (ctx->ble_connected && !ctx->in_trash && !ctx->is_today_doc) {
            push_item(out_items, max_items, &n, SUB_ACT_GOTO_EDITOR, "編集モードへ切替");
        }
        if (ctx->ble_connected) {
            push_item(out_items, max_items, &n, SUB_ACT_SEARCH_DOC, "ドキュメント内検索");
        }
        if (ctx->sd_mounted && !ctx->in_trash && !ctx->is_today_doc && ctx->has_todo_items) {
            push_item(out_items, max_items, &n, SUB_ACT_PUSH_TODOS, "TODO を GoogleTasks に送信");
        }
        if (!ctx->in_trash && !ctx->is_today_doc) {
            push_item(out_items, max_items, &n, SUB_ACT_GEMINI_ALL, "Gemini 漢字変換 (全文)");
        }
        push_item(out_items, max_items, &n, SUB_ACT_READER_TOGGLE_MD, "表示切替 (MD ↔ TXT)");
        push_item(out_items, max_items, &n, SUB_ACT_CYCLE_FONT, "文字サイズ切替 (16/20/24px)");
        if (ctx->sd_mounted && !ctx->in_trash) {
            if (ctx->is_today_doc) {
                push_item(out_items, max_items, &n, SUB_ACT_TODAY_SYNC, "Calendar/Tasks 同期");
            } else {
                push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Google Drive 双方向同期");
            }
        }
        push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "画面回転 (横 ↔ 縦)");
        push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "画面フルリフレッシュ");
        push_ble_item(out_items, max_items, &n, ctx->ble_connected);
        push_item(out_items, max_items, &n, SUB_ACT_WIFI_PORTAL, "設定ポータル (Wi-Fi/Drive)");
        push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "スリープ");
        return n;
    }

    /* SUBMENU_VIEW_EDITOR (only reachable when BLE keyboard is connected) */
    if (ctx->ble_connected) {
        push_item(out_items, max_items, &n, SUB_ACT_EDITOR_SAVE, "保存する");
        push_item(out_items, max_items, &n, SUB_ACT_SEARCH_DOC, "ドキュメント内検索");
        if (ctx->sd_mounted && ctx->has_todo_items) {
            push_item(out_items, max_items, &n, SUB_ACT_PUSH_TODOS, "TODO を GoogleTasks に送信");
        }
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_READER, "リーダー表示へ切替");
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_FILE_LIST, "ノート一覧へ");
        push_item(out_items, max_items, &n, SUB_ACT_GEMINI_PARA, "Gemini 漢字変換 (段落)");
        push_item(out_items, max_items, &n, SUB_ACT_GEMINI_ALL, "Gemini 漢字変換 (全文)");
        if (ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Google Drive 双方向同期");
        }
        push_item(out_items, max_items, &n, SUB_ACT_CYCLE_FONT, "文字サイズ切替 (16/20/24px)");
    } else {
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_READER, "リーダー表示へ切替");
        push_item(out_items, max_items, &n, SUB_ACT_GOTO_FILE_LIST, "ノート一覧へ");
        if (ctx->sd_mounted) {
            push_item(out_items, max_items, &n, SUB_ACT_DRIVE_SYNC, "Google Drive 双方向同期");
        }
    }
    push_item(out_items, max_items, &n, SUB_ACT_TOGGLE_ROTATION, "画面回転 (横 ↔ 縦)");
    push_item(out_items, max_items, &n, SUB_ACT_FULL_REFRESH, "画面フルリフレッシュ");
    push_ble_item(out_items, max_items, &n, ctx->ble_connected);
    push_item(out_items, max_items, &n, SUB_ACT_WIFI_PORTAL, "設定ポータル (Wi-Fi/Drive)");
    push_item(out_items, max_items, &n, SUB_ACT_SLEEP, "スリープ");
    return n;
}
