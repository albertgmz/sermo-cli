#include "util.h"

#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void *checked(void *p)
{
    if (!p) {
        fputs("sermo: out of memory\n", stderr);
        exit(1);
    }
    return p;
}

void *xmalloc(size_t n)
{
    return checked(malloc(n ? n : 1));
}

void *xrealloc(void *p, size_t n)
{
    return checked(realloc(p, n ? n : 1));
}

char *xstrdup(const char *s)
{
    return strcpy(xmalloc(strlen(s) + 1), s);
}

static void sb_reserve(sb_t *sb, size_t extra)
{
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap)
        return;
    while (sb->cap < need)
        sb->cap = sb->cap ? sb->cap * 2 : 64;
    sb->data = xrealloc(sb->data, sb->cap);
}

void sb_appendn(sb_t *sb, const char *text, size_t n)
{
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, text, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_append(sb_t *sb, const char *text)
{
    sb_appendn(sb, text, strlen(text));
}

void sb_appendf(sb_t *sb, const char *fmt, ...)
{
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    int n = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (n >= 0) {
        sb_reserve(sb, (size_t)n);
        vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, again);
        sb->len += (size_t)n;
    }
    va_end(again);
}

void sb_free(sb_t *sb)
{
    free(sb->data);
    *sb = (sb_t){0};
}

char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    return s;
}

static int is_unreserved(unsigned char c)
{
    return isalnum(c) || (c && strchr("-._~", c));
}

char *urlencode(const char *s)
{
    sb_t out = {0};
    sb_append(&out, "");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (is_unreserved(c))
            sb_appendn(&out, s, 1);
        else
            sb_appendf(&out, "%%%02X", c);
    }
    return out.data;
}

/* Sequence length announced by a lead byte, 0 if it cannot start one. */
static size_t lead_length(unsigned char c)
{
    if (c < 0x80)
        return 1;
    if (c < 0xC2 || c > 0xF4)
        return 0;
    return c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
}

/* The second byte has a narrower range after some leads: no overlongs, surrogates or > U+10FFFF. */
static int valid_second(unsigned char lead, unsigned char c)
{
    unsigned char low = lead == 0xE0 ? 0xA0 : lead == 0xF0 ? 0x90 : 0x80;
    unsigned char high = lead == 0xED ? 0x9F : lead == 0xF4 ? 0x8F : 0xBF;
    return c >= low && c <= high;
}

size_t utf8_valid(const char *s)
{
    const unsigned char *u = (const unsigned char *)s;
    size_t n = lead_length(u[0]);
    if (n > 1 && !valid_second(u[0], u[1]))
        return 0;
    for (size_t i = 2; i < n; i++)
        if ((u[i] & 0xC0) != 0x80)
            return 0;
    return n;
}

/* All of them take three bytes. Decoded here because mbrtowc depends on the locale. */
int utf8_hidden(const char *s, size_t n)
{
    static const struct {
        long first, last;
    } hidden[] = {{0x200B, 0x200B}, {0x200E, 0x200F}, {0x202A, 0x202E},
                  {0x2060, 0x2064}, {0x2066, 0x2069}, {0xFEFF, 0xFEFF}};
    if (n != 3)
        return 0;
    const unsigned char *u = (const unsigned char *)s;
    long cp = (long)(u[0] & 0x0F) << 12 | (long)(u[1] & 0x3F) << 6 | (u[2] & 0x3F);
    for (size_t i = 0; i < sizeof hidden / sizeof hidden[0]; i++)
        if (cp >= hidden[i].first && cp <= hidden[i].last)
            return 1;
    return 0;
}

/* Writes the clean form of the character at r to w; returns the bytes consumed. */
static size_t clean_char(const char *r, char **w)
{
    unsigned char c = (unsigned char)*r;
    size_t n = utf8_valid(r);
    if (!n) {
        *(*w)++ = '?';
        return 1;
    }
    /* U+0080..U+009F (terminal controls) is C2 80..9F in UTF-8. */
    if (c < 0x20 || c == 0x7F || (c == 0xC2 && (unsigned char)r[1] <= 0x9F)) {
        *(*w)++ = ' ';
        return n;
    }
    if (utf8_hidden(r, n))
        return n;
    memmove(*w, r, n);
    *w += n;
    return n;
}

