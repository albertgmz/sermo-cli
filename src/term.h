#ifndef TERM_H
#define TERM_H

#include <stddef.h>
#include <sys/types.h>

/* Raw mode on the alternate screen; term_start also installs the signal handlers. 0 on success. */
int term_start(void);
/* Gives the terminal back as it was; harmless when already left. Async-signal-safe. */
void term_leave(void);
/* Raw mode again after term_leave. 0 on success. */
int term_resume(void);
void term_write(const char *data, size_t len);
/* Whether input arrives within timeout_ms. */
int term_ready(int timeout_ms);
/* read(), keeping an escape sequence together. */
ssize_t term_read(char *buf, size_t size);
/* Discards what has been typed and not read yet. */
void term_flush(void);
/* Whether the window changed size since the last call. */
int term_resized(void);

#endif
