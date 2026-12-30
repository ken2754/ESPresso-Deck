#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DOC_BUF_MAX_CAPACITY    (1024 * 1024) /* 1 MB max per document in PSRAM */
#define DOC_UNDO_MAX_STEPS      128

typedef struct {
    bool is_insert;
    size_t pos;
    size_t len;
    char *data;
} doc_undo_op_t;

typedef struct {
    char *buf;
    size_t cap;
    size_t gap_start; /* Also equals current logical cursor byte offset */
    size_t gap_end;
    bool dirty;

    /* Simple linear undo/redo stack */
    doc_undo_op_t undo_stack[DOC_UNDO_MAX_STEPS];
    size_t undo_count;
    size_t undo_cursor; /* Points to next redo slot (<= undo_count) */
} doc_buffer_t;

bool doc_buf_init(doc_buffer_t *doc, size_t initial_cap);
void doc_buf_free(doc_buffer_t *doc);
void doc_buf_clear(doc_buffer_t *doc);

/**
 * @brief Replace buffer contents from UTF-8 text (normalizing CRLF -> LF).
 */
bool doc_buf_load(doc_buffer_t *doc, const char *utf8_text, size_t len);

size_t doc_buf_length(const doc_buffer_t *doc);
size_t doc_buf_cursor(const doc_buffer_t *doc);
size_t doc_buf_utf8_char_count(const doc_buffer_t *doc);
bool doc_buf_is_dirty(const doc_buffer_t *doc);
void doc_buf_mark_clean(doc_buffer_t *doc);

/**
 * @brief Read byte at logical offset [0..length-1].
 */
char doc_buf_char_at(const doc_buffer_t *doc, size_t pos);

/**
 * @brief Copy a logical slice [pos, pos+len) into a null-terminated destination buffer.
 */
size_t doc_buf_copy_range(const doc_buffer_t *doc, size_t pos, size_t len, char *out, size_t out_cap);

/**
 * @brief Extract entire document into a newly allocated null-terminated buffer (caller frees).
 */
char *doc_buf_extract_all(const doc_buffer_t *doc, size_t *out_len);

/* Editing operations (UTF-8 boundary safe & recorded on Undo stack) */
bool doc_buf_insert(doc_buffer_t *doc, const char *utf8, size_t len);
bool doc_buf_delete_prev_char(doc_buffer_t *doc);
bool doc_buf_delete_next_char(doc_buffer_t *doc);
bool doc_buf_delete_range(doc_buffer_t *doc, size_t start, size_t end);

/**
 * @brief Search UTF-8 text (ASCII case-insensitive) forward or backward from start_pos.
 * @return true if found, setting *out_pos to matched byte offset.
 */
bool doc_buf_find(const doc_buffer_t *doc,
                  const char *query,
                  size_t start_pos,
                  bool forward,
                  bool wrap,
                  size_t *out_pos);

/* Undo / Redo */
bool doc_buf_undo(doc_buffer_t *doc);
bool doc_buf_redo(doc_buffer_t *doc);

/* Cursor movement (UTF-8 codepoint safe) */
void doc_buf_move_to(doc_buffer_t *doc, size_t pos);
void doc_buf_move_left(doc_buffer_t *doc);
void doc_buf_move_right(doc_buffer_t *doc);
void doc_buf_move_line_start(doc_buffer_t *doc);
void doc_buf_move_line_end(doc_buffer_t *doc);
void doc_buf_move_up(doc_buffer_t *doc);
void doc_buf_move_down(doc_buffer_t *doc);

/**
 * @brief Compute 1-based line number and 1-based UTF-8 column of current cursor.
 */
void doc_buf_cursor_line_col(const doc_buffer_t *doc, size_t *out_line, size_t *out_col);

#ifdef __cplusplus
}
#endif
