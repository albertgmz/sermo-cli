#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void *checked(void *p)
{
    if (!p) {
        fputs("fcuba: out of memory\n", stderr);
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

char *str_oneline(const char *s)
{
    char *out = xstrdup(s ? s : "");
    size_t w = 0;
    for (const unsigned char *r = (const unsigned char *)out; *r; r++) {
        /* U+0080..U+009F (terminal controls) is C2 80..9F in UTF-8. */
        if (r[0] == 0xC2 && r[1] >= 0x80 && r[1] <= 0x9F) {
            out[w++] = ' ';
            r++;
        } else {
            out[w++] = (*r < 0x20 || *r == 0x7F) ? ' ' : (char)*r;
        }
    }
    out[w] = '\0';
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

size_t utf8_width(const char *s)
{
    size_t width = 0, left = strlen(s);
    while (left) {
        long wc;
        size_t n = utf8_next(s, left, &wc);
        int cols = wc < 0 ? 1 : wcwidth((wchar_t)wc);
        width += cols > 0 ? (size_t)cols : 0;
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
    memcpy(out, iso, 16);
    out[10] = ' ';
    out[16] = '\0';
}