char *str_oneline(const char *s)
{
    char *out = xstrdup(s ? s : "");
    char *w = out;
    for (const char *r = out; *r;)
        r += clean_char(r, &w);
    *w = '\0';
    return out;
}

size_t utf8_next(const char *s, size_t left, long *wc)
{
    mbstate_t state = {0};
    wchar_t c;
    size_t n = mbrtowc(&c, s, left, &state);
    if (n == 0 || n > left) { /* invalid or truncated: resync on the next byte */
        *wc = -1;
        return 1;
    }
    *wc = (long)c;
    return n;
}

size_t utf8_glyph(const char *s, size_t left, int *cols)
{
    static const char selector[] = "\xEF\xB8\x8F"; /* U+FE0F */
    enum { SELECTOR = sizeof selector - 1 };
    long wc;
    size_t n = utf8_next(s, left, &wc);
    *cols = wc < 0 ? -1 : wcwidth((wchar_t)wc);
    /* Some terminals draw it in one column; counting the two of the others never goes past an edge. */
    if (*cols == 1 && left - n >= SELECTOR && memcmp(s + n, selector, SELECTOR) == 0) {
        *cols = 2;
        n += SELECTOR;
    }
    return n;
}

size_t utf8_width(const char *s)
{
    size_t width = 0, left = strlen(s);
    while (left) {
        int cols;
        size_t n = utf8_glyph(s, left, &cols);
        width += cols < 0 ? 1 : (size_t)cols; /* tui_fit draws a "?" for it */
        s += n;
        left -= n;
    }
    return width;
}

void format_date(const char *iso, char out[17])
{
    out[0] = '\0';
    if (!iso || strlen(iso) < 16 || iso[4] != '-' || iso[10] != 'T')
        return;
    for (int i = 0; i < 16; i++)
        if (iso[i] < ' ' || iso[i] > '~')
            return;
    memcpy(out, iso, 16);
    out[10] = ' ';
    out[16] = '\0';
}

/* Characters a terminal shows as blank or zero width. */
static int invisible(long cp)
{
    return cp == 0x09 || cp == 0x0D || cp == 0x20 || cp == 0xA0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202F) || cp == 0x205F ||
           cp == 0x2060 || cp == 0x3000 || cp == 0xFEFF;
}

/* Hyphen and the dash characters that look like it. */
static int dash_like(long cp)
{
    return cp == '-' || (cp >= 0x2010 && cp <= 0x2015) || cp == 0x2043 || cp == 0x2212 ||
           cp == 0xFE58 || cp == 0xFE63 || cp == 0xFF0D;
}

int looks_like_header(const char *s, size_t len)
{
    for (size_t i = 0; i < len;) {
        long cp;
        size_t n = utf8_next(s + i, len - i, &cp);
        if (!invisible(cp))
            return dash_like(cp);
        i += n;
    }
    return 0;
}

void sb_append_body(sb_t *sb, const char *text)
{
    for (;;) {
        if (looks_like_header(text, strcspn(text, "\n")))
            sb_append(sb, " ");
        size_t n = strcspn(text, "\n");
        if (!text[n])
            break;
        sb_appendn(sb, text, n + 1);
        text += n + 1;
    }
    sb_append(sb, text);
}

int make_dirs(const char *dir)
{
    char *copy = xstrdup(dir);
    int rc = 0;
    for (char *p = copy + 1; rc == 0; p++) {
        if (*p != '/' && *p != '\0')
            continue;
        char saved = *p;
        *p = '\0';
        if (mkdir(copy, 0700) != 0 && errno != EEXIST)
            rc = -1;
        *p = saved;
        if (!saved)
            break;
    }
    free(copy);
    return rc;
}
