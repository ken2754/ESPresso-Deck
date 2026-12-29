#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MOUNT_POINT      "/sdcard"
#define SD_NOTES_DIR        SD_MOUNT_POINT "/notes"
#define SD_SYNC_DIR         SD_MOUNT_POINT "/.sync"
#define SD_HISTORY_DIR      SD_MOUNT_POINT "/.history"
#define SD_META_DIR         SD_MOUNT_POINT "/.meta"

#define SD_FILENAME_MAX     128

typedef struct {
    char name[SD_FILENAME_MAX];
    size_t size;
    time_t mtime;
    bool is_dir;
    bool is_markdown;
} sd_file_entry_t;

esp_err_t sd_storage_init(void);
void sd_storage_deinit(void);
bool sd_storage_is_mounted(void);

esp_err_t sd_storage_ensure_dir(const char *path);

/**
 * @brief List .md / .txt files and subdirectories under dir_path (sorted: dirs first, then name).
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
