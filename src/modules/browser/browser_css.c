#include "browser_css.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "browser_document.h"
#include "core_sdk/memory.h"

#define CSS_BUF_MAX 768       /* One selector list, at-rule prelude or declaration. */
#define CSS_VALUE_MAX 384     /* One declaration value after var() substitution. */
#define CSS_DEPTH_MAX 16      /* Nested @media/@layer blocks. */
#define CSS_SEL_WORDS_MAX 192 /* Encoded selectors of the rule being read. */
#define CSS_SEL_MAX 32        /* Selectors in one selector list. */
#define CSS_COMPOUNDS_MAX 8   /* Compound selectors in one selector. */
#define CSS_CLASSES_MAX 8     /* Classes in one compound selector. */
#define CSS_VAR_DEPTH_MAX 6
#define CSS_VAR_VALUE_MAX 192
#define CSS_BUCKETS 256u
#define CSS_NONE 0xFFFFu

/* Caps on one page's rules, all in external memory; past them rules are dropped. */
#define CSS_MAX_RULES 4096u
#define CSS_MAX_DECLS 2048u
#define CSS_MAX_WORDS 16384u
#define CSS_MAX_VARS 1024u
#define CSS_MAX_VAR_BYTES (32u * 1024u)
#define CSS_MAX_LATE 1024u
#define CSS_MAX_LATE_BYTES (16u * 1024u)

/* Compound selector header word: class count, then flags. */
#define CSS_COMB_SHIFT 8
#define CSS_COMB_NONE 0u
#define CSS_COMB_DESCENDANT 1u
#define CSS_COMB_CHILD 2u
#define CSS_HAS_TAG (1u << 10)
#define CSS_HAS_ID (1u << 11)
#define CSS_IS_ROOT (1u << 12)
/* Followed by one word: :nth-child(an+b) as a << 16 | b, each an int16_t. */
#define CSS_HAS_NTH (1u << 13)
/* Followed by one word: the hash :not() excludes, of the kind CSS_NOT_KIND() says. */
#define CSS_HAS_NOT (1u << 14)
#define CSS_NOT_SHIFT 15
#define CSS_NOT_KIND(header) (((header) >> CSS_NOT_SHIFT) & 3u)
enum { CSS_NOT_CLASS, CSS_NOT_ID, CSS_NOT_TAG };

#define CSS_PROP_COUNT 8

typedef struct {
    uint32_t key; /* First class, else id, else tag of the rightmost compound; 0 for none. */
    uint32_t order;
    uint32_t specificity; /* ids << 16 | classes << 8 | tags */
    uint16_t decl;
    uint16_t next; /* Next rule in the same bucket. */
    uint16_t words;
    uint8_t word_count;
    uint8_t flags; /* CSS_RULE_* */
} css_rule_t;

#define CSS_RULE_AUTHOR (1u << 0)
/* From an @media block that matches only on a wider screen: kept only when it
 * shows the element, and never applied -- see browser_css_decl_t.wide_display. */
#define CSS_RULE_WIDE (1u << 1)
/* The viewport width a "wider screen" @media query is tried against. */
#define CSS_WIDE_VIEWPORT 1920

typedef struct {
    uint32_t hash;
    uint16_t offset;
    uint16_t len;
} css_var_t;

/* A color or background written with var(), read again once later sheets have
 * defined their variables: a dark theme often redefines them after the rules
 * that use them. */
typedef struct {
    uint16_t offset[2]; /* Color and background expressions in late_text. */
    uint8_t len[2];
    bool shorthand;
} css_late_t;

typedef struct {
    uint16_t offset; /* Into sel_words. */
    uint8_t count;
    uint32_t key;
    uint32_t specificity;
} css_pending_selector_t;

typedef struct {
    uint32_t tag, id;
    uint32_t classes[CSS_CLASSES_MAX];
    uint8_t class_count;
    uint8_t comb; /* Combinator to the compound on the left. */
    bool root;
    bool nth; /* :nth-child(nth_a n + nth_b) */
    int16_t nth_a, nth_b;
    bool negate; /* :not() of one class, id or tag */
    uint8_t not_kind;
    uint32_t not_hash;
    bool palette; /* A palette qualifier requires a dark scheme in the same compound. */
    bool scheme; /* [attr=dark]: always true, see css__parse_attribute() */
    bool any;    /* Something was parsed into it. */
} css_compound_t;

enum { CSS_CTX_RULES, CSS_CTX_DECLS, CSS_CTX_WIDE_RULES };

struct browser_css {
    int viewport_width, viewport_height;
    bool user_agent; /* The sheet being read is the built-in one. */
    uint32_t order;

    const css_rule_t *rules;
    size_t rule_count, rule_bytes;
    const browser_css_decl_t *decls;
    size_t decl_count, decl_bytes;
    const uint32_t *words;
    size_t word_count, word_bytes;
    const css_var_t *vars;
    size_t var_count, var_bytes;
    const char *var_text;
    size_t var_text_len, var_text_bytes;
    const css_late_t *late;
    size_t late_count, late_bytes;
    const char *late_text;
    size_t late_text_len, late_text_bytes;
    uint16_t buckets[CSS_BUCKETS];

    /* Stream parser. */
    uint8_t ctx[CSS_DEPTH_MAX];
    size_t depth; /* 0: top level, which holds rules. */
    size_t skip;  /* Inside a skipped block: its brace depth. */
    char buf[CSS_BUF_MAX];
    size_t buf_len;
    bool overflow;
    char quote;
    bool escape, slash, comment, star;
    int paren;

    /* The style rule being read. */
    uint32_t sel_words[CSS_SEL_WORDS_MAX];
    size_t sel_word_count;
    css_pending_selector_t sels[CSS_SEL_MAX];
    size_t sel_count;
    bool rule_is_root;
    bool rule_wide; /* The rule being read is inside a CSS_CTX_WIDE_RULES block. */
    browser_css_decl_t decl;
    css_late_t rule_late; /* Its var() color and background; len 0 for none. */
};

/* The built-in UA sheet: what Bruce hides and the default heading sizes. */
static const char CSS_UA_SHEET[] =
    "head,script,style,template,title,meta,link,base,svg,select,datalist,iframe,object,embed,video,audio,"
    "canvas,map,input,textarea,dialog{display:none}"
    "h1{font-size:2em;font-weight:bold}h2{font-size:1.5em;font-weight:bold}"
    "h3{font-size:1.17em;font-weight:bold}h4{font-weight:bold}"
    "h5{font-size:.83em;font-weight:bold}h6{font-size:.67em;font-weight:bold}"
    "b,strong,th,dt{font-weight:bold}center,th{text-align:center}";

/* ---- Small helpers --------------------------------------------------------- */

static bool css__is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static void css__trim(const char **text, size_t *len) {
    while (*len > 0 && css__is_space(**text)) {
        (*text)++;
        (*len)--;
    }
    while (*len > 0 && css__is_space((*text)[*len - 1])) (*len)--;
}

static bool css__equals(const char *text, size_t len, const char *word) {
    size_t word_len = strlen(word);
    return len == word_len && strncasecmp(text, word, len) == 0;
}

static bool css__starts_with(const char *text, size_t len, const char *prefix) {
    size_t prefix_len = strlen(prefix);
    return len >= prefix_len && strncasecmp(text, prefix, prefix_len) == 0;
}

#define CSS_FNV_OFFSET 2166136261u
#define CSS_FNV_PRIME 16777619u

static uint32_t css__hash_byte(uint32_t hash, uint8_t byte) { return (hash ^ byte) * CSS_FNV_PRIME; }

static uint32_t css__hash_finish(uint32_t hash) { return hash == 0 ? 1u : hash; }

uint32_t browser_css__hash(const char *text, size_t len) {
    uint32_t hash = CSS_FNV_OFFSET;
    for (size_t i = 0; i < len; ++i) hash = css__hash_byte(hash, (uint8_t)text[i]);
    return css__hash_finish(hash);
}

/* Finds the ')' matching the '(' just before `start`; returns len when unmatched. */
static size_t css__close_paren(const char *text, size_t len, size_t start) {
    int depth = 1;
    for (size_t i = start; i < len; ++i) {
        if (text[i] == '(') depth++;
        else if (text[i] == ')' && --depth == 0) return i;
    }
    return len;
}

static bool css__ext_append(const void **data, size_t *bytes, size_t *count, const void *item, size_t size,
                            size_t max_count) {
    if (*count >= max_count) return false;
    if (!browser_ext__reserve(data, bytes, *count * size, size, 16u * size, max_count * size)) return false;
    if (memory__external_memcpy(*data, *count * size, item, size) != BRUCE_OK) return false;
    (*count)++;
    return true;
}

