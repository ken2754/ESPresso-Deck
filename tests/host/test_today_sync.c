#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_gfx.h"
#include "epd_jp_font.h"
#include "reader_engine.h"
#include "submenu_model.h"
#include "today_sync.h"

static uint8_t *load_file(const char *path, size_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);
    *out_sz = (size_t)sz;
    return buf;
}

static void test_title_parsing(void)
{
    today_task_item_t t;
    memset(&t, 0, sizeof(t));
    today_parse_task_title_fields("[09:30] Proj2: 設計レビュー", &t);
    assert(t.has_time && t.task_time_min == 9 * 60 + 30);
    assert(t.has_tag && strcmp(t.tag_name, "Proj2") == 0);
    assert(t.has_seq && t.seq_number == 2 && strcmp(t.base_tag, "Proj") == 0);
    assert(strcmp(t.pure_title, "設計レビュー") == 0);

    /* Fullwidth Japanese colon */
    memset(&t, 0, sizeof(t));
    today_parse_task_title_fields("買物：牛乳を買う", &t);
    assert(!t.has_time);
    assert(t.has_tag && strcmp(t.tag_name, "買物") == 0);
    assert(!t.has_seq && strcmp(t.base_tag, "買物") == 0);
    assert(strcmp(t.pure_title, "牛乳を買う") == 0);

    /* Hyphenated sequential tag */
    memset(&t, 0, sizeof(t));
    today_parse_task_title_fields("Deck-10: テストを書く", &t);
    assert(t.has_tag && t.has_seq && t.seq_number == 10);
    assert(strcmp(t.base_tag, "Deck-") == 0);

    /* Plain inbox item */
    memset(&t, 0, sizeof(t));
    today_parse_task_title_fields("領収書を整理する", &t);
    assert(!t.has_time && !t.has_tag && !t.has_seq);
    assert(strcmp(t.pure_title, "領収書を整理する") == 0);

    printf("[PASS] ESPresso task title parsing ([HH:MM], ASCII/fullwidth colon, sequential tags)\n");
}

static today_task_item_t make_task(const char *id, const char *list_title, const char *title,
                                   bool done, int64_t comp_ep)
{
    today_task_item_t t;
    memset(&t, 0, sizeof(t));
    snprintf(t.id, sizeof(t.id), "%s", id);
    snprintf(t.tasklist_id, sizeof(t.tasklist_id), "tl_%s", list_title);
    snprintf(t.list_title, sizeof(t.list_title), "%s", list_title);
    snprintf(t.title, sizeof(t.title), "%s", title);
    t.is_done = done;
    t.remote_done = done;
    t.completed_epoch = comp_ep;
    today_parse_task_title_fields(t.title, &t);
    return t;
}

