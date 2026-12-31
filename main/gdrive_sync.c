#include "gdrive_sync.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"

#ifndef DECK_HOST_TEST
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "esp_log.h"
#include "google_auth.h"
#include "google_client.h"
#include "sd_storage.h"
#include "wifi_portal.h"
static const char *TAG = "GDRIVE_SYNC";
#define GDRIVE_API_FILES        "https://www.googleapis.com/drive/v3/files"
#define GDRIVE_UPLOAD_FILES     "https://www.googleapis.com/upload/drive/v3/files"
#define GDRIVE_FOLDER_MIME      "application/vnd.google-apps.folder"
#define GDRIVE_HTTP_TIMEOUT_MS  30000
static void *gd_alloc(size_t sz) { return google_psram_malloc(sz); }
static void *gd_realloc(void *p, size_t sz) { return google_psram_realloc(p, sz); }
#else
static void *gd_alloc(size_t sz) { return malloc(sz); }
static void *gd_realloc(void *p, size_t sz) { return realloc(p, sz); }
#endif

/* ==========================================================================
 * Compact Self-Contained RFC 1321 MD5 (matches Google Drive md5Checksum)
 * ========================================================================== */

static const uint32_t MD5_K[64] = {
    0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
    0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
    0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
    0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
    0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
    0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
    0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
    0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
    0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
    0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
    0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
    0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
    0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
    0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
    0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
    0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U
};

static const uint8_t MD5_S[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
};

static inline uint32_t md5_rotl(uint32_t x, uint8_t c)
{
    return (x << c) | (x >> (32U - c));
}

static void md5_transform(uint32_t st[4], const uint8_t block[64])
{
    uint32_t m[16];
    for (int i = 0; i < 16; i++) {
        m[i] = ((uint32_t)block[i * 4 + 0]) |
               ((uint32_t)block[i * 4 + 1] << 8) |
               ((uint32_t)block[i * 4 + 2] << 16) |
               ((uint32_t)block[i * 4 + 3] << 24);
    }

    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f = 0;
        int g = 0;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | (~d));
            g = (7 * i) % 16;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + md5_rotl(a + f + MD5_K[i] + m[g], MD5_S[i]);
        a = tmp;
    }

    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
}

void gdrive_md5_hex(const void *data, size_t len, char out_hex[GDRIVE_MD5_HEX_LEN])
{
    if (!out_hex) return;
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t st[4] = {0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U};

    size_t off = 0;
    while (len - off >= 64) {
        md5_transform(st, bytes + off);
        off += 64;
    }

    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - off;
    if (rem > 0 && bytes) memcpy(tail, bytes + off, rem);
    tail[rem] = 0x80U;

    size_t padded_len = (rem < 56) ? 64 : 128;
    uint64_t bit_len = (uint64_t)len * 8ULL;
    for (int i = 0; i < 8; i++) {
        tail[padded_len - 8 + i] = (uint8_t)((bit_len >> (8 * i)) & 0xFFU);
    }

    md5_transform(st, tail);
    if (padded_len == 128) {
        md5_transform(st, tail + 64);
    }

    uint8_t digest[16];
    for (int i = 0; i < 4; i++) {
        digest[i * 4 + 0] = (uint8_t)(st[i] & 0xFFU);
        digest[i * 4 + 1] = (uint8_t)((st[i] >> 8) & 0xFFU);
        digest[i * 4 + 2] = (uint8_t)((st[i] >> 16) & 0xFFU);
        digest[i * 4 + 3] = (uint8_t)((st[i] >> 24) & 0xFFU);
    }

    static const char HEX[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        out_hex[i * 2 + 0] = HEX[(digest[i] >> 4) & 0x0FU];
        out_hex[i * 2 + 1] = HEX[digest[i] & 0x0FU];
    }
    out_hex[32] = '\0';
}

/* ==========================================================================
 * Pure 3-Way Sync Logic & Helpers
 * ========================================================================== */

static bool md5_eq(const char *a, const char *b)
{
    if (!a || !b || a[0] == '\0' || b[0] == '\0') return false;
    return strcasecmp(a, b) == 0;
}

gdrive_sync_action_t gdrive_sync_decide(bool local_exists, const char *local_md5,
                                        bool remote_exists, const char *remote_md5,
                                        bool base_exists, const char *base_md5)
{
    if (!local_exists && !remote_exists) {
        return GDRIVE_ACT_PRUNE_STATE;
    }

    if (local_exists && remote_exists) {
        if (md5_eq(local_md5, remote_md5)) {
            return GDRIVE_ACT_RECORD_ONLY;
        }
        bool local_unchanged = base_exists && md5_eq(local_md5, base_md5);
        bool remote_unchanged = base_exists && md5_eq(remote_md5, base_md5);
        if (local_unchanged && !remote_unchanged) {
            return GDRIVE_ACT_DOWNLOAD_UPDATE;
        }
        if (remote_unchanged && !local_unchanged) {
            return GDRIVE_ACT_UPLOAD_UPDATE;
        }
        /* Both modified since baseline, or both created independently without baseline */
        return GDRIVE_ACT_CONFLICT;
    }

    if (local_exists && !remote_exists) {
        if (!base_exists) {
            return GDRIVE_ACT_UPLOAD_NEW;
        }
        if (md5_eq(local_md5, base_md5)) {
            return GDRIVE_ACT_DELETE_LOCAL;
        }
        /* Local was edited after remote deletion -> preserve local work by re-uploading */
        return GDRIVE_ACT_UPLOAD_NEW;
    }

    /* !local_exists && remote_exists */
    if (!base_exists) {
        return GDRIVE_ACT_DOWNLOAD_NEW;
    }
    if (md5_eq(remote_md5, base_md5)) {
        return GDRIVE_ACT_TRASH_REMOTE;
    }
    /* Remote was edited after local deletion -> restore remote version */
    return GDRIVE_ACT_DOWNLOAD_NEW;
}

bool gdrive_make_conflict_name(const char *rel_path,
                               const char *timestamp_str,
                               char *out_path,
                               size_t out_cap)
{
    if (!rel_path || !timestamp_str || !out_path || out_cap < 16) return false;

    const char *slash = strrchr(rel_path, '/');
    const char *base = slash ? (slash + 1) : rel_path;
    const char *dot = strrchr(base, '.');

    int written = 0;
    if (dot && dot > base) {
        size_t prefix_len = (size_t)(dot - rel_path);
        written = snprintf(out_path, out_cap, "%.*s.conflict-%s%s",
                           (int)prefix_len, rel_path, timestamp_str, dot);
    } else {
        written = snprintf(out_path, out_cap, "%s.conflict-%s", rel_path, timestamp_str);
    }
    return (written > 0 && (size_t)written < out_cap);
}

static bool is_drive_id_char(char c)
{
    return isalnum((unsigned char)c) || c == '-' || c == '_';
}