/* ---- Values ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint32_t rgb;
} css_named_color_t;

static const css_named_color_t CSS_NAMED_COLORS[] = {
    {"black", 0x000000},     {"white", 0xffffff},      {"red", 0xff0000},        {"green", 0x008000},
    {"blue", 0x0000ff},      {"yellow", 0xffff00},     {"orange", 0xffa500},     {"purple", 0x800080},
    {"gray", 0x808080},      {"grey", 0x808080},       {"silver", 0xc0c0c0},     {"maroon", 0x800000},
    {"navy", 0x000080},      {"teal", 0x008080},       {"olive", 0x808000},      {"lime", 0x00ff00},
    {"aqua", 0x00ffff},      {"cyan", 0x00ffff},       {"fuchsia", 0xff00ff},    {"magenta", 0xff00ff},
    {"pink", 0xffc0cb},      {"brown", 0xa52a2a},      {"gold", 0xffd700},       {"indigo", 0x4b0082},
    {"violet", 0xee82ee},    {"crimson", 0xdc143c},    {"darkgray", 0xa9a9a9},   {"darkgrey", 0xa9a9a9},
    {"lightgray", 0xd3d3d3}, {"lightgrey", 0xd3d3d3},  {"dimgray", 0x696969},    {"whitesmoke", 0xf5f5f5},
    {"darkblue", 0x00008b},  {"darkred", 0x8b0000},    {"darkgreen", 0x006400},  {"lightblue", 0xadd8e6},
    {"steelblue", 0x4682b4}, {"tomato", 0xff6347},     {"coral", 0xff7f50},      {"salmon", 0xfa8072},
    {"beige", 0xf5f5dc},     {"ivory", 0xfffff0},      {"khaki", 0xf0e68c},      {"tan", 0xd2b48c},
    {"chocolate", 0xd2691e}, {"orangered", 0xff4500},  {"royalblue", 0x4169e1},  {"slategray", 0x708090},
    {"seagreen", 0x2e8b57},  {"skyblue", 0x87ceeb},    {"turquoise", 0x40e0d0},  {"darkorange", 0xff8c00},
    {"limegreen", 0x32cd32}, {"forestgreen", 0x228b22}, {"gainsboro", 0xdcdcdc}, {"lavender", 0xe6e6fa},
    {"linen", 0xfaf0e6},     {"snow", 0xfffafa},       {"aliceblue", 0xf0f8ff},  {"ghostwhite", 0xf8f8ff},
};

static int css__hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint8_t css__channel(float value) {
    if (value < 0.0f) value = 0.0f;
    if (value > 1.0f) value = 1.0f;
    return (uint8_t)lroundf(value * 255.0f);
}

static uint32_t css__rgb(float r, float g, float b, float alpha) {
    if (alpha < 0.5f) return BROWSER_CSS_TRANSPARENT; /* Mostly see-through: the background shows. */
    return 0xFF000000u | (uint32_t)css__channel(r) << 16 | (uint32_t)css__channel(g) << 8 | css__channel(b);
}

/* Reads up to 4 numbers of a color function: "1 2 3 / .5" or "1, 2, 3, .5".
 * `percent[i]` says whether number i had a '%'; "none" reads as 0. */
static size_t css__color_args(const char *text, size_t len, float values[4], bool percent[4]) {
    char args[96];
    if (len >= sizeof(args)) return 0;
    memcpy(args, text, len);
    args[len] = '\0';
    size_t count = 0;
    char *p = args;
    while (*p != '\0' && count < 4) {
        while (*p == ' ' || *p == ',' || *p == '/' || *p == '\t') p++;
        if (*p == '\0') break;
        if (strncasecmp(p, "none", 4) == 0) {
            values[count] = 0.0f;
            percent[count++] = false;
            p += 4;
            continue;
        }
        char *end = NULL;
        float value = strtof(p, &end);
        if (end == p) return 0;
        percent[count] = *end == '%';
        values[count++] = value;
        p = end;
        while (*p != '\0' && *p != ' ' && *p != ',' && *p != '/') p++; /* A unit such as "deg". */
    }
    return count;
}

static float css__hue_to_rgb(float p, float q, float t) {
    if (t < 0.0f) t += 1.0f;
    if (t > 1.0f) t -= 1.0f;
    if (t < 1.0f / 6.0f) return p + (q - p) * 6.0f * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3.0f) return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    return p;
}

static float css__srgb_gamma(float linear) {
    if (linear <= 0.0031308f) return 12.92f * linear;
    return 1.055f * powf(linear, 1.0f / 2.4f) - 0.055f;
}

static float css__alpha(const float values[4], const bool percent[4], size_t count) {
    if (count < 4) return 1.0f;
    return percent[3] ? values[3] / 100.0f : values[3];
}

