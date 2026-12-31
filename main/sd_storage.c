#include "sd_storage.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef DECK_HOST_TEST
#include "board_pins.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static const char *TAG = "SD_STORAGE";

static sdmmc_card_t *s_sd_card = NULL;
static bool s_spi_initialized = false;

static bool sd_is_ready(void) { return s_sd_card != NULL; }
static void *sd_alloc(size_t sz)
{
    void *p = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(sz);
}
#else
static bool sd_is_ready(void) { return true; }
static void *sd_alloc(size_t sz) { return malloc(sz); }
#endif

/* ==========================================================================
 * Pure / Host-Testable Path Validation & Sorting Helpers
 * ========================================================================== */

static bool has_ext(const char *name, const char *ext)
{
    if (!name || !ext) return false;
    size_t nlen = strlen(name);
    size_t elen = strlen(ext);
    return (nlen > elen) && (strcasecmp(name + nlen - elen, ext) == 0);
}

int sd_storage_path_depth(const char *rel_dir)
{
    if (!rel_dir || rel_dir[0] == '\0') return 0;
    int depth = 0;
    const char *p = rel_dir;
    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        depth++;
        while (*p && *p != '/') p++;
    }
    return depth;
}

bool sd_storage_validate_ascii_name(const char *name, bool allow_dot)
{
    if (!name) return false;
    size_t len = strlen(name);
    if (len == 0 || len > 80) return false;
    if (name[0] == '.' || name[len - 1] == '.') return false;
    if (strstr(name, "..") != NULL) return false;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        bool ok = (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  (c == '_') || (c == '-') ||
                  (allow_dot && c == '.');
        if (!ok) return false;
    }
    return true;
}

bool sd_storage_normalize_doc_name(const char *input,
                                   const char *orig_name,
                                   char *out_name,
                                   size_t out_cap)
{
    if (!input || !out_name || out_cap < 8) return false;
    if (!sd_storage_validate_ascii_name(input, true)) return false;

    if (has_ext(input, ".md") || has_ext(input, ".txt")) {
        int n = snprintf(out_name, out_cap, "%s", input);
        return (n > 0 && (size_t)n < out_cap);
    }

    const char *ext = (orig_name && has_ext(orig_name, ".txt")) ? ".txt" : ".md";
    int n = snprintf(out_name, out_cap, "%s%s", input, ext);
    return (n > 0 && (size_t)n < out_cap);
}

static int compare_entries_mtime_desc(const void *a, const void *b)
{
    const sd_file_entry_t *ea = (const sd_file_entry_t *)a;
    const sd_file_entry_t *eb = (const sd_file_entry_t *)b;
    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;
    }
    /* Descending by mtime (newest first) */
    if (ea->mtime != eb->mtime) {
        return (ea->mtime > eb->mtime) ? -1 : 1;
    }
    return strcasecmp(ea->name, eb->name);
}

void sd_storage_sort_entries_mtime_desc(sd_file_entry_t *entries, size_t count)
{
    if (!entries || count < 2) return;
    qsort(entries, count, sizeof(sd_file_entry_t), compare_entries_mtime_desc);
}

/* ==========================================================================
 * Directory & File Operations
 * ========================================================================== */

esp_err_t sd_storage_ensure_dir(const char *path)
{
    if (!path) return ESP_ERR_INVALID_ARG;
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    if (mkdir(path, 0777) == 0 || errno == EEXIST) {
        return ESP_OK;
    }
#ifndef DECK_HOST_TEST
    ESP_LOGE(TAG, "mkdir(%s) failed: %s", path, strerror(errno));
#endif
    return ESP_FAIL;
}

esp_err_t sd_storage_create_dir(const char *full_path)
{
    if (!full_path || full_path[0] == '\0') return ESP_ERR_INVALID_ARG;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;

    struct stat st;
    if (stat(full_path, &st) == 0) {
        return ESP_ERR_INVALID_STATE; /* Already exists */
    }
    if (mkdir(full_path, 0777) != 0) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "create_dir(%s) failed: %s", full_path, strerror(errno));
