#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    JP_MODE_ASCII = 0,     /* Half-width alphanumeric (EN) */
    JP_MODE_HIRAGANA,      /* Romaji -> Hiragana (かな) */
    JP_MODE_KATAKANA,      /* Romaji -> Katakana (カナ) */
} jp_input_mode_t;

#define JP_PREEDIT_MAX 8

typedef struct {
    jp_input_mode_t mode;
    char preedit[JP_PREEDIT_MAX];
    size_t preedit_len;
} jp_input_t;

void jp_input_init(jp_input_t *jp, jp_input_mode_t initial_mode);
void jp_input_set_mode(jp_input_t *jp, jp_input_mode_t mode, char *out_commit, size_t out_cap);
void jp_input_cycle_mode(jp_input_t *jp, char *out_commit, size_t out_cap);
jp_input_mode_t jp_input_get_mode(const jp_input_t *jp);
const char *jp_input_mode_label(jp_input_mode_t mode);

/**
 * @brief Feed one printable US ASCII character into the input engine.
 *
 * @param jp          Input engine state.
 * @param ch          Printable ASCII character (0x20..0x7E).
 * @param out_commit  Receives newly committed UTF-8 string (may be empty if still composing).
 * @param out_cap     Capacity of out_commit in bytes (recommend >= 32).
 * @return Number of bytes written to out_commit (excluding NUL).
 */
size_t jp_input_feed_char(jp_input_t *jp, char ch, char *out_commit, size_t out_cap);

/**
 * @brief Handle Backspace. If composing preedit is non-empty, removes 1 preedit char
 *        and returns true (caller should NOT delete from document buffer).
 */
bool jp_input_backspace(jp_input_t *jp);

/**
 * @brief Flush any pending preedit (e.g., trailing 'n' -> 'ん'/'ン', others emitted as-is or cleared).
 * @param commit_raw_remainder If true, emit non-'n' pending ASCII; if false, discard non-'n' partial romaji.
 * @return Number of bytes written to out_commit.
 */
size_t jp_input_flush(jp_input_t *jp, bool commit_raw_remainder, char *out_commit, size_t out_cap);

const char *jp_input_preedit(const jp_input_t *jp);
bool jp_input_has_preedit(const jp_input_t *jp);

#ifdef __cplusplus
}
#endif