/* Parses a color; keywords that mean "the parent's color" give BROWSER_CSS_INHERIT. */
static bool css__parse_color(const char *text, size_t len, uint32_t *out) {
    css__trim(&text, &len);
    if (len == 0) return false;
    if (text[0] == '#') {
        int digits[8];
        size_t n = len - 1;
        if (n != 3 && n != 4 && n != 6 && n != 8) return false;
        for (size_t i = 0; i < n; ++i) {
            digits[i] = css__hex_digit(text[1 + i]);
            if (digits[i] < 0) return false;
        }
        int r, g, b, a = 255;
        if (n <= 4) {
            r = digits[0] * 17;
            g = digits[1] * 17;
            b = digits[2] * 17;
            if (n == 4) a = digits[3] * 17;
        } else {
            r = digits[0] * 16 + digits[1];
            g = digits[2] * 16 + digits[3];
            b = digits[4] * 16 + digits[5];
            if (n == 8) a = digits[6] * 16 + digits[7];
        }
        *out = css__rgb(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
        return true;
    }

    const char *open = memchr(text, '(', len);
    if (open != NULL) {
        size_t name_len = (size_t)(open - text);
        size_t start = name_len + 1;
        size_t close = css__close_paren(text, len, start);
        float v[4];
        bool pct[4];
        size_t count = css__color_args(text + start, close - start, v, pct);
        if (count < 3) return false;
        float alpha = css__alpha(v, pct, count);
        if (css__equals(text, name_len, "rgb") || css__equals(text, name_len, "rgba")) {
            for (int i = 0; i < 3; ++i) v[i] = pct[i] ? v[i] / 100.0f : v[i] / 255.0f;
            *out = css__rgb(v[0], v[1], v[2], alpha);
            return true;
        }
        if (css__equals(text, name_len, "hsl") || css__equals(text, name_len, "hsla")) {
            float h = fmodf(v[0], 360.0f) / 360.0f, s = v[1] / 100.0f, l = v[2] / 100.0f;
            if (h < 0.0f) h += 1.0f;
            float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
            float p = 2.0f * l - q;
            *out = css__rgb(
                css__hue_to_rgb(p, q, h + 1.0f / 3.0f), css__hue_to_rgb(p, q, h), css__hue_to_rgb(p, q, h - 1.0f / 3.0f),
                alpha
            );
            return true;
        }
        if (css__equals(text, name_len, "oklch")) {
            float lightness = pct[0] ? v[0] / 100.0f : v[0];
            float chroma = pct[1] ? v[1] * 0.4f / 100.0f : v[1];
            float hue = v[2] * 3.14159265f / 180.0f;
            float a = chroma * cosf(hue), b = chroma * sinf(hue);
            float l_ = lightness + 0.3963377774f * a + 0.2158037573f * b;
            float m_ = lightness - 0.1055613458f * a - 0.0638541728f * b;
            float s_ = lightness - 0.0894841775f * a - 1.2914855480f * b;
            float l3 = l_ * l_ * l_, m3 = m_ * m_ * m_, s3 = s_ * s_ * s_;
            float r = 4.0767416621f * l3 - 3.3077115913f * m3 + 0.2309699292f * s3;
            float g = -1.2684380046f * l3 + 2.6097574011f * m3 - 0.3413193965f * s3;
            float bl = -0.0041960863f * l3 - 0.7034186147f * m3 + 1.7076147010f * s3;
            *out = css__rgb(css__srgb_gamma(r), css__srgb_gamma(g), css__srgb_gamma(bl), alpha);
            return true;
        }
        return false;
    }

    if (css__equals(text, len, "transparent")) {
        *out = BROWSER_CSS_TRANSPARENT;
        return true;
    }
    if (css__equals(text, len, "currentcolor") || css__equals(text, len, "inherit") ||
        css__equals(text, len, "initial") || css__equals(text, len, "unset") || css__equals(text, len, "revert")) {
        *out = BROWSER_CSS_INHERIT;
        return true;
    }
    for (size_t i = 0; i < sizeof(CSS_NAMED_COLORS) / sizeof(CSS_NAMED_COLORS[0]); ++i) {
        if (css__equals(text, len, CSS_NAMED_COLORS[i].name)) {
            *out = 0xFF000000u | CSS_NAMED_COLORS[i].rgb;
            return true;
        }
    }
    return false;
}

/* A length in px for @media; em and rem count as 16 px. */
static bool css__media_length(const char *text, size_t len, float *out_px) {
    char number[32];
    css__trim(&text, &len);
    if (len == 0 || len >= sizeof(number)) return false;
    memcpy(number, text, len);
    number[len] = '\0';
    char *end = NULL;
    float value = strtof(number, &end);
    if (end == number) return false;
    if (strncasecmp(end, "em", 2) == 0 || strncasecmp(end, "rem", 3) == 0) value *= 16.0f;
    *out_px = value;
    return true;
}

static bool css__parse_font_size(const browser_css_t *css, const char *text, size_t len, browser_css_decl_t *decl) {
    static const struct {
        const char *name;
        float px;
    } KEYWORDS[] = {
        {"xx-small", 9},  {"x-small", 10},  {"small", 13},     {"medium", 16},
        {"large", 18},    {"x-large", 24},  {"xx-large", 32},  {"xxx-large", 48},
    };
    css__trim(&text, &len);
    for (size_t i = 0; i < sizeof(KEYWORDS) / sizeof(KEYWORDS[0]); ++i) {
        if (css__equals(text, len, KEYWORDS[i].name)) {
            decl->font_size = KEYWORDS[i].px;
            decl->font_size_unit = BROWSER_CSS_SIZE_PX;
            return true;
        }
    }
    float em = 0.0f;
    if (css__equals(text, len, "smaller")) em = 0.83f;
    else if (css__equals(text, len, "larger")) em = 1.2f;
    else if (css__equals(text, len, "inherit") || css__equals(text, len, "unset")) em = 1.0f;
    if (em > 0.0f) {
        decl->font_size = em;
        decl->font_size_unit = BROWSER_CSS_SIZE_EM;
        return true;
    }

    char number[32];
    if (len == 0 || len >= sizeof(number)) return false;
    memcpy(number, text, len);
    number[len] = '\0';
    char *unit = NULL;
    float value = strtof(number, &unit);
    if (unit == number || value <= 0.0f) return false;
    browser_css_size_unit_t size_unit = BROWSER_CSS_SIZE_PX;
    if (strcasecmp(unit, "px") == 0) {
    } else if (strcasecmp(unit, "pt") == 0) {
        value = value * 4.0f / 3.0f;
    } else if (strcasecmp(unit, "em") == 0) {
        size_unit = BROWSER_CSS_SIZE_EM;
    } else if (strcasecmp(unit, "rem") == 0) {
        size_unit = BROWSER_CSS_SIZE_REM;
    } else if (strcmp(unit, "%") == 0) {
        size_unit = BROWSER_CSS_SIZE_EM;
        value /= 100.0f;
    } else if (strcasecmp(unit, "ex") == 0 || strcasecmp(unit, "ch") == 0) {
        size_unit = BROWSER_CSS_SIZE_EM;
        value /= 2.0f;
    } else if (strcasecmp(unit, "vw") == 0) {
        value = value * (float)css->viewport_width / 100.0f;
    } else if (strcasecmp(unit, "vh") == 0) {
        value = value * (float)css->viewport_height / 100.0f;
    } else {
        return false;
    }
    decl->font_size = value;
    decl->font_size_unit = (uint8_t)size_unit;
    return true;
}

/* True for a clip that leaves nothing visible: rect() of 1px or less each
 * side, or clip-path inset() of half or more -- the "visually hidden" pattern. */
static uint8_t css__parse_clip(const char *text, size_t len) {
    bool rect = css__starts_with(text, len, "rect(");
    if (!rect && !css__starts_with(text, len, "inset(")) return 0;
    size_t i = rect ? 5 : 6;
    int numbers = 0;
    while (i < len && text[i] != ')') {
        if (isdigit((unsigned char)text[i]) || text[i] == '.') {
            float value = strtof(text + i, NULL);
            while (i < len && (isdigit((unsigned char)text[i]) || text[i] == '.')) i++;
            bool percent = i < len && text[i] == '%';
            if (rect ? value > 1.0f : !(percent && value >= 50.0f)) return 0;
            numbers++;
            continue;
        }
        i++;
    }
    return numbers > 0;
}

static uint8_t css__parse_display(const char *text, size_t len) {
    size_t word = 0;
    while (word < len && !css__is_space(text[word])) word++;
    if (css__equals(text, word, "none")) return BROWSER_CSS_DISPLAY_NONE;
    if (css__starts_with(text, word, "inline") || css__equals(text, word, "contents")) {
        return BROWSER_CSS_DISPLAY_INLINE;
    }
    if (css__equals(text, word, "block") || css__equals(text, word, "flex") || css__equals(text, word, "grid") ||
        css__equals(text, word, "list-item") || css__equals(text, word, "table") ||
        css__equals(text, word, "flow-root") || css__starts_with(text, word, "table-")) {
        return BROWSER_CSS_DISPLAY_BLOCK;
    }
    return 0;
}

static uint8_t css__parse_align(const char *text, size_t len) {
    if (css__equals(text, len, "left") || css__equals(text, len, "start") || css__equals(text, len, "justify") ||
        css__equals(text, len, "-webkit-left")) {
        return BROWSER_CSS_ALIGN_LEFT;
    }
    if (css__equals(text, len, "center") || css__equals(text, len, "-webkit-center")) return BROWSER_CSS_ALIGN_CENTER;
    if (css__equals(text, len, "right") || css__equals(text, len, "end") || css__equals(text, len, "-webkit-right")) {
        return BROWSER_CSS_ALIGN_RIGHT;
    }
    return 0;
}

static bool css__parse_weight(const char *text, size_t len, uint8_t *out_bold) {
    if (css__equals(text, len, "bold") || css__equals(text, len, "bolder")) *out_bold = 1;
    else if (css__equals(text, len, "normal") || css__equals(text, len, "lighter")) *out_bold = 0;
    else if (len > 0 && isdigit((unsigned char)text[0])) *out_bold = atoi(text) >= 600;
    else return false;
    return true;
}

/* `background` shorthand: its color is any part that reads as one. */
static bool css__parse_background(const char *text, size_t len, uint32_t *out) {
    size_t i = 0;
    while (i < len) {
        while (i < len && css__is_space(text[i])) i++;
        size_t start = i;
        while (i < len && !css__is_space(text[i])) {
            if (text[i] == '(') i = css__close_paren(text, len, i + 1);
            if (i < len) i++;
        }
        uint32_t color;
        if (i > start && css__parse_color(text + start, i - start, &color)) {
            *out = color == BROWSER_CSS_INHERIT ? BROWSER_CSS_TRANSPARENT : color;
            return true;
        }
    }
    *out = BROWSER_CSS_TRANSPARENT; /* The shorthand resets the color it doesn't name. */
    return true;
}

/* ---- Custom properties --------------------------------------------------------- */

static const css_var_t *css__find_var(const browser_css_t *css, uint32_t hash) {
    for (size_t i = css->var_count; i > 0; --i) {
        if (css->vars[i - 1].hash == hash) return &css->vars[i - 1];
    }
    return NULL;
}

static void css__define_var(browser_css_t *css, const char *name, size_t name_len, const char *value, size_t len) {
    if (len > CSS_VAR_VALUE_MAX) return;
    size_t offset = css->var_text_len;
    if (offset + len > 0xFFFFu) return;
    if (len > 0) {
        if (!browser_ext__reserve(
                (const void **)&css->var_text, &css->var_text_bytes, css->var_text_len, len, 1024u, CSS_MAX_VAR_BYTES
            )) {
            return;
        }
        if (memory__external_memcpy(css->var_text, offset, value, len) != BRUCE_OK) return;
        css->var_text_len += len;
    }
    css_var_t var = {.hash = browser_css__hash(name, name_len), .offset = (uint16_t)offset, .len = (uint16_t)len};
    /* Newest wins: css__find_var() searches from the end. */
    (void)css__ext_append(
        (const void **)&css->vars, &css->var_bytes, &css->var_count, &var, sizeof(var), CSS_MAX_VARS
    );
}

/* Copies `text` to `out` with every var() replaced; -1 when one can't be. */
static int css__expand(const browser_css_t *css, const char *text, size_t len, char *out, size_t cap, int depth) {
    if (depth > CSS_VAR_DEPTH_MAX) return -1;
    size_t o = 0;
    size_t i = 0;
    while (i < len) {
        bool at_var = len - i >= 4 && strncasecmp(text + i, "var(", 4) == 0 &&
                      (i == 0 || !(isalnum((unsigned char)text[i - 1]) || text[i - 1] == '-'));
        if (!at_var) {
            if (o + 1 >= cap) return -1;
            out[o++] = text[i++];
            continue;
        }
        size_t start = i + 4;
        size_t close = css__close_paren(text, len, start);
        size_t comma = start;
        int nest = 0;
        while (comma < close && !(text[comma] == ',' && nest == 0)) {
            if (text[comma] == '(') nest++;
            else if (text[comma] == ')') nest--;
            comma++;
        }
        const char *name = text + start;
        size_t name_len = comma - start;
        css__trim(&name, &name_len);
        const css_var_t *var = css__find_var(css, browser_css__hash(name, name_len));
        int n;
        if (var != NULL) {
            n = css__expand(css, css->var_text + var->offset, var->len, out + o, cap - o, depth + 1);
        } else if (comma < close) {
            n = css__expand(css, text + comma + 1, close - comma - 1, out + o, cap - o, depth + 1);
        } else {
            return -1;
        }
        if (n < 0) return -1;
        o += (size_t)n;
        i = close < len ? close + 1 : len;
    }
    out[o] = '\0';
    return (int)o;
}

/* ---- Declarations ---------------------------------------------------------------- */

/* Keep variable expressions until the selector actually matches. Rewriting
 * old declarations as each stylesheet arrives would rewrite flash-backed pages. */
static bool css__keep_color(browser_css_t *css, int slot, const char *value, size_t len, bool shorthand) {
    if (len > UINT8_MAX || css->late_count >= CSS_MAX_LATE) return false;
    size_t i = 0;
    while (i + 4 <= len && strncasecmp(value + i, "var(", 4) != 0) ++i;
    if (i + 4 > len) return false;
    size_t offset = css->late_text_len;
    if (!browser_ext__reserve((const void **)&css->late_text, &css->late_text_bytes, offset, len,
                              1024u, CSS_MAX_LATE_BYTES) ||
        memory__external_memcpy(css->late_text, offset, value, len) != BRUCE_OK) return false;
    css->rule_late.offset[slot] = (uint16_t)offset;
    css->rule_late.len[slot] = (uint8_t)len;
    if (slot == 1) css->rule_late.shorthand = shorthand;
    css->late_text_len += len;
    return true;
}

static void css__resolve_colors(const browser_css_t *css, browser_css_decl_t *decl) {
    const css_late_t *late = &css->late[decl->late - 1];
    for (int slot = 0; slot < 2; ++slot) {
        if (!late->len[slot]) continue;
        char expanded[CSS_VALUE_MAX];
        int len = css__expand(css, css->late_text + late->offset[slot], late->len[slot],
                              expanded, sizeof(expanded), 0);
        if (len <= 0) continue;
        const char *text = expanded;
        size_t size = (size_t)len;
        css__trim(&text, &size);
        uint32_t color;
        bool ok = slot && late->shorthand ? css__parse_background(text, size, &color)
                                          : css__parse_color(text, size, &color);
        if (!ok) continue;
        if (slot) decl->background = color == BROWSER_CSS_INHERIT ? BROWSER_CSS_TRANSPARENT : color;
        else decl->color = color;
        decl->set |= slot ? BROWSER_CSS_PROP_BACKGROUND : BROWSER_CSS_PROP_COLOR;
    }
}

static void css__declaration(browser_css_t *css, const char *text, size_t len, browser_css_decl_t *decl, bool define_vars) {
    const char *colon = memchr(text, ':', len);
    if (colon == NULL) return;
    const char *name = text;
    size_t name_len = (size_t)(colon - text);
    const char *value = colon + 1;
    size_t value_len = len - name_len - 1;
    css__trim(&name, &name_len);
    css__trim(&value, &value_len);

    bool important = false;
    if (value_len >= 9 && strncasecmp(value + value_len - 9, "important", 9) == 0) {
        size_t bang = value_len - 9;
        while (bang > 0 && css__is_space(value[bang - 1])) bang--;
        if (bang > 0 && value[bang - 1] == '!') {
            important = true;
            value_len = bang - 1;
            css__trim(&value, &value_len);
        }
    }

    if (name_len > 2 && name[0] == '-' && name[1] == '-') {
        if (define_vars) css__define_var(css, name, name_len, value, value_len);
        return;
    }

    uint8_t prop;
    if (css__equals(name, name_len, "display")) prop = BROWSER_CSS_PROP_DISPLAY;
    else if (css__equals(name, name_len, "color")) prop = BROWSER_CSS_PROP_COLOR;
    else if (css__equals(name, name_len, "background-color") || css__equals(name, name_len, "background")) {
        prop = BROWSER_CSS_PROP_BACKGROUND;
    } else if (css__equals(name, name_len, "text-align")) prop = BROWSER_CSS_PROP_ALIGN;
    else if (css__equals(name, name_len, "font-size")) prop = BROWSER_CSS_PROP_FONT_SIZE;
    else if (css__equals(name, name_len, "font-weight")) prop = BROWSER_CSS_PROP_WEIGHT;
    else if (css__equals(name, name_len, "visibility")) prop = BROWSER_CSS_PROP_VISIBILITY;
    else if (css__equals(name, name_len, "clip") || css__equals(name, name_len, "clip-path")) prop = BROWSER_CSS_PROP_CLIP;
    else return;
    /* Within one block an !important declaration beats a later normal one. */
    if (!important && (decl->important & prop) != 0) return;

    bool stored_color = decl == &css->decl && !css->rule_wide &&
                        (prop == BROWSER_CSS_PROP_COLOR || prop == BROWSER_CSS_PROP_BACKGROUND);
    int slot = prop == BROWSER_CSS_PROP_BACKGROUND;
    if (stored_color && css__keep_color(css, slot, value, value_len, css__equals(name, name_len, "background"))) {
        if (important) decl->important |= prop;
        return;
    }
    char expanded[CSS_VALUE_MAX];
    int expanded_len = css__expand(css, value, value_len, expanded, sizeof(expanded), 0);
    if (expanded_len <= 0) return;
    const char *v = expanded;
    size_t vlen = (size_t)expanded_len;
    css__trim(&v, &vlen);

    bool ok = false;
    switch (prop) {
    case BROWSER_CSS_PROP_DISPLAY:
        decl->display = css__parse_display(v, vlen);
        ok = decl->display != 0;
        break;
    case BROWSER_CSS_PROP_COLOR: ok = css__parse_color(v, vlen, &decl->color); break;
    case BROWSER_CSS_PROP_BACKGROUND:
        if (css__equals(name, name_len, "background")) {
            ok = css__parse_background(v, vlen, &decl->background);
        } else {
            ok = css__parse_color(v, vlen, &decl->background);
            if (ok && decl->background == BROWSER_CSS_INHERIT) decl->background = BROWSER_CSS_TRANSPARENT;
        }
        break;
    case BROWSER_CSS_PROP_ALIGN:
        decl->align = css__parse_align(v, vlen);
        ok = decl->align != 0;
        break;
    case BROWSER_CSS_PROP_FONT_SIZE: ok = css__parse_font_size(css, v, vlen, decl); break;
    case BROWSER_CSS_PROP_WEIGHT: ok = css__parse_weight(v, vlen, &decl->bold); break;
    case BROWSER_CSS_PROP_CLIP:
        decl->clipped = css__parse_clip(v, vlen);
        ok = true;
        break;
    case BROWSER_CSS_PROP_VISIBILITY:
        ok = css__equals(v, vlen, "hidden") || css__equals(v, vlen, "collapse") || css__equals(v, vlen, "visible");
        decl->hidden = !css__equals(v, vlen, "visible");
        break;
    default: break;
    }
    if (!ok) return;
    if (stored_color) css->rule_late.len[slot] = 0;
    decl->set |= prop;
    if (important) decl->important |= prop;
}

/* Runs `css__declaration()` on each ';'-separated part of a block's text. */
static void css__declarations(browser_css_t *css, const char *text, size_t len, browser_css_decl_t *decl) {
    size_t start = 0;
    int paren = 0;
    char quote = 0;
    for (size_t i = 0; i <= len; ++i) {
        char c = i < len ? text[i] : ';';
        if (quote != 0) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '(') paren++;
        else if (c == ')' && paren > 0) paren--;
        else if (c == ';' && paren == 0) {
            if (i > start) css__declaration(css, text + start, i - start, decl, false);
            start = i + 1;
        }
    }
}