bool gdrive_parse_folder_spec(const char *input, char *out_value, size_t out_cap)
{
    if (!out_value || out_cap == 0) return false;
    out_value[0] = '\0';

    if (!input) {
        strncpy(out_value, GDRIVE_DEFAULT_FOLDER, out_cap - 1);
        out_value[out_cap - 1] = '\0';
        return false;
    }

    /* Trim leading/trailing whitespace */
    while (*input && isspace((unsigned char)*input)) input++;
    size_t len = strlen(input);
    while (len > 0 && isspace((unsigned char)input[len - 1])) len--;

    if (len == 0) {
        strncpy(out_value, GDRIVE_DEFAULT_FOLDER, out_cap - 1);
        out_value[out_cap - 1] = '\0';
        return false;
    }

    /* 1. Full Google Drive folder URL: .../folders/<ID>[?...] */
    const char *folders_tag = strstr(input, "/folders/");
    if (folders_tag && (size_t)(folders_tag - input) < len) {
        const char *id_start = folders_tag + strlen("/folders/");
        const char *end = input + len;
        size_t i = 0;
        while (id_start < end && is_drive_id_char(*id_start) && i + 1 < out_cap) {
            out_value[i++] = *id_start++;
        }
        out_value[i] = '\0';
        if (i >= 10) return true;
    }

    /* Copy trimmed value */
    size_t copy_n = (len < out_cap - 1) ? len : (out_cap - 1);
    memcpy(out_value, input, copy_n);
    out_value[copy_n] = '\0';

    /* 2. Heuristic for raw Drive Folder ID (usually 25-44 chars of [A-Za-z0-9_-], mixed case/digits) */
    if (copy_n >= 16 && copy_n <= 64) {
        bool all_id_chars = true;
        bool has_digit = false;
        for (size_t i = 0; i < copy_n; i++) {
            if (!is_drive_id_char(out_value[i])) {
                all_id_chars = false;
                break;
            }
            if (isdigit((unsigned char)out_value[i])) has_digit = true;
        }
        if (all_id_chars && has_digit) {
            return true;
        }
    }

    return false;
}

size_t gdrive_url_encode(const char *src, char *dst, size_t dst_cap)
{
    if (!src || !dst || dst_cap == 0) return 0;
    static const char HEX[] = "0123456789ABCDEF";
    size_t out = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            if (out + 1 >= dst_cap) break;
            dst[out++] = (char)c;
        } else {
            if (out + 3 >= dst_cap) break;
            dst[out++] = '%';
            dst[out++] = HEX[(c >> 4) & 0x0FU];
            dst[out++] = HEX[c & 0x0FU];
        }
    }
    dst[out] = '\0';
    return out;
}

char *gdrive_build_multipart_body(const char *filename,
                                  const char *parent_folder_id,
                                  const char *mime_type,
                                  const void *content,
                                  size_t content_len,
                                  size_t *out_total_len)
{
    if (!filename || !parent_folder_id || !out_total_len) return NULL;
    *out_total_len = 0;

    cJSON *meta = cJSON_CreateObject();
    if (!meta) return NULL;
    cJSON_AddStringToObject(meta, "name", filename);
    cJSON *parents = cJSON_CreateArray();
    cJSON_AddItemToArray(parents, cJSON_CreateString(parent_folder_id));
    cJSON_AddItemToObject(meta, "parents", parents);
    char *meta_json = cJSON_PrintUnformatted(meta);
    cJSON_Delete(meta);
    if (!meta_json) return NULL;

    const char *ct = (mime_type && mime_type[0]) ? mime_type : "text/plain; charset=utf-8";
    size_t meta_len = strlen(meta_json);
    size_t header_est = 256 + meta_len + strlen(ct) + 64;
    char *body = (char *)gd_alloc(header_est + content_len + 64);
    if (!body) {
        free(meta_json);
        return NULL;
    }

    int h1 = snprintf(body, header_est,
                      "--%s\r\n"
                      "Content-Type: application/json; charset=UTF-8\r\n\r\n"
                      "%s\r\n"
                      "--%s\r\n"
                      "Content-Type: %s\r\n\r\n",
                      GDRIVE_MULTIPART_BOUNDARY,
                      meta_json,
                      GDRIVE_MULTIPART_BOUNDARY,
                      ct);
    free(meta_json);
    if (h1 <= 0) {
        free(body);
        return NULL;
    }

    size_t pos = (size_t)h1;
    if (content && content_len > 0) {
        memcpy(body + pos, content, content_len);
        pos += content_len;
    }
    int tail = snprintf(body + pos, 64, "\r\n--%s--", GDRIVE_MULTIPART_BOUNDARY);
    if (tail <= 0) {
        free(body);
        return NULL;
    }
    pos += (size_t)tail;
    body[pos] = '\0';
    *out_total_len = pos;
    return body;
}

/* ==========================================================================
 * Baseline Sync State JSON Persistence
 * ========================================================================== */

void gdrive_state_init(gdrive_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
}

void gdrive_state_free(gdrive_state_t *st)
{
    if (!st) return;
    free(st->entries);
    memset(st, 0, sizeof(*st));
}

const gdrive_state_entry_t *gdrive_state_find(const gdrive_state_t *st, const char *rel_path)
{
    if (!st || !rel_path) return NULL;
    for (size_t i = 0; i < st->count; i++) {
        if (strcmp(st->entries[i].path, rel_path) == 0) {
            return &st->entries[i];
        }
    }
    return NULL;
}

bool gdrive_state_upsert(gdrive_state_t *st, const gdrive_state_entry_t *entry)
{
    if (!st || !entry || entry->path[0] == '\0') return false;
    for (size_t i = 0; i < st->count; i++) {
        if (strcmp(st->entries[i].path, entry->path) == 0) {
            st->entries[i] = *entry;
            return true;
        }
    }
    if (st->count >= st->cap) {
        size_t ncap = (st->cap == 0) ? 32 : (st->cap * 2);
        gdrive_state_entry_t *ne = (gdrive_state_entry_t *)gd_realloc(
            st->entries, ncap * sizeof(gdrive_state_entry_t));
        if (!ne) return false;
        st->entries = ne;
        st->cap = ncap;
    }
    st->entries[st->count++] = *entry;
    return true;
}

esp_err_t gdrive_state_parse_json(const char *json_str, gdrive_state_t *out_state)
{
    if (!json_str || !out_state) return ESP_ERR_INVALID_ARG;
    gdrive_state_free(out_state);

    cJSON *root = cJSON_Parse(json_str);
    if (!root) return ESP_ERR_INVALID_RESPONSE;

    cJSON *fid = cJSON_GetObjectItem(root, "folder_id");
    if (fid && cJSON_IsString(fid) && fid->valuestring) {
        strncpy(out_state->folder_id, fid->valuestring, sizeof(out_state->folder_id) - 1);
    }

    cJSON *files = cJSON_GetObjectItem(root, "files");
    if (files && cJSON_IsArray(files)) {
        int n = cJSON_GetArraySize(files);
        for (int i = 0; i < n && i < GDRIVE_MAX_SYNC_FILES; i++) {
            cJSON *item = cJSON_GetArrayItem(files, i);
            if (!item || !cJSON_IsObject(item)) continue;
            cJSON *p = cJSON_GetObjectItem(item, "path");
            cJSON *id = cJSON_GetObjectItem(item, "id");
            cJSON *md5 = cJSON_GetObjectItem(item, "md5");
            cJSON *mt = cJSON_GetObjectItem(item, "modifiedTime");
            if (!p || !cJSON_IsString(p) || !p->valuestring || p->valuestring[0] == '\0') continue;

            gdrive_state_entry_t e;
            memset(&e, 0, sizeof(e));
            strncpy(e.path, p->valuestring, sizeof(e.path) - 1);
            if (id && cJSON_IsString(id) && id->valuestring) {
                strncpy(e.id, id->valuestring, sizeof(e.id) - 1);
            }
            if (md5 && cJSON_IsString(md5) && md5->valuestring) {
                strncpy(e.md5, md5->valuestring, sizeof(e.md5) - 1);
            }
            if (mt && cJSON_IsString(mt) && mt->valuestring) {
                strncpy(e.modified_time, mt->valuestring, sizeof(e.modified_time) - 1);
            }
            gdrive_state_upsert(out_state, &e);
        }
    }

    cJSON_Delete(root);
    return ESP_OK;
}

