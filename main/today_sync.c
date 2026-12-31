#include "today_sync.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "sd_storage.h"

#ifndef DECK_HOST_TEST
#include "esp_log.h"
#include "google_auth.h"
#include "google_client.h"
static const char *TAG = "TODAY_SYNC";
#define TODAY_CALLOC(n, sz)  google_psram_calloc((n), (sz))
#define TODAY_MALLOC(sz)     google_psram_malloc((sz))
#define TODAY_REALLOC(p, sz) google_psram_realloc((p), (sz))
#else
#define TODAY_CALLOC(n, sz)  calloc((n), (sz))
#define TODAY_MALLOC(sz)     malloc((sz))
#define TODAY_REALLOC(p, sz) realloc((p), (sz))
#endif

#define TASKS_API_BASE       "https://tasks.googleapis.com/tasks/v1"
#define CAL_API_BASE         "https://www.googleapis.com/calendar/v3"
#define DEFAULT_TASK_LIST    "@default"

/* --- String / UTF-8 / Time Helpers --- */

static void str_trim_inplace(char *s)
{
    if (!s || s[0] == '\0') return;
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
}

#ifndef DECK_HOST_TEST
static void utf8_trim_incomplete_tail(char *s)
{
    if (!s) return;
    size_t len = strlen(s);
    if (len == 0) return;
    size_t i = len;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) {
        i--;
    }
    if (i == 0) {
        s[0] = '\0';
        return;
    }
    unsigned char lead = (unsigned char)s[i - 1];
    size_t expected = 1;
    if ((lead & 0x80) == 0x00) expected = 1;
    else if ((lead & 0xE0) == 0xC0) expected = 2;
    else if ((lead & 0xF0) == 0xE0) expected = 3;
    else if ((lead & 0xF8) == 0xF0) expected = 4;
    else {
        s[i - 1] = '\0';
        return;
    }
    if (len - (i - 1) < expected) {
        s[i - 1] = '\0';
    }
}

static void sanitize_single_line(char *s)
{
    if (!s) return;
    for (char *p = s; *p != '\0'; p++) {
        if (*p == '\r' || *p == '\n' || *p == '\t') {
            *p = ' ';
        }
    }
    str_trim_inplace(s);
}

static bool str_has_non_ws(const char *s)
{
    if (!s) return false;
    while (*s) {
        if (!isspace((unsigned char)*s)) return true;
        s++;
    }
    return false;
}