void browser_css__parse_inline(browser_css_t *css, const char *style, size_t len, browser_css_decl_t *out_decl) {
    memset(out_decl, 0, sizeof(*out_decl));
    if (css == NULL || style == NULL) return;
    css__declarations(css, style, len, out_decl);
}

/* ---- Selectors ----------------------------------------------------------------- */

static bool css__ident_char(char c) {
    return isalnum((unsigned char)c) || c == '-' || c == '_' || (unsigned char)c >= 0x80 || c == '\\';
}

/* Hashes the identifier at text[*i], decoding escapes; 0 when there is none. */
static uint32_t css__read_ident(const char *text, size_t len, size_t *i, bool lowercase) {
    uint32_t hash = CSS_FNV_OFFSET;
    size_t start = *i;
    while (*i < len && css__ident_char(text[*i])) {
        char c = text[(*i)++];
        if (c != '\\') {
            hash = css__hash_byte(hash, (uint8_t)(lowercase ? tolower((unsigned char)c) : c));
            continue;
        }
        if (*i >= len) break;
        if (css__hex_digit(text[*i]) < 0) {
            hash = css__hash_byte(hash, (uint8_t)text[(*i)++]);
            continue;
        }
        uint32_t code = 0;
        for (int n = 0; n < 6 && *i < len && css__hex_digit(text[*i]) >= 0; ++n) {
            code = code * 16u + (uint32_t)css__hex_digit(text[(*i)++]);
        }
        if (*i < len && css__is_space(text[*i])) (*i)++;
        /* As UTF-8, the way the same character arrives in a class attribute. */
        if (code < 0x80) {
            hash = css__hash_byte(hash, (uint8_t)code);
        } else if (code < 0x800) {
            hash = css__hash_byte(hash, (uint8_t)(0xC0 | (code >> 6)));
            hash = css__hash_byte(hash, (uint8_t)(0x80 | (code & 0x3F)));
        } else {
            hash = css__hash_byte(hash, (uint8_t)(0xE0 | ((code >> 12) & 0x0F)));
            hash = css__hash_byte(hash, (uint8_t)(0x80 | ((code >> 6) & 0x3F)));
            hash = css__hash_byte(hash, (uint8_t)(0x80 | (code & 0x3F)));
        }
    }
    return *i > start ? css__hash_finish(hash) : 0;
}

