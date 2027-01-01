#include "term.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

static struct termios saved_mode;
static volatile sig_atomic_t raw_active, resized;

void term_write(const char *data, size_t len)
{
    while (len) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n < 0 && errno != EINTR)
            return;
        if (n > 0) {
            data += n;
            len -= (size_t)n;
        }
    }
}

void term_leave(void)
{
    static const char leave[] = "\x1b[0m\x1b[?25h\x1b[?1049l";
    if (!raw_active)
        return;
    raw_active = 0;
    term_write(leave, sizeof leave - 1);
    tcsetattr(STDIN_FILENO, TCSADRAIN, &saved_mode);
}

static void on_fatal_signal(int number)
{
    term_leave();
    signal(number, SIG_DFL);
    raise(number);
}

static void on_resize(int number)
{
    (void)number;
    resized = 1;
}

static void handle_signal(int number, void (*handler)(int))
{
    struct sigaction action = {0};
    action.sa_handler = handler;
    sigemptyset(&action.sa_mask);
    sigaction(number, &action, NULL);
}

int term_resume(void)
{
    struct termios raw = saved_mode;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    raw.c_cc[VSUSP] = _POSIX_VDISABLE; /* suspending would leave the terminal raw */
    raw_active = 1;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0)
        return -1;
    static const char enter[] = "\x1b[?1049h\x1b[?25l\x1b[2J";
    term_write(enter, sizeof enter - 1);
    return 0;
}

int term_start(void)
{
    if (tcgetattr(STDIN_FILENO, &saved_mode) != 0)
        return -1;
    atexit(term_leave);
    handle_signal(SIGINT, on_fatal_signal);
    handle_signal(SIGTERM, on_fatal_signal);
    handle_signal(SIGHUP, on_fatal_signal);
    handle_signal(SIGQUIT, on_fatal_signal);
    handle_signal(SIGWINCH, on_resize);
    return term_resume();
}

int term_ready(int timeout_ms)
{
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
    return poll(&p, 1, timeout_ms) > 0;
}

ssize_t term_read(char *buf, size_t size)
{
    ssize_t n = read(STDIN_FILENO, buf, size);
    /* A lone ESC may be the start of a sequence split in two reads. */
    if (n == 1 && buf[0] == '\x1b' && term_ready(30)) {
        ssize_t more = read(STDIN_FILENO, buf + 1, size - 1);
        n += more > 0 ? more : 0;
    }
    return n;
}

void term_flush(void)
{
    tcflush(STDIN_FILENO, TCIFLUSH);
}

int term_resized(void)
{
    int was = resized != 0;
    resized = 0;
    return was;
}
