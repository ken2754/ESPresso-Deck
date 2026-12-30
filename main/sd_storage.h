#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifndef DECK_HOST_TEST
#include "esp_err.h"
#else
typedef int esp_err_t;
#define ESP_OK                  0
#define ESP_FAIL               -1
#define ESP_ERR_NO_MEM          0x101
#define ESP_ERR_INVALID_ARG     0x102
#define ESP_ERR_INVALID_STATE   0x103
#define ESP_ERR_INVALID_SIZE    0x104
#define ESP_ERR_NOT_FOUND       0x105
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MOUNT_POINT          "/sdcard"
#define SD_NOTES_DIR            SD_MOUNT_POINT "/notes"
#define SD_SYNC_DIR             SD_MOUNT_POINT "/.sync"
#define SD_HISTORY_DIR          SD_MOUNT_POINT "/.history"
#define SD_META_DIR             SD_MOUNT_POINT "/.meta"
#define SD_TRASH_DIR            SD_MOUNT_POINT "/.trash"
#define SD_TRASH_AUTO_PURGE_PCT 90

#define SD_FILENAME_MAX         128
#define SD_REL_PATH_MAX         192
#define SD_MAX_DIR_DEPTH        4   /* Matches GDRIVE_MAX_DEPTH */
#define SD_SEARCH_MAX_RESULTS   32

typedef struct {
    char name[SD_FILENAME_MAX];
    size_t size;
    time_t mtime;
    bool is_dir;
    bool is_markdown;
} sd_file_entry_t;

typedef struct {
    char rel_path[SD_REL_PATH_MAX];
    char snippet[96];
    size_t byte_offset;
    bool name_match;
} sd_search_hit_t;

/* --------------------------------------------------------------------------
 * Pure / host-testable path & sorting helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Return directory depth of a relative path under /sdcard/notes
 *        ("" -> 0, "work" -> 1, "a/b/c/d" -> 4).
 */
int sd_storage_path_depth(const char *rel_dir);

/**
 * @brief Validate ASCII-only filename or folder name:
 *        [A-Za-z0-9_-] (plus '.' when allow_dot==true; rejects leading/trailing '.', "..").
 */
bool sd_storage_validate_ascii_name(const char *name, bool allow_dot);

/**
 * @brief Normalize & validate an ASCII document filename, keeping orig_name's extension
 *        (.md or .txt) if input omits it.
 */
bool sd_storage_normalize_doc_name(const char *input,
                                   const char *orig_name,
                                   char *out_name,
                                   size_t out_cap);

/**
 * @brief Sort entries in-place: directories first (mtime desc, name asc),
 *        then documents (mtime desc, name asc).
 */
void sd_storage_sort_entries_mtime_desc(sd_file_entry_t *entries, size_t count);

/* --------------------------------------------------------------------------
 * Filesystem operations (POSIX-compatible; SD init/mount only on ESP-IDF)
 * -------------------------------------------------------------------------- */

#ifndef DECK_HOST_TEST
esp_err_t sd_storage_init(void);
void sd_storage_deinit(void);
bool sd_storage_is_mounted(void);
esp_err_t sd_storage_get_usage(uint64_t *out_total_bytes, uint64_t *out_used_bytes);
esp_err_t sd_storage_auto_purge_trash_if_needed(size_t *out_deleted);
#endif

esp_err_t sd_storage_ensure_dir(const char *path);

/**
 * @brief Create a new directory; returns ESP_ERR_INVALID_STATE if it already exists.
 */
esp_err_t sd_storage_create_dir(const char *full_path);

/**
 * @brief Check whether dir_path is an empty directory (no entries other than "." / "..").
 */
bool sd_storage_is_dir_empty(const char *dir_path);

/**
 * @brief Remove dir_path ONLY if it is a completely empty directory.
 */
esp_err_t sd_storage_remove_empty_dir(const char *dir_path);

/**
 * @brief Rename or move a file/directory without overwriting an existing destination.
 */
esp_err_t sd_storage_rename_entry(const char *old_path, const char *new_path);

/**
 * @brief Move a document into trash_dir (picking a unique name if one already exists).
 */
esp_err_t sd_storage_move_to_trash(const char *src_full_path,
                                   const char *trash_dir,
                                   char *out_trash_name,
                                   size_t out_cap);

/**
 * @brief Restore a trashed document from trash_dir into dest_dir (picking a unique name if needed).
 */
esp_err_t sd_storage_restore_from_trash(const char *trash_dir,
                                        const char *trash_name,
                                        const char *dest_dir,
                                        char *out_restored_name,
                                        size_t out_cap);

/**
 * @brief If SD usage exceeds max_usage_pct (e.g. 90%), delete oldest-mtime files from
 *        trash_dir until usage drops to or below max_usage_pct.
 */
esp_err_t sd_storage_purge_trash_until_under(const char *trash_dir,
                                             uint64_t total_bytes,
                                             uint64_t used_bytes,
                                             int max_usage_pct,
                                             size_t *out_deleted);

/**
 * @brief Recursively search filenames and contents under root_dir (up to SD_MAX_DIR_DEPTH)
 *        for UTF-8 query (ASCII case-insensitive).
 */
esp_err_t sd_storage_global_search(const char *root_dir,
                                   const char *query,
                                   sd_search_hit_t *out_hits,
                                   size_t max_hits,
                                   size_t *out_count);

/**
 * @brief List all directories under root_dir up to SD_MAX_DIR_DEPTH (entry 0 is "" for root).
 */
esp_err_t sd_storage_list_all_dirs(const char *root_dir,
                                   char (*out_rel_dirs)[SD_REL_PATH_MAX],
                                   size_t max_dirs,
                                   size_t *out_count);

/**
 * @brief List .md / .txt files and subdirectories under dir_path
 *        (sorted: directories first, then descending by mtime).
 */
esp_err_t sd_storage_list_notes(const char *dir_path,
                                sd_file_entry_t *out_entries,
                                size_t max_entries,
                                size_t *out_count);

/**
 * @brief Read an entire UTF-8 text file into a null-terminated PSRAM buffer.
 *        Caller frees *out_buf via free().
 */
esp_err_t sd_storage_read_file(const char *full_path,
                               char **out_buf,
                               size_t *out_len,
                               size_t max_bytes);

/**
 * @brief Atomically write data to full_path via temporary file + rename().
 */
esp_err_t sd_storage_write_file_atomic(const char *full_path,
                                       const void *data,
                                       size_t len);

#ifdef __cplusplus
}
#endif
