#include "edit.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* TMPDIR, unless anyone could swap files in it (world-writable without the sticky bit). */
static const char *draft_dir(void)
{
    const char *dir = getenv("TMPDIR");
    struct stat st;
    if (!dir || !dir[0] || stat(dir, &st) != 0 || ((st.st_mode & S_IWOTH) && !(st.st_mode & S_ISVTX)))
        return "/tmp";
    return dir;
}

char *draft_create(const char *text)
{
    sb_t path = {0};
    sb_appendf(&path, "%s/sermo_cli-XXXXXX", draft_dir());
    int fd = mkstemp(path.data);
    if (fd < 0) {
        sb_free(&path);
        return NULL;
    }
    size_t n = strlen(text);
    int ok = write(fd, text, n) == (ssize_t)n;
    ok = close(fd) == 0 && ok;
    if (ok)
        return path.data;
    unlink(path.data);
    sb_free(&path);
    return NULL;
}

/* The editor, or whoever controls the directory, may have replaced the file: only a private
 * regular file of ours with a single name is read, so that nothing else can end up being sent. */
static FILE *open_draft(const char *path)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return NULL;
    struct stat st;
    int ours = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1 &&
               !(st.st_mode & (S_IRWXG | S_IRWXO));
    FILE *f = ours ? fdopen(fd, "rb") : NULL;
    if (!f)
        close(fd);
    return f;
}

int draft_read(const char *path, sb_t *out, size_t max)
{
    FILE *f = open_draft(path);
    if (!f)
        return -1;
    char block[4096];
    size_t n;
    sb_append(out, "");
    while (out->len <= max && (n = fread(block, 1, sizeof block, f)) > 0)
        sb_appendn(out, block, n);
    int rc = ferror(f) ? -1 : 0;
    fclose(f);
    return rc;
}

static const char *editor_command(void)
{
    const char *editor = getenv("VISUAL");
    if (!editor || !editor[0])
        editor = getenv("EDITOR");
    return editor && editor[0] ? editor : NULL;
}

static void exec_editor(const char *path)
{
    const char *editor = editor_command();
    sb_t script = {0};
    /* Through the shell, so that the variable may carry arguments. */
    if (editor)
        sb_appendf(&script, "%s \"$@\"", editor);
    else
        sb_append(&script, "command -v nano >/dev/null 2>&1 && exec nano \"$@\"; exec vi \"$@\"");
    execl("/bin/sh", "sh", "-c", script.data, "sh", path, (char *)NULL);
    _exit(127);
}

int editor_run(const char *path)
{
    /* Ctrl-C belongs to the editor while it runs. */
    struct sigaction ignore = {.sa_handler = SIG_IGN}, old_int, old_quit;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGINT, &ignore, &old_int);
    sigaction(SIGQUIT, &ignore, &old_quit);
    int status = -1;
    pid_t child = fork();
    if (child == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        exec_editor(path);
    }
    while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR)
        ;
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGQUIT, &old_quit, NULL);
    return child > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}