char *gdrive_state_serialize_json(const gdrive_state_t *st)
{
    if (!st) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddStringToObject(root, "folder_id", st->folder_id);
    cJSON *files = cJSON_CreateArray();
    for (size_t i = 0; i < st->count; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "path", st->entries[i].path);
        cJSON_AddStringToObject(item, "id", st->entries[i].id);
        cJSON_AddStringToObject(item, "md5", st->entries[i].md5);
        if (st->entries[i].modified_time[0]) {
            cJSON_AddStringToObject(item, "modifiedTime", st->entries[i].modified_time);
        }
        cJSON_AddItemToArray(files, item);
    }
    cJSON_AddItemToObject(root, "files", files);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/* ==========================================================================
 * ESP-IDF Google Drive API v3 Runtime Sync Implementation
 * ========================================================================== */
#ifndef DECK_HOST_TEST

typedef struct {
    char rel_path[GDRIVE_PATH_MAX];
    char md5[GDRIVE_MD5_HEX_LEN];
    size_t size;
} local_file_t;

typedef struct {
    char rel_path[GDRIVE_PATH_MAX];
    char id[GDRIVE_ID_MAX];
    char parent_id[GDRIVE_ID_MAX];
    char md5[GDRIVE_MD5_HEX_LEN];
    char modified_time[GDRIVE_MTIME_MAX];
} remote_file_t;

typedef struct {
    char rel_dir[GDRIVE_PATH_MAX];
    char id[GDRIVE_ID_MAX];
} remote_dir_t;

typedef struct {
    local_file_t *locals;
    size_t local_count;
    remote_file_t *remotes;
    size_t remote_count;
    remote_dir_t *rdirs;
    size_t rdir_count;
    char root_folder_id[GDRIVE_ID_MAX];
} sync_ctx_t;

static bool is_syncable_ext(const char *name)
{
    if (!name || name[0] == '.') return false;
    size_t n = strlen(name);
    if (n > 3 && strcasecmp(name + n - 3, ".md") == 0) return true;
    if (n > 4 && strcasecmp(name + n - 4, ".txt") == 0) return true;
    return false;
}

static const char *mime_for_path(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    if (n > 3 && strcasecmp(path + n - 3, ".md") == 0) {
        return "text/markdown; charset=utf-8";
    }
    return "text/plain; charset=utf-8";
}

static void escape_drive_query_literal(const char *in, char *out, size_t cap)
{
    size_t p = 0;
    for (const char *s = in; *s && p + 2 < cap; s++) {
        if (*s == '\'' || *s == '\\') {
            out[p++] = '\\';
        }
        out[p++] = *s;
    }
    out[p] = '\0';
}

static void emit_progress(gdrive_sync_progress_cb_t cb, void *ctx, const char *msg)
{
    if (cb && msg) cb(msg, ctx);
}

static esp_err_t ensure_local_parent_dirs(const char *rel_path)
{
    char cur[320];
    snprintf(cur, sizeof(cur), "%s", SD_NOTES_DIR);

    const char *p = rel_path;
    const char *slash;
    while ((slash = strchr(p, '/')) != NULL) {
        size_t seg_len = (size_t)(slash - p);
        if (seg_len > 0) {
            size_t clen = strlen(cur);
            if (clen + 1 + seg_len >= sizeof(cur)) return ESP_ERR_INVALID_ARG;
            cur[clen] = '/';
            memcpy(cur + clen + 1, p, seg_len);
            cur[clen + 1 + seg_len] = '\0';
            esp_err_t err = sd_storage_ensure_dir(cur);
            if (err != ESP_OK) return err;
        }
        p = slash + 1;
    }
    return ESP_OK;
}

static void scan_local_dir(sync_ctx_t *ctx, const char *abs_dir, const char *rel_prefix, int depth)
{
    if (depth > GDRIVE_MAX_DEPTH || ctx->local_count >= GDRIVE_MAX_SYNC_FILES) return;

    DIR *dir = opendir(abs_dir);
    if (!dir) return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && ctx->local_count < GDRIVE_MAX_SYNC_FILES) {
        if (ent->d_name[0] == '.') continue;

        char full[384];
        snprintf(full, sizeof(full), "%s/%s", abs_dir, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;

        char rel[GDRIVE_PATH_MAX];
        if (rel_prefix && rel_prefix[0]) {
            int n = snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, ent->d_name);
            if (n <= 0 || (size_t)n >= sizeof(rel)) continue;
        } else {
            int n = snprintf(rel, sizeof(rel), "%s", ent->d_name);
            if (n <= 0 || (size_t)n >= sizeof(rel)) continue;
        }

        if (S_ISDIR(st.st_mode)) {
            scan_local_dir(ctx, full, rel, depth + 1);
        } else if (S_ISREG(st.st_mode) && is_syncable_ext(ent->d_name)) {
            if ((size_t)st.st_size > GDRIVE_MAX_FILE_BYTES) {
                ESP_LOGW(TAG, "Skipping oversized local file %s (%ld bytes)", rel, (long)st.st_size);
                continue;
            }
            char *buf = NULL;
            size_t len = 0;
            if (sd_storage_read_file(full, &buf, &len, GDRIVE_MAX_FILE_BYTES) == ESP_OK) {
                local_file_t *lf = &ctx->locals[ctx->local_count++];
                memset(lf, 0, sizeof(*lf));
                strncpy(lf->rel_path, rel, sizeof(lf->rel_path) - 1);
                gdrive_md5_hex(buf, len, lf->md5);
                lf->size = len;
                free(buf);
            }
        }
    }
    closedir(dir);
}

static void record_remote_dir(sync_ctx_t *ctx, const char *rel_dir, const char *id)
{
    if (!rel_dir || !id || ctx->rdir_count >= GDRIVE_MAX_SYNC_DIRS) return;
    for (size_t i = 0; i < ctx->rdir_count; i++) {
        if (strcmp(ctx->rdirs[i].rel_dir, rel_dir) == 0) {
            strncpy(ctx->rdirs[i].id, id, sizeof(ctx->rdirs[i].id) - 1);
            return;
        }
    }
    remote_dir_t *rd = &ctx->rdirs[ctx->rdir_count++];
    memset(rd, 0, sizeof(*rd));
    strncpy(rd->rel_dir, rel_dir, sizeof(rd->rel_dir) - 1);
    strncpy(rd->id, id, sizeof(rd->id) - 1);
}

static const char *find_remote_dir_id(const sync_ctx_t *ctx, const char *rel_dir)
{
    if (!rel_dir || rel_dir[0] == '\0') return ctx->root_folder_id;
    for (size_t i = 0; i < ctx->rdir_count; i++) {
        if (strcmp(ctx->rdirs[i].rel_dir, rel_dir) == 0) {
            return ctx->rdirs[i].id;
        }
    }
    return NULL;
}