static void url_encode(char *dst, size_t dst_len, const char *src)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t d = 0;
    if (!dst || dst_len == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    for (size_t s = 0; src[s] != '\0' && d + 4 < dst_len; s++) {
        unsigned char c = (unsigned char)src[s];
        if (isalnum((int)c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[d++] = (char)c;
        } else {
            dst[d++] = '%';
            dst[d++] = hex[c >> 4];
            dst[d++] = hex[c & 0x0F];
        }
    }
    dst[d] = '\0';
}

static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? (unsigned)-3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static bool parse_iso_date_yyyymmdd(const char *s, int *out_yyyymmdd)
{
    if (!s || !out_yyyymmdd) return false;
    int y = 0, m = 0, d = 0;
    if (sscanf(s, "%d-%d-%d", &y, &m, &d) != 3) return false;
    if (y < 1970 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    *out_yyyymmdd = y * 10000 + m * 100 + d;
    return true;
}

static bool parse_rfc3339_to_epoch(const char *s, time_t *out_epoch)
{
    if (!s || !out_epoch) return false;
    int y = 0, m = 0, d = 0, hh = 0, mm = 0, ss = 0;
    int pos = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d%n", &y, &m, &d, &hh, &mm, &ss, &pos) < 6) {
        return false;
    }
    if (m < 1 || m > 12 || d < 1 || d > 31 || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) {
        return false;
    }

    const char *p = s + pos;
    if (*p == '.') {
        p++;
        while (*p && isdigit((unsigned char)*p)) p++;
    }

    int tz_offset_sec = 0;
    if (*p == 'Z' || *p == 'z') {
        tz_offset_sec = 0;
    } else if (*p == '+' || *p == '-') {
        int sign = (*p == '-') ? -1 : 1;
        p++;
        int tzh = 0, tzm = 0;
        if (sscanf(p, "%2d:%2d", &tzh, &tzm) == 2 || sscanf(p, "%2d%2d", &tzh, &tzm) == 2) {
            tz_offset_sec = sign * (tzh * 3600 + tzm * 60);
        }
    }

    int64_t days = days_from_civil(y, (unsigned)m, (unsigned)d);
    int64_t utc_sec = days * 86400LL + hh * 3600LL + mm * 60LL + ss - tz_offset_sec;
    *out_epoch = (time_t)utc_sec;
    return true;
}

static void format_utc_rfc3339(time_t t, char *buf, size_t len)
{
    struct tm gtm = {0};
    gmtime_r(&t, &gtm);
    snprintf(buf, len, "%04d-%02d-%02dT%02d:%02d:%02dZ",
             gtm.tm_year + 1900, gtm.tm_mon + 1, gtm.tm_mday,
             gtm.tm_hour, gtm.tm_min, gtm.tm_sec);
}

static int get_local_yyyymmdd(time_t t)
{
    struct tm ltm = {0};
    localtime_r(&t, &ltm);
    return (ltm.tm_year + 1900) * 10000 + (ltm.tm_mon + 1) * 100 + ltm.tm_mday;
}
#endif

void today_format_date_jp(time_t now, char *out, size_t out_cap)
{
    static const char *k_wday[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    if (!out || out_cap == 0) return;
    struct tm ltm = {0};
    localtime_r(&now, &ltm);
    int wd = (ltm.tm_wday >= 0 && ltm.tm_wday < 7) ? ltm.tm_wday : 0;
    snprintf(out, out_cap, "%04d-%02d-%02d (%s)",
             ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday, k_wday[wd]);
}

/* --- State Lifecycle --- */

bool today_state_init(today_state_t *st)
{
    if (!st) return false;
    memset(st, 0, sizeof(*st));
    st->tasks = (today_task_item_t *)TODAY_CALLOC(TODAY_MAX_TASKS, sizeof(today_task_item_t));
    st->events = (today_cal_event_t *)TODAY_CALLOC(TODAY_MAX_EVENTS, sizeof(today_cal_event_t));
    if (!st->tasks || !st->events) {
        today_state_free(st);
        return false;
    }
    st->task_cap = TODAY_MAX_TASKS;
    st->event_cap = TODAY_MAX_EVENTS;
    return true;
}

void today_state_free(today_state_t *st)
{
    if (!st) return;
    free(st->tasks);
    free(st->events);
    memset(st, 0, sizeof(*st));
}

void today_state_clear(today_state_t *st)
{
    if (!st) return;
    st->task_count = 0;
    st->event_count = 0;
    st->last_sync_epoch = 0;
    st->date_str[0] = '\0';
    st->has_overflow_tasks = false;
    st->has_overflow_events = false;
}

/* --- ESPresso-Compatible GTD Title Parsing, Sequential Filter & Sorting --- */

static bool extract_hhmm_bracket(const char *title, int *out_h, int *out_m,
                                 size_t *out_start, size_t *out_end)
{
    if (!title) return false;
    for (size_t i = 0; title[i] != '\0'; i++) {
        if (title[i] != '[') continue;
        size_t j = i + 1;
        if (!isdigit((unsigned char)title[j])) continue;
        int h = title[j] - '0';
        j++;
        if (isdigit((unsigned char)title[j])) {
            h = h * 10 + (title[j] - '0');
            j++;
        }
        if (title[j] != ':') continue;
        j++;
        if (!isdigit((unsigned char)title[j]) || !isdigit((unsigned char)title[j + 1])) continue;
        int m = (title[j] - '0') * 10 + (title[j + 1] - '0');
        j += 2;
        if (title[j] != ']') continue;
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            if (out_h) *out_h = h;
            if (out_m) *out_m = m;
            if (out_start) *out_start = i;
            if (out_end) *out_end = j + 1;
            return true;
        }
    }
    return false;
}

static void strip_hhmm_brackets_and_ws(const char *src, char *dst, size_t dst_len)
{
    size_t d = 0;
    size_t i = 0;
    while (src[i] != '\0' && d + 1 < dst_len) {
        size_t st = 0, en = 0;
        if (src[i] == '[' && extract_hhmm_bracket(src + i, NULL, NULL, &st, &en) && st == 0) {
            i += en;
            while (src[i] != '\0' && isspace((unsigned char)src[i])) i++;
        } else {
            dst[d++] = src[i++];
        }
    }
    dst[d] = '\0';
    str_trim_inplace(dst);
}

void today_parse_task_title_fields(const char *display_title, today_task_item_t *out)
{
    if (!display_title || !out) return;

    out->has_time = false;
    out->task_time_min = 0;
    out->has_tag = false;
    out->has_seq = false;
    out->seq_number = 0;
    out->tag_name[0] = '\0';
    out->base_tag[0] = '\0';

    int h = 0, m = 0;
    if (extract_hhmm_bracket(display_title, &h, &m, NULL, NULL)) {
        out->has_time = true;
        out->task_time_min = h * 60 + m;
    }

    int colon_idx = -1;
    int colon_len = 1;
    bool in_bracket = false;
    for (int i = 0; display_title[i] != '\0'; i++) {
        unsigned char ch = (unsigned char)display_title[i];
        if (ch == '[') {
            in_bracket = true;
        } else if (ch == ']') {
            in_bracket = false;
        } else if (!in_bracket) {
            if (ch == ':') {
                colon_idx = i;
                colon_len = 1;
                break;
            } else if (ch == 0xEF && (unsigned char)display_title[i + 1] == 0xBC &&
                       (unsigned char)display_title[i + 2] == 0x9A) {
                colon_idx = i;
                colon_len = 3;
                break;
            }
        }
    }

    if (colon_idx > 0) {
        char raw_prefix[128] = {0};
        size_t copy_len = ((size_t)colon_idx < sizeof(raw_prefix) - 1) ? (size_t)colon_idx : (sizeof(raw_prefix) - 1);
        memcpy(raw_prefix, display_title, copy_len);
        raw_prefix[copy_len] = '\0';
        str_trim_inplace(raw_prefix);

        strip_hhmm_brackets_and_ws(raw_prefix, out->tag_name, sizeof(out->tag_name));
        if (out->tag_name[0] != '\0') {
            out->has_tag = true;
            strncpy(out->pure_title, display_title + colon_idx + colon_len, sizeof(out->pure_title) - 1);
            out->pure_title[sizeof(out->pure_title) - 1] = '\0';
            str_trim_inplace(out->pure_title);

            size_t tlen = strlen(out->tag_name);
            size_t dstart = tlen;
            while (dstart > 0 && isdigit((unsigned char)out->tag_name[dstart - 1])) {
                dstart--;
            }
            if (dstart < tlen) {
                out->has_seq = true;
                out->seq_number = atoi(out->tag_name + dstart);
                size_t blen = (dstart < sizeof(out->base_tag) - 1) ? dstart : (sizeof(out->base_tag) - 1);
                memcpy(out->base_tag, out->tag_name, blen);
                out->base_tag[blen] = '\0';
                str_trim_inplace(out->base_tag);
            } else {
                strncpy(out->base_tag, out->tag_name, sizeof(out->base_tag) - 1);
                out->base_tag[sizeof(out->base_tag) - 1] = '\0';
            }
            return;
        }
    }

    strncpy(out->pure_title, display_title, sizeof(out->pure_title) - 1);
    out->pure_title[sizeof(out->pure_title) - 1] = '\0';
}

static int cmp_gtd_task(const void *a, const void *b)
{
    const today_task_item_t *ia = (const today_task_item_t *)a;
    const today_task_item_t *ib = (const today_task_item_t *)b;

    int inbox_a = (!ia->has_tag && !ia->has_time) ? 0 : 1;
    int inbox_b = (!ib->has_tag && !ib->has_time) ? 0 : 1;
    if (inbox_a != inbox_b) return inbox_a - inbox_b;

    int time_a = ia->has_time ? ia->task_time_min : INT_MAX;
    int time_b = ib->has_time ? ib->task_time_min : INT_MAX;
    if (time_a != time_b) return time_a - time_b;

    int c = strcmp(ia->list_title, ib->list_title);
    if (c != 0) return c;

    const char *tag_a = ia->has_tag ? ia->tag_name : "";
    const char *tag_b = ib->has_tag ? ib->tag_name : "";
    c = strcmp(tag_a, tag_b);
    if (c != 0) return c;

    int date_a = ia->has_date ? ia->task_date : INT_MAX;
    int date_b = ib->has_date ? ib->task_date : INT_MAX;
    if (date_a != date_b) return date_a - date_b;

    c = strcmp(ia->pure_title, ib->pure_title);
    if (c != 0) return c;

    if (ia->completed_epoch < ib->completed_epoch) return -1;
    if (ia->completed_epoch > ib->completed_epoch) return 1;
    return strcmp(ia->id, ib->id);
}

static int cmp_completed_epoch(const void *a, const void *b)
{
    const today_task_item_t *ia = (const today_task_item_t *)a;
    const today_task_item_t *ib = (const today_task_item_t *)b;
    if (ia->completed_epoch < ib->completed_epoch) return -1;
    if (ia->completed_epoch > ib->completed_epoch) return 1;
    return 0;
}

static int cmp_cal_event(const void *a, const void *b)
{
    const today_cal_event_t *ia = (const today_cal_event_t *)a;
    const today_cal_event_t *ib = (const today_cal_event_t *)b;

    if (ia->has_time != ib->has_time) {
        return ia->has_time ? -1 : 1;
    }
    if (ia->has_time && ia->task_time_min != ib->task_time_min) {
        return ia->task_time_min - ib->task_time_min;
    }
    int c = strcmp(ia->pure_title, ib->pure_title);
    if (c != 0) return c;
    return strcmp(ia->id, ib->id);
}

void today_sort_calendar_events(today_cal_event_t *events, size_t count)
{
    if (events && count > 1) {
        qsort(events, count, sizeof(today_cal_event_t), cmp_cal_event);
    }
}

void today_gtd_filter_and_sort(today_task_item_t *needs_items,
                               size_t *inout_needs_count,
                               today_task_item_t *done_items,
                               size_t done_count,
                               today_state_t *out_state)
{
    if (!out_state || !out_state->tasks) return;

    size_t needs_cnt = (needs_items && inout_needs_count) ? *inout_needs_count : 0;

    /* Sequential tag filter on needsAction tasks only (ESPresso rule):
     * Keep only the smallest seq_number within the same (list_title, base_tag) group. */
    size_t filt_cnt = 0;
    for (size_t i = 0; i < needs_cnt; i++) {
        const today_task_item_t *it = &needs_items[i];
        if (it->has_seq) {
            int min_seq = it->seq_number;
            for (size_t j = 0; j < needs_cnt; j++) {
                const today_task_item_t *ot = &needs_items[j];
                if (ot->has_seq &&
                    strcmp(ot->list_title, it->list_title) == 0 &&
                    strcmp(ot->base_tag, it->base_tag) == 0 &&
                    ot->seq_number < min_seq) {
                    min_seq = ot->seq_number;
                }
            }
            if (it->seq_number != min_seq) continue;
        }
        if (filt_cnt != i) needs_items[filt_cnt] = *it;
        filt_cnt++;
    }
    needs_cnt = filt_cnt;
    if (inout_needs_count) *inout_needs_count = needs_cnt;

    if (needs_cnt > 1) {
        qsort(needs_items, needs_cnt, sizeof(today_task_item_t), cmp_gtd_task);
    }

    /* Trim to out_state->task_cap (default 100): trim oldest completed tasks first */
    size_t cap = out_state->task_cap;
    size_t total = needs_cnt + done_count;
    size_t final_needs = needs_cnt;
    size_t final_done_start = 0;
    size_t final_done_cnt = done_count;
    out_state->has_overflow_tasks = false;

    if (total > cap) {
        size_t num_to_trim = total - cap;
        if (done_items && num_to_trim <= done_count) {
            if (done_count > 1) {
                qsort(done_items, done_count, sizeof(today_task_item_t), cmp_completed_epoch);
            }
            final_done_start = num_to_trim;
            final_done_cnt = done_count - num_to_trim;
            if (final_done_cnt > 1) {
                qsort(done_items + final_done_start, final_done_cnt, sizeof(today_task_item_t), cmp_gtd_task);
            }
        } else {
            final_done_cnt = 0;
            final_needs = (needs_cnt > cap) ? cap : needs_cnt;
            out_state->has_overflow_tasks = true;
        }
    } else if (done_items && done_count > 1) {
        qsort(done_items, done_count, sizeof(today_task_item_t), cmp_gtd_task);
    }

    out_state->task_count = 0;
    for (size_t i = 0; i < final_needs && out_state->task_count < cap; i++) {
        today_task_item_t *dst = &out_state->tasks[out_state->task_count++];
        *dst = needs_items[i];
        dst->is_done = false;
        dst->remote_done = false;
        dst->pending_dirty = false;
    }
    for (size_t i = 0; i < final_done_cnt && out_state->task_count < cap; i++) {
        today_task_item_t *dst = &out_state->tasks[out_state->task_count++];
        *dst = done_items[final_done_start + i];
        dst->is_done = true;
        dst->remote_done = true;
        dst->pending_dirty = false;
    }
}

void today_merge_pending_toggles(today_state_t *fresh_state,
                                 const today_state_t *prev_state)
{
    if (!fresh_state || !prev_state) return;
    for (size_t pi = 0; pi < prev_state->task_count; pi++) {
        const today_task_item_t *old = &prev_state->tasks[pi];
        if (!old->pending_dirty || old->id[0] == '\0') continue;

        bool matched = false;
        for (size_t fi = 0; fi < fresh_state->task_count; fi++) {
            today_task_item_t *cur = &fresh_state->tasks[fi];
            if (strcmp(cur->id, old->id) == 0) {
                cur->is_done = old->is_done;
                cur->pending_dirty = (cur->is_done != cur->remote_done);
                matched = true;
                break;
            }
        }
        /* Keep unsent local toggle visible even if remote filtered it out */
        if (!matched && fresh_state->task_count < fresh_state->task_cap) {
            fresh_state->tasks[fresh_state->task_count++] = *old;
        }
    }
}

/* --- Dynamic String Builder for Markdown --- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} md_sb_t;

static bool md_sb_append_n(md_sb_t *sb, const char *s, size_t n)
{
    if (n == 0) return true;
    if (sb->len + n + 1 > sb->cap) {
        size_t new_cap = (sb->cap == 0) ? 2048 : sb->cap * 2;
        while (new_cap < sb->len + n + 1) new_cap *= 2;
        char *nb = (char *)TODAY_REALLOC(sb->buf, new_cap);
        if (!nb) return false;
        sb->buf = nb;
        sb->cap = new_cap;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
    return true;
}

static bool md_sb_append(md_sb_t *sb, const char *s)
{
    return s ? md_sb_append_n(sb, s, strlen(s)) : true;
}

char *today_build_markdown(const today_state_t *st, size_t *out_len)
{
    md_sb_t sb = {0};
    char line[320];

    if (st && st->date_str[0] != '\0') {
        snprintf(line, sizeof(line), "# TODAY  %s\n\n", st->date_str);
    } else {
        snprintf(line, sizeof(line), "# TODAY\n\n");
    }
    if (!md_sb_append(&sb, line)) { free(sb.buf); return NULL; }

    /* Tasks section FIRST (top of document for instant check-off on wake) */
    if (!md_sb_append(&sb, "## Tasks\n\n")) { free(sb.buf); return NULL; }
    if (!st || st->task_count == 0) {
        if (!md_sb_append(&sb, "(No tasks for today)\n")) { free(sb.buf); return NULL; }
    } else {
        for (size_t i = 0; i < st->task_count; i++) {
            const today_task_item_t *t = &st->tasks[i];
            snprintf(line, sizeof(line), "- [%c] %.200s\n",
                     t->is_done ? 'x' : ' ', t->title);
            if (!md_sb_append(&sb, line)) { free(sb.buf); return NULL; }
        }
        if (st->has_overflow_tasks) {
            if (!md_sb_append(&sb, "\n*(More tasks exceed display limit)*\n")) {
                free(sb.buf);
                return NULL;
            }
        }
    }

    if (!md_sb_append(&sb, "\n---\n\n## Calendar\n\n")) { free(sb.buf); return NULL; }

    /* Calendar section BELOW Tasks */
    if (!st || st->event_count == 0) {
        if (!md_sb_append(&sb, "(No events for today)\n")) { free(sb.buf); return NULL; }
    } else {
        for (size_t i = 0; i < st->event_count; i++) {
            const today_cal_event_t *ev = &st->events[i];
            if (ev->is_all_day) {
                snprintf(line, sizeof(line), "- [All-day] %.190s\n", ev->title);
            } else {
                snprintf(line, sizeof(line), "- %.200s\n", ev->title);
            }
            if (!md_sb_append(&sb, line)) { free(sb.buf); return NULL; }
        }
        if (st->has_overflow_events) {
            if (!md_sb_append(&sb, "- ...(More events omitted)\n")) { free(sb.buf); return NULL; }
        }
    }

    if (out_len) *out_len = sb.len;
    return sb.buf;
}

