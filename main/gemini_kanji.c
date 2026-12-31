#include "gemini_kanji.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

#ifndef DECK_HOST_TEST
#include "esp_log.h"
#include "google_client.h"
#include "wifi_portal.h"
static const char *TAG = "GEMINI_KANJI";
#define GEMINI_API_BASE         "https://generativelanguage.googleapis.com/v1beta/models"
#define GEMINI_HTTP_TIMEOUT_MS  45000
static void *gk_alloc(size_t sz) { return google_psram_malloc(sz); }
static void *gk_realloc(void *p, size_t sz) { return google_psram_realloc(p, sz); }
#else
static void *gk_alloc(size_t sz) { return malloc(sz); }
#endif

static const char *KANJI_SYSTEM_PROMPT =
    "あなたは日本語の正確なかな漢字変換エンジンです。\n"
    "入力された文章中のひらがな・カタカナ部分を、文脈に応じて自然な日本語（漢字かな交じり）に変換してください。\n"
    "厳守事項:\n"
    "1. Markdown記法（#, -, *, >, ```, `code`, [text](url), テーブル等）、英単語、数字、既存の漢字、改行・空行構造は一切改変しないこと。\n"
    "2. 要約・追記・言い換え・解説・前置き・後書きは絶対に出力しないこと。\n"
    "3. <context>タグがある場合は文脈参照のみに使い、出力には含めないこと。<target>内の変換結果本文のみをそのまま出力すること。\n"
    "4. 出力を```や<target>タグで囲まないこと。";

static inline bool is_utf8_cont(uint8_t b)
{
    return (b & 0xC0U) == 0x80U;
}

static size_t snap_utf8_back(const char *s, size_t pos)
{
    while (pos > 0 && is_utf8_cont((uint8_t)s[pos])) {
        pos--;
    }
    return pos;
}

void gemini_kanji_find_paragraph_bounds(const char *text,
                                        size_t len,
                                        size_t cursor_pos,
                                        size_t *out_start,
                                        size_t *out_end)
{
    if (!out_start || !out_end) return;
    *out_start = 0;
    *out_end = len;
    if (!text || len == 0) return;

    if (cursor_pos > len) cursor_pos = len;

    /* Scan backward for "\n\n" */
    size_t start = cursor_pos;
    while (start >= 2) {
        if (text[start - 1] == '\n' && text[start - 2] == '\n') {
            break;
        }
        start--;
    }
    if (start < 2) start = 0;

    /* Scan forward for "\n\n" */
    size_t end = cursor_pos;
    while (end + 1 < len) {
        if (text[end] == '\n' && text[end + 1] == '\n') {
            break;
        }
        end++;
    }
    if (end + 1 >= len) end = len;

    *out_start = start;
    *out_end = end;
}

size_t gemini_kanji_split_chunks(const char *text,
                                 size_t len,
                                 size_t max_chunk_bytes,
                                 gemini_chunk_t *out_chunks,
                                 size_t max_chunks)
{
    if (!text || len == 0 || !out_chunks || max_chunks == 0) return 0;
    if (max_chunk_bytes < 64) max_chunk_bytes = 64;

    size_t count = 0;
    size_t pos = 0;

    while (pos < len && count < max_chunks) {
        size_t rem = len - pos;
        size_t chunk_len = rem;

        if (rem > max_chunk_bytes) {
            size_t limit = pos + max_chunk_bytes;
            size_t best_split = 0;

            /* 1. Prefer paragraph break "\n\n" in the second half of the window */
            for (size_t i = limit; i > pos + (max_chunk_bytes / 3); i--) {
                if (i >= 2 && text[i - 1] == '\n' && text[i - 2] == '\n') {
                    best_split = i;
                    break;
                }
            }
            /* 2. Next prefer Markdown heading boundary "\n#" */
            if (best_split == 0) {
                for (size_t i = limit; i > pos + (max_chunk_bytes / 3); i--) {
                    if (i >= 1 && i < len && text[i - 1] == '\n' && text[i] == '#') {
                        best_split = i;
                        break;
                    }
                }
            }
            /* 3. Fallback: single newline '\n' */
            if (best_split == 0) {
                for (size_t i = limit; i > pos; i--) {
                    if (text[i - 1] == '\n') {
                        best_split = i;
                        break;
                    }
                }
            }
            /* 4. Hard UTF-8 safe split if a single line exceeds max_chunk_bytes */
            if (best_split == 0) {
                best_split = snap_utf8_back(text, limit);
                if (best_split <= pos) best_split = limit;
            }
            chunk_len = best_split - pos;
        }

        /* Preceding context slice (up to GEMINI_KANJI_CONTEXT_BYTES, UTF-8 aligned) */
        size_t ctx_start = (pos > GEMINI_KANJI_CONTEXT_BYTES) ? (pos - GEMINI_KANJI_CONTEXT_BYTES) : 0;
        if (ctx_start > 0) {
            while (ctx_start < pos && is_utf8_cont((uint8_t)text[ctx_start])) ctx_start++;
            /* Align to next newline if available for cleaner context */
            for (size_t k = ctx_start; k < pos; k++) {
                if (text[k] == '\n' && k + 1 < pos) {
                    ctx_start = k + 1;
                    break;
                }
            }
        }

        out_chunks[count].start = pos;
        out_chunks[count].len = chunk_len;
        out_chunks[count].ctx_start = ctx_start;
        out_chunks[count].ctx_len = pos - ctx_start;
        count++;
        pos += chunk_len;
    }

    return count;
}