static esp_err_t create_remote_folder(const char *name,
                                      const char *parent_id,
                                      char *out_id,
                                      size_t out_cap,
                                      char *out_err,
                                      size_t err_cap)
{
    cJSON *body = cJSON_CreateObject();
    if (!body) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(body, "name", name);
    cJSON_AddStringToObject(body, "mimeType", GDRIVE_FOLDER_MIME);
    if (parent_id && parent_id[0]) {
        cJSON *parents = cJSON_CreateArray();
        cJSON_AddItemToArray(parents, cJSON_CreateString(parent_id));
        cJSON_AddItemToObject(body, "parents", parents);
    }
    char *json_body = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!json_body) return ESP_ERR_NO_MEM;

    cJSON *resp = NULL;
    int status = 0;
    esp_err_t err = google_http_json_auth(HTTP_METHOD_POST,
                                          GDRIVE_API_FILES "?fields=id,name",
                                          json_body, &resp, &status, out_err, err_cap);
    free(json_body);
    if (err != ESP_OK || !resp) return (err != ESP_OK) ? err : ESP_FAIL;

    cJSON *id = cJSON_GetObjectItem(resp, "id");
    if (!id || !cJSON_IsString(id) || !id->valuestring) {
        cJSON_Delete(resp);
        return ESP_ERR_INVALID_RESPONSE;
    }
    strncpy(out_id, id->valuestring, out_cap - 1);
    out_id[out_cap - 1] = '\0';
    cJSON_Delete(resp);
    return ESP_OK;
}

static esp_err_t resolve_root_folder(const char *spec,
                                     char *out_id,
                                     size_t out_cap,
                                     char *out_err,
                                     size_t err_cap)
{
    char parsed[128] = {0};
    bool looks_like_id = gdrive_parse_folder_spec(spec, parsed, sizeof(parsed));

    /* 1. Try direct ID lookup if input looks like a Folder ID or Drive URL */
    if (looks_like_id) {
        char url[256];
        snprintf(url, sizeof(url), "%s/%s?fields=id,name,mimeType,trashed", GDRIVE_API_FILES, parsed);
        cJSON *resp = NULL;
        int status = 0;
        esp_err_t err = google_http_json_auth(HTTP_METHOD_GET, url, NULL, &resp, &status, out_err, err_cap);
        if (err == ESP_OK && resp) {
            cJSON *id = cJSON_GetObjectItem(resp, "id");
            cJSON *mt = cJSON_GetObjectItem(resp, "mimeType");
            cJSON *tr = cJSON_GetObjectItem(resp, "trashed");
            bool valid_folder = id && cJSON_IsString(id) &&
                                mt && cJSON_IsString(mt) &&
                                strcmp(mt->valuestring, GDRIVE_FOLDER_MIME) == 0 &&
                                !(tr && cJSON_IsTrue(tr));
            if (valid_folder) {
                strncpy(out_id, id->valuestring, out_cap - 1);
                out_id[out_cap - 1] = '\0';
                ESP_LOGI(TAG, "Resolved Drive folder by ID: %s", out_id);
                cJSON_Delete(resp);
                return ESP_OK;
            }
            cJSON_Delete(resp);
        }
        /* Clear error if falling back to name search (only when not a URL) */
        if (strstr(spec ? spec : "", "/folders/") != NULL) {
            if (out_err && err_cap > 0 && out_err[0] == '\0') {
                snprintf(out_err, err_cap, "Folder ID not found");
            }
            return ESP_ERR_NOT_FOUND;
        }
        if (out_err && err_cap > 0) out_err[0] = '\0';
    }

    /* 2. Search folder by name in My Drive (heap-allocated scratch to keep task stack lean) */
    typedef struct {
        char esc_name[256];
        char query[384];
        char enc_q[768];
        char url[1280];
    } resolve_scratch_t;

    resolve_scratch_t *sc = (resolve_scratch_t *)gd_alloc(sizeof(*sc));
    if (!sc) return ESP_ERR_NO_MEM;
    memset(sc, 0, sizeof(*sc));

    escape_drive_query_literal(parsed, sc->esc_name, sizeof(sc->esc_name));
    snprintf(sc->query, sizeof(sc->query),
             "mimeType='%s' and name='%s' and trashed=false",
             GDRIVE_FOLDER_MIME, sc->esc_name);
    gdrive_url_encode(sc->query, sc->enc_q, sizeof(sc->enc_q));
    snprintf(sc->url, sizeof(sc->url), "%s?q=%s&fields=files(id,name)&pageSize=10",
             GDRIVE_API_FILES, sc->enc_q);

    cJSON *resp = NULL;
    int status = 0;
    esp_err_t err = google_http_json_auth(HTTP_METHOD_GET, sc->url, NULL, &resp, &status, out_err, err_cap);
    free(sc);
    if (err != ESP_OK || !resp) return (err != ESP_OK) ? err : ESP_FAIL;

    cJSON *files = cJSON_GetObjectItem(resp, "files");
    if (files && cJSON_IsArray(files) && cJSON_GetArraySize(files) > 0) {
        cJSON *f0 = cJSON_GetArrayItem(files, 0);
        cJSON *id = f0 ? cJSON_GetObjectItem(f0, "id") : NULL;
        if (id && cJSON_IsString(id) && id->valuestring) {
            strncpy(out_id, id->valuestring, out_cap - 1);
            out_id[out_cap - 1] = '\0';
            ESP_LOGI(TAG, "Resolved Drive folder '%s' -> %s", parsed, out_id);
            cJSON_Delete(resp);
            return ESP_OK;
        }
    }
    cJSON_Delete(resp);

    /* 3. Not found -> create folder automatically */
    ESP_LOGI(TAG, "Drive folder '%s' not found; creating it...", parsed);
    return create_remote_folder(parsed, NULL, out_id, out_cap, out_err, err_cap);
}

static esp_err_t ensure_remote_parent_folder(sync_ctx_t *ctx,
                                             const char *rel_path,
                                             char *out_parent_id,
                                             size_t out_cap,
                                             char *out_err,
                                             size_t err_cap)
{
    const char *slash = strrchr(rel_path, '/');
    if (!slash) {
        strncpy(out_parent_id, ctx->root_folder_id, out_cap - 1);
        out_parent_id[out_cap - 1] = '\0';
        return ESP_OK;
    }

    char cur_rel[GDRIVE_PATH_MAX] = {0};
    char parent_id[GDRIVE_ID_MAX];
    strncpy(parent_id, ctx->root_folder_id, sizeof(parent_id) - 1);
    parent_id[sizeof(parent_id) - 1] = '\0';

    const char *p = rel_path;
    while (p < slash) {
        const char *next = strchr(p, '/');
        if (!next || next > slash) break;
        size_t seg_len = (size_t)(next - p);
        if (seg_len > 0) {
            char seg[128] = {0};
            size_t cp = (seg_len < sizeof(seg) - 1) ? seg_len : (sizeof(seg) - 1);
            memcpy(seg, p, cp);
            seg[cp] = '\0';

            if (cur_rel[0]) {
                strncat(cur_rel, "/", sizeof(cur_rel) - strlen(cur_rel) - 1);
            }
            strncat(cur_rel, seg, sizeof(cur_rel) - strlen(cur_rel) - 1);

            const char *existing = find_remote_dir_id(ctx, cur_rel);
            if (existing) {
                strncpy(parent_id, existing, sizeof(parent_id) - 1);
                parent_id[sizeof(parent_id) - 1] = '\0';
            } else {
                char new_id[GDRIVE_ID_MAX] = {0};
                esp_err_t err = create_remote_folder(seg, parent_id, new_id, sizeof(new_id), out_err, err_cap);
                if (err != ESP_OK) return err;
                record_remote_dir(ctx, cur_rel, new_id);
                strncpy(parent_id, new_id, sizeof(parent_id) - 1);
                parent_id[sizeof(parent_id) - 1] = '\0';
            }
        }
        p = next + 1;
    }

    strncpy(out_parent_id, parent_id, out_cap - 1);
    out_parent_id[out_cap - 1] = '\0';
    return ESP_OK;
}