static void test_gtd_sequential_filter_sort_and_capacity(void)
{
    today_task_item_t needs[120];
    size_t ncnt = 0;

    /* Same list "Work", base_tag "Proj" -> only Proj1 must survive */
    needs[ncnt++] = make_task("t_p3", "Work", "Proj3: リリース", false, 0);
    needs[ncnt++] = make_task("t_p1", "Work", "Proj1: 要件整理", false, 0);
    needs[ncnt++] = make_task("t_p2", "Work", "Proj2: 実装", false, 0);

    /* Different list "Home", same base_tag "Proj" -> Proj2 is min in Home so it must survive */
    needs[ncnt++] = make_task("t_hp2", "Home", "Proj2: 棚の片付け", false, 0);
    needs[ncnt++] = make_task("t_hp5", "Home", "Proj5: ペンキ塗り", false, 0);

    /* Timed task & Inbox task (Inbox should sort first, then timed task) */
    needs[ncnt++] = make_task("t_tm", "Work", "[08:15] 定例準備", false, 0);
    needs[ncnt++] = make_task("t_in", "Work", "すぐやるメモ", false, 0);

    today_task_item_t done[4];
    done[0] = make_task("t_d1", "Work", "朝のメール確認", true, 1700000100);

    today_state_t st;
    assert(today_state_init(&st));
    today_gtd_filter_and_sort(needs, &ncnt, done, 1, &st);

    /* Filtered needs: t_in, t_tm, t_hp2, t_p1 (4 items) + 1 done = 5 items */
    assert(ncnt == 4);
    assert(st.task_count == 5);
    assert(strcmp(st.tasks[0].id, "t_in") == 0);   /* Inbox first */
    assert(strcmp(st.tasks[1].id, "t_tm") == 0);   /* Timed next */
    assert(strcmp(st.tasks[2].id, "t_hp2") == 0);  /* List "Home" before "Work" */
    assert(strcmp(st.tasks[3].id, "t_p1") == 0);   /* Only Proj1 from Work/Proj */
    assert(strcmp(st.tasks[4].id, "t_d1") == 0 && st.tasks[4].is_done);

    /* Capacity relaxation check: >24 tasks (up to 100) must NOT be clipped at 24 */
    today_task_item_t many_needs[80];
    today_task_item_t many_done[35];
    for (int i = 0; i < 80; i++) {
        char id[24], title[48];
        snprintf(id, sizeof(id), "n_%03d", i);
        snprintf(title, sizeof(title), "Task %03d", i);
        many_needs[i] = make_task(id, "Main", title, false, 0);
    }
    for (int i = 0; i < 35; i++) {
        char id[24], title[48];
        snprintf(id, sizeof(id), "d_%03d", i);
        snprintf(title, sizeof(title), "Done %03d", i);
        many_done[i] = make_task(id, "Main", title, true, 1700000000 + i * 60);
    }
    size_t mn = 80;
    today_gtd_filter_and_sort(many_needs, &mn, many_done, 35, &st);
    assert(st.task_count == TODAY_MAX_TASKS); /* 80 needs + 20 newest done = 100 */
    assert(!st.has_overflow_tasks);
    /* Verify oldest done tasks (d_000..d_014) were trimmed first and d_034 survived */
    bool found_d000 = false, found_d034 = false;
    for (size_t i = 0; i < st.task_count; i++) {
        if (strcmp(st.tasks[i].id, "d_000") == 0) found_d000 = true;
        if (strcmp(st.tasks[i].id, "d_034") == 0) found_d034 = true;
    }
    assert(!found_d000 && found_d034);

    today_state_free(&st);
    printf("[PASS] ESPresso GTD sequential filter, priority sort & 100-task capacity\n");
}