char *today_build_placeholder_markdown(size_t *out_len)
{
    const char *msg =
        "# TODAY\n\n"
        "Google Calendar / Tasks have not been synced yet.\n\n"
        "---\n\n"
        "## How to Sync\n\n"
        "- Device button: **BOOT tap** -> Sync Calendar/Tasks\n"
        "- Keyboard: **Ctrl+G**\n\n"
        "After syncing, select a task line with rotary Up/Down and press **Rotary Push** (or Enter / Space / x) to toggle completion.\n";
    size_t n = strlen(msg);
    char *out = (char *)TODAY_MALLOC(n + 1);
    if (!out) return NULL;
    memcpy(out, msg, n + 1);
    if (out_len) *out_len = n;
    return out;
}

/* --- #TODO Section Extraction, @due Date/Time Parser & Next-3am Calculator --- */

static int days_in_month(int y, int m)
{
    static const int k_dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 0;
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) return 29;
    return k_dim[m - 1];
}

static bool valid_ymd(int y, int m, int d)
{
    return (y >= 2000 && y <= 2099 && m >= 1 && m <= 12 && d >= 1 && d <= days_in_month(y, m));
}

static bool valid_hm(int h, int m)
{
    return (h >= 0 && h <= 23 && m >= 0 && m <= 59);
}

static bool parse_time_part(const char *s, size_t len, int *out_h, int *out_m)
{
    if (!s || len < 3 || len > 5) return false;
    int h = 0, m = 0;
    const char *colon = (const char *)memchr(s, ':', len);
    if (colon) {
        size_t hl = (size_t)(colon - s);
        size_t ml = len - hl - 1;
        if (hl < 1 || hl > 2 || ml != 2) return false;
        for (size_t i = 0; i < hl; i++) if (!isdigit((unsigned char)s[i])) return false;
        for (size_t i = 0; i < ml; i++) if (!isdigit((unsigned char)colon[1 + i])) return false;
        h = (hl == 1) ? (s[0] - '0') : ((s[0] - '0') * 10 + (s[1] - '0'));
        m = (colon[1] - '0') * 10 + (colon[2] - '0');
        if (!valid_hm(h, m)) return false;
        *out_h = h;
        *out_m = m;
        return true;
    }
    if (len == 4) {
        for (size_t i = 0; i < 4; i++) if (!isdigit((unsigned char)s[i])) return false;
        h = (s[0] - '0') * 10 + (s[1] - '0');
        m = (s[2] - '0') * 10 + (s[3] - '0');
        if (!valid_hm(h, m)) return false;
        *out_h = h;
        *out_m = m;
        return true;
    }
    return false;
}

static bool parse_date_part(const char *s, size_t len, int cur_y, int cur_m, int cur_d,
                            int *out_y, int *out_m, int *out_d)
{
    if (!s || len < 3 || len > 10) return false;

    /* 1. Compact 8-digit YYYYMMDD */
    if (len == 8) {
        for (size_t i = 0; i < 8; i++) if (!isdigit((unsigned char)s[i])) return false;
        int y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
        int m = (s[4] - '0') * 10 + (s[5] - '0');
        int d = (s[6] - '0') * 10 + (s[7] - '0');
        if (!valid_ymd(y, m, d)) return false;
        *out_y = y; *out_m = m; *out_d = d;
        return true;
    }

    /* 2. Compact 4-digit MMDD (year omitted -> roll over to next year if already past) */
    if (len == 4) {
        for (size_t i = 0; i < 4; i++) if (!isdigit((unsigned char)s[i])) return false;
        int m = (s[0] - '0') * 10 + (s[1] - '0');
        int d = (s[2] - '0') * 10 + (s[3] - '0');
        int y = cur_y;
        if (!valid_ymd(y, m, d)) return false;
        if (m < cur_m || (m == cur_m && d < cur_d)) {
            y++;
            if (!valid_ymd(y, m, d)) return false;
        }
        *out_y = y; *out_m = m; *out_d = d;
        return true;
    }

    /* 3. Delimited YYYY-MM-DD / YYYY/MM/DD or MM-DD / MM/DD */
    char tmp[16];
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, s, len);
    tmp[len] = '\0';

    int a = 0, b = 0, c = 0;
    char sep1 = 0, sep2 = 0;
    int pos = 0;
    if (sscanf(tmp, "%d%c%d%c%d%n", &a, &sep1, &b, &sep2, &c, &pos) == 5 &&
        (size_t)pos == len && (sep1 == '-' || sep1 == '/') && sep2 == sep1) {
        if (!valid_ymd(a, b, c)) return false;
        *out_y = a; *out_m = b; *out_d = c;
        return true;
    }
    pos = 0;
    if (sscanf(tmp, "%d%c%d%n", &a, &sep1, &b, &pos) == 3 &&
        (size_t)pos == len && (sep1 == '-' || sep1 == '/')) {
        int y = cur_y;
        if (!valid_ymd(y, a, b)) return false;
        if (a < cur_m || (a == cur_m && b < cur_d)) {
            y++;
            if (!valid_ymd(y, a, b)) return false;
        }
        *out_y = y; *out_m = a; *out_d = b;
        return true;
    }
    return false;
}

/**
 * Parse a token starting right after '@' (length tok_len).
 * Supported variants:
 *   @yyyymmdd_hhmm, @yyyymmdd-hhmm, @yyyymmddThhmm, @yyyy-mm-dd_hh:mm, @yyyy/mm/dd_hh:mm
 *   @yyyymmdd, @yyyy-mm-dd, @yyyy/mm/dd
 *   @mmdd_hhmm, @mmdd-hhmm, @mm/dd_hh:mm, @mm-dd_hh:mm, @mmdd, @mm/dd, @mm-dd
 *   @hh:mm, @hhmm (when 4-digit is not a valid MMDD, e.g. @1430 / @0900 / @0945)
 */
static bool parse_at_due_token(const char *tok, size_t tok_len,
                               int cur_y, int cur_m, int cur_d,
                               bool *out_has_date, int *out_y, int *out_m, int *out_d,
                               bool *out_has_time, int *out_h, int *out_min)
{
    if (!tok || tok_len < 3 || tok_len > 20 || !isdigit((unsigned char)tok[0])) return false;

    *out_has_date = false;
    *out_has_time = false;

    /* Check for date + separator ('_', 'T', 't', or '-' after 8-digit/4-digit compact date) + time */
    const char *sep = NULL;
    for (size_t i = 0; i < tok_len; i++) {
        if (tok[i] == '_' || tok[i] == 'T' || tok[i] == 't') {
            sep = tok + i;
            break;
        }
    }
    /* Also allow @yyyymmdd-hhmm / @mmdd-hhmm (single '-' followed by 4 digits or HH:MM) */
    if (!sep) {
        for (size_t i = 4; i < tok_len; i++) {
            if (tok[i] == '-' && (i == 4 || i == 8)) {
                size_t rem = tok_len - i - 1;
                if (rem >= 4 && (rem == 4 || memchr(tok + i + 1, ':', rem) != NULL)) {
                    sep = tok + i;
                    break;
                }
            }
        }
    }

    if (sep) {
        size_t dlen = (size_t)(sep - tok);
        size_t tlen = tok_len - dlen - 1;
        int y = 0, m = 0, d = 0, hh = 0, mm = 0;
        if (parse_date_part(tok, dlen, cur_y, cur_m, cur_d, &y, &m, &d) &&
            parse_time_part(sep + 1, tlen, &hh, &mm)) {
            *out_has_date = true; *out_y = y; *out_m = m; *out_d = d;
            *out_has_time = true; *out_h = hh; *out_min = mm;
            return true;
        }
        return false;
    }

    /* Time-only with explicit colon: @HH:MM or @H:MM -> today + [HH:MM] */
    if (memchr(tok, ':', tok_len) != NULL) {
        int hh = 0, mm = 0;
        if (parse_time_part(tok, tok_len, &hh, &mm)) {
            *out_has_date = true; *out_y = cur_y; *out_m = cur_m; *out_d = cur_d;
            *out_has_time = true; *out_h = hh; *out_min = mm;
            return true;
        }
        return false;
    }

    /* Date-only (YYYYMMDD, YYYY-MM-DD, YYYY/MM/DD, MM/DD, MM-DD, or valid MMDD) */
    int y = 0, m = 0, d = 0;
    if (parse_date_part(tok, tok_len, cur_y, cur_m, cur_d, &y, &m, &d)) {
        *out_has_date = true; *out_y = y; *out_m = m; *out_d = d;
        return true;
    }

    /* Compact 4-digit time-only fallback (e.g. @1430, @0900, @0945) */
    int hh = 0, mm = 0;
    if (tok_len == 4 && parse_time_part(tok, tok_len, &hh, &mm)) {
        *out_has_date = true; *out_y = cur_y; *out_m = cur_m; *out_d = cur_d;
        *out_has_time = true; *out_h = hh; *out_min = mm;
        return true;
    }

    return false;
}

static bool is_todo_heading_line(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    size_t hashes = 0;
    while (i < len && s[i] == '#') { hashes++; i++; }
    if (hashes < 1 || hashes > 6) return false;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i + 4 > len) return false;
    if (strncasecmp(s + i, "TODO", 4) != 0) return false;
    i += 4;
    if (i < len && !isspace((unsigned char)s[i]) && s[i] != ':' && s[i] != '#') {
        return false;
    }
    return true;
}

static bool is_section_break_line(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i >= len) return false;
    if (s[i] == '#') return true;
    /* Horizontal rule: --- / *** / ___ */
    char rc = s[i];
    if (rc == '-' || rc == '*' || rc == '_') {
        size_t cnt = 0;
        for (size_t j = i; j < len; j++) {
            if (s[j] == rc) cnt++;
            else if (s[j] != ' ' && s[j] != '\t' && s[j] != '\r') return false;
        }
        if (cnt >= 3) return true;
    }
    return false;
}

