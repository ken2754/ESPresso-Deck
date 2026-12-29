#include "jp_input.h"

#include <ctype.h>
#include <string.h>

typedef struct {
    const char *romaji;
    const char *kana; /* UTF-8 Hiragana; Katakana is derived dynamically by +0x60 codepoint shift */
} romaji_rule_t;

/* Comprehensive Romaji -> Hiragana table (Hepburn + Kunrei + IME aliases) */
static const romaji_rule_t s_romaji_table[] = {
    /* Vowels */
    {"a", "あ"}, {"i", "い"}, {"u", "う"}, {"e", "え"}, {"o", "お"},

    /* K */
    {"ka", "か"}, {"ki", "き"}, {"ku", "く"}, {"ke", "け"}, {"ko", "こ"},
    {"kya", "きゃ"}, {"kyi", "きぃ"}, {"kyu", "きゅ"}, {"kye", "きぇ"}, {"kyo", "きょ"},
    {"kwa", "くぁ"},

    /* G */
    {"ga", "が"}, {"gi", "ぎ"}, {"gu", "ぐ"}, {"ge", "げ"}, {"go", "ご"},
    {"gya", "ぎゃ"}, {"gyi", "ぎぃ"}, {"gyu", "ぎゅ"}, {"gye", "ぎぇ"}, {"gyo", "ぎょ"},
    {"gwa", "ぐぁ"},

    /* S */
    {"sa", "さ"}, {"si", "し"}, {"shi", "し"}, {"su", "す"}, {"se", "せ"}, {"so", "そ"},
    {"sya", "しゃ"}, {"syi", "しぃ"}, {"syu", "しゅ"}, {"sye", "しぇ"}, {"syo", "しょ"},
    {"sha", "しゃ"}, {"shu", "しゅ"}, {"she", "しぇ"}, {"sho", "しょ"},

    /* Z / J */
    {"za", "ざ"}, {"zi", "じ"}, {"ji", "じ"}, {"zu", "ず"}, {"ze", "ぜ"}, {"zo", "ぞ"},
    {"zya", "じゃ"}, {"zyi", "じぃ"}, {"zyu", "じゅ"}, {"zye", "じぇ"}, {"zyo", "じょ"},
    {"ja", "じゃ"}, {"ju", "じゅ"}, {"je", "じぇ"}, {"jo", "じょ"},
    {"jya", "じゃ"}, {"jyi", "じぃ"}, {"jyu", "じゅ"}, {"jye", "じぇ"}, {"jyo", "じょ"},

    /* T / C */
    {"ta", "た"}, {"ti", "ち"}, {"chi", "ち"}, {"tu", "つ"}, {"tsu", "つ"}, {"te", "て"}, {"to", "と"},
    {"tya", "ちゃ"}, {"tyi", "ちぃ"}, {"tyu", "ちゅ"}, {"tye", "ちぇ"}, {"tyo", "ちょ"},
    {"cha", "ちゃ"}, {"chu", "ちゅ"}, {"che", "ちぇ"}, {"cho", "ちょ"},
    {"cya", "ちゃ"}, {"cyi", "ちぃ"}, {"cyu", "ちゅ"}, {"cye", "ちぇ"}, {"cyo", "ちょ"},
    {"tsa", "つぁ"}, {"tsi", "つぃ"}, {"tse", "つぇ"}, {"tso", "つぉ"},
    {"tha", "てゃ"}, {"thi", "てぃ"}, {"thu", "てゅ"}, {"the", "てぇ"}, {"tho", "てょ"},
    {"twa", "とぁ"}, {"twi", "とぃ"}, {"twu", "とぅ"}, {"twe", "とぇ"}, {"two", "とぉ"},

    /* D */
    {"da", "だ"}, {"di", "ぢ"}, {"du", "づ"}, {"de", "で"}, {"do", "ど"},
    {"dya", "ぢゃ"}, {"dyi", "ぢぃ"}, {"dyu", "ぢゅ"}, {"dye", "ぢぇ"}, {"dyo", "ぢょ"},
    {"dha", "でゃ"}, {"dhi", "でぃ"}, {"dhu", "でゅ"}, {"dhe", "でぇ"}, {"dho", "でょ"},
    {"dwa", "どぁ"}, {"dwi", "どぃ"}, {"dwu", "どぅ"}, {"dwe", "どぇ"}, {"dwo", "どぉ"},

    /* N */
    {"na", "な"}, {"ni", "に"}, {"nu", "ぬ"}, {"ne", "ね"}, {"no", "の"},
    {"nya", "にゃ"}, {"nyi", "にぃ"}, {"nyu", "にゅ"}, {"nye", "にぇ"}, {"nyo", "にょ"},
    {"nn", "ん"}, {"n'", "ん"}, {"xn", "ん"},

    /* H / F */
    {"ha", "は"}, {"hi", "ひ"}, {"hu", "ふ"}, {"fu", "ふ"}, {"he", "へ"}, {"ho", "ほ"},
    {"hya", "ひゃ"}, {"hyi", "ひぃ"}, {"hyu", "ひゅ"}, {"hye", "ひぇ"}, {"hyo", "ひょ"},
    {"fa", "ふぁ"}, {"fi", "ふぃ"}, {"fe", "ふぇ"}, {"fo", "ふぉ"},
    {"fya", "ふゃ"}, {"fyu", "ふゅ"}, {"fyo", "ふょ"},

    /* B */
    {"ba", "ば"}, {"bi", "び"}, {"bu", "ぶ"}, {"be", "べ"}, {"bo", "ぼ"},
    {"bya", "びゃ"}, {"byi", "びぃ"}, {"byu", "びゅ"}, {"bye", "びぇ"}, {"byo", "びょ"},

    /* P */
    {"pa", "ぱ"}, {"pi", "ぴ"}, {"pu", "ぷ"}, {"pe", "ぺ"}, {"po", "ぽ"},
    {"pya", "ぴゃ"}, {"pyi", "ぴぃ"}, {"pyu", "ぴゅ"}, {"pye", "ぴぇ"}, {"pyo", "ぴょ"},

    /* M */
    {"ma", "ま"}, {"mi", "み"}, {"mu", "む"}, {"me", "め"}, {"mo", "も"},
    {"mya", "みゃ"}, {"myi", "みぃ"}, {"myu", "みゅ"}, {"mye", "みぇ"}, {"myo", "みょ"},

    /* Y */
    {"ya", "や"}, {"yi", "い"}, {"yu", "ゆ"}, {"ye", "いぇ"}, {"yo", "よ"},

    /* R */
    {"ra", "ら"}, {"ri", "り"}, {"ru", "る"}, {"re", "れ"}, {"ro", "ろ"},
    {"rya", "りゃ"}, {"ryi", "りぃ"}, {"ryu", "りゅ"}, {"rye", "りぇ"}, {"ryo", "りょ"},

    /* W */
    {"wa", "わ"}, {"wi", "うぃ"}, {"wu", "う"}, {"we", "うぇ"}, {"wo", "を"},
    {"wha", "うぁ"}, {"whi", "うぃ"}, {"whu", "う"}, {"whe", "うぇ"}, {"who", "うぉ"},

    /* V */
    {"va", "ゔぁ"}, {"vi", "ゔぃ"}, {"vu", "ゔ"}, {"ve", "ゔぇ"}, {"vo", "ゔぉ"},

    /* Small kana (x / l prefix) */
    {"xa", "ぁ"}, {"xi", "ぃ"}, {"xu", "ぅ"}, {"xe", "ぇ"}, {"xo", "ぉ"},
    {"la", "ぁ"}, {"li", "ぃ"}, {"lu", "ぅ"}, {"le", "ぇ"}, {"lo", "ぉ"},
    {"xya", "ゃ"}, {"xyu", "ゅ"}, {"xyo", "ょ"},
    {"lya", "ゃ"}, {"lyu", "ゅ"}, {"lyo", "ょ"},
    {"xtu", "っ"}, {"xtsu", "っ"}, {"ltu", "っ"}, {"ltsu", "っ"},
    {"xwa", "ゎ"}, {"lwa", "ゎ"},
    {"xka", "ヵ"}, {"lka", "ヵ"}, {"xke", "ヶ"}, {"lke", "ヶ"},
};

