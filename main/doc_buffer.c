#include "doc_buffer.h"

#include <stdlib.h>
#include <string.h>

#ifndef DECK_HOST_TEST
#include "esp_heap_caps.h"
static void *doc_alloc(size_t sz)
{
    void *p = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(sz);
}
#else
static void *doc_alloc(size_t sz)
{
    return malloc(sz);
}
#endif

static inline size_t gap_size(const doc_buffer_t *doc)
{
    return doc->gap_end - doc->gap_start;
}

static inline bool is_utf8_cont(uint8_t b)
{
    return (b & 0xC0U) == 0x80U;
}

static void free_undo_entry(doc_undo_op_t *op)
{
    free(op->data);
    op->data = NULL;
    op->len = 0;
}

static void clear_undo_stack(doc_buffer_t *doc)
{
    for (size_t i = 0; i < doc->undo_count; i++) {
        free_undo_entry(&doc->undo_stack[i]);
    }
    doc->undo_count = 0;
    doc->undo_cursor = 0;
}

static void push_undo(doc_buffer_t *doc, bool is_insert, size_t pos, const char *data, size_t len)
{
    if (len == 0) return;

    /* Discard redo tail */
    for (size_t i = doc->undo_cursor; i < doc->undo_count; i++) {
        free_undo_entry(&doc->undo_stack[i]);
    }
    doc->undo_count = doc->undo_cursor;

    /* Drop oldest if full */
    if (doc->undo_count >= DOC_UNDO_MAX_STEPS) {
        free_undo_entry(&doc->undo_stack[0]);
        memmove(&doc->undo_stack[0], &doc->undo_stack[1],
                sizeof(doc_undo_op_t) * (DOC_UNDO_MAX_STEPS - 1));
        doc->undo_count--;
        doc->undo_cursor--;
    }

    char *copy = (char *)doc_alloc(len);
    if (!copy) return;
    memcpy(copy, data, len);

    doc_undo_op_t *slot = &doc->undo_stack[doc->undo_count++];
    slot->is_insert = is_insert;
    slot->pos = pos;
    slot->len = len;
    slot->data = copy;
    doc->undo_cursor = doc->undo_count;
}

static bool ensure_gap(doc_buffer_t *doc, size_t needed)
{
    if (gap_size(doc) >= needed) return true;

    size_t text_len = doc_buf_length(doc);
    size_t new_cap = (doc->cap > 0) ? doc->cap : 32768;
    while (new_cap < text_len + needed + 4096) {
        if (new_cap >= DOC_BUF_MAX_CAPACITY) {
            new_cap = DOC_BUF_MAX_CAPACITY;
            break;
        }
        new_cap *= 2;
        if (new_cap > DOC_BUF_MAX_CAPACITY) new_cap = DOC_BUF_MAX_CAPACITY;
    }
    if (new_cap < text_len + needed) return false;

    char *new_buf = (char *)doc_alloc(new_cap);
    if (!new_buf) return false;

    size_t after_len = doc->cap - doc->gap_end;
    if (doc->gap_start > 0) {
        memcpy(new_buf, doc->buf, doc->gap_start);
    }
    size_t new_gap_end = new_cap - after_len;
    if (after_len > 0) {
        memcpy(new_buf + new_gap_end, doc->buf + doc->gap_end, after_len);
    }

    free(doc->buf);
    doc->buf = new_buf;
    doc->cap = new_cap;
    doc->gap_end = new_gap_end;
    return true;
}

bool doc_buf_init(doc_buffer_t *doc, size_t initial_cap)
{
    if (!doc) return false;
    memset(doc, 0, sizeof(*doc));
    if (initial_cap < 4096) initial_cap = 4096;
    if (initial_cap > DOC_BUF_MAX_CAPACITY) initial_cap = DOC_BUF_MAX_CAPACITY;

    doc->buf = (char *)doc_alloc(initial_cap);
    if (!doc->buf) return false;
    doc->cap = initial_cap;
    doc->gap_start = 0;
    doc->gap_end = initial_cap;
    doc->dirty = false;
    return true;
}

