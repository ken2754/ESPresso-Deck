#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef DECK_HOST_TEST
#include "esp_err.h"
#else
typedef int esp_err_t;
#define ESP_OK                    0
#define ESP_FAIL                 -1
#define ESP_ERR_NO_MEM           0x101
#define ESP_ERR_INVALID_ARG      0x102
#define ESP_ERR_INVALID_STATE    0x103
#define ESP_ERR_NOT_FOUND        0x105
#define ESP_ERR_INVALID_RESPONSE 0x108
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define GDRIVE_SYNC_STATE_PATH    "/sdcard/.sync/state.json"
#define GDRIVE_DEFAULT_FOLDER     "ESPresso-Deck"
#define GDRIVE_MAX_SYNC_FILES     256
#define GDRIVE_MAX_SYNC_DIRS      64
#define GDRIVE_MAX_DEPTH          4
#define GDRIVE_MAX_FILE_BYTES     (1024 * 1024)
#define GDRIVE_PATH_MAX           192
#define GDRIVE_ID_MAX             96
#define GDRIVE_MD5_HEX_LEN        33
#define GDRIVE_MTIME_MAX          40
#define GDRIVE_MULTIPART_BOUNDARY "espresso_deck_sync_boundary_9f3a"

typedef enum {
    GDRIVE_ACT_RECORD_ONLY = 0,   /* Identical local & remote; ensure baseline matches */
    GDRIVE_ACT_PRUNE_STATE,       /* Absent on both sides; remove stale baseline entry */
    GDRIVE_ACT_UPLOAD_NEW,        /* Create new file on Drive */
    GDRIVE_ACT_UPLOAD_UPDATE,     /* Overwrite existing Drive file with local changes */
    GDRIVE_ACT_DOWNLOAD_NEW,      /* Download new file from Drive to local SD */
    GDRIVE_ACT_DOWNLOAD_UPDATE,   /* Overwrite local SD file with remote changes */
    GDRIVE_ACT_DELETE_LOCAL,      /* Deleted remotely while untouched locally */
    GDRIVE_ACT_TRASH_REMOTE,      /* Deleted locally while untouched remotely (trashed=true) */
    GDRIVE_ACT_CONFLICT,          /* Both diverged: preserve local as *.conflict-*, pull remote */
} gdrive_sync_action_t;

typedef struct {
    char path[GDRIVE_PATH_MAX];
    char id[GDRIVE_ID_MAX];
    char md5[GDRIVE_MD5_HEX_LEN];
    char modified_time[GDRIVE_MTIME_MAX];
} gdrive_state_entry_t;

typedef struct {
    char folder_id[GDRIVE_ID_MAX];
    gdrive_state_entry_t *entries;
    size_t count;
    size_t cap;
} gdrive_state_t;

typedef struct {
    int uploaded;
    int downloaded;
    int conflicts;
    int trashed_remote;
    int deleted_local;
    int unchanged;
    int errors;
    bool current_file_updated;
    char resolved_folder_id[GDRIVE_ID_MAX];
    char summary[96];
} gdrive_sync_stats_t;

typedef void (*gdrive_sync_progress_cb_t)(const char *status_msg, void *user_ctx);

/* --------------------------------------------------------------------------
 * Host-testable pure logic helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Compute lowercase 32-char hexadecimal MD5 digest (RFC 1321).
 */
void gdrive_md5_hex(const void *data, size_t len, char out_hex[GDRIVE_MD5_HEX_LEN]);

/**
 * @brief Pure 3-way sync decision function comparing local, remote, and baseline MD5s.
 */
gdrive_sync_action_t gdrive_sync_decide(bool local_exists, const char *local_md5,
                                        bool remote_exists, const char *remote_md5,
                                        bool base_exists, const char *base_md5);

/**
 * @brief Build conflict-preserved relative path:
 *        "sub/note.md" + "20261229-2145" -> "sub/note.conflict-20261229-2145.md".
 */
bool gdrive_make_conflict_name(const char *rel_path,
                               const char *timestamp_str,
                               char *out_path,
                               size_t out_cap);

/**
 * @brief Extract Drive Folder ID from a URL or ID string.
 *        Returns true if input looks like an explicit Drive Folder ID / URL;
 *        returns false (and copies trimmed folder name) if input is a plain folder name.
 */
bool gdrive_parse_folder_spec(const char *input,
                              char *out_value,
                              size_t out_cap);

/**
 * @brief Percent-encode a string for URL query parameters.
 */
size_t gdrive_url_encode(const char *src, char *dst, size_t dst_cap);

/**
 * @brief Build RFC 2046 multipart/related upload body for creating a Drive file.
 *        Caller frees returned buffer via free().
 */
char *gdrive_build_multipart_body(const char *filename,
                                  const char *parent_folder_id,
                                  const char *mime_type,
                                  const void *content,
                                  size_t content_len,
                                  size_t *out_total_len);

void gdrive_state_init(gdrive_state_t *st);
void gdrive_state_free(gdrive_state_t *st);
bool gdrive_state_upsert(gdrive_state_t *st, const gdrive_state_entry_t *entry);
const gdrive_state_entry_t *gdrive_state_find(const gdrive_state_t *st, const char *rel_path);
esp_err_t gdrive_state_parse_json(const char *json_str, gdrive_state_t *out_state);
char *gdrive_state_serialize_json(const gdrive_state_t *st);

#ifndef DECK_HOST_TEST
/**
 * @brief Run full 3-way bidirectional sync between /sdcard/notes and the configured
 *        Google Drive folder. Assumes Wi-Fi is already connected.
 * @param active_rel_path Optional relative path (under /sdcard/notes) of the currently
 *                        open file so stats.current_file_updated can be flagged if modified.
 */
esp_err_t gdrive_sync_run(const char *active_rel_path,
                          gdrive_sync_progress_cb_t progress_cb,
                          void *cb_ctx,
                          gdrive_sync_stats_t *out_stats,
                          char *out_err,
                          size_t err_cap);
#endif

#ifdef __cplusplus
}
#endif