static bool is_code_fence_line(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i + 3 > len) return false;
    return (s[i] == '`' && s[i + 1] == '`' && s[i + 2] == '`') ||
           (s[i] == '~' && s[i + 1] == '~' && s[i + 2] == '~');
}

size_t today_extract_todos_from_markdown(const char *utf8_src,
                                         size_t src_len,
                                         time_t now,
                                         today_todo_entry_t *out_items,
                                         size_t max_items)
{
    if (!utf8_src || src_len == 0) return 0;

    struct tm ltm = {0};
    if (now <= 0) now = time(NULL);
    localtime_r(&now, &ltm);
    int cur_y = ltm.tm_year + 1900;
    int cur_m = ltm.tm_mon + 1;
    int cur_d = ltm.tm_mday;
    if (cur_y < 2000) { cur_y = 2026; cur_m = 1; cur_d = 1; }

    size_t found = 0;
    bool in_code = false;
    bool in_todo = false;
    size_t pos = 0;

    while (pos < src_len) {
        size_t line_start = pos;
        const char *nl = (const char *)memchr(utf8_src + pos, '\n', src_len - pos);
        size_t content_len = nl ? (size_t)(nl - (utf8_src + pos)) : (src_len - pos);
        size_t line_end = nl ? (size_t)((nl - utf8_src) + 1) : src_len;
        pos = line_end;

        size_t trim_len = content_len;
        if (trim_len > 0 && utf8_src[line_start + trim_len - 1] == '\r') trim_len--;
        const char *line = utf8_src + line_start;

        if (is_code_fence_line(line, trim_len)) {
            in_code = !in_code;
            continue;
        }
        if (in_code) continue;

        if (is_todo_heading_line(line, trim_len)) {
            in_todo = true;
            continue;
        }
        if (in_todo && is_section_break_line(line, trim_len)) {
            in_todo = false;
            continue;
        }
        if (!in_todo) continue;

        /* Match "- ", "- [ ] ", "- [x] ", "- [X] " */
        size_t i = 0;
        while (i < trim_len && (line[i] == ' ' || line[i] == '\t')) i++;
        if (i + 2 > trim_len || line[i] != '-' || line[i + 1] != ' ') continue;
        i += 2;
        while (i < trim_len && (line[i] == ' ' || line[i] == '\t')) i++;

        bool is_completed = false;
        if (i + 3 <= trim_len && line[i] == '[' && line[i + 2] == ']' &&
            (line[i + 1] == ' ' || line[i + 1] == 'x' || line[i + 1] == 'X') &&
            (i + 3 == trim_len || line[i + 3] == ' ' || line[i + 3] == '\t')) {
            is_completed = (line[i + 1] == 'x' || line[i + 1] == 'X');
            i += 3;
            while (i < trim_len && (line[i] == ' ' || line[i] == '\t')) i++;
        }

        if (i >= trim_len) continue; /* Empty bullet */

        /* Copy body text to mutable buffer to scan and strip @due token */
        char raw_body[TODAY_TITLE_MAX];
        size_t blen = trim_len - i;
        if (blen >= sizeof(raw_body)) blen = sizeof(raw_body) - 1;
        memcpy(raw_body, line + i, blen);
        raw_body[blen] = '\0';
        str_trim_inplace(raw_body);
        if (raw_body[0] == '\0') continue;

        bool has_date = false, has_time = false;
        int dy = 0, dm = 0, dd = 0, dh = 0, dmin = 0;
        size_t tok_start = 0, tok_end = 0;
        bool matched_tok = false;

        for (size_t k = 0; raw_body[k] != '\0'; k++) {
            if (raw_body[k] != '@') continue;
            if (k > 0 && !isspace((unsigned char)raw_body[k - 1])) continue;
            size_t e = k + 1;
            while (raw_body[e] != '\0' && !isspace((unsigned char)raw_body[e])) e++;
            /* Strip trailing ASCII punctuation like ',' or ')' if any */
            size_t eff_e = e;
            while (eff_e > k + 1 && (raw_body[eff_e - 1] == ',' || raw_body[eff_e - 1] == '.' ||
                                     raw_body[eff_e - 1] == ')')) {
                eff_e--;
            }
            if (parse_at_due_token(raw_body + k + 1, eff_e - (k + 1),
                                   cur_y, cur_m, cur_d,
                                   &has_date, &dy, &dm, &dd,
                                   &has_time, &dh, &dmin)) {
                tok_start = k;
                tok_end = eff_e;
                matched_tok = true;
                break;
            }
        }

        char clean_title[TODAY_TITLE_MAX];
        if (matched_tok) {
            size_t out_p = 0;
            if (tok_start > 0) {
                memcpy(clean_title, raw_body, tok_start);
                out_p = tok_start;
            }
            /* Collapse whitespace around removed token */
            while (out_p > 0 && isspace((unsigned char)clean_title[out_p - 1])) out_p--;
            const char *after = raw_body + tok_end;
            while (*after && isspace((unsigned char)*after)) after++;
            if (out_p > 0 && *after != '\0' && out_p + 1 < sizeof(clean_title)) {
                clean_title[out_p++] = ' ';
            }
            size_t alen = strlen(after);
            if (out_p + alen >= sizeof(clean_title)) alen = sizeof(clean_title) - 1 - out_p;
            memcpy(clean_title + out_p, after, alen);
            clean_title[out_p + alen] = '\0';
            str_trim_inplace(clean_title);
        } else {
            snprintf(clean_title, sizeof(clean_title), "%s", raw_body);
        }

        if (clean_title[0] == '\0') continue;

        if (out_items && found < max_items) {
            today_todo_entry_t *ent = &out_items[found];
            memset(ent, 0, sizeof(*ent));
            ent->line_start = line_start;
            ent->line_end = line_end;
            ent->is_completed = is_completed;
            if (has_time && !extract_hhmm_bracket(clean_title, NULL, NULL, NULL, NULL)) {
                snprintf(ent->title, sizeof(ent->title), "[%02d:%02d] %.170s", dh, dmin, clean_title);
            } else {
                snprintf(ent->title, sizeof(ent->title), "%s", clean_title);
            }
            if (has_date) {
                snprintf(ent->due_rfc3339, sizeof(ent->due_rfc3339),
                         "%04d-%02d-%02dT00:00:00.000Z", dy, dm, dd);
            }
        }
        found++;
    }

    return found;
}

char *today_remove_pushed_todo_lines(const char *utf8_src,
                                     size_t src_len,
                                     const today_todo_entry_t *items,
                                     size_t count,
                                     size_t *out_len)
{
    if (!utf8_src) return NULL;
    char *out = (char *)TODAY_MALLOC(src_len + 1);
    if (!out) return NULL;

    size_t src_pos = 0;
    size_t dst_pos = 0;
    for (size_t i = 0; i < count; i++) {
        if (!items[i].pushed) continue;
        size_t ls = items[i].line_start;
        size_t le = items[i].line_end;
        if (ls < src_pos || le > src_len || ls >= le) continue;
        size_t keep = ls - src_pos;
        if (keep > 0) {
            memcpy(out + dst_pos, utf8_src + src_pos, keep);
            dst_pos += keep;
        }
        src_pos = le;
    }
    if (src_pos < src_len) {
        size_t rem = src_len - src_pos;
        memcpy(out + dst_pos, utf8_src + src_pos, rem);
        dst_pos += rem;
    }
    out[dst_pos] = '\0';
    if (out_len) *out_len = dst_pos;
    return out;
}

uint64_t today_seconds_until_next_3am(time_t now)
{
    if (now < 1700000000) return 0;
    struct tm ltm = {0};
    localtime_r(&now, &ltm);

    struct tm target = ltm;
    target.tm_hour = 3;
    target.tm_min = 0;
    target.tm_sec = 0;
    target.tm_isdst = -1;
    time_t t3 = mktime(&target);

    /* Ensure at least 60s in the future to prevent immediate wakeup loops around 03:00 */
    if (t3 <= now + 60) {
        target.tm_mday += 1;
        target.tm_hour = 3;
        target.tm_min = 0;
        target.tm_sec = 0;
        target.tm_isdst = -1;
        t3 = mktime(&target);
    }
    if (t3 <= now) return 86400ULL;
    return (uint64_t)(t3 - now);
}

/* --- JSON State Serialization --- */