typedef struct {
    uint8_t ids, classes, tags;
} css_specificity_t;

/* Parses the an+b of :nth-child(): "odd", "even", "3", "2n", "-n+3", "2n + 1". "of S" isn't supported. */
static bool css__parse_nth(const char *text, size_t len, int16_t *out_a, int16_t *out_b) {
    css__trim(&text, &len);
    if (css__equals(text, len, "odd")) {
        *out_a = 2;
        *out_b = 1;
        return true;
    }
    if (css__equals(text, len, "even")) {
        *out_a = 2;
        *out_b = 0;
        return true;
    }
    size_t i = 0;
    int a = 0, b = 0, sign = 1;
    if (i < len && (text[i] == '+' || text[i] == '-')) sign = text[i++] == '-' ? -1 : 1;
    int value = 0;
    bool digits = false;
    while (i < len && isdigit((unsigned char)text[i]) && value < 10000) {
        value = value * 10 + (text[i++] - '0');
        digits = true;
    }
    if (i < len && (text[i] == 'n' || text[i] == 'N')) {
        a = sign * (digits ? value : 1);
        i++;
        while (i < len && css__is_space(text[i])) i++;
        if (i < len) {
            if (text[i] != '+' && text[i] != '-') return false;
            sign = text[i++] == '-' ? -1 : 1;
            while (i < len && css__is_space(text[i])) i++;
            value = 0;
            digits = false;
            while (i < len && isdigit((unsigned char)text[i]) && value < 10000) {
                value = value * 10 + (text[i++] - '0');
                digits = true;
            }
            if (!digits) return false;
            b = sign * value;
        }
    } else {
        if (!digits) return false;
        b = sign * value;
    }
    if (i != len) return false;
    *out_a = (int16_t)a;
    *out_b = (int16_t)b;
    return true;
}

/* True when the `index`th child (from 1) is one of a*n+b for some n >= 0. */
static bool css__nth_matches(int a, int b, int index) {
    if (a == 0) return index == b;
    int steps = index - b;
    return steps % a == 0 && steps / a >= 0;
}

/* True for a pseudo-class of user action -- :hover, :focus and the like --
 * which never holds in Bruce, where page elements aren't hovered or focused. */
static bool css__user_action(const char *text, size_t len) {
    css__trim(&text, &len);
    if (len < 2 || text[0] != ':') return false;
    text++;
    len--;
    return css__equals(text, len, "hover") || css__equals(text, len, "focus") || css__equals(text, len, "active") ||
           css__equals(text, len, "focus-within") || css__equals(text, len, "focus-visible") ||
           css__equals(text, len, "visited");
}

/* True for an attribute value that names a dark color scheme: "dark",
 * "dark_dimmed", MkDocs' "slate" and the like. */
static bool css__dark_scheme(const char *text, size_t len) {
    for (size_t k = 0; k + 4 <= len; ++k) {
        if (strncasecmp(text + k, "dark", 4) == 0) return true;
    }
    return css__equals(text, len, "slate") || css__equals(text, len, "night") || css__equals(text, len, "black");
}

/* An attribute selector. Bruce keeps no attributes beyond class and id, so
 * only [attr=dark-scheme] means something: like prefers-color-scheme, it is
 * taken to hold, so a page's dark theme is the one used. Any other is false. */
static bool css__parse_attribute(const char *text, size_t len, size_t *i, css_compound_t *compound, css_specificity_t *spec) {
    size_t close = *i + 1;
    while (close < len && text[close] != ']') close++;
    if (close >= len) return false;
    const char *eq = memchr(text + *i, '=', close - *i);
    if (eq == NULL || (eq[-1] != '[' && !css__ident_char(eq[-1]) && eq[-1] != '~')) return false;
    const char *value = eq + 1;
    size_t value_len = (size_t)(text + close - value);
    css__trim(&value, &value_len);
    if (value_len >= 2 && (value[0] == '"' || value[0] == '\'') && value[value_len - 1] == value[0]) {
        value++;
        value_len -= 2;
    }
    const char *name = text + *i + 1;
    size_t name_len = (size_t)(eq - name);
    css__trim(&name, &name_len);
    if (css__dark_scheme(value, value_len)) compound->scheme = true;
    else if (css__equals(name, name_len, "data-md-color-primary")) compound->palette = true;
    else return false;
    compound->any = true;
    spec->classes++;
    *i = close + 1;
    return true;
}

/* Parses one simple selector at text[*i] into `compound`. */
static bool css__parse_simple(const char *text, size_t len, size_t *i, css_compound_t *compound, css_specificity_t *spec) {
    char c = text[*i];
    if (c == '[') return css__parse_attribute(text, len, i, compound, spec);
    if (c == '*') {
        (*i)++;
        compound->any = true;
        return true;
    }
    if (c == '.' || c == '#') {
        (*i)++;
        uint32_t hash = css__read_ident(text, len, i, false);
        if (hash == 0) return false;
        if (c == '#') {
            compound->id = hash;
            spec->ids++;
        } else {
            if (compound->class_count >= CSS_CLASSES_MAX) return false;
            compound->classes[compound->class_count++] = hash;
            spec->classes++;
        }
        compound->any = true;
        return true;
    }
    if (c == ':') {
        (*i)++;
        if (*i < len && text[*i] == ':') return false; /* A pseudo-element: nothing Bruce draws. */
        size_t name_start = *i;
        while (*i < len && (isalnum((unsigned char)text[*i]) || text[*i] == '-')) (*i)++;
        const char *name = text + name_start;
        size_t name_len = *i - name_start;
        if (css__equals(name, name_len, "root") || css__equals(name, name_len, "host")) {
            compound->root = true;
            compound->any = true;
            spec->classes++;
            return true;
        }
        if (css__equals(name, name_len, "link") || css__equals(name, name_len, "any-link")) {
            compound->any = true;
            spec->classes++;
            return true;
        }
        if (css__equals(name, name_len, "first-child")) {
            compound->nth = true;
            compound->nth_a = 0;
            compound->nth_b = 1;
            compound->any = true;
            spec->classes++;
            return true;
        }
        if (css__equals(name, name_len, "nth-child") && *i < len && text[*i] == '(') {
            size_t close = css__close_paren(text, len, *i + 1);
            if (close >= len || !css__parse_nth(text + *i + 1, close - *i - 1, &compound->nth_a, &compound->nth_b)) {
                return false;
            }
            compound->nth = true;
            compound->any = true;
            spec->classes++;
            *i = close + 1;
            return true;
        }
        if (css__equals(name, name_len, "not") && *i < len && text[*i] == '(') {
            size_t close = css__close_paren(text, len, *i + 1);
            if (close >= len) return false;
            if (css__user_action(text + *i + 1, close - *i - 1)) {
                /* Nothing is hovered, focused or pressed here, so :not() of it always holds. */
                compound->any = true;
                spec->classes++;
                *i = close + 1;
                return true;
            }
            if (compound->negate) return false; /* Only one other :not() per compound. */
            css_compound_t inner = {0};
            css_specificity_t inner_spec = {0};
            size_t j = *i + 1;
            while (j < close && css__is_space(text[j])) j++;
            if (j >= close || !css__parse_simple(text, close, &j, &inner, &inner_spec)) return false;
            while (j < close && css__is_space(text[j])) j++;
            if (j != close) return false; /* Only one simple selector inside. */
            if (inner.class_count == 1 && inner.id == 0 && inner.tag == 0 && !inner.root && !inner.nth) {
                compound->not_kind = CSS_NOT_CLASS;
                compound->not_hash = inner.classes[0];
            } else if (inner.id != 0 && inner.class_count == 0 && inner.tag == 0 && !inner.root && !inner.nth) {
                compound->not_kind = CSS_NOT_ID;
                compound->not_hash = inner.id;
            } else if (inner.tag != 0 && inner.class_count == 0 && inner.id == 0 && !inner.root && !inner.nth) {
                compound->not_kind = CSS_NOT_TAG;
                compound->not_hash = inner.tag;
            } else {
                return false;
            }
            compound->negate = true;
            compound->any = true;
            spec->ids += inner_spec.ids;
            spec->classes += inner_spec.classes;
            spec->tags += inner_spec.tags;
            *i = close + 1;
            return true;
        }
        bool is_where = css__equals(name, name_len, "where");
        if ((is_where || css__equals(name, name_len, "is")) && *i < len && text[*i] == '(') {
            size_t start = *i + 1;
            size_t close = css__close_paren(text, len, start);
            if (close >= len) return false;
            css_specificity_t inner = {0};
            size_t j = start;
            while (j < close) {
                /* Only one compound: a list or a combinator inside isn't supported. */
                if (!css__parse_simple(text, close, &j, compound, &inner)) return false;
            }
            if (!is_where) {
                spec->ids += inner.ids;
                spec->classes += inner.classes;
                spec->tags += inner.tags;
            }
            *i = close + 1;
            return true;
        }
        return false; /* :hover, :last-child and the rest never match here. */
    }
    if (css__ident_char(c) && c != '\\' && !isdigit((unsigned char)c)) {
        compound->tag = css__read_ident(text, len, i, true);
        if (compound->tag == 0) return false;
        compound->any = true;
        spec->tags++;
        return true;
    }
    return false;
}

