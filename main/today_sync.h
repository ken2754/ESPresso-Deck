#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TODAY_DOC_NAME          "TODAY.md"
#define TODAY_DOC_PATH          "/sdcard/.meta/TODAY.md"
#define TODAY_STATE_PATH        "/sdcard/.meta/today_state.json"

#define TODAY_MAX_TASKS         100
#define TODAY_MAX_EVENTS        50
#define TODAY_RAW_TASKS_CAP     256
#define TODAY_RAW_EVENTS_CAP    128

#define TODAY_ID_MAX            128
#define TODAY_LIST_ID_MAX       96
#define TODAY_LIST_TITLE_MAX    64
#define TODAY_TITLE_MAX         192
#define TODAY_TAG_MAX           64
#define TODAY_DEFAULT_CALENDAR  "primary"

typedef struct {
    char id[TODAY_ID_MAX];
    char tasklist_id[TODAY_LIST_ID_MAX];
    char list_title[TODAY_LIST_TITLE_MAX];
    char title[TODAY_TITLE_MAX];
    char pure_title[TODAY_TITLE_MAX];
    char tag_name[TODAY_TAG_MAX];
    char base_tag[TODAY_TAG_MAX];
    int seq_number;
    bool has_seq;
    bool has_tag;
    bool has_date;
    int task_date;           /* YYYYMMDD (local) */
    bool has_time;
    int task_time_min;       /* hh * 60 + mm */
    int64_t completed_epoch;
    bool is_done;            /* Current local checked state */
    bool remote_done;        /* Last synced Google Tasks state */
    bool pending_dirty;      /* True when local toggle has not yet been pushed */
} today_task_item_t;

typedef struct {
    char id[TODAY_ID_MAX];
    char title[TODAY_TITLE_MAX];      /* "[HH:MM] Summary" or "Summary" */
    char pure_title[TODAY_TITLE_MAX];
    bool has_time;
    int task_time_min;                /* hh * 60 + mm */
    bool is_all_day;
} today_cal_event_t;

typedef struct {
    today_task_item_t *tasks;
    size_t task_count;
    size_t task_cap;

    today_cal_event_t *events;
    size_t event_count;
    size_t event_cap;

    int64_t last_sync_epoch;
    char date_str[32];                /* e.g. "2026-12-30 (Wed)" */
    bool has_overflow_tasks;
    bool has_overflow_events;
} today_state_t;

typedef struct {
    bool ok;
    int pushed_tasks;
    int push_errors;
    int task_count;
    int event_count;
    char error_msg[96];
} today_sync_summary_t;

#define TODAY_MAX_PUSH_TODOS    64

typedef struct {
    size_t line_start;                /* Byte offset of line start in source Markdown */
    size_t line_end;                  /* Byte offset right after line's trailing '\n' (or EOF) */
    char title[TODAY_TITLE_MAX];      /* Clean task title (with [HH:MM] prefix if time specified) */
    char due_rfc3339[32];             /* "YYYY-MM-DDT00:00:00.000Z" or empty */
    bool is_completed;                /* true when written as "- [x]" or "- [X]" */
    bool pushed;                      /* Set true once Google Tasks API returns 200 OK */
} today_todo_entry_t;

typedef struct {
    int found_count;
    int pushed_count;
    int error_count;
    char error_msg[96];
} today_todo_push_summary_t;

typedef void (*today_sync_progress_cb_t)(const char *status_line, void *user_ctx);

/* State lifecycle */
bool today_state_init(today_state_t *st);
void today_state_free(today_state_t *st);
void today_state_clear(today_state_t *st);

/* ESPresso-compatible GTD title parsing, sequential tag filter & sorting */
void today_parse_task_title_fields(const char *display_title, today_task_item_t *out);
void today_gtd_filter_and_sort(today_task_item_t *needs_items,
                               size_t *inout_needs_count,
                               today_task_item_t *done_items,
                               size_t done_count,
                               today_state_t *out_state);
void today_sort_calendar_events(today_cal_event_t *events, size_t count);

/* Preserve unsent local toggles across remote refresh */
void today_merge_pending_toggles(today_state_t *fresh_state,
                                 const today_state_t *prev_state);

/* Markdown rendering & fallback placeholder (Tasks first, then Calendar) */
char *today_build_markdown(const today_state_t *st, size_t *out_len);
char *today_build_placeholder_markdown(size_t *out_len);

/* Extract '- ', '- [ ] ', '- [x] ' items under #TODO headings & remove pushed lines */
size_t today_extract_todos_from_markdown(const char *utf8_src,
                                         size_t src_len,
                                         time_t now,
                                         today_todo_entry_t *out_items,
                                         size_t max_items);
char *today_remove_pushed_todo_lines(const char *utf8_src,
                                     size_t src_len,
                                     const today_todo_entry_t *items,
                                     size_t count,
                                     size_t *out_len);

/* Compute seconds until next local 03:00:00 (at least 60s in the future) */
uint64_t today_seconds_until_next_3am(time_t now);

/* JSON state serialization (for /sdcard/.meta/today_state.json) */
char *today_state_to_json(const today_state_t *st);
bool today_state_from_json(const char *json_str, today_state_t *out_st);

/* Persistence helpers (customizable paths for host tests; pass NULL for defaults) */
bool today_state_load_file(const char *state_path, today_state_t *out_st);
bool today_state_save_file(const char *state_path, const today_state_t *st);

/* Toggle global task index in state & persist state file */
bool today_state_toggle_task(today_state_t *st, size_t task_idx, bool now_checked);
size_t today_state_pending_count(const today_state_t *st);

/* Load TODAY.md text (or placeholder if not yet synced) */
char *today_load_markdown_or_placeholder(const char *doc_path, size_t *out_len);

/* Format local date string "YYYY-MM-DD (Day)" */
void today_format_date_jp(time_t now, char *out, size_t out_cap);

#ifndef DECK_HOST_TEST
/**
 * @brief Run Google Tasks + Calendar sync (assumes Wi-Fi is already connected).
 *        1. Pushes any local pending_dirty checkbox toggles to Google Tasks.
 *        2. Fetches latest Google Tasks (with ESPresso GTD filter/sort) and today's Calendar events.
 *        3. Writes /sdcard/.meta/TODAY.md and /sdcard/.meta/today_state.json atomically.
 */
bool today_sync_run(const char *target_task_list,
                    const char *target_cal_name,
                    today_sync_progress_cb_t progress_cb,
                    void *progress_ctx,
                    today_sync_summary_t *out_summary);

/**
 * @brief Push #TODO items from a normal document to Google Tasks API (assumes Wi-Fi connected).
 *        On success for one or more items, allocates updated Markdown (with only pushed lines removed)
 *        into *out_updated_md (caller frees).
 */
bool today_push_todos_from_markdown(const char *utf8_src,
                                    size_t src_len,
                                    const char *target_task_list,
                                    today_sync_progress_cb_t progress_cb,
                                    void *progress_ctx,
                                    char **out_updated_md,
                                    size_t *out_updated_len,
                                    today_todo_push_summary_t *out_summary);
#endif

#ifdef __cplusplus
}
#endif
