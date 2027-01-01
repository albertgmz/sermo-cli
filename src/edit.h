#ifndef EDIT_H
#define EDIT_H

#include "util.h"

/* New private temporary file (0600) holding text; its path (malloc'd), or NULL. */
char *draft_create(const char *text);
/* Appends the file to out (a little over max bytes at most). 0 on success. */
int draft_read(const char *path, sb_t *out, size_t max);
/* Runs $VISUAL, $EDITOR, nano or vi on path and waits. 0 if it ended well. */
int editor_run(const char *path);

#endif