#define ROMAJI_RULE_COUNT (sizeof(s_romaji_table) / sizeof(s_romaji_table[0]))

static void append_utf8_kana(char *dst, size_t cap, size_t *len, const char *hira_utf8, bool to_katakana)
{
    const uint8_t *p = (const uint8_t *)hira_utf8;
    while (*p) {
        uint32_t cp = 0;
        if (p[0] < 0x80) {
            cp = p[0];
            p += 1;
        } else if ((p[0] & 0xE0) == 0xC0 && p[1]) {
            cp = ((uint32_t)(p[0] & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
            p += 2;
        } else if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((uint32_t)(p[0] & 0x0F) << 12) |
                 ((uint32_t)(p[1] & 0x3F) << 6) |
                 (uint32_t)(p[2] & 0x3F);
            p += 3;
        } else {
            p += 1;
            continue;
        }

        if (to_katakana && cp >= 0x3041 && cp <= 0x3096) {
            cp += 0x60; /* Hiragana -> Katakana */
        }

        if (cp < 0x80) {
            if (*len + 1 < cap) dst[(*len)++] = (char)cp;
        } else if (cp < 0x800) {
            if (*len + 2 < cap) {
                dst[(*len)++] = (char)(0xC0 | (cp >> 6));
                dst[(*len)++] = (char)(0x80 | (cp & 0x3F));
            }
        } else {
            if (*len + 3 < cap) {
                dst[(*len)++] = (char)(0xE0 | (cp >> 12));
                dst[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                dst[(*len)++] = (char)(0x80 | (cp & 0x3F));
            }
        }
    }
    if (cap > 0) dst[*len] = '\0';
}

static void append_raw(char *dst, size_t cap, size_t *len, const char *s, size_t n)
{
    for (size_t i = 0; i < n && *len + 1 < cap; i++) {
        dst[(*len)++] = s[i];
    }
    if (cap > 0) dst[*len] = '\0';
}

static const char *lookup_exact(const char *buf)
{
    for (size_t i = 0; i < ROMAJI_RULE_COUNT; i++) {
        if (strcmp(s_romaji_table[i].romaji, buf) == 0) {
            return s_romaji_table[i].kana;
        }
    }
    return NULL;
}

static bool has_prefix_match(const char *buf, size_t len)
{
    for (size_t i = 0; i < ROMAJI_RULE_COUNT; i++) {
        if (strncmp(s_romaji_table[i].romaji, buf, len) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_sokuon_consonant(char c)
{
    switch (c) {
        case 'b': case 'c': case 'd': case 'f': case 'g': case 'h':
        case 'j': case 'k': case 'm': case 'p': case 'q': case 'r':
        case 's': case 't': case 'v': case 'w': case 'x': case 'z':
            return true;
        default:
            return false;
    }
}

static const char *kana_punctuation(char ch)
{
    switch (ch) {
        case ',': return "、";
        case '.': return "。";
        case '-': return "ー";
        case '[': return "「";
        case ']': return "」";
        case '/': return "・";
        case '~': return "〜";
        default:  return NULL;
    }
}

void jp_input_init(jp_input_t *jp, jp_input_mode_t initial_mode)
{
    if (!jp) return;
    memset(jp, 0, sizeof(*jp));
    jp->mode = initial_mode;
}

void jp_input_set_mode(jp_input_t *jp, jp_input_mode_t mode, char *out_commit, size_t out_cap)
{
    if (!jp) return;
    if (out_commit && out_cap > 0) out_commit[0] = '\0';
    if (jp->mode != mode) {
        if (out_commit && out_cap > 0) {
            jp_input_flush(jp, false, out_commit, out_cap);
        } else {
            jp->preedit_len = 0;
            jp->preedit[0] = '\0';
        }
        jp->mode = mode;
    }
}

void jp_input_cycle_mode(jp_input_t *jp, char *out_commit, size_t out_cap)
{
    if (!jp) return;
    jp_input_mode_t next = (jp_input_mode_t)(((int)jp->mode + 1) % 3);
    jp_input_set_mode(jp, next, out_commit, out_cap);
}

jp_input_mode_t jp_input_get_mode(const jp_input_t *jp)
{
    return jp ? jp->mode : JP_MODE_ASCII;
}

const char *jp_input_mode_label(jp_input_mode_t mode)
{
    switch (mode) {
        case JP_MODE_HIRAGANA: return "かな";
        case JP_MODE_KATAKANA: return "カナ";
        case JP_MODE_ASCII:
        default:               return "EN";
    }
}

bool jp_input_backspace(jp_input_t *jp)
{
    if (!jp || jp->preedit_len == 0) return false;
    jp->preedit_len--;
    jp->preedit[jp->preedit_len] = '\0';
    return true;
}

size_t jp_input_flush(jp_input_t *jp, bool commit_raw_remainder, char *out_commit, size_t out_cap)
{
    if (!jp || !out_commit || out_cap == 0) return 0;
    size_t out_len = 0;
    out_commit[0] = '\0';
    if (jp->preedit_len == 0) return 0;

    bool to_kata = (jp->mode == JP_MODE_KATAKANA);
    if (jp->preedit_len == 1 && jp->preedit[0] == 'n') {
        append_utf8_kana(out_commit, out_cap, &out_len, "ん", to_kata);
    } else if (commit_raw_remainder) {
        append_raw(out_commit, out_cap, &out_len, jp->preedit, jp->preedit_len);
    }

    jp->preedit_len = 0;
    jp->preedit[0] = '\0';
    return out_len;
}

size_t jp_input_feed_char(jp_input_t *jp, char ch, char *out_commit, size_t out_cap)
{
    if (!jp || !out_commit || out_cap == 0) return 0;
    size_t out_len = 0;
    out_commit[0] = '\0';

    if (jp->mode == JP_MODE_ASCII) {
        append_raw(out_commit, out_cap, &out_len, &ch, 1);
        return out_len;
    }

    bool to_kata = (jp->mode == JP_MODE_KATAKANA);

    /* Handle n' -> ん explicitly */
    if (ch == '\'' && jp->preedit_len == 1 && jp->preedit[0] == 'n') {
        append_utf8_kana(out_commit, out_cap, &out_len, "ん", to_kata);
        jp->preedit_len = 0;
        jp->preedit[0] = '\0';
        return out_len;
    }

    /* Non-lowercase letters (digits, uppercase, spaces, punctuation, Markdown symbols) */
    if (!(ch >= 'a' && ch <= 'z')) {
        /* Flush pending 'n' -> ん (and raw remainder for other dangling consonants) */
        if (jp->preedit_len > 0) {
            if (jp->preedit_len == 1 && jp->preedit[0] == 'n') {
                append_utf8_kana(out_commit, out_cap, &out_len, "ん", to_kata);
            } else {
                append_raw(out_commit, out_cap, &out_len, jp->preedit, jp->preedit_len);
            }
            jp->preedit_len = 0;
            jp->preedit[0] = '\0';
        }

        const char *punct = kana_punctuation(ch);
        if (punct) {
            append_utf8_kana(out_commit, out_cap, &out_len, punct, false);
        } else {
            append_raw(out_commit, out_cap, &out_len, &ch, 1);
        }
        return out_len;
    }

    /* Lowercase a..z romaji processing */
    if (jp->preedit_len + 1 < JP_PREEDIT_MAX) {
        jp->preedit[jp->preedit_len++] = ch;
        jp->preedit[jp->preedit_len] = '\0';
    }

    /* Loop to resolve sokuon / 'n' + next char / exact matches cleanly */
    for (int guard = 0; guard < 4 && jp->preedit_len > 0; guard++) {
        /* 1. Exact romaji match (e.g., "ka", "shi", "nn", "ltsu") */
        const char *exact = lookup_exact(jp->preedit);
        if (exact) {
            append_utf8_kana(out_commit, out_cap, &out_len, exact, to_kata);
            jp->preedit_len = 0;
            jp->preedit[0] = '\0';
            break;
        }

        /* 2. Pending 'n' followed by non-vowel / non-'y' / non-'n' -> commit ん and re-evaluate tail */
        if (jp->preedit_len == 2 && jp->preedit[0] == 'n') {
            char c2 = jp->preedit[1];
            if (c2 != 'a' && c2 != 'i' && c2 != 'u' && c2 != 'e' && c2 != 'o' && c2 != 'y' && c2 != 'n') {
                append_utf8_kana(out_commit, out_cap, &out_len, "ん", to_kata);
                jp->preedit[0] = c2;
                jp->preedit[1] = '\0';
                jp->preedit_len = 1;
                continue;
            }
        }

        /* 3. Double consonant -> Sokuon っ/ッ (keep second consonant) */
        if (jp->preedit_len == 2 && jp->preedit[0] == jp->preedit[1] && is_sokuon_consonant(jp->preedit[0])) {
            append_utf8_kana(out_commit, out_cap, &out_len, "っ", to_kata);
            jp->preedit[0] = jp->preedit[1];
            jp->preedit[1] = '\0';
            jp->preedit_len = 1;
            continue;
        }

        /* 4. Valid prefix of a longer romaji sequence -> keep buffering */
        if (has_prefix_match(jp->preedit, jp->preedit_len)) {
            break;
        }

        /* 5. No match possible: emit oldest byte as-is and shift left to re-check remaining suffix */
        if (jp->preedit_len > 1) {
            append_raw(out_commit, out_cap, &out_len, &jp->preedit[0], 1);
            memmove(jp->preedit, jp->preedit + 1, jp->preedit_len);
            jp->preedit_len--;
            continue;
        } else {
            append_raw(out_commit, out_cap, &out_len, &jp->preedit[0], 1);
            jp->preedit_len = 0;
            jp->preedit[0] = '\0';
            break;
        }
    }

    return out_len;
}

const char *jp_input_preedit(const jp_input_t *jp)
{
    return jp ? jp->preedit : "";
}

bool jp_input_has_preedit(const jp_input_t *jp)
{
    return jp && jp->preedit_len > 0;
}
