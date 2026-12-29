#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef DECK_HOST_TEST
#include "esp_err.h"
#else
typedef int esp_err_t;
#define ESP_OK                  0
#define ESP_FAIL               -1
#define ESP_ERR_NO_MEM          0x101
#define ESP_ERR_INVALID_ARG     0x102
#define ESP_ERR_INVALID_STATE   0x103
#define ESP_ERR_INVALID_RESPONSE 0x108
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define GEMINI_KANJI_DEFAULT_CHUNK_BYTES  3000 /* ~1000 Japanese chars per chunk */
#define GEMINI_KANJI_CONTEXT_BYTES        320  /* Preceding lines for homophone context */
#define GEMINI_KANJI_MAX_CHUNKS           64

typedef struct {
    size_t start;
    size_t len;
    size_t ctx_start;
    size_t ctx_len;
} gemini_chunk_t;

typedef void (*gemini_kanji_progress_cb_t)(int current_chunk, int total_chunks, void *user_ctx);

/**
 * @brief Locate the paragraph [out_start, out_end) containing cursor_pos,
 *        delimited by blank lines ("\n\n").
 */
void gemini_kanji_find_paragraph_bounds(const char *text,
                                        size_t len,
                                        size_t cursor_pos,
                                        size_t *out_start,
                                        size_t *out_end);

/**
 * @brief Split a UTF-8 document into paragraph/heading-aligned chunks <= max_chunk_bytes,
 *        never cutting mid-UTF-8 codepoint, with preceding context slices.
 */
size_t gemini_kanji_split_chunks(const char *text,
                                 size_t len,
                                 size_t max_chunk_bytes,
                                 gemini_chunk_t *out_chunks,
                                 size_t max_chunks);

/**
 * @brief Build a Gemini generateContent JSON request string for Japanese Kana->Kanji conversion.
 *        Caller frees returned string via free().
 */
char *gemini_kanji_build_request_json(const char *target,
                                      size_t target_len,
                                      const char *context,
                                      size_t context_len);

/**
 * @brief Parse Gemini generateContent JSON response and extract clean converted text
 *        (stripping accidental <target> tags if echoed). Caller frees *out_text.
 */
esp_err_t gemini_kanji_extract_response_text(const char *resp_json,
                                             char **out_text,
                                             size_t *out_len);

#ifndef DECK_HOST_TEST
/**
 * @brief Convert UTF-8 Kana/Katakana/mixed text to natural Kanji-Kana Japanese using Gemini API.
 *        Assumes Wi-Fi is already connected. Automatically splits long documents into chunks.
 *        Caller frees *out_converted via free().
 */
esp_err_t gemini_kanji_convert_text(const char *src,
                                    size_t src_len,
                                    const char *initial_context,
                                    size_t initial_context_len,
                                    gemini_kanji_progress_cb_t progress_cb,
                                    void *cb_ctx,
                                    char **out_converted,
                                    size_t *out_len,
                                    char *out_err,
                                    size_t err_cap);
#endif

#ifdef __cplusplus
}
#endif