char *today_state_to_json(const today_state_t *st)
{
    if (!st) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddNumberToObject(root, "last_sync_epoch", (double)st->last_sync_epoch);
    cJSON_AddStringToObject(root, "date_str", st->date_str);
    cJSON_AddBoolToObject(root, "overflow_tasks", st->has_overflow_tasks);
    cJSON_AddBoolToObject(root, "overflow_events", st->has_overflow_events);

    cJSON *ev_arr = cJSON_AddArrayToObject(root, "events");
    for (size_t i = 0; i < st->event_count; i++) {
        const today_cal_event_t *ev = &st->events[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", ev->id);
        cJSON_AddStringToObject(o, "title", ev->title);
        cJSON_AddStringToObject(o, "pure_title", ev->pure_title);
        cJSON_AddBoolToObject(o, "has_time", ev->has_time);
        cJSON_AddNumberToObject(o, "time_min", ev->task_time_min);
        cJSON_AddBoolToObject(o, "all_day", ev->is_all_day);
        cJSON_AddItemToArray(ev_arr, o);
    }

    cJSON *t_arr = cJSON_AddArrayToObject(root, "tasks");
    for (size_t i = 0; i < st->task_count; i++) {
        const today_task_item_t *t = &st->tasks[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", t->id);
        cJSON_AddStringToObject(o, "tasklist_id", t->tasklist_id);
        cJSON_AddStringToObject(o, "list_title", t->list_title);
        cJSON_AddStringToObject(o, "title", t->title);
        cJSON_AddBoolToObject(o, "is_done", t->is_done);
        cJSON_AddBoolToObject(o, "remote_done", t->remote_done);
        cJSON_AddBoolToObject(o, "pending_dirty", t->pending_dirty);
        cJSON_AddItemToArray(t_arr, o);
    }

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

bool today_state_from_json(const char *json_str, today_state_t *out_st)
{
    if (!json_str || !out_st || !out_st->tasks || !out_st->events) return false;
    cJSON *root = cJSON_Parse(json_str);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return false;
    }

    today_state_clear(out_st);

    cJSON *lse = cJSON_GetObjectItem(root, "last_sync_epoch");
    if (lse && cJSON_IsNumber(lse)) out_st->last_sync_epoch = (int64_t)lse->valuedouble;

    cJSON *ds = cJSON_GetObjectItem(root, "date_str");
    if (ds && cJSON_IsString(ds)) {
        strncpy(out_st->date_str, ds->valuestring, sizeof(out_st->date_str) - 1);
    }

    cJSON *ot = cJSON_GetObjectItem(root, "overflow_tasks");
    if (ot && cJSON_IsBool(ot)) out_st->has_overflow_tasks = cJSON_IsTrue(ot);

    cJSON *oe = cJSON_GetObjectItem(root, "overflow_events");
    if (oe && cJSON_IsBool(oe)) out_st->has_overflow_events = cJSON_IsTrue(oe);

    cJSON *ev_arr = cJSON_GetObjectItem(root, "events");
    if (ev_arr && cJSON_IsArray(ev_arr)) {
        int n = cJSON_GetArraySize(ev_arr);
        for (int i = 0; i < n && out_st->event_count < out_st->event_cap; i++) {
            cJSON *o = cJSON_GetArrayItem(ev_arr, i);
            if (!o || !cJSON_IsObject(o)) continue;
            today_cal_event_t *ev = &out_st->events[out_st->event_count];
            memset(ev, 0, sizeof(*ev));
            cJSON *id = cJSON_GetObjectItem(o, "id");
            cJSON *title = cJSON_GetObjectItem(o, "title");
            cJSON *pure = cJSON_GetObjectItem(o, "pure_title");
            cJSON *ht = cJSON_GetObjectItem(o, "has_time");
            cJSON *tm = cJSON_GetObjectItem(o, "time_min");
            cJSON *ad = cJSON_GetObjectItem(o, "all_day");
            if (id && cJSON_IsString(id)) strncpy(ev->id, id->valuestring, sizeof(ev->id) - 1);
            if (title && cJSON_IsString(title)) strncpy(ev->title, title->valuestring, sizeof(ev->title) - 1);
            if (pure && cJSON_IsString(pure)) strncpy(ev->pure_title, pure->valuestring, sizeof(ev->pure_title) - 1);
            if (ht && cJSON_IsBool(ht)) ev->has_time = cJSON_IsTrue(ht);
            if (tm && cJSON_IsNumber(tm)) ev->task_time_min = tm->valueint;
            if (ad && cJSON_IsBool(ad)) ev->is_all_day = cJSON_IsTrue(ad);
            out_st->event_count++;
        }
    }

    cJSON *t_arr = cJSON_GetObjectItem(root, "tasks");
    if (t_arr && cJSON_IsArray(t_arr)) {
        int n = cJSON_GetArraySize(t_arr);
        for (int i = 0; i < n && out_st->task_count < out_st->task_cap; i++) {
            cJSON *o = cJSON_GetArrayItem(t_arr, i);
            if (!o || !cJSON_IsObject(o)) continue;
            today_task_item_t *t = &out_st->tasks[out_st->task_count];
            memset(t, 0, sizeof(*t));
            cJSON *id = cJSON_GetObjectItem(o, "id");
            cJSON *tl = cJSON_GetObjectItem(o, "tasklist_id");
            cJSON *lt = cJSON_GetObjectItem(o, "list_title");
            cJSON *title = cJSON_GetObjectItem(o, "title");
            cJSON *done = cJSON_GetObjectItem(o, "is_done");
            cJSON *rdone = cJSON_GetObjectItem(o, "remote_done");
            cJSON *dirty = cJSON_GetObjectItem(o, "pending_dirty");
            if (id && cJSON_IsString(id)) strncpy(t->id, id->valuestring, sizeof(t->id) - 1);
            if (tl && cJSON_IsString(tl)) strncpy(t->tasklist_id, tl->valuestring, sizeof(t->tasklist_id) - 1);
            if (lt && cJSON_IsString(lt)) strncpy(t->list_title, lt->valuestring, sizeof(t->list_title) - 1);
            if (title && cJSON_IsString(title)) strncpy(t->title, title->valuestring, sizeof(t->title) - 1);
            today_parse_task_title_fields(t->title, t);
            t->is_done = (done && cJSON_IsBool(done)) ? cJSON_IsTrue(done) : false;
            t->remote_done = (rdone && cJSON_IsBool(rdone)) ? cJSON_IsTrue(rdone) : t->is_done;
            t->pending_dirty = (dirty && cJSON_IsBool(dirty)) ? cJSON_IsTrue(dirty) : (t->is_done != t->remote_done);
            out_st->task_count++;
        }
    }

    cJSON_Delete(root);
    return true;
}

bool today_state_load_file(const char *state_path, today_state_t *out_st)
{
    if (!out_st) return false;
    const char *path = (state_path && state_path[0]) ? state_path : TODAY_STATE_PATH;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz <= 0 || sz > 256 * 1024) {
        fclose(fp);
        return false;
    }
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)TODAY_MALLOC((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t nr = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[nr] = '\0';

    bool ok = today_state_from_json(buf, out_st);
    free(buf);
    return ok;
}

bool today_state_save_file(const char *state_path, const today_state_t *st)
{
    if (!st) return false;
    const char *path = (state_path && state_path[0]) ? state_path : TODAY_STATE_PATH;
    char *json = today_state_to_json(st);
    if (!json) return false;

#ifndef DECK_HOST_TEST
    esp_err_t err = sd_storage_write_file_atomic(path, json, strlen(json));
    free(json);
    return (err == ESP_OK);
#else
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) { free(json); return false; }
    size_t n = strlen(json);
    bool ok = (fwrite(json, 1, n, fp) == n);
    fclose(fp);
    free(json);
    if (!ok) { remove(tmp); return false; }
    return (rename(tmp, path) == 0);
#endif
}

bool today_state_toggle_task(today_state_t *st, size_t task_idx, bool now_checked)
{
    if (!st || task_idx >= st->task_count) return false;
    today_task_item_t *t = &st->tasks[task_idx];
    t->is_done = now_checked;
    t->pending_dirty = (t->is_done != t->remote_done);
    return true;
}

size_t today_state_pending_count(const today_state_t *st)
{
    if (!st) return 0;
    size_t cnt = 0;
    for (size_t i = 0; i < st->task_count; i++) {
        if (st->tasks[i].pending_dirty) cnt++;
    }
    return cnt;
}

char *today_load_markdown_or_placeholder(const char *doc_path, size_t *out_len)
{
    const char *path = (doc_path && doc_path[0]) ? doc_path : TODAY_DOC_PATH;
    FILE *fp = fopen(path, "rb");
    if (fp) {
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        if (sz > 0 && sz <= 512 * 1024) {
            fseek(fp, 0, SEEK_SET);
            char *buf = (char *)TODAY_MALLOC((size_t)sz + 1);
            if (buf) {
                size_t nr = fread(buf, 1, (size_t)sz, fp);
                fclose(fp);
                buf[nr] = '\0';
                if (out_len) *out_len = nr;
                return buf;
            }
        }
        fclose(fp);
    }
    return today_build_placeholder_markdown(out_len);
}

/* --- ESP32 Network Sync (Google Tasks v1 + Google Calendar v3) --- */

#ifndef DECK_HOST_TEST

static bool is_system_or_readonly_calendar(const char *cal_id, const char *access_role)
{
    if (cal_id && (strstr(cal_id, "#contacts@group.v.calendar.google.com") != NULL ||
                   strstr(cal_id, "#holiday@group.v.calendar.google.com") != NULL)) {
        return true;
    }
    if (access_role && access_role[0] != '\0') {
        if (strcasecmp(access_role, "owner") != 0 && strcasecmp(access_role, "writer") != 0) {
            return true;
        }
    }
    return false;
}

static bool is_syncable_calendar_event(cJSON *evt)
{
    if (!evt) return false;

    cJSON *status = cJSON_GetObjectItem(evt, "status");
    if (status && cJSON_IsString(status) && strcmp(status->valuestring, "cancelled") == 0) {
        return false;
    }

    cJSON *event_type = cJSON_GetObjectItem(evt, "eventType");
    if (event_type && cJSON_IsString(event_type) && event_type->valuestring[0] != '\0') {
        if (strcmp(event_type->valuestring, "default") != 0) {
            return false;
        }
    }

    cJSON *locked = cJSON_GetObjectItem(evt, "locked");
    if (locked && cJSON_IsTrue(locked)) {
        return false;
    }

    cJSON *organizer = cJSON_GetObjectItem(evt, "organizer");
    if (organizer) {
        cJSON *org_email = cJSON_GetObjectItem(organizer, "email");
        if (org_email && cJSON_IsString(org_email) &&
            (strstr(org_email->valuestring, "#contacts@group.v.calendar.google.com") != NULL ||
             strstr(org_email->valuestring, "#holiday@group.v.calendar.google.com") != NULL)) {
            return false;
        }
    }
    return true;
}

static int fetch_all_tasklists(char (*list_ids)[TODAY_LIST_ID_MAX],
                               char (*list_titles)[TODAY_LIST_TITLE_MAX],
                               int max_lists,
                               const char *target_task_list,
                               char *out_err,
                               size_t err_len)
{
    cJSON *tl_json = NULL;
    int status = 0;
    if (google_http_json_auth(HTTP_METHOD_GET, TASKS_API_BASE "/users/@me/lists",
                              NULL, &tl_json, &status, out_err, err_len) != ESP_OK || !tl_json) {
        if (tl_json) cJSON_Delete(tl_json);
        return -1;
    }

    int list_cnt = 0;
    char target_norm[64] = {0};
    if (target_task_list && str_has_non_ws(target_task_list)) {
        strncpy(target_norm, target_task_list, sizeof(target_norm) - 1);
        str_trim_inplace(target_norm);
    }

    cJSON *tl_items = cJSON_GetObjectItem(tl_json, "items");
    if (tl_items && cJSON_IsArray(tl_items)) {
        int n = cJSON_GetArraySize(tl_items);
        for (int i = 0; i < n && list_cnt < max_lists; i++) {
            cJSON *tl = cJSON_GetArrayItem(tl_items, i);
            cJSON *id = cJSON_GetObjectItem(tl, "id");
            cJSON *title = cJSON_GetObjectItem(tl, "title");
            if (!id || !cJSON_IsString(id)) continue;
            const char *tstr = (title && cJSON_IsString(title)) ? title->valuestring : "";
            if (target_norm[0] != '\0') {
                char tbuf[64] = {0};
                strncpy(tbuf, tstr, sizeof(tbuf) - 1);
                str_trim_inplace(tbuf);
                if (strcasecmp(tbuf, target_norm) == 0) {
                    strncpy(list_ids[0], id->valuestring, TODAY_LIST_ID_MAX - 1);
                    strncpy(list_titles[0], tbuf, TODAY_LIST_TITLE_MAX - 1);
                    list_cnt = 1;
                    break;
                }
            } else {
                strncpy(list_ids[list_cnt], id->valuestring, TODAY_LIST_ID_MAX - 1);
                strncpy(list_titles[list_cnt], tstr, TODAY_LIST_TITLE_MAX - 1);
                list_cnt++;
            }
        }
    }
    cJSON_Delete(tl_json);

    if (list_cnt == 0) {
        strncpy(list_ids[0], DEFAULT_TASK_LIST, TODAY_LIST_ID_MAX - 1);
        list_titles[0][0] = '\0';
        list_cnt = 1;
    }
    return list_cnt;
}

static esp_err_t patch_task_status(const char *tasklist_id,
                                   const char *task_id,
                                   bool is_done,
                                   char (*fallback_list_ids)[TODAY_LIST_ID_MAX],
                                   int fallback_list_cnt)
{
    if (!task_id || !task_id[0]) return ESP_ERR_INVALID_ARG;

    cJSON *body = cJSON_CreateObject();
    if (!body) return ESP_ERR_NO_MEM;
    const char *status_str = is_done ? "completed" : "needsAction";
    cJSON_AddStringToObject(body, "status", status_str);
    if (!is_done) {
        cJSON_AddNullToObject(body, "completed");
    }
    char *body_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_str) return ESP_ERR_NO_MEM;

    char enc_tid[256] = {0};
    url_encode(enc_tid, sizeof(enc_tid), task_id);

    const char *pref = (tasklist_id && tasklist_id[0]) ? tasklist_id : DEFAULT_TASK_LIST;
    char enc_tl[192] = {0};
    url_encode(enc_tl, sizeof(enc_tl), pref);
    char url[640];
    snprintf(url, sizeof(url), TASKS_API_BASE "/lists/%s/tasks/%s", enc_tl, enc_tid);

    cJSON *resp = NULL;
    int http_status = 0;
    esp_err_t err = google_http_json_auth(HTTP_METHOD_PATCH, url, body_str, &resp, &http_status, NULL, 0);
    if (resp) cJSON_Delete(resp);
    if (err == ESP_OK) {
        free(body_str);
        return ESP_OK;
    }

    if (http_status == 404 && fallback_list_ids && fallback_list_cnt > 0) {
        for (int i = 0; i < fallback_list_cnt; i++) {
            if (strcmp(fallback_list_ids[i], pref) == 0) continue;
            url_encode(enc_tl, sizeof(enc_tl), fallback_list_ids[i]);
            snprintf(url, sizeof(url), TASKS_API_BASE "/lists/%s/tasks/%s", enc_tl, enc_tid);
            resp = NULL;
            http_status = 0;
            err = google_http_json_auth(HTTP_METHOD_PATCH, url, body_str, &resp, &http_status, NULL, 0);
            if (resp) cJSON_Delete(resp);
            if (err == ESP_OK) {
                free(body_str);
                return ESP_OK;
            }
        }
    }

    free(body_str);
    return (err == ESP_OK) ? ESP_FAIL : err;
}

