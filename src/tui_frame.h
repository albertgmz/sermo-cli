/* Screen layout and the clipped, styled output that every drawing goes through. */
#ifndef TUI_FRAME_H
#define TUI_FRAME_H

#include "util.h"

typedef enum {
    ST_TEXT,
    ST_BRIGHT,
    ST_BORDER, /* outer, double line */
    ST_LINE,   /* inner, single line */
    ST_TITLE,
    ST_HEADER,
    ST_DETAIL,
    ST_MARK,
    ST_QUOTE,
    ST_CODE,
    ST_PROMPT,
    ST_LOGO,
    ST_BANNER,
    ST_BAR,
    ST_BAR_KEY,
    ST_SELECTED,
    ST_COUNT
} Style;

/* What fits in the terminal. Rows count from 1; the content starts on row top. */
typedef struct {
    int framed, banner, heading; /* heading: a row with the names of the columns */
    int top, height, width;      /* width: without the outer frame */
} Layout;

typedef struct {
    sb_t out;
    int rows, cols, colour;
    int left; /* columns left on this row; nothing is written past them */
} Canvas;

Layout tui_layout(int rows, int cols, int heading);

/* Moves the cursor; outside the terminal, what follows is not written. */
void canvas_at(Canvas *c, int row, int col);
/* Starts a blank row. */
void canvas_row(Canvas *c, int row);
/* At most cols columns of text, space-padded to them when pad is set. */
void canvas_put(Canvas *c, Style style, const char *text, int cols, int pad);
/* As much of text as fits. */
void canvas_print(Canvas *c, Style style, const char *text);
/* n times a glyph one column wide. */
void canvas_fill(Canvas *c, Style style, const char *glyph, int n);
/* A whole row: first, double line with a title and, if there is room, info on the right, last. */
void canvas_rule(Canvas *c, int row, const char *first, const char *last, const char *title, const char *info);
/* Hints like "[?]Ayuda [r]Recargar", with the keys highlighted. */
void canvas_keys(Canvas *c, Style key, Style label, const char *hints);

/* Hints that fit in cols columns: without their labels if the whole text does not. */
void tui_fit_keys(sb_t *out, const char *hints, int cols);

#endif