static void test_markdown_reader_toggle_and_persistence(void)
{
    today_state_t st;
    assert(today_state_init(&st));
    snprintf(st.date_str, sizeof(st.date_str), "2026-12-30 (水)");
    st.last_sync_epoch = 1798600000;

    /* Add calendar events out of order and sort */
    st.event_count = 3;
    snprintf(st.events[0].id, sizeof(st.events[0].id), "cal_all");
    snprintf(st.events[0].title, sizeof(st.events[0].title), "年末休み");
    snprintf(st.events[0].pure_title, sizeof(st.events[0].pure_title), "年末休み");
    st.events[0].has_time = false;
    st.events[0].is_all_day = true;

    snprintf(st.events[1].id, sizeof(st.events[1].id), "cal_1400");
    snprintf(st.events[1].title, sizeof(st.events[1].title), "[14:00] 歯医者");
    snprintf(st.events[1].pure_title, sizeof(st.events[1].pure_title), "歯医者");
    st.events[1].has_time = true;
    st.events[1].task_time_min = 14 * 60;

    snprintf(st.events[2].id, sizeof(st.events[2].id), "cal_0900");
    snprintf(st.events[2].title, sizeof(st.events[2].title), "[09:00] 朝会");
    snprintf(st.events[2].pure_title, sizeof(st.events[2].pure_title), "朝会");
    st.events[2].has_time = true;
    st.events[2].task_time_min = 9 * 60;

    today_sort_calendar_events(st.events, st.event_count);
    assert(strcmp(st.events[0].id, "cal_0900") == 0);
    assert(strcmp(st.events[1].id, "cal_1400") == 0);
    assert(strcmp(st.events[2].id, "cal_all") == 0);

    /* Add 25 tasks so TODAY.md spans multiple Reader pages */
    for (int i = 0; i < 25; i++) {
        char id[24], title[64];
        snprintf(id, sizeof(id), "task_%02d", i);
        snprintf(title, sizeof(title), "項目%02d: タスクの進捗を確認する", i);
        st.tasks[st.task_count++] = make_task(id, "Main", title, (i == 24), 0);
    }

    size_t md_len = 0;
    char *md = today_build_markdown(&st, &md_len);
    assert(md != NULL && md_len > 200);
    assert(strstr(md, "# TODAY  2026-12-30 (水)") != NULL);
    const char *p_tasks = strstr(md, "## Tasks");
    const char *p_hr    = strstr(md, "\n---\n");
    const char *p_cal   = strstr(md, "## Calendar");
    assert(p_tasks != NULL && p_hr != NULL && p_cal != NULL);
    assert(p_tasks < p_hr && p_hr < p_cal); /* Tasks FIRST, then ---, then Calendar */
    assert(strstr(md, "- [09:00] 朝会") != NULL);
    assert(strstr(md, "- [All-day] 年末休み") != NULL);

    /* Lay out in Reader and verify global task index mapping across pages */
    epd_gfx_set_rotation(EPD_ROT_LANDSCAPE_90);
    reader_doc_t rd;
    reader_doc_init(&rd);
    assert(reader_doc_layout(&rd, md, md_len, true, 2));
    assert(reader_doc_page_count(&rd) >= 2);

    int total_seen = 0;
    for (size_t p = 0; p < reader_doc_page_count(&rd); p++) {
        size_t pcnt = reader_doc_page_task_count(&rd, p);
        for (size_t k = 0; k < pcnt; k++) {
            int li = reader_doc_page_task_line(&rd, p, (int)k);
            assert(li >= 0);
            int gidx = reader_doc_global_task_index(&rd, li);
            assert(gidx == total_seen);
            total_seen++;
        }
    }
    assert(total_seen == 25);

    /* Toggle task #20 (on page >= 1): [ ] -> [x] */
    int target_line = -1;
    for (size_t li = 0; li < rd.line_count; li++) {
        if (reader_doc_global_task_index(&rd, (int)li) == 20) {
            target_line = (int)li;
            break;
        }
    }
    assert(target_line >= 0);
    bool now_checked = false;
    assert(reader_doc_toggle_task_in_markdown(md, md_len, rd.lines[target_line].task_mark_offset, &now_checked));
    assert(now_checked == true);
    assert(today_state_toggle_task(&st, 20, now_checked));
    assert(today_state_pending_count(&st) == 1);

    /* Persist state to temp JSON file and reload */
    const char *tmp_state = "/tmp/test_today_state.json";
    assert(today_state_save_file(tmp_state, &st));

    today_state_t reloaded;
    assert(today_state_init(&reloaded));
    assert(today_state_load_file(tmp_state, &reloaded));
    assert(reloaded.task_count == 25);
    assert(reloaded.event_count == 3);
    assert(reloaded.tasks[20].is_done == true);
    assert(reloaded.tasks[20].remote_done == false);
    assert(reloaded.tasks[20].pending_dirty == true);
    assert(today_state_pending_count(&reloaded) == 1);

    /* Verify pending toggle preservation on remote refresh failure */
    today_state_t fresh;
    assert(today_state_init(&fresh));
    fresh.tasks[fresh.task_count++] = make_task("task_20", "Main", "項目20: タスクの進捗を確認する", false, 0);
    today_merge_pending_toggles(&fresh, &reloaded);
    assert(fresh.tasks[0].is_done == true && fresh.tasks[0].pending_dirty == true);

    /* Toggling back to original remote state clears pending_dirty */
    assert(today_state_toggle_task(&reloaded, 20, false));
    assert(today_state_pending_count(&reloaded) == 0);

    remove(tmp_state);
    reader_doc_free(&rd);
    today_state_free(&fresh);
    today_state_free(&reloaded);
    today_state_free(&st);
    free(md);
    printf("[PASS] TODAY.md Markdown layout (Tasks-first), multi-page global task mapping & JSON round-trip\n");
}