static esp_err_t scan_remote_folder(sync_ctx_t *ctx,
                                    const char *folder_id,
                                    const char *rel_prefix,
                                    int depth,
                                    char *out_err,
                                    size_t err_cap)
{
    if (depth > GDRIVE_MAX_DEPTH || ctx->remote_count >= GDRIVE_MAX_SYNC_FILES) return ESP_OK;

    typedef struct {
        char id[GDRIVE_ID_MAX];
        char rel[GDRIVE_PATH_MAX];
    } sub_item_t;
    typedef struct {
        char query[256];
        char enc_q[512];
        char page_token[256];
        char enc_pt[384];
        char url[1280];
        char rel[GDRIVE_PATH_MAX];
    } scan_scratch_t;

    sub_item_t *subs = (sub_item_t *)gd_alloc(32 * sizeof(sub_item_t));
    scan_scratch_t *sc = (scan_scratch_t *)gd_alloc(sizeof(*sc));
    if (!sc) {
        free(subs);
        return ESP_ERR_NO_MEM;
    }
    memset(sc, 0, sizeof(*sc));
    size_t sub_count = 0;

    snprintf(sc->query, sizeof(sc->query), "'%s' in parents and trashed=false", folder_id);
    gdrive_url_encode(sc->query, sc->enc_q, sizeof(sc->enc_q));

    esp_err_t result = ESP_OK;

    for (;;) {
        if (sc->page_token[0]) {
            gdrive_url_encode(sc->page_token, sc->enc_pt, sizeof(sc->enc_pt));
            snprintf(sc->url, sizeof(sc->url),
                     "%s?q=%s&fields=nextPageToken,files(id,name,mimeType,md5Checksum,modifiedTime,size)"
                     "&pageSize=100&pageToken=%s",
                     GDRIVE_API_FILES, sc->enc_q, sc->enc_pt);
        } else {
            snprintf(sc->url, sizeof(sc->url),
                     "%s?q=%s&fields=nextPageToken,files(id,name,mimeType,md5Checksum,modifiedTime,size)"
                     "&pageSize=100",
                     GDRIVE_API_FILES, sc->enc_q);
        }

        cJSON *resp = NULL;
        int status = 0;
        esp_err_t err = google_http_json_auth(HTTP_METHOD_GET, sc->url, NULL, &resp, &status, out_err, err_cap);
        if (err != ESP_OK || !resp) {
            result = (err != ESP_OK) ? err : ESP_FAIL;
            break;
        }

        cJSON *files = cJSON_GetObjectItem(resp, "files");
        if (files && cJSON_IsArray(files)) {
            int n = cJSON_GetArraySize(files);
            for (int i = 0; i < n; i++) {
                cJSON *item = cJSON_GetArrayItem(files, i);
                if (!item) continue;
                cJSON *jid = cJSON_GetObjectItem(item, "id");
                cJSON *jname = cJSON_GetObjectItem(item, "name");
                cJSON *jmime = cJSON_GetObjectItem(item, "mimeType");
                cJSON *jmd5 = cJSON_GetObjectItem(item, "md5Checksum");
                cJSON *jmt = cJSON_GetObjectItem(item, "modifiedTime");
                if (!jid || !cJSON_IsString(jid) || !jname || !cJSON_IsString(jname)) continue;
                if (jname->valuestring[0] == '.') continue;

                if (rel_prefix && rel_prefix[0]) {
                    int rn = snprintf(sc->rel, sizeof(sc->rel), "%s/%s", rel_prefix, jname->valuestring);
                    if (rn <= 0 || (size_t)rn >= sizeof(sc->rel)) continue;
                } else {
                    int rn = snprintf(sc->rel, sizeof(sc->rel), "%s", jname->valuestring);
                    if (rn <= 0 || (size_t)rn >= sizeof(sc->rel)) continue;
                }

                bool is_folder = jmime && cJSON_IsString(jmime) &&
                                 strcmp(jmime->valuestring, GDRIVE_FOLDER_MIME) == 0;
                if (is_folder) {
                    record_remote_dir(ctx, sc->rel, jid->valuestring);
                    if (subs && sub_count < 32 && depth < GDRIVE_MAX_DEPTH) {
                        strncpy(subs[sub_count].id, jid->valuestring, sizeof(subs[sub_count].id) - 1);
                        subs[sub_count].id[sizeof(subs[sub_count].id) - 1] = '\0';
                        strncpy(subs[sub_count].rel, sc->rel, sizeof(subs[sub_count].rel) - 1);
                        subs[sub_count].rel[sizeof(subs[sub_count].rel) - 1] = '\0';
                        sub_count++;
                    }
                    continue;
                }

                if (!is_syncable_ext(jname->valuestring)) continue;
                if (!jmd5 || !cJSON_IsString(jmd5) || !jmd5->valuestring[0]) continue;
                if (ctx->remote_count >= GDRIVE_MAX_SYNC_FILES) continue;

                remote_file_t *rf = &ctx->remotes[ctx->remote_count++];
                memset(rf, 0, sizeof(*rf));
                strncpy(rf->rel_path, sc->rel, sizeof(rf->rel_path) - 1);
                strncpy(rf->id, jid->valuestring, sizeof(rf->id) - 1);
                strncpy(rf->parent_id, folder_id, sizeof(rf->parent_id) - 1);
                strncpy(rf->md5, jmd5->valuestring, sizeof(rf->md5) - 1);
                if (jmt && cJSON_IsString(jmt) && jmt->valuestring) {
                    strncpy(rf->modified_time, jmt->valuestring, sizeof(rf->modified_time) - 1);
                }
            }
        }

        cJSON *npt = cJSON_GetObjectItem(resp, "nextPageToken");
        if (npt && cJSON_IsString(npt) && npt->valuestring && npt->valuestring[0]) {
            strncpy(sc->page_token, npt->valuestring, sizeof(sc->page_token) - 1);
            sc->page_token[sizeof(sc->page_token) - 1] = '\0';
            cJSON_Delete(resp);
        } else {
            cJSON_Delete(resp);
            break;
        }
    }
    free(sc);

    if (result == ESP_OK && subs) {
        for (size_t i = 0; i < sub_count; i++) {
            result = scan_remote_folder(ctx, subs[i].id, subs[i].rel, depth + 1, out_err, err_cap);
            if (result != ESP_OK) break;
        }
    }
    free(subs);
    return result;
}