static esp_err_t resolve_calendar_id(const char *cal_name_in, char *out_id, size_t out_len)
{
    if (!out_id || out_len == 0) return ESP_ERR_INVALID_ARG;
    out_id[0] = '\0';

    char target[64] = {0};
    if (cal_name_in && str_has_non_ws(cal_name_in)) {
        strncpy(target, cal_name_in, sizeof(target) - 1);
        str_trim_inplace(target);
    } else {
        strncpy(target, TODAY_DEFAULT_CALENDAR, sizeof(target) - 1);
    }

    char page_token[192] = {0};
    bool list_fetch_ok = false;

    while (true) {
        char url[512];
        if (page_token[0] != '\0') {
            char enc_pt[256] = {0};
            url_encode(enc_pt, sizeof(enc_pt), page_token);
            snprintf(url, sizeof(url), CAL_API_BASE "/users/me/calendarList?maxResults=250&pageToken=%s", enc_pt);
        } else {
            snprintf(url, sizeof(url), CAL_API_BASE "/users/me/calendarList?maxResults=250");
        }

        cJSON *cl_json = NULL;
        int status = 0;
        esp_err_t err = google_http_json_auth(HTTP_METHOD_GET, url, NULL, &cl_json, &status, NULL, 0);
        if (err != ESP_OK || !cl_json) {
            if (cl_json) cJSON_Delete(cl_json);
            if (!list_fetch_ok) return (err == ESP_OK) ? ESP_FAIL : err;
            break;
        }
        list_fetch_ok = true;

        cJSON *items = cJSON_GetObjectItem(cl_json, "items");
        if (items && cJSON_IsArray(items)) {
            int n = cJSON_GetArraySize(items);
            for (int i = 0; i < n; i++) {
                cJSON *it = cJSON_GetArrayItem(items, i);
                cJSON *summary = cJSON_GetObjectItem(it, "summary");
                cJSON *summary_ovr = cJSON_GetObjectItem(it, "summaryOverride");
                cJSON *id = cJSON_GetObjectItem(it, "id");
                cJSON *role = cJSON_GetObjectItem(it, "accessRole");
                cJSON *is_pri = cJSON_GetObjectItem(it, "primary");
                if (!id || !cJSON_IsString(id)) continue;

                const char *sum_str = (summary && cJSON_IsString(summary)) ? summary->valuestring : "";
                const char *ovr_str = (summary_ovr && cJSON_IsString(summary_ovr)) ? summary_ovr->valuestring : "";
                const char *role_str = (role && cJSON_IsString(role)) ? role->valuestring : "";

                char sbuf[64] = {0}, obuf[64] = {0};
                strncpy(sbuf, sum_str, sizeof(sbuf) - 1);
                str_trim_inplace(sbuf);
                strncpy(obuf, ovr_str, sizeof(obuf) - 1);
                str_trim_inplace(obuf);

                bool matched = (sbuf[0] != '\0' && strcasecmp(sbuf, target) == 0) ||
                               (obuf[0] != '\0' && strcasecmp(obuf, target) == 0) ||
                               (strcasecmp(target, "primary") == 0 && is_pri && cJSON_IsTrue(is_pri));
                if (!matched) continue;

                if (is_system_or_readonly_calendar(id->valuestring, role_str)) {
                    continue;
                }

                strncpy(out_id, id->valuestring, out_len - 1);
                out_id[out_len - 1] = '\0';
                cJSON_Delete(cl_json);
                return ESP_OK;
            }
        }

        cJSON *npt = cJSON_GetObjectItem(cl_json, "nextPageToken");
        if (npt && cJSON_IsString(npt) && npt->valuestring[0] != '\0') {
            strncpy(page_token, npt->valuestring, sizeof(page_token) - 1);
            page_token[sizeof(page_token) - 1] = '\0';
        } else {
            page_token[0] = '\0';
        }
        cJSON_Delete(cl_json);
        if (page_token[0] == '\0') break;
    }

    /* Fallback to "primary" directly if target was primary and calendarList lacked flag */
    if (strcasecmp(target, "primary") == 0) {
        strncpy(out_id, "primary", out_len - 1);
        out_id[out_len - 1] = '\0';
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

static void fetch_tasks_from_lists(char (*list_ids)[TODAY_LIST_ID_MAX],
                                   char (*list_titles)[TODAY_LIST_TITLE_MAX],
                                   int list_cnt,
                                   int today_yyyymmdd,
                                   today_task_item_t *raw_needs,
                                   size_t *out_needs_cnt,
                                   today_task_item_t *raw_done,
                                   size_t *out_done_cnt)
{
    *out_needs_cnt = 0;
    *out_done_cnt = 0;

    today_task_item_t *item = (today_task_item_t *)TODAY_CALLOC(1, sizeof(today_task_item_t));
    if (!item) return;

    for (int l = 0; l < list_cnt; l++) {
        char page_token[160] = {0};
        char enc_tl[192] = {0};
        url_encode(enc_tl, sizeof(enc_tl), list_ids[l]);

        while (true) {
            char url[640];
            if (page_token[0] != '\0') {
                char enc_pt[256] = {0};
                url_encode(enc_pt, sizeof(enc_pt), page_token);
                snprintf(url, sizeof(url),
                         TASKS_API_BASE "/lists/%s/tasks?showCompleted=true&showHidden=true&maxResults=100&pageToken=%s",
                         enc_tl, enc_pt);
            } else {
                snprintf(url, sizeof(url),
                         TASKS_API_BASE "/lists/%s/tasks?showCompleted=true&showHidden=true&maxResults=100",
                         enc_tl);
            }

            cJSON *resp = NULL;
            int status = 0;
            if (google_http_json_auth(HTTP_METHOD_GET, url, NULL, &resp, &status, NULL, 0) != ESP_OK || !resp) {
                if (resp) cJSON_Delete(resp);
                break;
            }

            cJSON *items = cJSON_GetObjectItem(resp, "items");
            if (items && cJSON_IsArray(items)) {
                int n = cJSON_GetArraySize(items);
                for (int i = 0; i < n; i++) {
                    cJSON *t = cJSON_GetArrayItem(items, i);
                    cJSON *id = cJSON_GetObjectItem(t, "id");
                    cJSON *title = cJSON_GetObjectItem(t, "title");
                    cJSON *st = cJSON_GetObjectItem(t, "status");
                    cJSON *deleted = cJSON_GetObjectItem(t, "deleted");
                    if (deleted && cJSON_IsTrue(deleted)) continue;
                    if (!id || !cJSON_IsString(id) || !title || !cJSON_IsString(title) || !str_has_non_ws(title->valuestring)) {
                        continue;
                    }

                    int task_date = 0;
                    bool has_date = false;
                    cJSON *due = cJSON_GetObjectItem(t, "due");
                    if (due && cJSON_IsString(due)) {
                        time_t due_ep = 0;
                        if (parse_rfc3339_to_epoch(due->valuestring, &due_ep)) {
                            task_date = get_local_yyyymmdd(due_ep);
                            has_date = true;
                        } else if (parse_iso_date_yyyymmdd(due->valuestring, &task_date)) {
                            has_date = true;
                        }
                        /* ESPresso rule: hide future-due tasks */
                        if (has_date && task_date > today_yyyymmdd) {
                            continue;
                        }
                    }

                    memset(item, 0, sizeof(*item));
                    strncpy(item->id, id->valuestring, sizeof(item->id) - 1);
                    strncpy(item->tasklist_id, list_ids[l], sizeof(item->tasklist_id) - 1);
                    strncpy(item->list_title, list_titles[l], sizeof(item->list_title) - 1);
                    strncpy(item->title, title->valuestring, sizeof(item->title) - 1);
                    utf8_trim_incomplete_tail(item->title);
                    sanitize_single_line(item->title);
                    item->has_date = has_date;
                    item->task_date = task_date;

                    today_parse_task_title_fields(item->title, item);

                    const char *status_s = (st && cJSON_IsString(st)) ? st->valuestring : "needsAction";
                    if (strcmp(status_s, "needsAction") == 0) {
                        if (*out_needs_cnt < TODAY_RAW_TASKS_CAP) {
                            item->is_done = false;
                            item->remote_done = false;
                            raw_needs[(*out_needs_cnt)++] = *item;
                        }
                    } else if (strcmp(status_s, "completed") == 0) {
                        bool is_today = false;
                        cJSON *comp = cJSON_GetObjectItem(t, "completed");
                        cJSON *upd = cJSON_GetObjectItem(t, "updated");
                        if (comp && cJSON_IsString(comp)) {
                            time_t ep = 0;
                            if (parse_rfc3339_to_epoch(comp->valuestring, &ep)) {
                                if (get_local_yyyymmdd(ep) == today_yyyymmdd) {
                                    is_today = true;
                                    item->completed_epoch = (int64_t)ep;
                                }
                            } else {
                                is_today = true;
                            }
                        } else {
                            is_today = true;
                            if (upd && cJSON_IsString(upd)) {
                                time_t ep = 0;
                                if (parse_rfc3339_to_epoch(upd->valuestring, &ep)) {
                                    item->completed_epoch = (int64_t)ep;
                                }
                            }
                        }
                        if (is_today && *out_done_cnt < TODAY_RAW_TASKS_CAP) {
                            item->is_done = true;
                            item->remote_done = true;
                            raw_done[(*out_done_cnt)++] = *item;
                        }
                    }
                }
            }

            cJSON *npt = cJSON_GetObjectItem(resp, "nextPageToken");
            if (npt && cJSON_IsString(npt) && npt->valuestring[0] != '\0') {
                strncpy(page_token, npt->valuestring, sizeof(page_token) - 1);
                page_token[sizeof(page_token) - 1] = '\0';
            } else {
                page_token[0] = '\0';
            }
            cJSON_Delete(resp);
            if (page_token[0] == '\0') break;
        }
    }

    free(item);
}

static void fetch_today_calendar_events(const char *cal_name_in,
                                        time_t now,
                                        int today_yyyymmdd,
                                        today_state_t *out_state)
{
    char cal_id[128] = {0};
    if (resolve_calendar_id(cal_name_in, cal_id, sizeof(cal_id)) != ESP_OK) {
        ESP_LOGW(TAG, "Calendar '%s' could not be resolved.", cal_name_in ? cal_name_in : TODAY_DEFAULT_CALENDAR);
        return;
    }

    struct tm tm_today = {0};
    localtime_r(&now, &tm_today);
    tm_today.tm_hour = 0;
    tm_today.tm_min = 0;
    tm_today.tm_sec = 0;
    tm_today.tm_isdst = -1;
    time_t today_start = mktime(&tm_today);
    time_t period_start = today_start;
    time_t period_end = today_start + 86400 - 1;

    char tmin_str[32], tmax_str[32];
    format_utc_rfc3339(period_start, tmin_str, sizeof(tmin_str));
    format_utc_rfc3339(period_end, tmax_str, sizeof(tmax_str));

    char enc_cal[192] = {0}, enc_tmin[64] = {0}, enc_tmax[64] = {0};
    url_encode(enc_cal, sizeof(enc_cal), cal_id);
    url_encode(enc_tmin, sizeof(enc_tmin), tmin_str);
    url_encode(enc_tmax, sizeof(enc_tmax), tmax_str);

    today_cal_event_t *raw_ev = (today_cal_event_t *)TODAY_CALLOC(TODAY_RAW_EVENTS_CAP, sizeof(today_cal_event_t));
    if (!raw_ev) return;
    size_t raw_cnt = 0;

    char page_token[192] = {0};
    while (raw_cnt < TODAY_RAW_EVENTS_CAP) {
        char url[800];
        if (page_token[0] != '\0') {
            char enc_pt[256] = {0};
            url_encode(enc_pt, sizeof(enc_pt), page_token);
            snprintf(url, sizeof(url),
                     CAL_API_BASE "/calendars/%s/events?timeMin=%s&timeMax=%s&singleEvents=true&orderBy=startTime&eventTypes=default&maxResults=%d&pageToken=%s",
                     enc_cal, enc_tmin, enc_tmax, TODAY_RAW_EVENTS_CAP, enc_pt);
        } else {
            snprintf(url, sizeof(url),
                     CAL_API_BASE "/calendars/%s/events?timeMin=%s&timeMax=%s&singleEvents=true&orderBy=startTime&eventTypes=default&maxResults=%d",
                     enc_cal, enc_tmin, enc_tmax, TODAY_RAW_EVENTS_CAP);
        }

        cJSON *resp = NULL;
        int status = 0;
        if (google_http_json_auth(HTTP_METHOD_GET, url, NULL, &resp, &status, NULL, 0) != ESP_OK || !resp) {
            if (resp) cJSON_Delete(resp);
            break;
        }

        cJSON *items = cJSON_GetObjectItem(resp, "items");
        if (items && cJSON_IsArray(items)) {
            int n = cJSON_GetArraySize(items);
            for (int i = 0; i < n && raw_cnt < TODAY_RAW_EVENTS_CAP; i++) {
                cJSON *evt = cJSON_GetArrayItem(items, i);
                cJSON *id = cJSON_GetObjectItem(evt, "id");
                if (!id || !cJSON_IsString(id)) continue;
                if (!is_syncable_calendar_event(evt)) continue;

                cJSON *start = cJSON_GetObjectItem(evt, "start");
                cJSON *end = cJSON_GetObjectItem(evt, "end");
                cJSON *sdt = start ? cJSON_GetObjectItem(start, "dateTime") : NULL;
                cJSON *sd = start ? cJSON_GetObjectItem(start, "date") : NULL;

                int event_date = 0;
                bool is_timed = false;
                int task_time_min = 0;
                bool include_today = false;

                if (sdt && cJSON_IsString(sdt)) {
                    time_t ep = 0;
                    if (parse_rfc3339_to_epoch(sdt->valuestring, &ep)) {
                        struct tm ltm = {0};
                        localtime_r(&ep, &ltm);
                        event_date = (ltm.tm_year + 1900) * 10000 + (ltm.tm_mon + 1) * 100 + ltm.tm_mday;
                        is_timed = true;
                        task_time_min = ltm.tm_hour * 60 + ltm.tm_min;
                        include_today = (event_date == today_yyyymmdd);
                    }
                } else if (sd && cJSON_IsString(sd)) {
                    if (parse_iso_date_yyyymmdd(sd->valuestring, &event_date)) {
                        is_timed = false;
                        if (event_date == today_yyyymmdd) {
                            include_today = true;
                        } else if (event_date < today_yyyymmdd) {
                            cJSON *ed = end ? cJSON_GetObjectItem(end, "date") : NULL;
                            int end_date = 0;
                            if (ed && cJSON_IsString(ed) && parse_iso_date_yyyymmdd(ed->valuestring, &end_date)) {
                                include_today = (end_date > today_yyyymmdd);
                            }
                        }
                    }
                }
                if (!include_today) continue;

                char summary_buf[TODAY_TITLE_MAX] = {0};
                cJSON *sum = cJSON_GetObjectItem(evt, "summary");
                if (sum && cJSON_IsString(sum) && str_has_non_ws(sum->valuestring)) {
                    strncpy(summary_buf, sum->valuestring, sizeof(summary_buf) - 1);
                    utf8_trim_incomplete_tail(summary_buf);
                    sanitize_single_line(summary_buf);
                } else {
                    strncpy(summary_buf, "Untitled Event", sizeof(summary_buf) - 1);
                }

                today_cal_event_t *dst = &raw_ev[raw_cnt++];
                memset(dst, 0, sizeof(*dst));
                snprintf(dst->id, sizeof(dst->id), "cal_%.120s", id->valuestring);
                if (is_timed) {
                    snprintf(dst->title, sizeof(dst->title), "[%02d:%02d] %.170s",
                             task_time_min / 60, task_time_min % 60, summary_buf);
                } else {
                    strncpy(dst->title, summary_buf, sizeof(dst->title) - 1);
                }
                utf8_trim_incomplete_tail(dst->title);
                strncpy(dst->pure_title, summary_buf, sizeof(dst->pure_title) - 1);
                dst->has_time = is_timed;
                dst->task_time_min = task_time_min;
                dst->is_all_day = !is_timed;
            }
        }

        cJSON *npt = cJSON_GetObjectItem(resp, "nextPageToken");
        if (npt && cJSON_IsString(npt) && npt->valuestring[0] != '\0') {
            strncpy(page_token, npt->valuestring, sizeof(page_token) - 1);
            page_token[sizeof(page_token) - 1] = '\0';
        } else {
            page_token[0] = '\0';
        }
        cJSON_Delete(resp);
        if (page_token[0] == '\0') break;
    }

    today_sort_calendar_events(raw_ev, raw_cnt);

    out_state->event_count = 0;
    out_state->has_overflow_events = (raw_cnt > out_state->event_cap);
    size_t keep = (raw_cnt > out_state->event_cap) ? out_state->event_cap : raw_cnt;
    for (size_t i = 0; i < keep; i++) {
        out_state->events[out_state->event_count++] = raw_ev[i];
    }
    free(raw_ev);
}

bool today_sync_run(const char *target_task_list,
                    const char *target_cal_name,
                    today_sync_progress_cb_t progress_cb,
                    void *progress_ctx,
                    today_sync_summary_t *out_summary)
{
    if (out_summary) memset(out_summary, 0, sizeof(*out_summary));

    if (!google_auth_is_configured()) {
        if (out_summary) snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "Google OAuth not set");
        return false;
    }

    today_state_t prev_st = {0}, fresh_st = {0};
    if (!today_state_init(&prev_st) || !today_state_init(&fresh_st)) {
        today_state_free(&prev_st);
        today_state_free(&fresh_st);
        if (out_summary) snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "Out of memory");
        return false;
    }

    today_state_load_file(TODAY_STATE_PATH, &prev_st);

    char (*list_ids)[TODAY_LIST_ID_MAX] = TODAY_CALLOC(12, sizeof(*list_ids));
    char (*list_titles)[TODAY_LIST_TITLE_MAX] = TODAY_CALLOC(12, sizeof(*list_titles));
    today_task_item_t *raw_needs = TODAY_CALLOC(TODAY_RAW_TASKS_CAP, sizeof(today_task_item_t));
    today_task_item_t *raw_done = TODAY_CALLOC(TODAY_RAW_TASKS_CAP, sizeof(today_task_item_t));
    if (!list_ids || !list_titles || !raw_needs || !raw_done) {
        free(list_ids); free(list_titles); free(raw_needs); free(raw_done);
        today_state_free(&prev_st);
        today_state_free(&fresh_st);
        if (out_summary) snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "PSRAM alloc failed");
        return false;
    }

    if (progress_cb) progress_cb("Fetching task lists...", progress_ctx);
    char api_err[64] = {0};
    int list_cnt = fetch_all_tasklists(list_ids, list_titles, 12, target_task_list, api_err, sizeof(api_err));
    if (list_cnt < 0) {
        free(list_ids); free(list_titles); free(raw_needs); free(raw_done);
        today_state_free(&prev_st);
        today_state_free(&fresh_st);
        if (out_summary) {
            snprintf(out_summary->error_msg, sizeof(out_summary->error_msg),
                     "%s", api_err[0] ? api_err : "Tasks API error");
        }
        return false;
    }

    /* Step 1: Push unsent local checkbox toggles to Google Tasks */
    int pushed = 0;
    int push_errs = 0;
    size_t pending_total = today_state_pending_count(&prev_st);
    if (pending_total > 0 && progress_cb) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Pushing task updates (%u)...", (unsigned)pending_total);
        progress_cb(msg, progress_ctx);
    }
    for (size_t i = 0; i < prev_st.task_count; i++) {
        today_task_item_t *t = &prev_st.tasks[i];
        if (!t->pending_dirty || t->id[0] == '\0') continue;
        if (patch_task_status(t->tasklist_id, t->id, t->is_done, list_ids, list_cnt) == ESP_OK) {
            t->remote_done = t->is_done;
            t->pending_dirty = false;
            pushed++;
        } else {
            ESP_LOGW(TAG, "Failed to push status for task '%s'", t->title);
            push_errs++;
        }
    }

    time_t now = time(NULL);
    int today_yyyymmdd = get_local_yyyymmdd(now);
    today_format_date_jp(now, fresh_st.date_str, sizeof(fresh_st.date_str));
    fresh_st.last_sync_epoch = (int64_t)now;

    /* Step 2: Fetch latest Tasks & apply ESPresso GTD filter + sort */
    if (progress_cb) progress_cb("Fetching Google Tasks...", progress_ctx);
    size_t needs_cnt = 0, done_cnt = 0;
    fetch_tasks_from_lists(list_ids, list_titles, list_cnt, today_yyyymmdd,
                           raw_needs, &needs_cnt, raw_done, &done_cnt);
    today_gtd_filter_and_sort(raw_needs, &needs_cnt, raw_done, done_cnt, &fresh_st);

    /* Preserve any toggles that failed to push so user changes are never silently dropped */
    if (push_errs > 0) {
        today_merge_pending_toggles(&fresh_st, &prev_st);
    }

    /* Step 3: Fetch today's Calendar events */
    if (progress_cb) progress_cb("Fetching Google Calendar...", progress_ctx);
    fetch_today_calendar_events(target_cal_name, now, today_yyyymmdd, &fresh_st);

    /* Step 4: Write TODAY.md & today_state.json atomically */
    size_t md_len = 0;
    char *md = today_build_markdown(&fresh_st, &md_len);
    bool write_ok = false;
    if (md) {
        write_ok = (sd_storage_write_file_atomic(TODAY_DOC_PATH, md, md_len) == ESP_OK);
        free(md);
    }
    if (write_ok) {
        write_ok = today_state_save_file(TODAY_STATE_PATH, &fresh_st);
    }

    if (out_summary) {
        out_summary->ok = write_ok;
        out_summary->pushed_tasks = pushed;
        out_summary->push_errors = push_errs;
        out_summary->task_count = (int)fresh_st.task_count;
        out_summary->event_count = (int)fresh_st.event_count;
        if (!write_ok) {
            snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "SD write failed");
        }
    }

    ESP_LOGI(TAG, "TODAY sync done: pushed=%d (err=%d), tasks=%u, events=%u",
             pushed, push_errs, (unsigned)fresh_st.task_count, (unsigned)fresh_st.event_count);

    free(list_ids);
    free(list_titles);
    free(raw_needs);
    free(raw_done);
    today_state_free(&prev_st);
    today_state_free(&fresh_st);
    return write_ok;
}