/* Parses one selector (no commas) and adds it to the rule being read. */
static void css__add_selector(browser_css_t *css, const char *text, size_t len) {
    css__trim(&text, &len);
    if (len == 0 || css->sel_count >= CSS_SEL_MAX) return;
    css_compound_t compounds[CSS_COMPOUNDS_MAX];
    size_t n = 0;
    memset(&compounds[0], 0, sizeof(compounds[0]));
    css_specificity_t spec = {0};
    uint8_t pending = CSS_COMB_NONE;

    size_t i = 0;
    while (i < len) {
        char c = text[i];
        if (css__is_space(c)) {
            if (compounds[n].any && pending == CSS_COMB_NONE) pending = CSS_COMB_DESCENDANT;
            i++;
            continue;
        }
        if (c == '>') {
            if (!compounds[n].any) return;
            pending = CSS_COMB_CHILD;
            i++;
            continue;
        }
        if (pending != CSS_COMB_NONE) {
            if (n + 1 >= CSS_COMPOUNDS_MAX) return;
            n++;
            memset(&compounds[n], 0, sizeof(compounds[n]));
            compounds[n].comb = pending;
            pending = CSS_COMB_NONE;
        }
        if (!css__parse_simple(text, len, &i, &compounds[n], &spec)) return;
    }
    if (!compounds[n].any || pending != CSS_COMB_NONE) return;

    /* Material theme overrides pair the palette name with the color scheme
     * in either order. Never apply the standalone palette or light variants. */
    for (size_t k = 0; k <= n; ++k) {
        if (compounds[k].palette && !compounds[k].scheme) return;
    }

    /* Stored rightmost compound first, which is the order matching walks. */
    size_t offset = css->sel_word_count;
    for (size_t k = n + 1; k > 0; --k) {
        const css_compound_t *compound = &compounds[k - 1];
        size_t need = 5u + compound->class_count;
        if (css->sel_word_count + need > CSS_SEL_WORDS_MAX) {
            css->sel_word_count = offset;
            return;
        }
        uint32_t header = compound->class_count | (uint32_t)compound->comb << CSS_COMB_SHIFT;
        if (compound->tag != 0) header |= CSS_HAS_TAG;
        if (compound->id != 0) header |= CSS_HAS_ID;
        if (compound->root) header |= CSS_IS_ROOT;
        if (compound->nth) header |= CSS_HAS_NTH;
        if (compound->negate) header |= CSS_HAS_NOT | (uint32_t)compound->not_kind << CSS_NOT_SHIFT;
        css->sel_words[css->sel_word_count++] = header;
        if (compound->tag != 0) css->sel_words[css->sel_word_count++] = compound->tag;
        if (compound->id != 0) css->sel_words[css->sel_word_count++] = compound->id;
        if (compound->nth) {
            css->sel_words[css->sel_word_count++] = (uint32_t)(uint16_t)compound->nth_a << 16 | (uint16_t)compound->nth_b;
        }
        if (compound->negate) css->sel_words[css->sel_word_count++] = compound->not_hash;
        for (size_t c = 0; c < compound->class_count; ++c) {
            css->sel_words[css->sel_word_count++] = compound->classes[c];
        }
    }

    const css_compound_t *right = &compounds[n];
    uint32_t key = right->class_count > 0 ? right->classes[0] : right->id != 0 ? right->id : right->tag;
    css->sels[css->sel_count++] = (css_pending_selector_t){
        .offset = (uint16_t)offset,
        .count = (uint8_t)(css->sel_word_count - offset),
        .key = key,
        .specificity = (uint32_t)spec.ids << 16 | (uint32_t)spec.classes << 8 | spec.tags,
    };
    /* [data-theme=dark] alone sits on <html> or <body>: its variables are the page's. */
    bool scheme_only = right->scheme && right->tag == 0 && right->id == 0 && right->class_count == 0 &&
                       !right->nth && !right->negate;
    if (n == 0 && (right->root || right->tag == browser_css__hash("html", 4) || scheme_only)) css->rule_is_root = true;
}

static void css__parse_selectors(browser_css_t *css, const char *text, size_t len) {
    css->sel_count = 0;
    css->sel_word_count = 0;
    css->rule_is_root = false;
    size_t start = 0;
    int paren = 0;
    for (size_t i = 0; i <= len; ++i) {
        char c = i < len ? text[i] : ',';
        if (c == '(') paren++;
        else if (c == ')' && paren > 0) paren--;
        else if (c == '\\' && i + 1 < len) i++;
        else if (c == ',' && paren == 0) {
            css__add_selector(css, text + start, i - start);
            start = i + 1;
        }
    }
}

static void css__commit_rule(browser_css_t *css) {
    if (css->rule_wide) {
        /* Only "shown on a wider screen" matters from it. */
        if ((css->decl.set & BROWSER_CSS_PROP_DISPLAY) == 0 || css->decl.display == BROWSER_CSS_DISPLAY_NONE) return;
        css->decl.set = BROWSER_CSS_PROP_DISPLAY;
    }
    if (css->sel_count == 0 || css->decl_count >= CSS_MAX_DECLS) return;
    if ((css->rule_late.len[0] || css->rule_late.len[1]) &&
        css__ext_append((const void **)&css->late, &css->late_bytes, &css->late_count,
                        &css->rule_late, sizeof(css->rule_late), CSS_MAX_LATE)) {
        css->decl.late = (uint16_t)css->late_count;
    }
    if (!css->decl.set && !css->decl.late) return;
    uint16_t decl_index = (uint16_t)css->decl_count;
    if (!css__ext_append(
            (const void **)&css->decls, &css->decl_bytes, &css->decl_count, &css->decl, sizeof(css->decl),
            CSS_MAX_DECLS
        )) {
        return;
    }
    for (size_t s = 0; s < css->sel_count; ++s) {
        const css_pending_selector_t *sel = &css->sels[s];
        size_t words = css->word_count;
        if (words + sel->count > CSS_MAX_WORDS || css->rule_count >= CSS_MAX_RULES) return;
        if (!browser_ext__reserve(
                (const void **)&css->words, &css->word_bytes, words * sizeof(uint32_t), sel->count * sizeof(uint32_t),
                256u * sizeof(uint32_t), CSS_MAX_WORDS * sizeof(uint32_t)
            ) ||
            memory__external_memcpy(
                css->words, words * sizeof(uint32_t), &css->sel_words[sel->offset], sel->count * sizeof(uint32_t)
            ) != BRUCE_OK) {
            return;
        }
        css->word_count += sel->count;
        uint32_t bucket = sel->key % CSS_BUCKETS;
        css_rule_t rule = {
            .key = sel->key,
            .order = css->order++,
            .specificity = sel->specificity,
            .decl = decl_index,
            .next = css->buckets[bucket],
            .words = (uint16_t)words,
            .word_count = sel->count,
            .flags = (uint8_t)((css->user_agent ? 0 : CSS_RULE_AUTHOR) | (css->rule_wide ? CSS_RULE_WIDE : 0)),
        };
        uint16_t index = (uint16_t)css->rule_count;
        if (!css__ext_append(
                (const void **)&css->rules, &css->rule_bytes, &css->rule_count, &rule, sizeof(rule), CSS_MAX_RULES
            )) {
            return;
        }
        css->buckets[bucket] = index;
    }
}

/* ---- @media ------------------------------------------------------------------------ */

static bool css__media_dimension(const browser_css_t *css, const char *name, size_t len, float *out) {
    if (css__equals(name, len, "width")) *out = (float)css->viewport_width;
    else if (css__equals(name, len, "height")) *out = (float)css->viewport_height;
    else return false;
    return true;
}

static bool css__compare(float a, const char *op, size_t op_len, float b) {
    if (css__equals(op, op_len, "<")) return a < b;
    if (css__equals(op, op_len, "<=")) return a <= b;
    if (css__equals(op, op_len, ">")) return a > b;
    if (css__equals(op, op_len, ">=")) return a >= b;
    if (css__equals(op, op_len, "=")) return fabsf(a - b) < 0.5f;
    return false;
}

/* (width >= 48rem), (400px < width <= 700px) and the like. */
static bool css__media_range(const browser_css_t *css, const char *text, size_t len) {
    const char *parts[5];
    size_t part_len[5];
    size_t count = 0;
    size_t i = 0;
    while (i < len && count < 5) {
        while (i < len && css__is_space(text[i])) i++;
        if (i >= len) break;
        size_t start = i;
        bool op = text[i] == '<' || text[i] == '>' || text[i] == '=';
        while (i < len && !css__is_space(text[i]) && (text[i] == '<' || text[i] == '>' || text[i] == '=') == op) i++;
        parts[count] = text + start;
        part_len[count++] = i - start;
    }
    if (count != 3 && count != 5) return false;
    for (size_t k = 0; k + 2 < count; k += 2) {
        float a, b;
        if (!css__media_dimension(css, parts[k], part_len[k], &a) && !css__media_length(parts[k], part_len[k], &a)) {
            return false;
        }
        if (!css__media_dimension(css, parts[k + 2], part_len[k + 2], &b) &&
            !css__media_length(parts[k + 2], part_len[k + 2], &b)) {
            return false;
        }
        if (!css__compare(a, parts[k + 1], part_len[k + 1], b)) return false;
    }
    return true;
}