static void test_todo_extraction_and_removal(void)
{
    setenv("TZ", "JST-9", 1);
    tzset();
    /* Fixed reference date: 2026-12-30 10:00:00 JST */
    struct tm ref_tm = {0};
    ref_tm.tm_year = 2026 - 1900;
    ref_tm.tm_mon = 12 - 1;
    ref_tm.tm_mday = 30;
    ref_tm.tm_hour = 10;
    ref_tm.tm_min = 0;
    ref_tm.tm_sec = 0;
    ref_tm.tm_isdst = -1;
    time_t ref_now = mktime(&ref_tm);

    const char *sample =
        "# 通常のメモ\n"
        "- これはTODOではない\n"
        "\n"
        "```markdown\n"
        "#TODO\n"
        "- コードブロック内は無視\n"
        "```\n"
        "\n"
        "#TODO\n"
        "- 牛乳を買う @20261231_1430\n"
        "- [ ] 歯医者予約 @2026-12-31_9:05\n"
        "- [x] 領収書提出 @20261231\n"
        "- 年始挨拶 @0105\n"
        "- 夕方コール @17:45\n"
        "- メール送信 contact@example.com @1530\n"
        "- [X] [08:00] 朝の体操 @20261231_0800\n"
        "\n"
        "## メモ\n"
        "- セクション外は対象外\n"
        "\n"
        "## TODO\n"
        "- 期限なしタスク\n"
        "---\n"
        "- 区切り線以降も対象外\n";

    today_todo_entry_t items[16];
    size_t count = today_extract_todos_from_markdown(sample, strlen(sample), ref_now, items, 16);
    assert(count == 8);

    /* 0: @20261231_1430 */
    assert(strcmp(items[0].title, "[14:30] 牛乳を買う") == 0);
    assert(strcmp(items[0].due_rfc3339, "2026-12-31T00:00:00.000Z") == 0);
    assert(!items[0].is_completed);

    /* 1: @2026-12-31_9:05 */
    assert(strcmp(items[1].title, "[09:05] 歯医者予約") == 0);
    assert(strcmp(items[1].due_rfc3339, "2026-12-31T00:00:00.000Z") == 0);
    assert(!items[1].is_completed);

    /* 2: - [x] @20261231 (date-only, completed) */
    assert(strcmp(items[2].title, "領収書提出") == 0);
    assert(strcmp(items[2].due_rfc3339, "2026-12-31T00:00:00.000Z") == 0);
    assert(items[2].is_completed);

    /* 3: @0105 rolls over from Dec 2026 to Jan 2027 */
    assert(strcmp(items[3].title, "年始挨拶") == 0);
    assert(strcmp(items[3].due_rfc3339, "2027-01-05T00:00:00.000Z") == 0);

    /* 4: @17:45 time-only -> today + [17:45] */
    assert(strcmp(items[4].title, "[17:45] 夕方コール") == 0);
    assert(strcmp(items[4].due_rfc3339, "2026-12-30T00:00:00.000Z") == 0);

    /* 5: email preserved, @1530 parsed as today 15:30 */
    assert(strcmp(items[5].title, "[15:30] メール送信 contact@example.com") == 0);
    assert(strcmp(items[5].due_rfc3339, "2026-12-30T00:00:00.000Z") == 0);

    /* 6: existing [08:00] prefix not duplicated */
    assert(strcmp(items[6].title, "[08:00] 朝の体操") == 0);
    assert(strcmp(items[6].due_rfc3339, "2026-12-31T00:00:00.000Z") == 0);
    assert(items[6].is_completed);

    /* 7: second ## TODO heading, no due */
    assert(strcmp(items[7].title, "期限なしタスク") == 0);
    assert(items[7].due_rfc3339[0] == '\0');
    assert(!items[7].is_completed);

    /* Count-only mode (out_items == NULL) returns same count */
    assert(today_extract_todos_from_markdown(sample, strlen(sample), ref_now, NULL, 0) == 8);

    /* Mark all except item[1] as pushed and verify partial line removal */
    for (size_t i = 0; i < count; i++) items[i].pushed = (i != 1);
    size_t out_len = 0;
    char *updated = today_remove_pushed_todo_lines(sample, strlen(sample), items, count, &out_len);
    assert(updated != NULL);
    assert(strstr(updated, "#TODO\n") != NULL);                 /* Heading kept */
    assert(strstr(updated, "歯医者予約") != NULL);               /* Failed item kept */
    assert(strstr(updated, "牛乳を買う") == NULL);               /* Pushed item removed */
    assert(strstr(updated, "期限なしタスク") == NULL);            /* Second section pushed item removed */
    assert(strstr(updated, "これはTODOではない") != NULL);       /* Prose kept */
    assert(strstr(updated, "コードブロック内は無視") != NULL);   /* Fence kept */
    assert(strstr(updated, "セクション外は対象外") != NULL);     /* Other heading kept */
    assert(strstr(updated, "区切り線以降も対象外") != NULL);     /* After HR kept */
    free(updated);

    printf("[PASS] #TODO extraction, @due variants, fence/section guards & partial line removal\n");
}