static esp_err_t upload_new_file(sync_ctx_t *ctx,
                                 const char *rel_path,
                                 const char *content,
                                 size_t content_len,
                                 gdrive_state_entry_t *out_entry,
                                 char *out_err,
                                 size_t err_cap)
{
    char parent_id[GDRIVE_ID_MAX] = {0};
    esp_err_t err = ensure_remote_parent_folder(ctx, rel_path, parent_id, sizeof(parent_id), out_err, err_cap);
    if (err != ESP_OK) return err;

    const char *slash = strrchr(rel_path, '/');
    const char *basename = slash ? (slash + 1) : rel_path;

    size_t mp_len = 0;
    char *mp_body = gdrive_build_multipart_body(basename, parent_id, mime_for_path(rel_path),
                                                content, content_len, &mp_len);
    if (!mp_body) return ESP_ERR_NO_MEM;

    char ct[96];
    snprintf(ct, sizeof(ct), "multipart/related; boundary=%s", GDRIVE_MULTIPART_BOUNDARY);

    char *raw = NULL;
    size_t raw_len = 0;
    int status = 0;
    err = google_http_request_auth_ex(
        HTTP_METHOD_POST,
        GDRIVE_UPLOAD_FILES "?uploadType=multipart&fields=id,md5Checksum,modifiedTime",
        ct, mp_body, mp_len, GDRIVE_HTTP_TIMEOUT_MS,
        &raw, &raw_len, &status, out_err, err_cap);
    free(mp_body);
    if (err != ESP_OK || !raw) {
        free(raw);
        return (err != ESP_OK) ? err : ESP_FAIL;
    }

    cJSON *resp = cJSON_Parse(raw);
    free(raw);
    if (!resp) return ESP_ERR_INVALID_RESPONSE;

    memset(out_entry, 0, sizeof(*out_entry));
    strncpy(out_entry->path, rel_path, sizeof(out_entry->path) - 1);
    cJSON *id = cJSON_GetObjectItem(resp, "id");
    cJSON *md5 = cJSON_GetObjectItem(resp, "md5Checksum");
    cJSON *mt = cJSON_GetObjectItem(resp, "modifiedTime");
    if (id && cJSON_IsString(id)) strncpy(out_entry->id, id->valuestring, sizeof(out_entry->id) - 1);
    if (md5 && cJSON_IsString(md5)) {
        strncpy(out_entry->md5, md5->valuestring, sizeof(out_entry->md5) - 1);
    } else {
        gdrive_md5_hex(content, content_len, out_entry->md5);
    }
    if (mt && cJSON_IsString(mt)) {
        strncpy(out_entry->modified_time, mt->valuestring, sizeof(out_entry->modified_time) - 1);
    }
    cJSON_Delete(resp);
    return (out_entry->id[0] != '\0') ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t upload_update_file(const char *rel_path,
                                    const char *file_id,
                                    const char *content,
                                    size_t content_len,
                                    gdrive_state_entry_t *out_entry,
                                    char *out_err,
                                    size_t err_cap)
{
    char url[256];
    snprintf(url, sizeof(url),
             "%s/%s?uploadType=media&fields=id,md5Checksum,modifiedTime",
             GDRIVE_UPLOAD_FILES, file_id);

    char *raw = NULL;
    size_t raw_len = 0;
    int status = 0;
    esp_err_t err = google_http_request_auth_ex(
        HTTP_METHOD_PATCH, url, mime_for_path(rel_path),
        content, content_len, GDRIVE_HTTP_TIMEOUT_MS,
        &raw, &raw_len, &status, out_err, err_cap);
    if (err != ESP_OK || !raw) {
        free(raw);
        return (err != ESP_OK) ? err : ESP_FAIL;
    }

    cJSON *resp = cJSON_Parse(raw);
    free(raw);
    if (!resp) return ESP_ERR_INVALID_RESPONSE;

    memset(out_entry, 0, sizeof(*out_entry));
    strncpy(out_entry->path, rel_path, sizeof(out_entry->path) - 1);
    strncpy(out_entry->id, file_id, sizeof(out_entry->id) - 1);
    cJSON *md5 = cJSON_GetObjectItem(resp, "md5Checksum");
    cJSON *mt = cJSON_GetObjectItem(resp, "modifiedTime");
    if (md5 && cJSON_IsString(md5)) {
        strncpy(out_entry->md5, md5->valuestring, sizeof(out_entry->md5) - 1);
    } else {
        gdrive_md5_hex(content, content_len, out_entry->md5);
    }
    if (mt && cJSON_IsString(mt)) {
        strncpy(out_entry->modified_time, mt->valuestring, sizeof(out_entry->modified_time) - 1);
    }
    cJSON_Delete(resp);
    return ESP_OK;
}

static esp_err_t download_remote_file(const remote_file_t *rf, char *out_err, size_t err_cap)
{
    char url[256];
    snprintf(url, sizeof(url), "%s/%s?alt=media", GDRIVE_API_FILES, rf->id);

    char *body = NULL;
    size_t body_len = 0;
    int status = 0;
    esp_err_t err = google_http_request_auth_ex(
        HTTP_METHOD_GET, url, NULL, NULL, 0, GDRIVE_HTTP_TIMEOUT_MS,
        &body, &body_len, &status, out_err, err_cap);
    if (err != ESP_OK) {
        free(body);
        return err;
    }

    err = ensure_local_parent_dirs(rf->rel_path);
    if (err != ESP_OK) {
        free(body);
        return err;
    }

    char full_path[320];
    snprintf(full_path, sizeof(full_path), "%s/%s", SD_NOTES_DIR, rf->rel_path);
    err = sd_storage_write_file_atomic(full_path, body ? body : "", body_len);
    free(body);
    return err;
}

static esp_err_t trash_remote_file(const char *file_id, char *out_err, size_t err_cap)
{
    char url[256];
    snprintf(url, sizeof(url), "%s/%s", GDRIVE_API_FILES, file_id);
    cJSON *resp = NULL;
    int status = 0;
    esp_err_t err = google_http_json_auth(HTTP_METHOD_PATCH, url, "{\"trashed\":true}",
                                          &resp, &status, out_err, err_cap);
    if (resp) cJSON_Delete(resp);
    return err;
}

static const local_file_t *find_local(const sync_ctx_t *ctx, const char *rel_path)
{
    for (size_t i = 0; i < ctx->local_count; i++) {
        if (strcmp(ctx->locals[i].rel_path, rel_path) == 0) return &ctx->locals[i];
    }
    return NULL;
}

static const remote_file_t *find_remote(const sync_ctx_t *ctx, const char *rel_path)
{
    for (size_t i = 0; i < ctx->remote_count; i++) {
        if (strcmp(ctx->remotes[i].rel_path, rel_path) == 0) return &ctx->remotes[i];
    }
    return NULL;
}

static void add_unique_path(char (*paths)[GDRIVE_PATH_MAX], size_t *count, size_t cap, const char *p)
{
    if (!p || !p[0] || *count >= cap) return;
    for (size_t i = 0; i < *count; i++) {
        if (strcmp(paths[i], p) == 0) return;
    }
    strncpy(paths[*count], p, GDRIVE_PATH_MAX - 1);
    paths[*count][GDRIVE_PATH_MAX - 1] = '\0';
    (*count)++;
}

static void format_conflict_timestamp(char *out, size_t cap)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (now >= 1700000000) {
        snprintf(out, cap, "%04d%02d%02d-%02d%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    } else {
        snprintf(out, cap, "local");
    }
}

esp_err_t gdrive_sync_run(const char *active_rel_path,
                          gdrive_sync_progress_cb_t progress_cb,
                          void *cb_ctx,
                          gdrive_sync_stats_t *out_stats,
                          char *out_err,
                          size_t err_cap)
{
    gdrive_sync_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    if (out_err && err_cap > 0) out_err[0] = '\0';

    if (!sd_storage_is_mounted()) {
        if (out_err && err_cap > 0) snprintf(out_err, err_cap, "SD not mounted");
        return ESP_ERR_INVALID_STATE;
    }
    if (!has_google_token_json()) {
        if (out_err && err_cap > 0) snprintf(out_err, err_cap, "Google OAuth not set");
        return ESP_ERR_INVALID_STATE;
    }

    /* 1. Resolve target Drive folder */
    emit_progress(progress_cb, cb_ctx, "Drive: Checking folder...");
    char folder_spec[128] = {0};
    get_gdrive_folder(folder_spec, sizeof(folder_spec));

    sync_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.locals = (local_file_t *)gd_alloc(GDRIVE_MAX_SYNC_FILES * sizeof(local_file_t));
    ctx.remotes = (remote_file_t *)gd_alloc(GDRIVE_MAX_SYNC_FILES * sizeof(remote_file_t));
    ctx.rdirs = (remote_dir_t *)gd_alloc(GDRIVE_MAX_SYNC_DIRS * sizeof(remote_dir_t));
    char (*all_paths)[GDRIVE_PATH_MAX] =
        (char (*)[GDRIVE_PATH_MAX])gd_alloc(GDRIVE_MAX_SYNC_FILES * 2 * GDRIVE_PATH_MAX);
    if (!ctx.locals || !ctx.remotes || !ctx.rdirs || !all_paths) {
        free(ctx.locals); free(ctx.remotes); free(ctx.rdirs); free(all_paths);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = resolve_root_folder(folder_spec, ctx.root_folder_id,
                                        sizeof(ctx.root_folder_id), out_err, err_cap);
    if (err != ESP_OK) {
        free(ctx.locals); free(ctx.remotes); free(ctx.rdirs); free(all_paths);
        return err;
    }
    strncpy(stats.resolved_folder_id, ctx.root_folder_id, sizeof(stats.resolved_folder_id) - 1);

    /* 2. Load previous baseline state */
    gdrive_state_t prev_state, next_state;
    gdrive_state_init(&prev_state);
    gdrive_state_init(&next_state);
    strncpy(next_state.folder_id, ctx.root_folder_id, sizeof(next_state.folder_id) - 1);

    char *state_raw = NULL;
    size_t state_len = 0;
    if (sd_storage_read_file(GDRIVE_SYNC_STATE_PATH, &state_raw, &state_len, 256 * 1024) == ESP_OK && state_raw) {
        gdrive_state_parse_json(state_raw, &prev_state);
        free(state_raw);
        /* Safety: if target folder changed, reset baseline so we never misclassify files as deleted */
        if (prev_state.folder_id[0] != '\0' && strcmp(prev_state.folder_id, ctx.root_folder_id) != 0) {
            ESP_LOGW(TAG, "Drive folder changed (%s -> %s); resetting sync baseline.",
                     prev_state.folder_id, ctx.root_folder_id);
            gdrive_state_free(&prev_state);
        }
    }

    /* 3. Scan local SD & remote Drive */
    emit_progress(progress_cb, cb_ctx, "Drive: Scanning local...");
    scan_local_dir(&ctx, SD_NOTES_DIR, "", 0);

    emit_progress(progress_cb, cb_ctx, "Drive: Listing remote...");
    err = scan_remote_folder(&ctx, ctx.root_folder_id, "", 0, out_err, err_cap);
    if (err != ESP_OK) {
        gdrive_state_free(&prev_state);
        gdrive_state_free(&next_state);
        free(ctx.locals); free(ctx.remotes); free(ctx.rdirs); free(all_paths);
        return err;
    }

    ESP_LOGI(TAG, "Sync scan complete: local=%u remote=%u baseline=%u",
             (unsigned)ctx.local_count, (unsigned)ctx.remote_count, (unsigned)prev_state.count);

    /* 4. Union of all paths */
    size_t total_paths = 0;
    const size_t max_paths = GDRIVE_MAX_SYNC_FILES * 2;
    for (size_t i = 0; i < ctx.local_count; i++) add_unique_path(all_paths, &total_paths, max_paths, ctx.locals[i].rel_path);
    for (size_t i = 0; i < ctx.remote_count; i++) add_unique_path(all_paths, &total_paths, max_paths, ctx.remotes[i].rel_path);
    for (size_t i = 0; i < prev_state.count; i++) add_unique_path(all_paths, &total_paths, max_paths, prev_state.entries[i].path);

    /* 5. Execute 3-way sync actions */
    for (size_t i = 0; i < total_paths; i++) {
        const char *rel = all_paths[i];
        const local_file_t *lf = find_local(&ctx, rel);
        const remote_file_t *rf = find_remote(&ctx, rel);
        const gdrive_state_entry_t *bf = gdrive_state_find(&prev_state, rel);

        gdrive_sync_action_t act = gdrive_sync_decide(
            lf != NULL, lf ? lf->md5 : NULL,
            rf != NULL, rf ? rf->md5 : NULL,
            bf != NULL, bf ? bf->md5 : NULL);

        char full_local[320];
        snprintf(full_local, sizeof(full_local), "%s/%s", SD_NOTES_DIR, rel);
        char step_msg[96];
        char item_err[64] = {0};

        switch (act) {
            case GDRIVE_ACT_RECORD_ONLY: {
                gdrive_state_entry_t e;
                memset(&e, 0, sizeof(e));
                strncpy(e.path, rel, sizeof(e.path) - 1);
                strncpy(e.id, rf->id, sizeof(e.id) - 1);
                strncpy(e.md5, rf->md5, sizeof(e.md5) - 1);
                strncpy(e.modified_time, rf->modified_time, sizeof(e.modified_time) - 1);
                gdrive_state_upsert(&next_state, &e);
                stats.unchanged++;
                break;
            }
            case GDRIVE_ACT_PRUNE_STATE:
                break;

            case GDRIVE_ACT_UPLOAD_NEW: {
                snprintf(step_msg, sizeof(step_msg), "Drive ↑New (%u/%u)", (unsigned)(i + 1), (unsigned)total_paths);
                emit_progress(progress_cb, cb_ctx, step_msg);
                char *buf = NULL;
                size_t len = 0;
                if (sd_storage_read_file(full_local, &buf, &len, GDRIVE_MAX_FILE_BYTES) == ESP_OK) {
                    gdrive_state_entry_t ne;
                    if (upload_new_file(&ctx, rel, buf, len, &ne, item_err, sizeof(item_err)) == ESP_OK) {
                        gdrive_state_upsert(&next_state, &ne);
                        stats.uploaded++;
                    } else {
                        ESP_LOGE(TAG, "Upload new failed (%s): %s", rel, item_err);
                        if (bf) gdrive_state_upsert(&next_state, bf);
                        stats.errors++;
                    }
                    free(buf);
                } else {
                    stats.errors++;
                }
                break;
            }

            case GDRIVE_ACT_UPLOAD_UPDATE: {
                snprintf(step_msg, sizeof(step_msg), "Drive ↑Upd (%u/%u)", (unsigned)(i + 1), (unsigned)total_paths);
                emit_progress(progress_cb, cb_ctx, step_msg);
                char *buf = NULL;
                size_t len = 0;
                if (sd_storage_read_file(full_local, &buf, &len, GDRIVE_MAX_FILE_BYTES) == ESP_OK) {
                    gdrive_state_entry_t ne;
                    if (upload_update_file(rel, rf->id, buf, len, &ne, item_err, sizeof(item_err)) == ESP_OK) {
                        gdrive_state_upsert(&next_state, &ne);
                        stats.uploaded++;
                    } else {
                        ESP_LOGE(TAG, "Upload update failed (%s): %s", rel, item_err);
                        if (bf) gdrive_state_upsert(&next_state, bf);
                        stats.errors++;
                    }
                    free(buf);
                } else {
                    stats.errors++;
                }
                break;
            }

            case GDRIVE_ACT_DOWNLOAD_NEW:
            case GDRIVE_ACT_DOWNLOAD_UPDATE: {
                snprintf(step_msg, sizeof(step_msg), "Drive ↓Get (%u/%u)", (unsigned)(i + 1), (unsigned)total_paths);
                emit_progress(progress_cb, cb_ctx, step_msg);
                if (download_remote_file(rf, item_err, sizeof(item_err)) == ESP_OK) {
                    gdrive_state_entry_t ne;
                    memset(&ne, 0, sizeof(ne));
                    strncpy(ne.path, rel, sizeof(ne.path) - 1);
                    strncpy(ne.id, rf->id, sizeof(ne.id) - 1);
                    strncpy(ne.md5, rf->md5, sizeof(ne.md5) - 1);
                    strncpy(ne.modified_time, rf->modified_time, sizeof(ne.modified_time) - 1);
                    gdrive_state_upsert(&next_state, &ne);
                    stats.downloaded++;
                    if (active_rel_path && strcmp(active_rel_path, rel) == 0) {
                        stats.current_file_updated = true;
                    }
                } else {
                    ESP_LOGE(TAG, "Download failed (%s): %s", rel, item_err);
                    if (bf) gdrive_state_upsert(&next_state, bf);
                    stats.errors++;
                }
                break;
            }

            case GDRIVE_ACT_DELETE_LOCAL: {
                /* Backup into /.history before deleting local copy */
                char *buf = NULL;
                size_t len = 0;
                if (sd_storage_read_file(full_local, &buf, &len, GDRIVE_MAX_FILE_BYTES) == ESP_OK && buf) {
                    const char *base = strrchr(rel, '/');
                    char bak[320];
                    snprintf(bak, sizeof(bak), "%s/%s.remote_del.bak", SD_HISTORY_DIR, base ? base + 1 : rel);
                    sd_storage_write_file_atomic(bak, buf, len);
                    free(buf);
                }
                if (unlink(full_local) == 0) {
                    stats.deleted_local++;
                    if (active_rel_path && strcmp(active_rel_path, rel) == 0) {
                        stats.current_file_updated = true;
                    }
                } else {
                    if (bf) gdrive_state_upsert(&next_state, bf);
                    stats.errors++;
                }
                break;
            }

            case GDRIVE_ACT_TRASH_REMOTE: {
                snprintf(step_msg, sizeof(step_msg), "Drive Trash (%u/%u)", (unsigned)(i + 1), (unsigned)total_paths);
                emit_progress(progress_cb, cb_ctx, step_msg);
                if (trash_remote_file(rf->id, item_err, sizeof(item_err)) == ESP_OK) {
                    stats.trashed_remote++;
                } else {
                    ESP_LOGE(TAG, "Trash remote failed (%s): %s", rel, item_err);
                    if (bf) gdrive_state_upsert(&next_state, bf);
                    stats.errors++;
                }
                break;
            }

            case GDRIVE_ACT_CONFLICT: {
                snprintf(step_msg, sizeof(step_msg), "Drive Conflict (%u/%u)", (unsigned)(i + 1), (unsigned)total_paths);
                emit_progress(progress_cb, cb_ctx, step_msg);

                char ts[24];
                format_conflict_timestamp(ts, sizeof(ts));
                char conflict_rel[GDRIVE_PATH_MAX];
                if (!gdrive_make_conflict_name(rel, ts, conflict_rel, sizeof(conflict_rel))) {
                    stats.errors++;
                    break;
                }

                /* 1. Preserve local file as conflict copy on SD and upload to Drive */
                char *local_buf = NULL;
                size_t local_len = 0;
                if (sd_storage_read_file(full_local, &local_buf, &local_len, GDRIVE_MAX_FILE_BYTES) == ESP_OK) {
                    char conflict_full[320];
                    snprintf(conflict_full, sizeof(conflict_full), "%s/%s", SD_NOTES_DIR, conflict_rel);
                    ensure_local_parent_dirs(conflict_rel);
                    sd_storage_write_file_atomic(conflict_full, local_buf, local_len);

                    gdrive_state_entry_t ce;
                    if (upload_new_file(&ctx, conflict_rel, local_buf, local_len, &ce, item_err, sizeof(item_err)) == ESP_OK) {
                        gdrive_state_upsert(&next_state, &ce);
                    }
                    free(local_buf);
                }

                /* 2. Download remote version to original path */
                if (download_remote_file(rf, item_err, sizeof(item_err)) == ESP_OK) {
                    gdrive_state_entry_t ne;
                    memset(&ne, 0, sizeof(ne));
                    strncpy(ne.path, rel, sizeof(ne.path) - 1);
                    strncpy(ne.id, rf->id, sizeof(ne.id) - 1);
                    strncpy(ne.md5, rf->md5, sizeof(ne.md5) - 1);
                    strncpy(ne.modified_time, rf->modified_time, sizeof(ne.modified_time) - 1);
                    gdrive_state_upsert(&next_state, &ne);
                    stats.conflicts++;
                    if (active_rel_path && strcmp(active_rel_path, rel) == 0) {
                        stats.current_file_updated = true;
                    }
                } else {
                    if (bf) gdrive_state_upsert(&next_state, bf);
                    stats.errors++;
                }
                break;
            }
        }
    }

    /* 6. Atomically persist updated baseline state */
    char *new_state_json = gdrive_state_serialize_json(&next_state);
    if (new_state_json) {
        sd_storage_write_file_atomic(GDRIVE_SYNC_STATE_PATH, new_state_json, strlen(new_state_json));
        free(new_state_json);
    }

    if (stats.conflicts > 0) {
        snprintf(stats.summary, sizeof(stats.summary),
                 "Sync OK: ↑%d ↓%d Conf:%d", stats.uploaded, stats.downloaded, stats.conflicts);
    } else if (stats.errors > 0) {
        snprintf(stats.summary, sizeof(stats.summary),
                 "Sync partial: ↑%d ↓%d Err:%d", stats.uploaded, stats.downloaded, stats.errors);
    } else {
        snprintf(stats.summary, sizeof(stats.summary),
                 "Sync OK: ↑%d ↓%d Del:%d", stats.uploaded, stats.downloaded,
                 stats.deleted_local + stats.trashed_remote);
    }

    ESP_LOGI(TAG, "%s (unchanged=%d)", stats.summary, stats.unchanged);
    if (out_stats) *out_stats = stats;

    gdrive_state_free(&prev_state);
    gdrive_state_free(&next_state);
    free(ctx.locals);
    free(ctx.remotes);
    free(ctx.rdirs);
    free(all_paths);
    return (stats.errors == 0) ? ESP_OK : ESP_FAIL;
}

#endif /* !DECK_HOST_TEST */