void doc_buf_free(doc_buffer_t *doc)
{
    if (!doc) return;
    clear_undo_stack(doc);
    free(doc->buf);
    memset(doc, 0, sizeof(*doc));
}

void doc_buf_clear(doc_buffer_t *doc)
{
    if (!doc) return;
    clear_undo_stack(doc);
    doc->gap_start = 0;
    doc->gap_end = doc->cap;
    doc->dirty = false;
}

bool doc_buf_load(doc_buffer_t *doc, const char *utf8_text, size_t len)
{
    if (!doc) return false;
    doc_buf_clear(doc);
    if (!utf8_text || len == 0) return true;
    if (!ensure_gap(doc, len)) return false;

    /* Copy while normalizing CRLF -> LF */
    for (size_t i = 0; i < len; i++) {
        if (utf8_text[i] == '\r') {
            if (i + 1 < len && utf8_text[i + 1] == '\n') continue;
            doc->buf[doc->gap_start++] = '\n';
        } else {
            doc->buf[doc->gap_start++] = utf8_text[i];
        }
    }
    doc_buf_move_to(doc, 0);
    doc->dirty = false;
    return true;
}

size_t doc_buf_length(const doc_buffer_t *doc)
{
    if (!doc || !doc->buf) return 0;
    return doc->cap - gap_size(doc);
}

size_t doc_buf_cursor(const doc_buffer_t *doc)
{
    return doc ? doc->gap_start : 0;
}

size_t doc_buf_utf8_char_count(const doc_buffer_t *doc)
{
    if (!doc || !doc->buf) return 0;
    size_t count = 0;
    for (size_t i = 0; i < doc->gap_start; i++) {
        if (!is_utf8_cont((uint8_t)doc->buf[i])) count++;
    }
    for (size_t i = doc->gap_end; i < doc->cap; i++) {
        if (!is_utf8_cont((uint8_t)doc->buf[i])) count++;
    }
    return count;
}

bool doc_buf_is_dirty(const doc_buffer_t *doc) { return doc && doc->dirty; }
void doc_buf_mark_clean(doc_buffer_t *doc) { if (doc) doc->dirty = false; }

char doc_buf_char_at(const doc_buffer_t *doc, size_t pos)
{
    if (!doc || !doc->buf) return '\0';
    size_t len = doc_buf_length(doc);
    if (pos >= len) return '\0';
    if (pos < doc->gap_start) return doc->buf[pos];
    return doc->buf[doc->gap_end + (pos - doc->gap_start)];
}

size_t doc_buf_copy_range(const doc_buffer_t *doc, size_t pos, size_t len, char *out, size_t out_cap)
{
    if (!doc || !out || out_cap == 0) return 0;
    size_t total = doc_buf_length(doc);
    if (pos >= total) {
        out[0] = '\0';
        return 0;
    }
    if (pos + len > total) len = total - pos;
    if (len >= out_cap) len = out_cap - 1;

    size_t copied = 0;
    if (pos < doc->gap_start) {
        size_t first = doc->gap_start - pos;
        if (first > len) first = len;
        memcpy(out, doc->buf + pos, first);
        copied += first;
    }
    if (copied < len) {
        size_t rem = len - copied;
        size_t after_off = (pos + copied) - doc->gap_start;
        memcpy(out + copied, doc->buf + doc->gap_end + after_off, rem);
        copied += rem;
    }
    out[copied] = '\0';
    return copied;
}

char *doc_buf_extract_all(const doc_buffer_t *doc, size_t *out_len)
{
    if (!doc) return NULL;
    size_t len = doc_buf_length(doc);
    char *out = (char *)doc_alloc(len + 1);
    if (!out) return NULL;
    size_t n = doc_buf_copy_range(doc, 0, len, out, len + 1);
    if (out_len) *out_len = n;
    return out;
}

