#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SUBMENU_MAX_ITEMS 18

typedef enum {
    SUBMENU_VIEW_EDITOR = 0,
    SUBMENU_VIEW_READER,
    SUBMENU_VIEW_FILE_LIST,
} submenu_view_t;

typedef enum {
    SUB_ACT_NONE = 0,
    SUB_ACT_OPEN_READER,
    SUB_ACT_OPEN_EDITOR,
    SUB_ACT_ENTER_DIR,
    SUB_ACT_PARENT_DIR,
    SUB_ACT_MOVE_FILE,
    SUB_ACT_RENAME_ENTRY,
    SUB_ACT_DELETE_FILE,
    SUB_ACT_DELETE_EMPTY_DIR,
    SUB_ACT_NEW_DIR,
    SUB_ACT_NEW_NOTE,
    SUB_ACT_SEARCH_GLOBAL,
    SUB_ACT_SEARCH_DOC,
    SUB_ACT_OPEN_TRASH,
    SUB_ACT_RESTORE_TRASH_FILE,
    SUB_ACT_CLOSE_TRASH,
    SUB_ACT_GOTO_FILE_LIST,
    SUB_ACT_GOTO_EDITOR,
    SUB_ACT_GOTO_READER,
    SUB_ACT_EDITOR_SAVE,
    SUB_ACT_GEMINI_PARA,
    SUB_ACT_GEMINI_ALL,
    SUB_ACT_READER_TOGGLE_MD,
    SUB_ACT_CYCLE_FONT,
    SUB_ACT_DRIVE_SYNC,
    SUB_ACT_TODAY_SYNC,
    SUB_ACT_PUSH_TODOS,
    SUB_ACT_TOGGLE_ROTATION,
    SUB_ACT_FULL_REFRESH,
    SUB_ACT_BLE_SCAN,
    SUB_ACT_BLE_DISCONNECT,
    SUB_ACT_WIFI_PORTAL,
    SUB_ACT_SLEEP,
} submenu_action_t;

typedef struct {
    submenu_action_t action;
    const char *label;
} submenu_item_t;

typedef struct {
    submenu_view_t view;
    bool ble_connected;
    bool sd_mounted;
    bool in_subfolder;
    bool in_trash;
    bool can_create_dir;     /* depth < SD_MAX_DIR_DEPTH */
    bool has_selection;      /* true when cursor highlights a file or folder in file list */
    bool sel_is_dir;
    bool sel_dir_is_empty;
    bool is_today_doc;       /* true when TODAY.md is selected (file list) or open (reader) */
    bool has_todo_items;     /* true when active normal doc has >=1 #TODO list item */
} submenu_ctx_t;

/**
 * @brief Build context-sensitive submenu items for BOOT short press.
 *        When ble_connected == false, all keyboard-dependent editing / text-entry
 *        actions (editor transition, new note, rename, new folder, search, Gemini) are omitted.
 * @return Number of items populated in out_items (<= max_items).
 */
size_t submenu_build(const submenu_ctx_t *ctx, submenu_item_t *out_items, size_t max_items);

#ifdef __cplusplus
}
#endif
