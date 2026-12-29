#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int permille;       /* 0..1000 normalized reading position (survives rotation & font resize) */
    int font_size_idx;  /* 0=16px, 1=20px, 2=24px */
    bool raw_text;      /* true if viewing .md as raw plain text */
} reader_bookmark_t;

/**
 * @brief Load saved bookmark for filename from /sdcard/.meta/bookmarks.json.
 * @return true if an entry existed, false otherwise (defaults written to *out).
 */
bool bookmarks_load(const char *filename, reader_bookmark_t *out);

/**
 * @brief Save or update bookmark for filename atomically to /sdcard/.meta/bookmarks.json.
 */
bool bookmarks_save(const char *filename, const reader_bookmark_t *bm);

#ifdef __cplusplus
}
#endif