static void test_next_3am_timer(void)
{
    setenv("TZ", "JST-9", 1);
    tzset();

    assert(today_seconds_until_next_3am(0) == 0);
    assert(today_seconds_until_next_3am(1000) == 0);

    struct tm t = {0};
    t.tm_year = 2026 - 1900; t.tm_mon = 12 - 1; t.tm_mday = 30;
    t.tm_hour = 2; t.tm_min = 58; t.tm_sec = 0; t.tm_isdst = -1;
    assert(today_seconds_until_next_3am(mktime(&t)) == 120ULL);

    /* Within 60s of 03:00 -> rolls to next day to avoid wakeup loops */
    t.tm_hour = 2; t.tm_min = 59; t.tm_sec = 30; t.tm_isdst = -1;
    assert(today_seconds_until_next_3am(mktime(&t)) == 86430ULL);

    /* Exactly 03:00:00 -> next day 03:00:00 (86400s) */
    t.tm_hour = 3; t.tm_min = 0; t.tm_sec = 0; t.tm_isdst = -1;
    assert(today_seconds_until_next_3am(mktime(&t)) == 86400ULL);

    /* 23:30:00 -> 3.5 hours = 12600s */
    t.tm_hour = 23; t.tm_min = 30; t.tm_sec = 0; t.tm_isdst = -1;
    assert(today_seconds_until_next_3am(mktime(&t)) == 12600ULL);

    printf("[PASS] Daily 03:00 AM timer calculation & wakeup-loop guard\n");
}

static bool submenu_has(const submenu_item_t *items, size_t cnt, submenu_action_t act)
{
    for (size_t i = 0; i < cnt; i++) {
        if (items[i].action == act) return true;
    }
    return false;
}