static esp_err_t create_google_task(const char *tasklist_id,
                                    const today_todo_entry_t *ent,
                                    char *out_err,
                                    size_t err_len)
{
    if (!ent || !ent->title[0]) return ESP_ERR_INVALID_ARG;
    const char *tl = (tasklist_id && tasklist_id[0]) ? tasklist_id : DEFAULT_TASK_LIST;

    cJSON *body = cJSON_CreateObject();
    if (!body) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(body, "title", ent->title);
    if (ent->due_rfc3339[0] != '\0') {
        cJSON_AddStringToObject(body, "due", ent->due_rfc3339);
    }
    if (ent->is_completed) {
        cJSON_AddStringToObject(body, "status", "completed");
    }
    char *body_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_str) return ESP_ERR_NO_MEM;

    char enc_tl[192] = {0};
    url_encode(enc_tl, sizeof(enc_tl), tl);
    char url[320];
    snprintf(url, sizeof(url), TASKS_API_BASE "/lists/%s/tasks", enc_tl);

    cJSON *resp = NULL;
    int status = 0;
    esp_err_t err = google_http_json_auth(HTTP_METHOD_POST, url, body_str,
                                          &resp, &status, out_err, err_len);
    free(body_str);
    if (resp) cJSON_Delete(resp);
    return err;
}

