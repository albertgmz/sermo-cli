#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>

#define SERMO_VERSION "0.1"

/* Growable, always NUL-terminated string buffer. Start from a zeroed struct. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} sb_t;

void sb_append(sb_t *sb, const char *text);
void sb_appendn(sb_t *sb, const char *text, size_t n);
void sb_appendf(sb_t *sb, const char *fmt, ...);
void sb_free(sb_t *sb);

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);

/* Whether a line's first visible character is a dash, like a post header ("--- 5 name date"). */
int looks_like_header(const char *s, size_t len);
/* Appends a post body; a line that looks like a post header gets a leading space. */
void sb_append_body(sb_t *sb, const char *text);
/* mkdir -p with mode 0700 for every directory that has to be created. */
int make_dirs(const char *dir);
/* Trims ASCII whitespace in place and returns the new start. */
char *trim(char *s);
/* Percent-encodes everything but RFC 3986 unreserved characters. */
char *urlencode(const char *s);
/* Length of the valid UTF-8 sequence at the start of the NUL-terminated s, or 0 if it is invalid. */
size_t utf8_valid(const char *s);
/* Whether the valid UTF-8 sequence of n bytes at s turns the direction of the text or shows nothing. */
int utf8_hidden(const char *s, size_t n);
/* Copy of s on one line: control characters become spaces, invalid bytes '?', hidden characters are dropped
 * (NULL gives ""). */
char *str_oneline(const char *s);
/* Decodes the first character of s (left > 0 bytes); *wc is -1 for an invalid byte. Returns its length. */
size_t utf8_next(const char *s, size_t left, long *wc);
/* Length and columns of the character at s, with the emoji selector after it; columns < 0 if unprintable. */
size_t utf8_glyph(const char *s, size_t left, int *cols);
/* Terminal columns used by a UTF-8 string; needs setlocale(LC_CTYPE, ...). */
size_t utf8_width(const char *s);
/* "2026-01-02T03:04:05.000Z" -> "2026-01-02 03:04" (UTC); "" if not ISO. */
void format_date(const char *iso, char out[17]);

#endif