void doc_buf_move_to(doc_buffer_t *doc, size_t pos)
{
    if (!doc || !doc->buf) return;
    size_t len = doc_buf_length(doc);
    if (pos > len) pos = len;

    /* Snap to UTF-8 leading byte */
    while (pos > 0 && pos < len && is_utf8_cont((uint8_t)doc_buf_char_at(doc, pos))) {
        pos--;
    }

    if (pos < doc->gap_start) {
        size_t shift = doc->gap_start - pos;
        doc->gap_end -= shift;
        memmove(doc->buf + doc->gap_end, doc->buf + pos, shift);
        doc->gap_start = pos;
    } else if (pos > doc->gap_start) {
        size_t shift = pos - doc->gap_start;
        memmove(doc->buf + doc->gap_start, doc->buf + doc->gap_end, shift);
        doc->gap_start += shift;
        doc->gap_end += shift;
    }
}

static bool insert_raw(doc_buffer_t *doc, const char *utf8, size_t len, bool record_undo)
{
    if (!doc || !utf8 || len == 0) return false;
    if (!ensure_gap(doc, len)) return false;

    size_t pos = doc->gap_start;
    memcpy(doc->buf + doc->gap_start, utf8, len);
    doc->gap_start += len;
    doc->dirty = true;
    if (record_undo) {
        push_undo(doc, true, pos, utf8, len);
    }
    return true;
}

bool doc_buf_insert(doc_buffer_t *doc, const char *utf8, size_t len)
{
    return insert_raw(doc, utf8, len, true);
}

static bool delete_backward_raw(doc_buffer_t *doc, size_t nbytes, bool record_undo)
{
    if (!doc || nbytes == 0 || doc->gap_start < nbytes) return false;
    size_t new_pos = doc->gap_start - nbytes;
    if (record_undo) {
        push_undo(doc, false, new_pos, doc->buf + new_pos, nbytes);
    }
    doc->gap_start = new_pos;
    doc->dirty = true;
    return true;
}

static bool delete_forward_raw(doc_buffer_t *doc, size_t nbytes, bool record_undo)
{
    if (!doc || nbytes == 0 || (doc->cap - doc->gap_end) < nbytes) return false;
    if (record_undo) {
        push_undo(doc, false, doc->gap_start, doc->buf + doc->gap_end, nbytes);
    }
    doc->gap_end += nbytes;
    doc->dirty = true;
    return true;
}

bool doc_buf_delete_prev_char(doc_buffer_t *doc)
{
    if (!doc || doc->gap_start == 0) return false;
    size_t n = 1;
    while (n < doc->gap_start && is_utf8_cont((uint8_t)doc->buf[doc->gap_start - n])) {
        n++;
    }
    return delete_backward_raw(doc, n, true);
}

bool doc_buf_delete_next_char(doc_buffer_t *doc)
{
    if (!doc || doc->gap_end >= doc->cap) return false;
    size_t avail = doc->cap - doc->gap_end;
    size_t n = 1;
    while (n < avail && is_utf8_cont((uint8_t)doc->buf[doc->gap_end + n])) {
        n++;
    }
    return delete_forward_raw(doc, n, true);
}

bool doc_buf_delete_range(doc_buffer_t *doc, size_t start, size_t end)
{
    if (!doc || !doc->buf) return false;
    size_t len = doc_buf_length(doc);
    if (start > end) {
        size_t tmp = start;
        start = end;
        end = tmp;
    }
    if (start > len) start = len;
    if (end > len) end = len;

    while (start > 0 && start < len && is_utf8_cont((uint8_t)doc_buf_char_at(doc, start))) {
        start--;
    }
    while (end < len && is_utf8_cont((uint8_t)doc_buf_char_at(doc, end))) {
        end++;
    }
    if (start >= end) return false;

    doc_buf_move_to(doc, end);
    return delete_backward_raw(doc, end - start, true);
}