static bool css__media_feature(const browser_css_t *css, const char *text, size_t len) {
    css__trim(&text, &len);
    if (memchr(text, '(', len) != NULL) return false;
    const char *colon = memchr(text, ':', len);
    if (colon == NULL) {
        if (memchr(text, '<', len) != NULL || memchr(text, '>', len) != NULL || memchr(text, '=', len) != NULL) {
            return css__media_range(css, text, len);
        }
        return css__equals(text, len, "color");
    }
    const char *name = text;
    size_t name_len = (size_t)(colon - text);
    const char *value = colon + 1;
    size_t value_len = len - name_len - 1;
    css__trim(&name, &name_len);
    css__trim(&value, &value_len);

    float px;
    float width = (float)css->viewport_width, height = (float)css->viewport_height;
    if (css__equals(name, name_len, "min-width")) return css__media_length(value, value_len, &px) && width >= px;
    if (css__equals(name, name_len, "max-width")) return css__media_length(value, value_len, &px) && width <= px;
    if (css__equals(name, name_len, "width")) return css__media_length(value, value_len, &px) && fabsf(width - px) < 0.5f;
    if (css__equals(name, name_len, "min-height")) return css__media_length(value, value_len, &px) && height >= px;
    if (css__equals(name, name_len, "max-height")) return css__media_length(value, value_len, &px) && height <= px;
    if (css__equals(name, name_len, "orientation")) {
        return css__equals(value, value_len, width > height ? "landscape" : "portrait");
    }
    if (css__equals(name, name_len, "prefers-color-scheme")) return css__equals(value, value_len, "dark");
    if (css__equals(name, name_len, "hover") || css__equals(name, name_len, "any-hover")) {
        return css__equals(value, value_len, "none");
    }
    if (css__equals(name, name_len, "pointer") || css__equals(name, name_len, "any-pointer")) {
        return css__equals(value, value_len, "coarse");
    }
    if (css__equals(name, name_len, "prefers-reduced-motion")) return css__equals(value, value_len, "reduce");
    return false;
}

static bool css__media_query(const browser_css_t *css, const char *text, size_t len) {
    css__trim(&text, &len);
    if (len == 0) return true;
    bool negate = false;
    bool ok = true;
    bool first = true;
    size_t i = 0;
    while (i < len) {
        while (i < len && css__is_space(text[i])) i++;
        if (i >= len) break;
        if (text[i] == '(') {
            size_t close = css__close_paren(text, len, i + 1);
            ok = ok && css__media_feature(css, text + i + 1, close - i - 1);
            i = close < len ? close + 1 : len;
            first = false;
            continue;
        }
        size_t start = i;
        while (i < len && !css__is_space(text[i]) && text[i] != '(') i++;
        const char *word = text + start;
        size_t word_len = i - start;
        if (first && css__equals(word, word_len, "not")) negate = true;
        else if (css__equals(word, word_len, "only") || css__equals(word, word_len, "and")) {
        } else if (!css__equals(word, word_len, "all") && !css__equals(word, word_len, "screen")) {
            ok = false; /* print, speech, "or" and anything unknown. */
        }
        first = false;
    }
    return negate ? !ok : ok;
}

bool browser_css__media_matches(const browser_css_t *css, const char *media, size_t len) {
    if (css == NULL || media == NULL) return true;
    css__trim(&media, &len);
    if (len == 0) return true;
    size_t start = 0;
    int paren = 0;
    for (size_t i = 0; i <= len; ++i) {
        char c = i < len ? media[i] : ',';
        if (c == '(') paren++;
        else if (c == ')' && paren > 0) paren--;
        else if (c == ',' && paren == 0) {
            if (css__media_query(css, media + start, i - start)) return true;
            start = i + 1;
        }
    }
    return false;
}

/* ---- Stream parser --------------------------------------------------------------- */

static void css__reset_buf(browser_css_t *css) {
    css->buf_len = 0;
    css->overflow = false;
    css->paren = 0;
}

static void css__append(browser_css_t *css, char c) {
    if (css->skip > 0) return;
    if (css__is_space(c)) c = ' ';
    if (css->buf_len == 0 && c == ' ') return;
    if (css->buf_len + 1 < sizeof(css->buf)) css->buf[css->buf_len++] = c;
    else css->overflow = true;
}

static uint8_t css__current_ctx(const browser_css_t *css) {
    return css->depth == 0 ? CSS_CTX_RULES : css->ctx[css->depth - 1];
}

static bool css__in_wide(const browser_css_t *css) {
    for (size_t d = 0; d < css->depth; ++d) {
        if (css->ctx[d] == CSS_CTX_WIDE_RULES) return true;
    }
    return false;
}

/* True when an @media prelude doesn't match this screen but would match a wide one. */
static bool css__media_wide_only(browser_css_t *css, const char *text, size_t len) {
    int width = css->viewport_width;
    css->viewport_width = CSS_WIDE_VIEWPORT;
    bool wide = browser_css__media_matches(css, text, len);
    css->viewport_width = width;
    return wide;
}

static void css__open_block(browser_css_t *css) {
    const char *text = css->buf;
    size_t len = css->buf_len;
    css__trim(&text, &len);
    if (css__current_ctx(css) == CSS_CTX_DECLS || css->overflow || css->depth >= CSS_DEPTH_MAX) {
        css->skip = 1; /* A nested rule, or more than fits: ignore the whole block. */
        return;
    }
    if (len > 0 && text[0] == '@') {
        size_t name_len = 1;
        while (name_len < len && (isalnum((unsigned char)text[name_len]) || text[name_len] == '-')) name_len++;
        uint8_t ctx = CSS_CTX_DECLS; /* Not a block of rules: skipped. */
        if (css__equals(text, name_len, "@media")) {
            if (browser_css__media_matches(css, text + name_len, len - name_len)) ctx = CSS_CTX_RULES;
            else if (css__media_wide_only(css, text + name_len, len - name_len)) ctx = CSS_CTX_WIDE_RULES;
        } else if (css__equals(text, name_len, "@layer")) {
            ctx = CSS_CTX_RULES;
        }
        if (ctx == CSS_CTX_RULES && css__in_wide(css)) ctx = CSS_CTX_WIDE_RULES;
        if (ctx != CSS_CTX_DECLS) css->ctx[css->depth++] = ctx;
        else css->skip = 1;
        return;
    }
    css->rule_wide = css__in_wide(css);
    css__parse_selectors(css, text, len);
    if (css->sel_count == 0) {
        css->skip = 1;
        return;
    }
    memset(&css->decl, 0, sizeof(css->decl));
    css->rule_late = (css_late_t){0};
    css->ctx[css->depth++] = CSS_CTX_DECLS;
}

static void css__end_declaration(browser_css_t *css) {
    if (css->buf_len > 0 && !css->overflow) {
        css__declaration(css, css->buf, css->buf_len, &css->decl, css->rule_is_root && !css->rule_wide);
    }
}

static void css__close_block(browser_css_t *css) {
    if (css->depth == 0) return; /* A stray '}'. */
    if (css__current_ctx(css) == CSS_CTX_DECLS) {
        css__end_declaration(css);
        css__commit_rule(css);
    }
    css->depth--;
}

static void css__char(browser_css_t *css, char c) {
    if (css->escape) {
        css->escape = false;
        css__append(css, c);
        return;
    }
    if (c == '\\') {
        css->escape = true;
        css__append(css, c);
        return;
    }
    if (css->quote != 0) {
        if (c == css->quote) css->quote = 0;
        css__append(css, c);
        return;
    }
    if (c == '"' || c == '\'') {
        css->quote = c;
        css__append(css, c);
        return;
    }
    if (css->skip > 0) {
        if (c == '{') css->skip++;
        else if (c == '}' && --css->skip == 0) css__reset_buf(css);
        return;
    }
    if (c == '(') css->paren++;
    else if (c == ')' && css->paren > 0) css->paren--;
    if (css->paren > 0) {
        css__append(css, c);
        return;
    }
    switch (c) {
    case '{':
        css__open_block(css);
        css__reset_buf(css);
        break;
    case '}':
        css__close_block(css);
        css__reset_buf(css);
        break;
    case ';':
        if (css__current_ctx(css) == CSS_CTX_DECLS) css__end_declaration(css);
        css__reset_buf(css); /* Or an at-rule statement such as @import or @charset: skipped. */
        break;
    default: css__append(css, c); break;
    }
}

