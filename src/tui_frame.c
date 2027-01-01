/* Screen layout and the clipped, styled output that every drawing goes through. */
#include "tui_frame.h"

#include <string.h>

#include "tui.h"

#define FRAME_ROWS 10
#define FRAME_COLS 40
#define HEADING_ROWS 16
#define BANNER_ROWS 20
#define BANNER_COLS 78

Layout tui_layout(int rows, int cols, int heading)
{
    Layout l = {0};
    l.framed = rows >= FRAME_ROWS && cols >= FRAME_COLS;
    l.banner = rows >= BANNER_ROWS && cols >= BANNER_COLS;
    l.heading = heading && l.framed && rows >= HEADING_ROWS;
    l.top = (l.banner ? 5 : 2) + l.heading;
    l.height = rows - (l.framed ? 3 : 1) - l.top + 1; /* frame, key bar and prompt; or just the last one */
    if (l.height < 1)
        l.height = 1;
    l.width = l.framed ? cols - 2 : cols;
    return l;
}

/* Styles ------------------------------------------------------------------ */

/* The background is always set, so that the colours are readable on a light terminal too. */
static const char *style_code(Style style, int colour)
{
    static const struct {
        const char *colour;
        int reverse; /* without colour */
    } styles[ST_COUNT] = {
        [ST_TEXT] = {"0;37;40", 0},    [ST_BRIGHT] = {"1;37;40", 0}, [ST_BORDER] = {"1;34;40", 0},
        [ST_LINE] = {"0;36;40", 0},    [ST_TITLE] = {"1;33;40", 0},  [ST_HEADER] = {"1;36;40", 0},
        [ST_DETAIL] = {"0;32;40", 0},  [ST_MARK] = {"1;33;40", 0},   [ST_QUOTE] = {"0;32;40", 0},
        [ST_CODE] = {"0;33;40", 0},    [ST_PROMPT] = {"1;32;40", 0}, [ST_LOGO] = {"1;36;44", 0},
        [ST_BANNER] = {"1;37;44", 0},  [ST_BAR] = {"1;37;44", 1},    [ST_BAR_KEY] = {"1;33;44", 1},
        [ST_SELECTED] = {"0;30;46", 1},
    };
    if (colour)
        return styles[style].colour;
    return styles[style].reverse ? "0;7" : "0";
}

/* Canvas ------------------------------------------------------------------ */

void canvas_at(Canvas *c, int row, int col)
{
    c->left = row <= c->rows && col <= c->cols ? c->cols - col + 1 : 0;
    if (c->left)
        sb_appendf(&c->out, "\x1b[%d;%dH", row, col);
}

void canvas_row(Canvas *c, int row)
{
    canvas_at(c, row, 1);
    if (c->left)
        sb_appendf(&c->out, "\x1b[%sm\x1b[2K", style_code(ST_TEXT, c->colour));
}

void canvas_put(Canvas *c, Style style, const char *text, int cols, int pad)
{
    sb_appendf(&c->out, "\x1b[%sm", style_code(style, c->colour));
    size_t start = c->out.len;
    tui_fit(&c->out, text, cols < c->left ? cols : c->left, pad);
    c->left -= (int)utf8_width(c->out.data + start);
}

void canvas_print(Canvas *c, Style style, const char *text)
{
    canvas_put(c, style, text, c->left, 0);
}

void canvas_fill(Canvas *c, Style style, const char *glyph, int n)
{
    sb_appendf(&c->out, "\x1b[%sm", style_code(style, c->colour));
    for (; n > 0 && c->left > 0; n--, c->left--)
        sb_append(&c->out, glyph);
}

void canvas_rule(Canvas *c, int row, const char *first, const char *last, const char *title, const char *info)
{
    enum { BRACKETS = 6, TITLE_MIN = 8 }; /* "═[ " and " ]═" */
    int room = c->cols - 2 - BRACKETS;
    int info_cols = *info ? (int)utf8_width(info) + BRACKETS - 1 : 0;
    if (room - info_cols < TITLE_MIN)
        info_cols = 0;
    canvas_row(c, row);
    canvas_print(c, ST_BORDER, first);
    canvas_print(c, ST_BORDER, "═[ ");
    canvas_put(c, ST_TITLE, title, room - info_cols, 0);
    canvas_print(c, ST_BORDER, " ]");
    canvas_fill(c, ST_BORDER, "═", c->left - 1 - info_cols);
    /* The terminal may have drawn the title wider than counted. */
    canvas_at(c, row, c->cols - info_cols);
    if (info_cols) {
        canvas_print(c, ST_BORDER, "[ ");
        canvas_print(c, ST_BRIGHT, info);
        canvas_print(c, ST_BORDER, " ]═");
    }
    canvas_print(c, ST_BORDER, last);
}

/* Key hints --------------------------------------------------------------- */

void canvas_keys(Canvas *c, Style key, Style label, const char *hints)
{
    sb_t part = {0};
    while (*hints) {
        size_t n = *hints == '[' ? strcspn(hints, "]") + 1 : strcspn(hints, "[");
        sb_appendn(&part, hints, n);
        canvas_print(c, *hints == '[' ? key : label, part.data);
        sb_free(&part);
        hints += n;
    }
}

void tui_fit_keys(sb_t *out, const char *hints, int cols)
{
    if ((int)utf8_width(hints) <= cols) {
        sb_append(out, hints);
        return;
    }
    for (; *hints; hints += strcspn(hints, "[")) {
        size_t n = strcspn(hints, "]") + 1;
        sb_appendn(out, hints, n);
        hints += n;
    }
}