#endif
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool sd_storage_is_dir_empty(const char *dir_path)
{
    if (!dir_path || !sd_is_ready()) return false;
    struct stat st;
    if (stat(dir_path, &st) != 0 || !S_ISDIR(st.st_mode)) return false;

    DIR *dir = opendir(dir_path);
    if (!dir) return false;

    bool empty = true;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        empty = false;
        break;
    }
    closedir(dir);
    return empty;
}

esp_err_t sd_storage_remove_empty_dir(const char *dir_path)
{
    if (!dir_path || !sd_is_ready()) return ESP_ERR_INVALID_ARG;
    if (!sd_storage_is_dir_empty(dir_path)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (rmdir(dir_path) != 0) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "rmdir(%s) failed: %s", dir_path, strerror(errno));
#endif
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t sd_storage_rename_entry(const char *old_path, const char *new_path)
{
    if (!old_path || !new_path || !sd_is_ready()) return ESP_ERR_INVALID_ARG;
    if (strcmp(old_path, new_path) == 0) return ESP_OK;

    struct stat st;
    if (stat(new_path, &st) == 0) {
        return ESP_ERR_INVALID_STATE; /* Destination already exists */
    }
    if (rename(old_path, new_path) != 0) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "rename(%s -> %s) failed: %s", old_path, new_path, strerror(errno));
#endif
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void list_dirs_rec(const char *abs_dir,
                          const char *rel_prefix,
                          int depth,
                          char (*out_rel_dirs)[SD_REL_PATH_MAX],
                          size_t max_dirs,
                          size_t *io_count)
{
    if (depth >= SD_MAX_DIR_DEPTH || *io_count >= max_dirs) return;
    DIR *dir = opendir(abs_dir);
    if (!dir) return;

    struct dirent *ent;
    char full[512];
    char rel[512];
    while ((ent = readdir(dir)) != NULL && *io_count < max_dirs) {
        if (ent->d_name[0] == '.') continue;
        int fn = snprintf(full, sizeof(full), "%s/%s", abs_dir, ent->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        int n = (rel_prefix && rel_prefix[0])
                    ? snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, ent->d_name)
                    : snprintf(rel, sizeof(rel), "%s", ent->d_name);
        if (n <= 0 || (size_t)n >= SD_REL_PATH_MAX) continue;

        memcpy(out_rel_dirs[*io_count], rel, (size_t)n + 1);
        (*io_count)++;

        list_dirs_rec(full, rel, depth + 1, out_rel_dirs, max_dirs, io_count);
    }
    closedir(dir);
}

static int compare_rel_dirs(const void *a, const void *b)
{
    const char *sa = (const char *)a;
    const char *sb = (const char *)b;
    if (sa[0] == '\0' && sb[0] != '\0') return -1;
    if (sb[0] == '\0' && sa[0] != '\0') return 1;
    return strcasecmp(sa, sb);
}

esp_err_t sd_storage_list_all_dirs(const char *root_dir,
                                   char (*out_rel_dirs)[SD_REL_PATH_MAX],
                                   size_t max_dirs,
                                   size_t *out_count)
{
    if (!root_dir || !out_rel_dirs || !out_count || max_dirs == 0) return ESP_ERR_INVALID_ARG;
    *out_count = 0;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;

    out_rel_dirs[0][0] = '\0'; /* Root "/" */
    size_t count = 1;
    list_dirs_rec(root_dir, "", 0, out_rel_dirs, max_dirs, &count);
    if (count > 2) {
        qsort(out_rel_dirs + 1, count - 1, SD_REL_PATH_MAX, compare_rel_dirs);
    }
    *out_count = count;
    return ESP_OK;
}

esp_err_t sd_storage_list_notes(const char *dir_path,
                                sd_file_entry_t *out_entries,
                                size_t max_entries,
                                size_t *out_count)
{
    if (!dir_path || !out_entries || !out_count) return ESP_ERR_INVALID_ARG;
    *out_count = 0;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;

    DIR *dir = opendir(dir_path);
    if (!dir) return ESP_FAIL;

    size_t count = 0;
    struct dirent *ent;
    char full[512];
    while ((ent = readdir(dir)) != NULL && count < max_entries) {
        if (ent->d_name[0] == '.') continue; /* Hide dotfiles / .sync / .history */

        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;

        bool is_dir = S_ISDIR(st.st_mode);
        bool is_md = !is_dir && has_ext(ent->d_name, ".md");
        bool is_txt = !is_dir && has_ext(ent->d_name, ".txt");
        if (!is_dir && !is_md && !is_txt) continue;

        sd_file_entry_t *dst = &out_entries[count++];
        memset(dst, 0, sizeof(*dst));
        size_t nlen = strlen(ent->d_name);
        if (nlen >= sizeof(dst->name)) nlen = sizeof(dst->name) - 1;
        memcpy(dst->name, ent->d_name, nlen);
        dst->name[nlen] = '\0';
        dst->size = is_dir ? 0 : (size_t)st.st_size;
        dst->mtime = st.st_mtime;
        dst->is_dir = is_dir;
        dst->is_markdown = is_md;
    }
    closedir(dir);

    sd_storage_sort_entries_mtime_desc(out_entries, count);
    *out_count = count;
    return ESP_OK;
}

esp_err_t sd_storage_read_file(const char *full_path,
                               char **out_buf,
                               size_t *out_len,
                               size_t max_bytes)
{
    if (!full_path || !out_buf) return ESP_ERR_INVALID_ARG;
    *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;

    struct stat st;
    if (stat(full_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return ESP_ERR_NOT_FOUND;
    }
    if ((size_t)st.st_size > max_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t sz = (size_t)st.st_size;
    char *buf = (char *)sd_alloc(sz + 1);
    if (!buf) return ESP_ERR_NO_MEM;

    FILE *fp = fopen(full_path, "rb");
    if (!fp) {
        free(buf);
        return ESP_FAIL;
    }
    size_t read_n = (sz > 0) ? fread(buf, 1, sz, fp) : 0;
    fclose(fp);

    buf[read_n] = '\0';
    *out_buf = buf;
    if (out_len) *out_len = read_n;
    return ESP_OK;
}

esp_err_t sd_storage_write_file_atomic(const char *full_path,
                                       const void *data,
                                       size_t len)
{
    if (!full_path || (!data && len > 0)) return ESP_ERR_INVALID_ARG;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;

    char tmp_path[384];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", full_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) {
        return ESP_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "Failed to open tmp file %s: %s", tmp_path, strerror(errno));
#endif
        return ESP_FAIL;
    }

    size_t written = (len > 0) ? fwrite(data, 1, len, fp) : 0;
    int flush_rc = fflush(fp);
    int fd = fileno(fp);
    if (fd >= 0) fsync(fd);
    fclose(fp);

    if (written != len || flush_rc != 0) {
        unlink(tmp_path);
        return ESP_FAIL;
    }

    unlink(full_path);
    if (rename(tmp_path, full_path) != 0) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "rename(%s -> %s) failed: %s", tmp_path, full_path, strerror(errno));
#endif
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* ==========================================================================
 * Trash Management & >90% Oldest-First Auto-Purge
 * ========================================================================== */

static bool pick_unique_dest_name(const char *dest_dir,
                                  const char *base_name,
                                  char *out_name,
                                  size_t out_cap,
                                  char *out_full,
                                  size_t out_full_cap)
{
    if (!dest_dir || !base_name || !out_name || !out_full) return false;

    int fn = snprintf(out_full, out_full_cap, "%s/%s", dest_dir, base_name);
    if (fn <= 0 || (size_t)fn >= out_full_cap) return false;

    struct stat st;
    if (stat(out_full, &st) != 0) {
        int nn = snprintf(out_name, out_cap, "%s", base_name);
        return (nn > 0 && (size_t)nn < out_cap);
    }

    const char *dot = strrchr(base_name, '.');
    size_t stem_len = (dot && dot != base_name) ? (size_t)(dot - base_name) : strlen(base_name);
    const char *ext = (dot && dot != base_name) ? dot : "";
    if (stem_len > 96) stem_len = 96;

    for (int idx = 1; idx <= 999; idx++) {
        char cand[SD_FILENAME_MAX];
        int cn = snprintf(cand, sizeof(cand), "%.*s_%d%s", (int)stem_len, base_name, idx, ext);
        if (cn <= 0 || (size_t)cn >= sizeof(cand)) continue;
        fn = snprintf(out_full, out_full_cap, "%s/%s", dest_dir, cand);
        if (fn <= 0 || (size_t)fn >= out_full_cap) continue;
        if (stat(out_full, &st) != 0) {
            int nn = snprintf(out_name, out_cap, "%s", cand);
            return (nn > 0 && (size_t)nn < out_cap);
        }
    }
    return false;
}

esp_err_t sd_storage_move_to_trash(const char *src_full_path,
                                   const char *trash_dir,
                                   char *out_trash_name,
                                   size_t out_cap)
{
    if (!src_full_path || !trash_dir || !sd_is_ready()) return ESP_ERR_INVALID_ARG;

    struct stat st;
    if (stat(src_full_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = sd_storage_ensure_dir(trash_dir);
    if (err != ESP_OK) return err;

    const char *slash = strrchr(src_full_path, '/');
    const char *base = slash ? (slash + 1) : src_full_path;
    if (base[0] == '\0') return ESP_ERR_INVALID_ARG;

    char chosen_name[SD_FILENAME_MAX];
    char dst_full[512];
    if (!pick_unique_dest_name(trash_dir, base, chosen_name, sizeof(chosen_name),
                               dst_full, sizeof(dst_full))) {
        return ESP_FAIL;
    }

    if (rename(src_full_path, dst_full) != 0) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "move_to_trash(%s -> %s) failed: %s",
                 src_full_path, dst_full, strerror(errno));
#endif
        return ESP_FAIL;
    }

    if (out_trash_name && out_cap > 0) {
        snprintf(out_trash_name, out_cap, "%s", chosen_name);
    }
    return ESP_OK;
}

esp_err_t sd_storage_restore_from_trash(const char *trash_dir,
                                        const char *trash_name,
                                        const char *dest_dir,
                                        char *out_restored_name,
                                        size_t out_cap)
{
    if (!trash_dir || !trash_name || !dest_dir || !sd_is_ready()) return ESP_ERR_INVALID_ARG;
    if (trash_name[0] == '\0' || strchr(trash_name, '/') != NULL) return ESP_ERR_INVALID_ARG;

    char src_full[512];
    int sn = snprintf(src_full, sizeof(src_full), "%s/%s", trash_dir, trash_name);
    if (sn <= 0 || (size_t)sn >= sizeof(src_full)) return ESP_ERR_INVALID_ARG;

    struct stat st;
    if (stat(src_full, &st) != 0 || !S_ISREG(st.st_mode)) {
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = sd_storage_ensure_dir(dest_dir);
    if (err != ESP_OK) return err;

    char chosen_name[SD_FILENAME_MAX];
    char dst_full[512];
    if (!pick_unique_dest_name(dest_dir, trash_name, chosen_name, sizeof(chosen_name),
                               dst_full, sizeof(dst_full))) {
        return ESP_FAIL;
    }

    if (rename(src_full, dst_full) != 0) {
#ifndef DECK_HOST_TEST
        ESP_LOGE(TAG, "restore_from_trash(%s -> %s) failed: %s",
                 src_full, dst_full, strerror(errno));
#endif
        return ESP_FAIL;
    }

    if (out_restored_name && out_cap > 0) {
        snprintf(out_restored_name, out_cap, "%s", chosen_name);
    }
    return ESP_OK;
}

typedef struct {
    char name[SD_FILENAME_MAX];
    size_t size;
    time_t mtime;
} trash_item_t;

static int compare_trash_oldest_first(const void *a, const void *b)
{
    const trash_item_t *ta = (const trash_item_t *)a;
    const trash_item_t *tb = (const trash_item_t *)b;
    if (ta->mtime != tb->mtime) {
        return (ta->mtime < tb->mtime) ? -1 : 1;
    }
    return strcasecmp(ta->name, tb->name);
}

esp_err_t sd_storage_purge_trash_until_under(const char *trash_dir,
                                             uint64_t total_bytes,
                                             uint64_t used_bytes,
                                             int max_usage_pct,
                                             size_t *out_deleted)
{
    if (out_deleted) *out_deleted = 0;
    if (!trash_dir || max_usage_pct <= 0 || max_usage_pct >= 100) return ESP_ERR_INVALID_ARG;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;
    if (total_bytes == 0) return ESP_OK;

    /* Trigger purge strictly when usage exceeds max_usage_pct (e.g. > 90%) */
    if (used_bytes * 100ULL <= total_bytes * (uint64_t)max_usage_pct) {
        return ESP_OK;
    }

    DIR *dir = opendir(trash_dir);
    if (!dir) return ESP_OK;

    const size_t max_items = 256;
    trash_item_t *items = (trash_item_t *)sd_alloc(max_items * sizeof(trash_item_t));
    if (!items) {
        closedir(dir);
        return ESP_ERR_NO_MEM;
    }

    size_t count = 0;
    struct dirent *ent;
    char full[512];
    while ((ent = readdir(dir)) != NULL && count < max_items) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        int fn = snprintf(full, sizeof(full), "%s/%s", trash_dir, ent->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        trash_item_t *it = &items[count++];
        memset(it, 0, sizeof(*it));
        size_t nlen = strlen(ent->d_name);
        if (nlen >= sizeof(it->name)) nlen = sizeof(it->name) - 1;
        memcpy(it->name, ent->d_name, nlen);
        it->name[nlen] = '\0';
        it->size = (size_t)st.st_size;
        it->mtime = st.st_mtime;
    }
    closedir(dir);

    if (count > 1) {
        qsort(items, count, sizeof(trash_item_t), compare_trash_oldest_first);
    }

    size_t deleted = 0;
    for (size_t i = 0; i < count; i++) {
        if (used_bytes * 100ULL <= total_bytes * (uint64_t)max_usage_pct) {
            break;
        }
        int fn = snprintf(full, sizeof(full), "%s/%s", trash_dir, items[i].name);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        if (unlink(full) == 0) {
            uint64_t freed = (uint64_t)items[i].size;
            used_bytes = (used_bytes > freed) ? (used_bytes - freed) : 0;
            deleted++;
#ifndef DECK_HOST_TEST
            ESP_LOGI(TAG, "Auto-purged old trash file '%s' (%u bytes)",
                     items[i].name, (unsigned)items[i].size);
#endif
        }
    }

    free(items);
    if (out_deleted) *out_deleted = deleted;
    return ESP_OK;
}

/* ==========================================================================
 * Global Search across /sdcard/notes (filename & content, depth <= 4)
 * ========================================================================== */

static inline uint8_t sd_ascii_lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

static inline bool sd_is_utf8_cont(uint8_t b)
{
    return (b & 0xC0U) == 0x80U;
}

static bool find_ci_mem(const char *hay,
                        size_t hay_len,
                        const char *needle,
                        size_t needle_len,
                        size_t *out_pos)
{
    if (!hay || !needle || needle_len == 0 || needle_len > hay_len) return false;
    bool n_is_cont = sd_is_utf8_cont((uint8_t)needle[0]);
    size_t max_start = hay_len - needle_len;

    for (size_t p = 0; p <= max_start; p++) {
        if (!n_is_cont && sd_is_utf8_cont((uint8_t)hay[p])) continue;
        size_t i = 0;
        for (; i < needle_len; i++) {
            if (sd_ascii_lower((uint8_t)hay[p + i]) != sd_ascii_lower((uint8_t)needle[i])) {
                break;
            }
        }
        if (i == needle_len) {
            if (out_pos) *out_pos = p;
            return true;
        }
    }
    return false;
}

static void build_search_snippet(const char *buf,
                                 size_t buf_len,
                                 size_t match_pos,
                                 char *out,
                                 size_t out_cap)
{
    if (!out || out_cap < 8) return;
    out[0] = '\0';
    if (!buf || buf_len == 0) return;
    if (match_pos > buf_len) match_pos = 0;

    size_t start = match_pos;
    size_t back = 0;
    while (start > 0 && back < 24 && buf[start - 1] != '\n' && buf[start - 1] != '\r') {
        start--;
        back++;
    }
    while (start < buf_len && sd_is_utf8_cont((uint8_t)buf[start])) {
        start++;
    }

    size_t pos = 0;
    if (start > 0 && buf[start - 1] != '\n' && buf[start - 1] != '\r' && out_cap > 4) {
        out[pos++] = '.';
        out[pos++] = '.';
    }

    size_t i = start;
    while (i < buf_len && pos + 5 < out_cap) {
        unsigned char c = (unsigned char)buf[i];
        if (c == '\n' || c == '\r') {
            if (i > match_pos) break;
            out[pos++] = ' ';
            i++;
            continue;
        }
        if (c == '\t') {
            out[pos++] = ' ';
            i++;
            continue;
        }
        size_t clen = 1;
        if (c >= 0xF0) clen = 4;
        else if (c >= 0xE0) clen = 3;
        else if (c >= 0xC0) clen = 2;
        if (i + clen > buf_len) break;
        if (pos + clen + 3 >= out_cap) break;
        memcpy(out + pos, buf + i, clen);
        pos += clen;
        i += clen;
    }

    if (i < buf_len && buf[i] != '\n' && buf[i] != '\r' && pos + 3 < out_cap) {
        out[pos++] = '.';
        out[pos++] = '.';
    }
    out[pos] = '\0';
}

static void global_search_rec(const char *abs_dir,
                              const char *rel_prefix,
                              int depth,
                              const char *query,
                              size_t qlen,
                              sd_search_hit_t *out_hits,
                              size_t max_hits,
                              size_t *io_count)
{
    if (depth > SD_MAX_DIR_DEPTH || *io_count >= max_hits) return;
    DIR *dir = opendir(abs_dir);
    if (!dir) return;

    struct dirent *ent;
    char full[512];
    char rel[512];
    while ((ent = readdir(dir)) != NULL && *io_count < max_hits) {
        if (ent->d_name[0] == '.') continue; /* Skip dotfiles / .trash / .sync / .meta */

        int fn = snprintf(full, sizeof(full), "%s/%s", abs_dir, ent->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0) continue;

        int rn = (rel_prefix && rel_prefix[0])
                     ? snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, ent->d_name)
                     : snprintf(rel, sizeof(rel), "%s", ent->d_name);
        if (rn <= 0 || (size_t)rn >= SD_REL_PATH_MAX) continue;

        if (S_ISDIR(st.st_mode)) {
            if (depth < SD_MAX_DIR_DEPTH) {
                global_search_rec(full, rel, depth + 1, query, qlen,
                                  out_hits, max_hits, io_count);
            }
            continue;
        }

        if (!S_ISREG(st.st_mode)) continue;
        if (!has_ext(ent->d_name, ".md") && !has_ext(ent->d_name, ".txt")) continue;

        bool name_matched = find_ci_mem(ent->d_name, strlen(ent->d_name), query, qlen, NULL);
        char *fbuf = NULL;
        size_t flen = 0;
        bool content_matched = false;
        size_t match_pos = 0;

        if (sd_storage_read_file(full, &fbuf, &flen, 256 * 1024) == ESP_OK && fbuf) {
            content_matched = find_ci_mem(fbuf, flen, query, qlen, &match_pos);
        }

        if (content_matched || name_matched) {
            sd_search_hit_t *hit = &out_hits[(*io_count)++];
            memset(hit, 0, sizeof(*hit));
            memcpy(hit->rel_path, rel, (size_t)rn + 1);
            hit->byte_offset = content_matched ? match_pos : 0;
            hit->name_match = name_matched;
            if (fbuf && flen > 0) {
                build_search_snippet(fbuf, flen, hit->byte_offset,
                                     hit->snippet, sizeof(hit->snippet));
            } else {
                snprintf(hit->snippet, sizeof(hit->snippet), "%s", "(filename match)");
            }
        }
        free(fbuf);
    }
    closedir(dir);
}

esp_err_t sd_storage_global_search(const char *root_dir,
                                   const char *query,
                                   sd_search_hit_t *out_hits,
                                   size_t max_hits,
                                   size_t *out_count)
{
    if (!root_dir || !query || query[0] == '\0' || !out_hits || !out_count || max_hits == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    if (!sd_is_ready()) return ESP_ERR_INVALID_STATE;

    size_t count = 0;
    global_search_rec(root_dir, "", 0, query, strlen(query), out_hits, max_hits, &count);
    *out_count = count;
    return ESP_OK;
}

/* ==========================================================================
 * ESP-IDF SDSPI Hardware Mount
 * ========================================================================== */
#ifndef DECK_HOST_TEST

esp_err_t sd_storage_init(void)
{
    if (s_sd_card != NULL) return ESP_OK;

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = SDSPI_MOSI_GPIO,
        .miso_io_num = SDSPI_MISO_GPIO,
        .sclk_io_num = SDSPI_CLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };

    esp_err_t ret = spi_bus_initialize(SDSPI_HOST_ID, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret == ESP_OK) {
        s_spi_initialized = true;
    } else if (ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "SPI3 init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SDSPI_HOST_ID;

    sdspi_device_config_t dev_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev_cfg.gpio_cs = SDSPI_CS_DAT3_GPIO;
    dev_cfg.host_id = SDSPI_HOST_ID;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };

    ret = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &dev_cfg, &mount_cfg, &s_sd_card);
    if (ret != ESP_OK) {
        s_sd_card = NULL;
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "SD card mounted at %s", SD_MOUNT_POINT);
    sd_storage_ensure_dir(SD_NOTES_DIR);
    sd_storage_ensure_dir(SD_SYNC_DIR);
    sd_storage_ensure_dir(SD_HISTORY_DIR);
    sd_storage_ensure_dir(SD_META_DIR);
    sd_storage_ensure_dir(SD_TRASH_DIR);
    return ESP_OK;
}