static void test_today_submenu_rules(void)
{
    submenu_item_t items[SUBMENU_MAX_ITEMS];

    /* 1. File list with TODAY.md selected + BLE connected: read-only, Today/All sync, BLE disconnect */
    submenu_ctx_t ctx = {
        .view = SUBMENU_VIEW_FILE_LIST,
        .ble_connected = true,
        .sd_mounted = true,
        .has_selection = true,
        .is_today_doc = true,
    };
    size_t n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has(items, n, SUB_ACT_OPEN_READER));
    assert(submenu_has(items, n, SUB_ACT_TODAY_SYNC));
    assert(submenu_has(items, n, SUB_ACT_DRIVE_SYNC));
    assert(submenu_has(items, n, SUB_ACT_BLE_DISCONNECT));
    assert(!submenu_has(items, n, SUB_ACT_BLE_SCAN));
    assert(!submenu_has(items, n, SUB_ACT_OPEN_EDITOR));
    assert(!submenu_has(items, n, SUB_ACT_RENAME_ENTRY));
    assert(!submenu_has(items, n, SUB_ACT_MOVE_FILE));
    assert(!submenu_has(items, n, SUB_ACT_DELETE_FILE));

    /* 1b. File list with BLE disconnected -> BLE scan, NO BLE disconnect */
    ctx.ble_connected = false;
    n = submenu_build(&ctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has(items, n, SUB_ACT_BLE_SCAN));
    assert(!submenu_has(items, n, SUB_ACT_BLE_DISCONNECT));

    /* 2. Reader viewing TODAY.md (even with BLE connected): no Editor, no Gemini, no Push TODO, Today-only sync */
    submenu_ctx_t rctx = {
        .view = SUBMENU_VIEW_READER,
        .ble_connected = true,
        .sd_mounted = true,
        .is_today_doc = true,
        .has_todo_items = true, /* Must still be suppressed on TODAY.md */
    };
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has(items, n, SUB_ACT_TODAY_SYNC));
    assert(submenu_has(items, n, SUB_ACT_BLE_DISCONNECT));
    assert(!submenu_has(items, n, SUB_ACT_BLE_SCAN));
    assert(!submenu_has(items, n, SUB_ACT_DRIVE_SYNC));
    assert(!submenu_has(items, n, SUB_ACT_GOTO_EDITOR));
    assert(!submenu_has(items, n, SUB_ACT_GEMINI_ALL));
    assert(!submenu_has(items, n, SUB_ACT_PUSH_TODOS));

    /* 3. Reader viewing normal doc: SUB_ACT_PUSH_TODOS shown ONLY when has_todo_items == true */
    rctx.is_today_doc = false;
    rctx.has_todo_items = false;
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(!submenu_has(items, n, SUB_ACT_PUSH_TODOS));

    rctx.has_todo_items = true;
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has(items, n, SUB_ACT_PUSH_TODOS));

    rctx.in_trash = true;
    n = submenu_build(&rctx, items, SUBMENU_MAX_ITEMS);
    assert(!submenu_has(items, n, SUB_ACT_PUSH_TODOS));

    /* 4. Editor view: SUB_ACT_PUSH_TODOS conditional + SUB_ACT_BLE_DISCONNECT when BLE connected */
    submenu_ctx_t ectx = {
        .view = SUBMENU_VIEW_EDITOR,
        .ble_connected = true,
        .sd_mounted = true,
        .has_todo_items = false,
    };
    n = submenu_build(&ectx, items, SUBMENU_MAX_ITEMS);
    assert(!submenu_has(items, n, SUB_ACT_PUSH_TODOS));
    assert(submenu_has(items, n, SUB_ACT_BLE_DISCONNECT));
    assert(!submenu_has(items, n, SUB_ACT_BLE_SCAN));

    ectx.has_todo_items = true;
    n = submenu_build(&ectx, items, SUBMENU_MAX_ITEMS);
    assert(submenu_has(items, n, SUB_ACT_PUSH_TODOS));

    printf("[PASS] TODAY.md, #TODO push & BLE disconnect submenu rules\n");
}

int main(int argc, char **argv)
{
    const char *font_path = (argc > 1) ? argv[1] : "main/jp_fonts.bin";
    size_t fsz = 0;
    uint8_t *fbuf = load_file(font_path, &fsz);
    assert(fbuf != NULL);
    assert(epd_jp_font_init_from_memory(fbuf, fsz) == ESP_OK);

    test_title_parsing();
    test_gtd_sequential_filter_sort_and_capacity();
    test_markdown_reader_toggle_and_persistence();
    test_todo_extraction_and_removal();
    test_next_3am_timer();
    test_today_submenu_rules();

    epd_jp_font_deinit();
    free(fbuf);
    printf("ALL TODAY.MD HOST TESTS PASSED!\n");
    return 0;
}