char *gemini_kanji_build_request_json(const char *target,
                                      size_t target_len,
                                      const char *context,
                                      size_t context_len)
{
    if (!target) return NULL;

    size_t prompt_cap = target_len + context_len + 128;
    char *user_prompt = (char *)gk_alloc(prompt_cap);
    if (!user_prompt) return NULL;

    size_t p = 0;
    if (context && context_len > 0) {
        p += (size_t)snprintf(user_prompt + p, prompt_cap - p, "<context>\n");
        memcpy(user_prompt + p, context, context_len);
        p += context_len;
        p += (size_t)snprintf(user_prompt + p, prompt_cap - p, "\n</context>\n<target>\n");
        memcpy(user_prompt + p, target, target_len);
        p += target_len;
        p += (size_t)snprintf(user_prompt + p, prompt_cap - p, "\n</target>");
    } else {
        memcpy(user_prompt, target, target_len);
        p = target_len;
        user_prompt[p] = '\0';
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *si = cJSON_CreateObject();
    cJSON *si_parts = cJSON_CreateArray();
    cJSON *si_part = cJSON_CreateObject();
    cJSON_AddStringToObject(si_part, "text", KANJI_SYSTEM_PROMPT);
    cJSON_AddItemToArray(si_parts, si_part);
    cJSON_AddItemToObject(si, "parts", si_parts);
    cJSON_AddItemToObject(root, "system_instruction", si);

    cJSON *contents = cJSON_CreateArray();
    cJSON *turn = cJSON_CreateObject();
    cJSON_AddStringToObject(turn, "role", "user");
    cJSON *parts = cJSON_CreateArray();
    cJSON *part = cJSON_CreateObject();
    cJSON_AddStringToObject(part, "text", user_prompt);
    cJSON_AddItemToArray(parts, part);
    cJSON_AddItemToObject(turn, "parts", parts);
    cJSON_AddItemToArray(contents, turn);
    cJSON_AddItemToObject(root, "contents", contents);

    cJSON *gcfg = cJSON_CreateObject();
    cJSON_AddNumberToObject(gcfg, "temperature", 0.1);
    cJSON_AddItemToObject(root, "generationConfig", gcfg);

    free(user_prompt);
    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json_str;
}

static void strip_optional_wrapper(char *s, size_t *io_len)
{
    if (!s || !io_len) return;
    size_t len = *io_len;

    const char *open_tag = "<target>";
    const char *close_tag = "</target>";
    size_t olen = strlen(open_tag);
    size_t clen = strlen(close_tag);

    if (len >= olen && strncmp(s, open_tag, olen) == 0) {
        size_t skip = olen;
        if (skip < len && s[skip] == '\n') skip++;
        memmove(s, s + skip, len - skip + 1);
        len -= skip;
    }
    if (len >= clen && strcmp(s + len - clen, close_tag) == 0) {
        len -= clen;
        if (len > 0 && s[len - 1] == '\n') len--;
        s[len] = '\0';
    }
    *io_len = len;
}

esp_err_t gemini_kanji_extract_response_text(const char *resp_json,
                                             char **out_text,
                                             size_t *out_len)
{
    if (!resp_json || !out_text) return ESP_ERR_INVALID_ARG;
    *out_text = NULL;
    if (out_len) *out_len = 0;

    cJSON *root = cJSON_Parse(resp_json);
    if (!root) return ESP_ERR_INVALID_RESPONSE;

    cJSON *cands = cJSON_GetObjectItem(root, "candidates");
    if (!cands || !cJSON_IsArray(cands) || cJSON_GetArraySize(cands) == 0) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *c0 = cJSON_GetArrayItem(cands, 0);
    cJSON *content = c0 ? cJSON_GetObjectItem(c0, "content") : NULL;
    cJSON *parts = content ? cJSON_GetObjectItem(content, "parts") : NULL;
    if (!parts || !cJSON_IsArray(parts)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }

    size_t total = 0;
    int n = cJSON_GetArraySize(parts);
    for (int i = 0; i < n; i++) {
        cJSON *p = cJSON_GetArrayItem(parts, i);
        cJSON *t = p ? cJSON_GetObjectItem(p, "text") : NULL;
        if (t && cJSON_IsString(t) && t->valuestring) {
            total += strlen(t->valuestring);
        }
    }

    char *buf = (char *)gk_alloc(total + 1);
    if (!buf) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    size_t off = 0;
    for (int i = 0; i < n; i++) {
        cJSON *p = cJSON_GetArrayItem(parts, i);
        cJSON *t = p ? cJSON_GetObjectItem(p, "text") : NULL;
        if (t && cJSON_IsString(t) && t->valuestring) {
            size_t tl = strlen(t->valuestring);
            memcpy(buf + off, t->valuestring, tl);
            off += tl;
        }
    }
    buf[off] = '\0';
    cJSON_Delete(root);

    strip_optional_wrapper(buf, &off);

    *out_text = buf;
    if (out_len) *out_len = off;
    return ESP_OK;
}

#ifndef DECK_HOST_TEST

esp_err_t gemini_kanji_convert_text(const char *src,
                                    size_t src_len,
                                    const char *initial_context,
                                    size_t initial_context_len,
                                    gemini_kanji_progress_cb_t progress_cb,
                                    void *cb_ctx,
                                    char **out_converted,
                                    size_t *out_len,
                                    char *out_err,
                                    size_t err_cap)
{
    if (!src || src_len == 0 || !out_converted) return ESP_ERR_INVALID_ARG;
    *out_converted = NULL;
    if (out_len) *out_len = 0;
    if (out_err && err_cap > 0) out_err[0] = '\0';

    char api_key[128] = {0};
    if (get_gemini_api_key(api_key, sizeof(api_key)) != ESP_OK || api_key[0] == '\0') {
        if (out_err && err_cap > 0) snprintf(out_err, err_cap, "Gemini API key not set");
        return ESP_ERR_INVALID_STATE;
    }

    char model[64] = {0};
    get_gemini_model(model, sizeof(model));
    if (model[0] == '\0') strncpy(model, GEMINI_DEFAULT_MODEL, sizeof(model) - 1);

    char url[256];
    snprintf(url, sizeof(url), "%s/%s:generateContent", GEMINI_API_BASE, model);

    gemini_chunk_t chunks[GEMINI_KANJI_MAX_CHUNKS];
    size_t chunk_count = gemini_kanji_split_chunks(src, src_len,
                                                   GEMINI_KANJI_DEFAULT_CHUNK_BYTES,
                                                   chunks, GEMINI_KANJI_MAX_CHUNKS);
    if (chunk_count == 0) return ESP_ERR_INVALID_ARG;

    size_t res_cap = src_len + 4096;
    char *res_buf = (char *)gk_alloc(res_cap);
    if (!res_buf) return ESP_ERR_NO_MEM;
    size_t res_len = 0;
    res_buf[0] = '\0';

    for (size_t i = 0; i < chunk_count; i++) {
        if (progress_cb) {
            progress_cb((int)(i + 1), (int)chunk_count, cb_ctx);
        }

        const char *ctx_ptr = NULL;
        size_t ctx_len = 0;
        if (i == 0 && initial_context && initial_context_len > 0) {
            ctx_ptr = initial_context;
            ctx_len = initial_context_len;
        } else if (i > 0 && res_len > 0) {
            /* Use already-converted trailing lines as rolling context */
            size_t tail_start = (res_len > GEMINI_KANJI_CONTEXT_BYTES)
                                    ? (res_len - GEMINI_KANJI_CONTEXT_BYTES) : 0;
            while (tail_start < res_len && is_utf8_cont((uint8_t)res_buf[tail_start])) tail_start++;
            ctx_ptr = res_buf + tail_start;
            ctx_len = res_len - tail_start;
        }

        char *req_body = gemini_kanji_build_request_json(src + chunks[i].start, chunks[i].len,
                                                         ctx_ptr, ctx_len);
        if (!req_body) {
            free(res_buf);
            return ESP_ERR_NO_MEM;
        }

        char *raw_resp = NULL;
        size_t raw_len = 0;
        int status = 0;
        ESP_LOGI(TAG, "Converting chunk %u/%u via %s (%u bytes)...",
                 (unsigned)(i + 1), (unsigned)chunk_count, model, (unsigned)chunks[i].len);
        esp_err_t err = google_http_request(HTTP_METHOD_POST, url, NULL, api_key, req_body,
                                            GEMINI_HTTP_TIMEOUT_MS, &raw_resp, &raw_len, &status);
        free(req_body);

        if (err != ESP_OK || status < 200 || status >= 300 || !raw_resp) {
            ESP_LOGE(TAG, "Gemini HTTP failed: err=%s status=%d", esp_err_to_name(err), status);
            if (out_err && err_cap > 0) {
                if (status > 0) snprintf(out_err, err_cap, "Gemini HTTP %d", status);
                else snprintf(out_err, err_cap, "Gemini network error");
            }
            free(raw_resp);
            free(res_buf);
            return (err != ESP_OK) ? err : ESP_FAIL;
        }

        char *piece = NULL;
        size_t piece_len = 0;
        err = gemini_kanji_extract_response_text(raw_resp, &piece, &piece_len);
        free(raw_resp);
        if (err != ESP_OK || !piece) {
            if (out_err && err_cap > 0) snprintf(out_err, err_cap, "Gemini parse error");
            free(piece);
            free(res_buf);
            return ESP_ERR_INVALID_RESPONSE;
        }

        /* Preserve exact trailing newlines from original chunk if model trimmed them */
        size_t orig_trail_nl = 0;
        const char *orig_end = src + chunks[i].start + chunks[i].len;
        while (orig_trail_nl < chunks[i].len && orig_end[-1 - (ptrdiff_t)orig_trail_nl] == '\n') {
            orig_trail_nl++;
        }
        size_t piece_trail_nl = 0;
        while (piece_trail_nl < piece_len && piece[piece_len - 1 - piece_trail_nl] == '\n') {
            piece_trail_nl++;
        }
        size_t extra_nl = (orig_trail_nl > piece_trail_nl) ? (orig_trail_nl - piece_trail_nl) : 0;

        if (res_len + piece_len + extra_nl + 1 > res_cap) {
            size_t ncap = (res_len + piece_len + extra_nl + 4096) * 2;
            char *nb = (char *)gk_realloc(res_buf, ncap);
            if (!nb) {
                free(piece);
                free(res_buf);
                return ESP_ERR_NO_MEM;
            }
            res_buf = nb;
            res_cap = ncap;
        }
        memcpy(res_buf + res_len, piece, piece_len);
        res_len += piece_len;
        for (size_t k = 0; k < extra_nl; k++) res_buf[res_len++] = '\n';
        res_buf[res_len] = '\0';
        free(piece);
    }

    *out_converted = res_buf;
    if (out_len) *out_len = res_len;
    return ESP_OK;
}

#endif /* !DECK_HOST_TEST */