static inline uint8_t doc_ascii_lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool doc_match_at(const doc_buffer_t *doc, size_t pos, const char *query, size_t qlen)
{
    for (size_t i = 0; i < qlen; i++) {
        uint8_t a = doc_ascii_lower((uint8_t)doc_buf_char_at(doc, pos + i));
        uint8_t b = doc_ascii_lower((uint8_t)query[i]);
        if (a != b) return false;
    }
    return true;
}

bool doc_buf_find(const doc_buffer_t *doc,
                  const char *query,
                  size_t start_pos,
                  bool forward,
                  bool wrap,
                  size_t *out_pos)
{
    if (!doc || !doc->buf || !query || query[0] == '\0') return false;
    size_t qlen = strlen(query);
    size_t len = doc_buf_length(doc);
    if (qlen > len) return false;

    size_t max_start = len - qlen;
    bool q_is_cont = is_utf8_cont((uint8_t)query[0]);

    if (forward) {
        size_t s = (start_pos <= len) ? start_pos : len;
        for (size_t p = s; p <= max_start; p++) {
            if (!q_is_cont && is_utf8_cont((uint8_t)doc_buf_char_at(doc, p))) continue;
            if (doc_match_at(doc, p, query, qlen)) {
                if (out_pos) *out_pos = p;
                return true;
            }
        }
        if (wrap && s > 0) {
            size_t lim = (s < max_start + 1) ? s : (max_start + 1);
            for (size_t p = 0; p < lim; p++) {
                if (!q_is_cont && is_utf8_cont((uint8_t)doc_buf_char_at(doc, p))) continue;
                if (doc_match_at(doc, p, query, qlen)) {
                    if (out_pos) *out_pos = p;
                    return true;
                }
            }
        }
        return false;
    }

    /* Backward search */
    size_t s = (start_pos <= max_start) ? start_pos : max_start;
    for (size_t p = s + 1; p > 0; p--) {
        size_t idx = p - 1;
        if (!q_is_cont && is_utf8_cont((uint8_t)doc_buf_char_at(doc, idx))) continue;
        if (doc_match_at(doc, idx, query, qlen)) {
            if (out_pos) *out_pos = idx;
            return true;
        }
    }
    if (wrap && s < max_start) {
        for (size_t p = max_start + 1; p > s + 1; p--) {
            size_t idx = p - 1;
            if (!q_is_cont && is_utf8_cont((uint8_t)doc_buf_char_at(doc, idx))) continue;
            if (doc_match_at(doc, idx, query, qlen)) {
                if (out_pos) *out_pos = idx;
                return true;
            }
        }
    }
    return false;
}

bool doc_buf_undo(doc_buffer_t *doc)
{
    if (!doc || doc->undo_cursor == 0) return false;
    doc_undo_op_t *op = &doc->undo_stack[--doc->undo_cursor];
    if (op->is_insert) {
        doc_buf_move_to(doc, op->pos);
        delete_forward_raw(doc, op->len, false);
    } else {
        doc_buf_move_to(doc, op->pos);
        insert_raw(doc, op->data, op->len, false);
    }
    return true;
}

bool doc_buf_redo(doc_buffer_t *doc)
{
    if (!doc || doc->undo_cursor >= doc->undo_count) return false;
    doc_undo_op_t *op = &doc->undo_stack[doc->undo_cursor++];
    if (op->is_insert) {
        doc_buf_move_to(doc, op->pos);
        insert_raw(doc, op->data, op->len, false);
    } else {
        doc_buf_move_to(doc, op->pos);
        delete_forward_raw(doc, op->len, false);
    }
    return true;
}

void doc_buf_move_left(doc_buffer_t *doc)
{
    if (!doc || doc->gap_start == 0) return;
    size_t pos = doc->gap_start - 1;
    while (pos > 0 && is_utf8_cont((uint8_t)doc->buf[pos])) {
        pos--;
    }
    doc_buf_move_to(doc, pos);
}

