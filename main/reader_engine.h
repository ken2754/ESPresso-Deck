#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    READER_RUN_NORMAL    = 0,
    READER_RUN_BOLD      = (1U << 0),
    READER_RUN_ITALIC    = (1U << 1),
    READER_RUN_CODE      = (1U << 2),
    READER_RUN_STRIKE    = (1U << 3),
    READER_RUN_LINK      = (1U << 4),
} reader_run_flags_t;

typedef enum {
    READER_LINE_TEXT = 0,
    READER_LINE_HR,           /* Horizontal rule */
    READER_LINE_CODE,         /* Code block line (with 25% dithered container) */
    READER_LINE_SPACER,       /* Vertical spacing between blocks */
} reader_line_kind_t;

typedef struct {
    uint32_t text_off;        /* Offset into reader_doc_t.text_pool */
    uint16_t text_len;        /* Byte length in UTF-8 */
    uint8_t flags;            /* reader_run_flags_t bitmask */
    uint8_t font_role;        /* Internal font role ID */
    int16_t x_offset;         /* X position relative to line left_x */
    int16_t width;            /* Rendered pixel width */
} reader_run_t;

#define READER_LINE_FLAG_CODE_FIRST    (1U << 0)
#define READER_LINE_FLAG_CODE_LAST     (1U << 1)
#define READER_LINE_FLAG_HEADING_RULE  (1U << 2)
#define READER_LINE_FLAG_TASK_ITEM     (1U << 3)
#define READER_LINE_FLAG_TASK_CHECKED  (1U << 4)

typedef struct {
    uint8_t kind;             /* reader_line_kind_t */
    uint8_t heading_level;    /* 0=body, 1=H1, 2=H2, 3+=H3 */
    uint8_t quote_depth;      /* Blockquote nesting depth */
    uint8_t flags;            /* READER_LINE_FLAG_* bitmask */
    int16_t left_x;           /* Starting X coordinate of text runs */
    int16_t height;           /* Pixel height of this visual line */
    uint32_t first_run;       /* Index into runs[] */
    uint16_t run_count;
    uint32_t task_mark_offset;/* Byte offset of ' '/'x' in source Markdown (when TASK_ITEM) */
} reader_line_t;

typedef struct {
    char *text_pool;
    size_t text_len;
    size_t text_cap;

    reader_run_t *runs;
    size_t run_count;
    size_t run_cap;

    reader_line_t *lines;
    size_t line_count;
    size_t line_cap;

    uint32_t *page_starts;    /* Starting line index for each page [0..page_count] */
    size_t page_count;
    size_t page_cap;

    /* Layout configuration cached for re-layout detection */
    int layout_w;
    int layout_h;
    int body_font_idx;        /* 0=16px, 1=20px, 2=24px */
    bool markdown_mode;
} reader_doc_t;

void reader_doc_init(reader_doc_t *rd);
void reader_doc_free(reader_doc_t *rd);

/**
 * @brief Parse and paginate UTF-8 text (Markdown or plain text) for the current
 *        epd_gfx_width() x epd_gfx_height() viewport.
 *
 * @param rd            Target reader document structure.
 * @param utf8_src      UTF-8 source text.
 * @param src_len       Byte length of utf8_src.
 * @param is_markdown   true to parse via md4c (CommonMark + GFM), false for plain text.
 * @param body_font_idx 0=16px, 1=20px, 2=24px base body size.
 * @return true on success.
 */
bool reader_doc_layout(reader_doc_t *rd,
                       const char *utf8_src,
                       size_t src_len,
                       bool is_markdown,
                       int body_font_idx);

size_t reader_doc_page_count(const reader_doc_t *rd);

/**
 * @brief Map a normalized reading progress (0..1000) to a valid page index.
 */
size_t reader_doc_page_for_permille(const reader_doc_t *rd, int permille);

/**
 * @brief Compute normalized reading progress (0..1000) for a given page index.
 */
int reader_doc_permille_for_page(const reader_doc_t *rd, size_t page_idx);

/**
 * @brief Count Markdown task-list checkbox items visible on page_idx.
 */
size_t reader_doc_page_task_count(const reader_doc_t *rd, size_t page_idx);

/**
 * @brief Return global line index of the task_idx-th checkbox on page_idx (or -1).
 */
int reader_doc_page_task_line(const reader_doc_t *rd, size_t page_idx, int task_idx);

/**
 * @brief Return 0-based global task index across the entire document for line_idx (or -1).
 */
int reader_doc_global_task_index(const reader_doc_t *rd, int line_idx);

/**
 * @brief Toggle the single '[ ]' <-> '[x]' mark byte at mark_offset in a Markdown buffer.
 * @return true if toggled cleanly, writing new checked state to *out_now_checked.
 */
bool reader_doc_toggle_task_in_markdown(char *utf8_buf,
                                        size_t len,
                                        uint32_t mark_offset,
                                        bool *out_now_checked);

/**
 * @brief Update the laid-out task line's checked flag and its ☐/☑ marker glyph in-place.
 */
void reader_doc_set_task_checked(reader_doc_t *rd, int line_idx, bool checked);

/**
 * @brief Render the specified page and reader status bar into a 1bpp framebuffer,
 *        optionally highlighting focused_line_idx (e.g. active checkbox row, or -1).
 */
void reader_doc_render_page_ex(const reader_doc_t *rd,
                               size_t page_idx,
                               int focused_line_idx,
                               uint8_t *fb,
                               const char *filename,
                               const char *ble_status,
                               int bat_pct,
                               bool is_charging);

/**
 * @brief Render the specified page and reader status bar (no focused task line).
 */
void reader_doc_render_page(const reader_doc_t *rd,
                            size_t page_idx,
                            uint8_t *fb,
                            const char *filename,
                            const char *ble_status,
                            int bat_pct,
                            bool is_charging);

/* Exported for unit testing Kinsoku classification */
bool reader_is_kinsoku_head(uint32_t cp);
bool reader_is_kinsoku_tail(uint32_t cp);

#ifdef __cplusplus
}
#endif