bool today_push_todos_from_markdown(const char *utf8_src,
                                    size_t src_len,
                                    const char *target_task_list,
                                    today_sync_progress_cb_t progress_cb,
                                    void *progress_ctx,
                                    char **out_updated_md,
                                    size_t *out_updated_len,
                                    today_todo_push_summary_t *out_summary)
{
    if (out_updated_md) *out_updated_md = NULL;
    if (out_updated_len) *out_updated_len = 0;
    if (out_summary) memset(out_summary, 0, sizeof(*out_summary));

    if (!utf8_src || src_len == 0) return false;
    if (!google_auth_is_configured()) {
        if (out_summary) snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "Google OAuth not set");
        return false;
    }

    today_todo_entry_t *items = (today_todo_entry_t *)TODAY_CALLOC(TODAY_MAX_PUSH_TODOS, sizeof(today_todo_entry_t));
    if (!items) {
        if (out_summary) snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "Out of memory");
        return false;
    }

    size_t total = today_extract_todos_from_markdown(utf8_src, src_len, time(NULL),
                                                     items, TODAY_MAX_PUSH_TODOS);
    size_t n = (total > TODAY_MAX_PUSH_TODOS) ? TODAY_MAX_PUSH_TODOS : total;
    if (out_summary) out_summary->found_count = (int)n;
    if (n == 0) {
        free(items);
        if (out_summary) snprintf(out_summary->error_msg, sizeof(out_summary->error_msg), "No #TODO items found");
        return false;
    }

    /* Resolve target task list ID (empty setting -> @default) */
    char dest_list_id[TODAY_LIST_ID_MAX] = DEFAULT_TASK_LIST;
    if (target_task_list && str_has_non_ws(target_task_list)) {
        char (*lids)[TODAY_LIST_ID_MAX] = TODAY_CALLOC(4, sizeof(*lids));
        char (*ltitles)[TODAY_LIST_TITLE_MAX] = TODAY_CALLOC(4, sizeof(*ltitles));
        if (lids && ltitles) {
            char err_buf[64] = {0};
            int lc = fetch_all_tasklists(lids, ltitles, 4, target_task_list, err_buf, sizeof(err_buf));
            if (lc > 0 && lids[0][0] != '\0') {
                snprintf(dest_list_id, sizeof(dest_list_id), "%s", lids[0]);
            }
        }
        free(lids);
        free(ltitles);
    }

    int pushed = 0;
    int errs = 0;
    char last_err[64] = {0};
    for (size_t i = 0; i < n; i++) {
        if (progress_cb) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Sending #TODO (%u/%u)...", (unsigned)(i + 1), (unsigned)n);
            progress_cb(msg, progress_ctx);
        }
        char api_err[64] = {0};
        if (create_google_task(dest_list_id, &items[i], api_err, sizeof(api_err)) == ESP_OK) {
            items[i].pushed = true;
            pushed++;
        } else {
            errs++;
            if (api_err[0] != '\0') {
                snprintf(last_err, sizeof(last_err), "%s", api_err);
            }
            ESP_LOGW(TAG, "Failed to create task '%s': %s", items[i].title, api_err);
        }
    }

    if (pushed > 0 && out_updated_md) {
        size_t new_len = 0;
        char *upd = today_remove_pushed_todo_lines(utf8_src, src_len, items, n, &new_len);
        *out_updated_md = upd;
        if (out_updated_len) *out_updated_len = new_len;
    }

    if (out_summary) {
        out_summary->pushed_count = pushed;
        out_summary->error_count = errs;
        if (pushed == 0 && errs > 0) {
            snprintf(out_summary->error_msg, sizeof(out_summary->error_msg),
                     "%s", last_err[0] ? last_err : "Tasks API send failed");
        }
    }

    free(items);
    return (pushed > 0);
}

#endif /* !DECK_HOST_TEST */