void sd_storage_deinit(void)
{
    if (s_sd_card != NULL) {
        esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_sd_card);
        s_sd_card = NULL;
    }
    if (s_spi_initialized) {
        spi_bus_free(SDSPI_HOST_ID);
        s_spi_initialized = false;
    }
    ESP_LOGI(TAG, "SD card unmounted and SPI3 freed.");
}

bool sd_storage_is_mounted(void)
{
    return s_sd_card != NULL;
}

esp_err_t sd_storage_get_usage(uint64_t *out_total_bytes, uint64_t *out_used_bytes)
{
    if (!out_total_bytes || !out_used_bytes) return ESP_ERR_INVALID_ARG;
    *out_total_bytes = 0;
    *out_used_bytes = 0;
    if (!s_sd_card) return ESP_ERR_INVALID_STATE;

    uint64_t total = 0;
    uint64_t free_b = 0;
    esp_err_t err = esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_b);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_vfs_fat_info failed: %s", esp_err_to_name(err));
        return err;
    }
    *out_total_bytes = total;
    *out_used_bytes = (total >= free_b) ? (total - free_b) : 0;
    return ESP_OK;
}

esp_err_t sd_storage_auto_purge_trash_if_needed(size_t *out_deleted)
{
    if (out_deleted) *out_deleted = 0;
    uint64_t total = 0, used = 0;
    esp_err_t err = sd_storage_get_usage(&total, &used);
    if (err != ESP_OK || total == 0) return err;
    return sd_storage_purge_trash_until_under(SD_TRASH_DIR, total, used,
                                              SD_TRASH_AUTO_PURGE_PCT, out_deleted);
}

#endif /* !DECK_HOST_TEST */
