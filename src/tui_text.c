/* Width-aware fitting and wrapping of text, and key decoding. */
#include <string.h>
#include <wchar.h>

#include "tui.h"
#include "util.h"

/* Text -------------------------------------------------------------------- */

/* Length and columns of the first character; columns < 0 if unprintable. */
static size_t glyph(const char *s, size_t left, int *cols)
{
    long wc;
    size_t n = utf8_next(s, left, &wc);
    *cols = wc < 0 ? -1 : wcwidth((wchar_t)wc);
    return n;
}

void tui_fit(sb_t *out, const char *s, int cols, int pad)
{
    size_t left = strlen(s);
    int used = 0;
    sb_append(out, "");
    while (left) {
        int width;
        size_t n = glyph(s, left, &width);
        int shown = width < 0 ? 1 : width;
        if (used + shown > cols)
            break;
        sb_appendn(out, width < 0 ? "?" : s, width < 0 ? 1 : n);
        used += shown;
        s += n;
        left -= n;
    }
    for (; pad && used < cols; used++)
        sb_append(out, " ");
}

/* Bytes of s that fit in width columns; *space is the last place to break at (0 if none). */
static size_t fit_length(const char *s, size_t len, int width, size_t *space)
{
    size_t i = 0;
    int used = 0, word = 0;
    *space = 0;
    while (i < len) {
        int cols;
        size_t n = glyph(s + i, len - i, &cols);
        cols = cols < 0 ? 1 : cols;
        if (i && used + cols > width)
            break;
        if (s[i] != ' ')
            word = 1;
        else if (word)
            *space = i; /* leading indentation is not a break point */
        used += cols;
        i += n;
    }
    return i;
}

/* Bytes of s that go on a line of width columns; *next is where the following line starts. */
static size_t wrap_point(const char *s, size_t len, int width, size_t *next)
{
    size_t space;
    size_t cut = fit_length(s, len, width, &space);
    *next = len;
    if (cut == len)
        return len;
    if (s[cut] != ' ' && space)
        cut = space;
    *next = cut;
    while (*next < len && s[*next] == ' ')
        (*next)++;
    while (cut && s[cut - 1] == ' ')
        cut--;
    return cut;
}

/* Bytes of the quote marks and code indentation that every line of a wrapped line repeats. */
static size_t hanging_prefix(const char *s, size_t len, int width)
{
    size_t n = 0;
    while (n + 2 <= len && memcmp(s + n, "> ", 2) == 0)
        n += 2;
    if (n + 4 <= len && memcmp(s + n, "    ", 4) == 0)
        n += 4;
    return 2 * n <= (size_t)width ? n : 0;
}

static void wrap_line(const char *s, size_t len, int width, sb_t *out)
{
    const char *prefix = s;
    size_t hang = hanging_prefix(s, len, width);
    int continued = 0;
    s += hang;
    len -= hang;
    do {
        /* A continuation must not pass for a post header either. */
        int guard = continued && looks_like_header(s, len);
        sb_appendn(out, prefix, hang);
        if (guard)
            sb_append(out, " ");
        continued = 1;
        size_t next;
        size_t cut = wrap_point(s, len, width - guard - (int)hang, &next);
        sb_appendn(out, s, cut);
        sb_append(out, "\n");
        s += next;
        len -= next;
    } while (len);
}

void tui_wrap(const char *text, int width, sb_t *out)
{
    sb_t flat = {0};
    sb_append(&flat, "");
    for (; *text; text++) {
        if (*text == '\t')
            sb_append(&flat, "    ");
        else
            sb_appendn(&flat, text, 1);
    }
    const char *line = flat.data;
    for (;;) {
        size_t len = strcspn(line, "\n");
        wrap_line(line, len, width, out);
        if (!line[len])
            break;
        line += len + 1;
    }
    sb_free(&flat);
}

/* Keys -------------------------------------------------------------------- */

static int sequence_key(const char *seq, size_t n)
{
    static const struct {
        const char *tail;
        int key;
    } known[] = {{"A", TUI_UP}, {"B", TUI_DOWN}, {"5~", TUI_PGUP}, {"6~", TUI_PGDN}};
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        if (strlen(known[i].tail) == n && memcmp(known[i].tail, seq, n) == 0)
            return known[i].key;
    return TUI_NONE;
}

int tui_key(const char *buf, size_t n, size_t *used)
{
    *used = 1;
    if (buf[0] != '\x1b')
        return (unsigned char)buf[0];
    if (n < 2 || (buf[1] != '[' && buf[1] != 'O'))
        return TUI_ESC;
    size_t end = 2;
    while (end < n && (buf[end] < 0x40 || buf[end] > 0x7E))
        end++;
    *used = end < n ? end + 1 : n;
    return sequence_key(buf + 2, *used - 2);
}