void doc_buf_move_right(doc_buffer_t *doc)
{
    if (!doc || doc->gap_end >= doc->cap) return;
    size_t avail = doc->cap - doc->gap_end;
    size_t n = 1;
    while (n < avail && is_utf8_cont((uint8_t)doc->buf[doc->gap_end + n])) {
        n++;
    }
    doc_buf_move_to(doc, doc->gap_start + n);
}

static size_t find_line_start(const doc_buffer_t *doc, size_t pos)
{
    while (pos > 0 && doc_buf_char_at(doc, pos - 1) != '\n') {
        pos--;
    }
    return pos;
}

static size_t find_line_end(const doc_buffer_t *doc, size_t pos)
{
    size_t len = doc_buf_length(doc);
    while (pos < len && doc_buf_char_at(doc, pos) != '\n') {
        pos++;
    }
    return pos;
}

static size_t count_utf8_between(const doc_buffer_t *doc, size_t a, size_t b)
{
    size_t c = 0;
    for (size_t i = a; i < b; i++) {
        if (!is_utf8_cont((uint8_t)doc_buf_char_at(doc, i))) c++;
    }
    return c;
}

static size_t advance_utf8_cols(const doc_buffer_t *doc, size_t start, size_t limit, size_t cols)
{
    size_t pos = start;
    size_t c = 0;
    while (pos < limit && c < cols) {
        pos++;
        while (pos < limit && is_utf8_cont((uint8_t)doc_buf_char_at(doc, pos))) {
            pos++;
        }
        c++;
    }
    return pos;
}

void doc_buf_move_line_start(doc_buffer_t *doc)
{
    if (!doc) return;
    doc_buf_move_to(doc, find_line_start(doc, doc->gap_start));
}

void doc_buf_move_line_end(doc_buffer_t *doc)
{
    if (!doc) return;
    doc_buf_move_to(doc, find_line_end(doc, doc->gap_start));
}

void doc_buf_move_up(doc_buffer_t *doc)
{
    if (!doc) return;
    size_t cur_start = find_line_start(doc, doc->gap_start);
    if (cur_start == 0) {
        doc_buf_move_to(doc, 0);
        return;
    }
    size_t col = count_utf8_between(doc, cur_start, doc->gap_start);
    size_t prev_end = cur_start - 1;
    size_t prev_start = find_line_start(doc, prev_end);
    doc_buf_move_to(doc, advance_utf8_cols(doc, prev_start, prev_end, col));
}

void doc_buf_move_down(doc_buffer_t *doc)
{
    if (!doc) return;
    size_t len = doc_buf_length(doc);
    size_t cur_start = find_line_start(doc, doc->gap_start);
    size_t cur_end = find_line_end(doc, doc->gap_start);
    if (cur_end >= len) {
        doc_buf_move_to(doc, len);
        return;
    }
    size_t col = count_utf8_between(doc, cur_start, doc->gap_start);
    size_t next_start = cur_end + 1;
    size_t next_end = find_line_end(doc, next_start);
    doc_buf_move_to(doc, advance_utf8_cols(doc, next_start, next_end, col));
}

void doc_buf_cursor_line_col(const doc_buffer_t *doc, size_t *out_line, size_t *out_col)
{
    if (!doc) {
        if (out_line) *out_line = 1;
        if (out_col) *out_col = 1;
        return;
    }
    size_t line = 1;
    size_t last_nl_after = 0;
    for (size_t i = 0; i < doc->gap_start; i++) {
        if (doc->buf[i] == '\n') {
            line++;
            last_nl_after = i + 1;
        }
    }
    size_t col = 1 + count_utf8_between(doc, last_nl_after, doc->gap_start);
    if (out_line) *out_line = line;
    if (out_col) *out_col = col;
}