void browser_css__feed(browser_css_t *css, const char *text, size_t len) {
    if (css == NULL || text == NULL) return;
    for (size_t i = 0; i < len; ++i) {
        char c = text[i];
        if (css->comment) {
            if (css->star && c == '/') css->comment = false;
            css->star = c == '*';
            continue;
        }
        if (css->slash) {
            css->slash = false;
            if (c == '*') {
                css->comment = true;
                css->star = false;
                continue;
            }
            css__char(css, '/');
        }
        if (c == '/' && css->quote == 0 && !css->escape) {
            css->slash = true;
            continue;
        }
        css__char(css, c);
    }
}

void browser_css__begin_sheet(browser_css_t *css) {
    if (css == NULL) return;
    css->depth = 0;
    css->skip = 0;
    css->quote = 0;
    css->escape = css->slash = css->comment = css->star = false;
    css__reset_buf(css);
}

void browser_css__end_sheet(browser_css_t *css) { browser_css__begin_sheet(css); }

size_t browser_css__kept(const browser_css_t *css) {
    return css != NULL ? css->rule_count + css->var_count : 0;
}

/* ---- Cascade --------------------------------------------------------------------- */

static size_t css__compound_words(uint32_t header) {
    return 1u + ((header & CSS_HAS_TAG) != 0) + ((header & CSS_HAS_ID) != 0) + ((header & CSS_HAS_NTH) != 0) + ((header & CSS_HAS_NOT) != 0) +
           (header & 0xFFu);
}

static bool css__compound_matches(const uint32_t *words, const browser_css_element_t *element, const uint32_t *pool) {
    uint32_t header = words[0];
    size_t k = 1;
    if ((header & CSS_HAS_TAG) != 0 && words[k++] != element->tag) return false;
    if ((header & CSS_HAS_ID) != 0 && words[k++] != element->id) return false;
    if ((header & CSS_IS_ROOT) != 0 && !element->root) return false;
    if ((header & CSS_HAS_NTH) != 0) {
        uint32_t nth = words[k++];
        if (!css__nth_matches((int16_t)(nth >> 16), (int16_t)(nth & 0xFFFFu), element->index)) return false;
    }
    if ((header & CSS_HAS_NOT) != 0) {
        uint32_t not_hash = words[k++];
        switch (CSS_NOT_KIND(header)) {
        case CSS_NOT_ID:
            if (element->id == not_hash) return false;
            break;
        case CSS_NOT_TAG:
            if (element->tag == not_hash) return false;
            break;
        default:
            for (uint8_t e = 0; e < element->class_count; ++e) {
                if (pool[element->class_offset + e] == not_hash) return false;
            }
            break;
        }
    }
    for (uint32_t c = 0; c < (header & 0xFFu); ++c) {
        uint32_t want = words[k++];
        bool found = false;
        for (uint8_t e = 0; e < element->class_count && !found; ++e) found = pool[element->class_offset + e] == want;
        if (!found) return false;
    }
    return true;
}

static bool css__rule_matches(
    const browser_css_t *css, const css_rule_t *rule, const browser_css_element_t *elements, size_t count,
    const uint32_t *pool
) {
    const uint32_t *words = css->words + rule->words;
    const uint32_t *end = words + rule->word_count;
    size_t e = count - 1;
    if (!css__compound_matches(words, &elements[e], pool)) return false;
    for (;;) {
        uint32_t comb = (words[0] >> CSS_COMB_SHIFT) & 3u;
        words += css__compound_words(words[0]);
        if (words >= end || comb == CSS_COMB_NONE) return true;
        if (comb == CSS_COMB_CHILD) {
            if (e == 0) return false;
            e--;
            if (!css__compound_matches(words, &elements[e], pool)) return false;
        } else {
            do {
                if (e == 0) return false;
                e--;
            } while (!css__compound_matches(words, &elements[e], pool));
        }
    }
}

#define CSS_PRIO_IMPORTANT (1ull << 62)
#define CSS_PRIO_AUTHOR (1ull << 61)

static void css__apply(browser_css_decl_t *out, uint64_t best[CSS_PROP_COUNT], const browser_css_decl_t *decl, uint64_t prio) {
    for (int bit = 0; bit < CSS_PROP_COUNT; ++bit) {
        uint8_t mask = (uint8_t)(1u << bit);
        if ((decl->set & mask) == 0) continue;
        uint64_t p = prio | ((decl->important & mask) != 0 ? CSS_PRIO_IMPORTANT : 0);
        if ((out->set & mask) != 0 && p < best[bit]) continue;
        best[bit] = p;
        out->set |= mask;
        if ((prio & CSS_PRIO_AUTHOR) != 0) out->author |= mask;
        else out->author &= (uint8_t)~mask;
        switch (mask) {
        case BROWSER_CSS_PROP_DISPLAY: out->display = decl->display; break;
        case BROWSER_CSS_PROP_COLOR: out->color = decl->color; break;
        case BROWSER_CSS_PROP_BACKGROUND: out->background = decl->background; break;
        case BROWSER_CSS_PROP_ALIGN: out->align = decl->align; break;
        case BROWSER_CSS_PROP_FONT_SIZE:
            out->font_size = decl->font_size;
            out->font_size_unit = decl->font_size_unit;
            break;
        case BROWSER_CSS_PROP_WEIGHT: out->bold = decl->bold; break;
        case BROWSER_CSS_PROP_VISIBILITY: out->hidden = decl->hidden; break;
        case BROWSER_CSS_PROP_CLIP: out->clipped = decl->clipped; break;
        default: break;
        }
    }
}

static void css__apply_bucket(
    const browser_css_t *css, uint32_t key, const browser_css_element_t *elements, size_t count, const uint32_t *pool,
    browser_css_decl_t *out, uint64_t best[CSS_PROP_COUNT]
) {
    for (uint16_t index = css->buckets[key % CSS_BUCKETS]; index != CSS_NONE; index = css->rules[index].next) {
        const css_rule_t *rule = &css->rules[index];
        if (rule->key != key || !css__rule_matches(css, rule, elements, count, pool)) continue;
        if ((rule->flags & CSS_RULE_WIDE) != 0) {
            out->wide_display = 1;
            continue;
        }
        uint64_t prio =
            ((rule->flags & CSS_RULE_AUTHOR) != 0 ? CSS_PRIO_AUTHOR : 0) | (uint64_t)rule->specificity << 32 | rule->order;
        browser_css_decl_t decl = css->decls[rule->decl];
        if (decl.late) css__resolve_colors(css, &decl);
        css__apply(out, best, &decl, prio);
    }
}

void browser_css__cascade(
    const browser_css_t *css, const browser_css_element_t *elements, size_t count, const uint32_t *class_pool,
    const browser_css_decl_t *inline_decl, browser_css_decl_t *out_decl
) {
    memset(out_decl, 0, sizeof(*out_decl));
    if (css == NULL || elements == NULL || count == 0) return;
    uint64_t best[CSS_PROP_COUNT] = {0};
    const browser_css_element_t *element = &elements[count - 1];
    for (uint8_t c = 0; c < element->class_count; ++c) {
        uint32_t key = class_pool[element->class_offset + c];
        bool seen = false;
        for (uint8_t d = 0; d < c && !seen; ++d) seen = class_pool[element->class_offset + d] == key;
        if (!seen) css__apply_bucket(css, key, elements, count, class_pool, out_decl, best);
    }
    if (element->id != 0) css__apply_bucket(css, element->id, elements, count, class_pool, out_decl, best);
    css__apply_bucket(css, element->tag, elements, count, class_pool, out_decl, best);
    css__apply_bucket(css, 0, elements, count, class_pool, out_decl, best);
    if (inline_decl != NULL && inline_decl->set != 0) {
        /* Above any selector's specificity. */
        css__apply(out_decl, best, inline_decl, CSS_PRIO_AUTHOR | 0x00FFFFFFFFFFFFFFull);
    }
}

/* ---- Lifetime -------------------------------------------------------------------- */

bruce_result_t browser_css__create(int viewport_width, int viewport_height, browser_css_t **out_css) {
    if (out_css == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    browser_css_t *css = memory__calloc(1, sizeof(*css));
    if (css == NULL) return BRUCE_ERR_NO_MEMORY;
    css->viewport_width = viewport_width;
    css->viewport_height = viewport_height;
    for (size_t i = 0; i < CSS_BUCKETS; ++i) css->buckets[i] = CSS_NONE;
    css->user_agent = true;
    browser_css__begin_sheet(css);
    browser_css__feed(css, CSS_UA_SHEET, sizeof(CSS_UA_SHEET) - 1u);
    browser_css__end_sheet(css);
    css->user_agent = false;
    *out_css = css;
    return BRUCE_OK;
}

void browser_css__destroy(browser_css_t *css) {
    if (css == NULL) return;
    if (css->rules != NULL) (void)memory__external_free(css->rules);
    if (css->decls != NULL) (void)memory__external_free(css->decls);
    if (css->words != NULL) (void)memory__external_free(css->words);
    if (css->vars != NULL) (void)memory__external_free(css->vars);
    if (css->late != NULL) (void)memory__external_free(css->late);
    if (css->late_text != NULL) (void)memory__external_free(css->late_text);
    if (css->var_text != NULL) (void)memory__external_free(css->var_text);
    memory__free(css);
}
