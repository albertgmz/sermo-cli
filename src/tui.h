#ifndef TUI_H
#define TUI_H

#include <stddef.h>

#include "config.h"
#include "util.h"

/* Keys above the byte range; other keys are returned as their byte value. */
enum { TUI_NONE = 256, TUI_ESC, TUI_UP, TUI_DOWN, TUI_PGUP, TUI_PGDN };

/* Full-screen UI; returns the process exit code. */
int tui_run(const Config *c);

/* Pure helpers, exposed for tests. */

typedef enum { TARGET_NONE, TARGET_THREAD, TARGET_POST, TARGET_CHAT, TARGET_MESSAGE } TargetKind;

/* What the address of an alert points to; *id is 0 for TARGET_NONE. */
TargetKind tui_target(const char *url, long long *id);

/* First key in buf (n > 0); *used receives the bytes it takes. */
int tui_key(const char *buf, size_t n, size_t *used);
/* Appends text wrapped to width columns, each output line ending in '\n'. Tabs become four spaces. */
void tui_wrap(const char *text, int width, sb_t *out);
/* Appends at most cols columns of s ('?' for unprintable bytes), space-padded to cols when pad is set. */
void tui_fit(sb_t *out, const char *s, int cols, int pad);

#endif
