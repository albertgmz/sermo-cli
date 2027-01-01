#include "attach.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NAME_BYTES 120
#define EXT_BYTES 32 /* a longer "extension" is just part of the name */
#define CACHE_SECONDS 86400

#ifdef __APPLE__
#define OPENER "open"
#else
#define OPENER "xdg-open"
#endif

/* The only types handed to the opener, each with the extension it gets. */
static const struct {
    const char *type, *ext;
} openable[] = {
    {"image/jpeg", "jpg"}, {"image/png", "png"},        {"image/gif", "gif"},       {"image/webp", "webp"},
    {"video/mp4", "mp4"},  {"video/webm", "webm"},      {"video/quicktime", "mov"}, {"audio/mpeg", "mp3"},
    {"audio/mp4", "m4a"},  {"audio/ogg", "ogg"},        {"audio/wav", "wav"},       {"application/pdf", "pdf"},
};
#define OPENABLE (sizeof openable / sizeof openable[0])

/* How a file of each of those extensions starts: head_len bytes of head and, if any, tail at offset at. The desktop
 * may choose the program by these bytes and not by the extension. */
static const struct {
    const char *ext, *head;
    size_t head_len, at;
    const char *tail;
} signatures[] = {
    {"jpg", "\xFF\xD8\xFF", 3, 0, ""},  {"png", "\x89PNG\r\n\x1A\n", 8, 0, ""},
    {"gif", "GIF87a", 6, 0, ""},        {"gif", "GIF89a", 6, 0, ""},
    {"webp", "RIFF", 4, 8, "WEBP"},     {"wav", "RIFF", 4, 8, "WAVE"},
    {"ogg", "OggS\0", 5, 0, ""},        {"webm", "\x1A\x45\xDF\xA3", 4, 0, ""},
    {"pdf", "%PDF-", 5, 0, ""},         {"mp3", "ID3\2\0", 5, 0, ""},
    {"mp3", "ID3\3\0", 5, 0, ""},       {"mp3", "ID3\4\0", 5, 0, ""},
    {"mp4", "\0\0", 2, 4, "ftyp"},      {"mov", "\0\0", 2, 4, "ftyp"},
    {"m4a", "\0\0", 2, 4, "ftyp"},
};
#define SIGNATURE_BYTES 12

/* Names and facts --------------------------------------------------------- */

/* Where the extension of a name starts, its dot included; the end of the name if it has none. */
static const char *extension_of(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && dot != name && strlen(dot) <= EXT_BYTES ? dot : name + strlen(name);
}

/* Shortens name to NAME_BYTES between two characters, keeping the extension. */
static void cut_name(char *name)
{
    if (strlen(name) <= NAME_BYTES)
        return;
    const char *ext = extension_of(name);
    size_t keep = NAME_BYTES - strlen(ext);
    while (keep && ((unsigned char)name[keep] & 0xC0) == 0x80)
        keep--;
    memmove(name + keep, ext, strlen(ext) + 1);
}

static const char *base_name(const char *path)
{
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\')
            path = p + 1;
    return path;
}

char *attach_name(const char *server_name, long long id)
{
    char *line = str_oneline(base_name(server_name ? server_name : ""));
    const char *start = line + strspn(line, ". -"); /* a leading dash would read as an option */
    size_t n = strlen(start);
    while (n && start[n - 1] == ' ')
        n--;
    sb_t out = {0};
    if (n)
        sb_appendn(&out, start, n);
    else
        sb_appendf(&out, "adjunto-%lld", id);
    free(line);
    cut_name(out.data);
    return out.data;
}

static long long rounded(long long n, long long unit)
{
    return n / unit + (n % unit >= unit / 2);
}

void attach_size(long long bytes, char *out, size_t size)
{
    if (bytes < 1024)
        snprintf(out, size, "%lld B", bytes);
    else if (rounded(bytes, 1024) < 1024)
        snprintf(out, size, "%lld KB", rounded(bytes, 1024));
    else
        snprintf(out, size, "%lld MB", rounded(bytes, 1024 * 1024));
}

void attach_label(const Attachment *f, sb_t *out)
{
    char size[32];
    attach_size(f->size, size, sizeof size);
    sb_appendf(out, "%s (%s)", f->name, size);
}

static const char *extension_for(const char *type)
{
    for (size_t i = 0; type && i < OPENABLE; i++)
        if (strcmp(type, openable[i].type) == 0)
            return openable[i].ext;
    return NULL;
}

/* A list item names its id "fileId", the metadata of one file "id". */
static int parse_file(const Json *j, Attachment *f)
{
    const Json *id = json_get(j, "fileId");
    long long number = json_int(id ? id : json_get(j, "id"));
    if (number <= 0)
        return -1;
    long long size = json_int(json_get(j, "byteSize"));
    *f = (Attachment){.id = number,
                      .size = size > 0 ? size : 0,
                      .ext = extension_for(json_str(json_get(j, "contentType"))),
                      .name = attach_name(json_str(json_get(j, "filename")), number)};
    return 0;
}

size_t attach_list(const Json *message, Attachment **files)
{
    const Json *list = json_get(message, "attachments");
    size_t count = json_type(list) == JSON_ARRAY ? json_len(list) : 0;
    *files = count ? xmalloc(count * sizeof **files) : NULL;
    size_t n = 0;
    for (size_t i = 0; i < count; i++)
        if (parse_file(json_at(list, i), &(*files)[n]) == 0)
            n++;
    return n;
}

void attach_clear(Attachment *f)
{
    free(f->name);
    f->name = NULL;
}

void attach_list_free(Attachment *files, size_t n)
{
    for (size_t i = 0; i < n; i++)
        attach_clear(&files[i]);
    free(files);
}

int attach_fetch(Api *api, long long id, Attachment *f, sb_t *error)
{
    char path[64];
    snprintf(path, sizeof path, "/api/v1/files/%lld/metadata", id);
    Json *j = api_get_json(api, path, error);
    if (!j)
        return -1;
    int rc = parse_file(j, f);
    json_free(j);
    if (rc != 0)
        sb_append(error, "Respuesta no válida del servidor");
    else
        f->id = id;
    return rc;
}

/* The unfinished file ----------------------------------------------------- */

static const int quit_signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
#define QUIT_SIGNALS (sizeof quit_signals / sizeof quit_signals[0])

static const char *unfinished; /* removed if a signal ends the program */
static struct sigaction previous[QUIT_SIGNALS];

static void restore_signals(void)
{
    for (size_t i = 0; i < QUIT_SIGNALS; i++)
        sigaction(quit_signals[i], &previous[i], NULL);
}

static void remove_and_die(int number)
{
    unlink(unfinished);
    restore_signals();
    raise(number);
}

static void guard_signals(const char *path)
{
    unfinished = path;
    struct sigaction guard = {.sa_handler = remove_and_die};
    sigemptyset(&guard.sa_mask);
    for (size_t i = 0; i < QUIT_SIGNALS; i++) {
        sigaction(quit_signals[i], NULL, &previous[i]);
        if (previous[i].sa_handler != SIG_IGN)
            sigaction(quit_signals[i], &guard, NULL);
    }
}

static int write_body(Api *api, const Attachment *f, int fd, sb_t *error)
{
    char path[64];
    snprintf(path, sizeof path, "/api/v1/files/%lld", f->id);
    char *body = NULL;
    int status = api_download(api, path, fd, f->size, &body);
    if (status != 200)
        api_error(api, status, body, error);
    free(body);
    return status == 200 ? 0 : -1;
}

/* Gives temp the name target without replacing anything; -1 with errno, EEXIST when the name is taken. */
static int publish(const char *temp, const char *target)
{
    if (link(temp, target) == 0)
        return 0;
    if (errno != EPERM && errno != ENOTSUP && errno != EOPNOTSUPP && errno != ENOSYS)
        return -1;
    /* No hard links here: take the name first, then move over it. */
    int fd = open(target, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
        return -1;
    close(fd);
    if (rename(temp, target) == 0)
        return 0;
    int saved = errno;
    unlink(target);
    errno = saved;
    return -1;
}

static void cannot_save(const char *target, sb_t *error)
{
    sb_appendf(error, "No se pudo guardar %s: %s", target, strerror(errno));
}

/* Where a downloaded file goes: exactly target, or else name in dir with a number while it is taken. */
typedef struct {
    const char *target, *dir, *name;
} Place;

/* The path to try after n taken ones. */
static void candidate(const Place *place, long n, sb_t *path)
{
    if (place->target) {
        sb_append(path, place->target);
        return;
    }
    if (place->dir)
        sb_appendf(path, "%s/", place->dir);
    const char *ext = extension_of(place->name);
    if (n)
        sb_appendf(path, "%.*s-%ld%s", (int)(ext - place->name), place->name, n, ext);
    else
        sb_append(path, place->name);
}

static char *put_in_place(const char *temp, const Place *place, sb_t *error)
{
    for (long n = 0;; n++) {
        sb_t path = {0};
        candidate(place, n, &path);
        if (publish(temp, path.data) == 0)
            return path.data;
        int taken = errno == EEXIST;
        if (!taken)
            cannot_save(path.data, error);
        else if (place->target)
            sb_appendf(error, "Ya existe: %s", path.data);
        sb_free(&path);
        if (!taken || place->target)
            return NULL;
    }
}

/* Downloads into a new 0600 file in dir and then puts it in place; the temporary file never stays. */
static char *download(Api *api, const Attachment *f, const char *dir, const Place *place, sb_t *error)
{
    sb_t temp = {0};
    sb_appendf(&temp, "%s/.sermo-XXXXXX", dir);
    int fd = mkstemp(temp.data);
    if (fd < 0) {
        cannot_save(place->target ? place->target : dir, error);
        sb_free(&temp);
        return NULL;
    }
    guard_signals(temp.data);
    int rc = write_body(api, f, fd, error);
    if (close(fd) != 0 && rc == 0) {
        cannot_save(dir, error);
        rc = -1;
    }
    char *path = rc == 0 ? put_in_place(temp.data, place, error) : NULL;
    unlink(temp.data);
    restore_signals();
    sb_free(&temp);
    return path;
}

static char *directory_of(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash)
        return xstrdup(".");
    sb_t out = {0};
    sb_appendn(&out, path, slash == path ? 1 : (size_t)(slash - path));
    return out.data;
}

char *attach_save(Api *api, const Attachment *f, const char *out, const char *dir, sb_t *error)
{
    struct stat st;
    if (out && lstat(out, &st) == 0) { /* not worth downloading */
        sb_appendf(error, "Ya existe: %s", out);
        return NULL;
    }
    char *folder = out ? directory_of(out) : xstrdup(dir ? dir : ".");
    Place place = {.target = out, .dir = dir, .name = f->name};
    char *path = download(api, f, folder, &place, error);
    free(folder);
    return path;
}

/* Cache and opener -------------------------------------------------------- */

static int has_display(void)
{
#ifdef __APPLE__
    return 1;
#else
    const char *x = getenv("DISPLAY"), *wayland = getenv("WAYLAND_DISPLAY");
    return (x && x[0]) || (wayland && wayland[0]);
#endif
}

/* <cache>/sermo, created and private; NULL with the reason in error. */
static char *cache_dir(sb_t *error)
{
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    sb_t dir = {0};
    if (xdg && xdg[0] == '/')
        sb_appendf(&dir, "%s/sermo", xdg);
    else if (home && home[0] == '/')
        sb_appendf(&dir, "%s/.cache/sermo", home);
    if (dir.data && make_dirs(dir.data) == 0 && chmod(dir.data, 0700) == 0)
        return dir.data;
    sb_append(error, "No se pudo crear el directorio de caché");
    sb_free(&dir);
    return NULL;
}

/* Whether name is one this program gives: <digits>.<ext>. */
static int is_cached_name(const char *name)
{
    size_t digits = strspn(name, "0123456789");
    if (!digits || name[digits] != '.')
        return 0;
    for (size_t i = 0; i < OPENABLE; i++)
        if (strcmp(name + digits + 1, openable[i].ext) == 0)
            return 1;
    return 0;
}

static void delete_old(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    time_t limit = time(NULL) - CACHE_SECONDS;
    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        if (!is_cached_name(e->d_name))
            continue;
        sb_t path = {0};
        sb_appendf(&path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(path.data, &st) == 0 && S_ISREG(st.st_mode) && st.st_mtime < limit)
            unlink(path.data);
        sb_free(&path);
    }
    closedir(d);
}

/* The file in the cache, downloaded unless it is already there whole. */
static char *cached(Api *api, const Attachment *f, sb_t *error)
{
    char *dir = cache_dir(error);
    if (!dir)
        return NULL;
    delete_old(dir);
    sb_t target = {0};
    sb_appendf(&target, "%s/%lld.%s", dir, f->id, f->ext);
    struct stat st;
    char *path = NULL;
    if (lstat(target.data, &st) == 0 && S_ISREG(st.st_mode) && (long long)st.st_size == f->size) {
        path = xstrdup(target.data);
    } else {
        unlink(target.data);
        Place place = {.target = target.data};
        path = download(api, f, dir, &place, error);
    }
    sb_free(&target);
    free(dir);
    return path;
}

/* Whether the bytes are an MPEG audio frame with a real bit rate; without one a web page after them shows through. */
static int starts_mp3_frame(const unsigned char *start, size_t got)
{
    return got >= 3 && start[0] == 0xFF && memchr("\xF2\xF3\xFA\xFB", start[1], 4) && start[2] >= 0x10 &&
           start[2] < 0xF0;
}

/* Whether the file at path starts as one of extension ext does. */
static int starts_like(const char *path, const char *ext)
{
    unsigned char start[SIGNATURE_BYTES];
    FILE *file = fopen(path, "rb");
    size_t got = file ? fread(start, 1, sizeof start, file) : 0;
    if (file)
        fclose(file);
    for (size_t i = 0; i < sizeof signatures / sizeof signatures[0]; i++) {
        size_t head = signatures[i].head_len, at = signatures[i].at, tail = strlen(signatures[i].tail);
        if (strcmp(ext, signatures[i].ext) == 0 && got >= head && got >= at + tail &&
            memcmp(start, signatures[i].head, head) == 0 && memcmp(start + at, signatures[i].tail, tail) == 0)
            return 1;
    }
    return strcmp(ext, "mp3") == 0 && starts_mp3_frame(start, got);
}

/* Takes a file that is not what its type says out of the cache and saves it like any other. */
static AttachResult save_instead(Api *api, const Attachment *f, const char *dir, char **path, sb_t *error)
{
    unlink(*path);
    free(*path);
    *path = attach_save(api, f, NULL, dir, error);
    return *path ? ATTACH_NOT_OPENED : ATTACH_FAILED;
}

/* Tells the parent, through the pipe, that the opener did not start. */
static void report_failure(int report)
{
    if (write(report, "x", 1) < 0)
        _exit(126);
    _exit(127);
}

/* In the grandchild: its own session, nothing on the terminal, and only the path. */
static void exec_opener(const char *path, int report)
{
    setsid();
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0)
        report_failure(report);
    if (null > 2)
        close(null);
    fcntl(report, F_SETFD, FD_CLOEXEC);
    execlp(OPENER, OPENER, path, (char *)NULL);
    report_failure(report);
}

/* In the child: leaves the opener to a grandchild and goes at once, so that no zombie is left however long the
 * opener lives. */
static void leave_opener(const char *path, int report)
{
    pid_t grandchild = fork();
    if (grandchild == 0)
        exec_opener(path, report);
    if (grandchild < 0)
        report_failure(report);
    _exit(0);
}

/* Whether nothing came through the pipe before the exec closed it. */
static int opener_runs(int report, pid_t child)
{
    char byte;
    ssize_t n;
    while ((n = read(report, &byte, 1)) < 0 && errno == EINTR) {
    }
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
    }
    return n == 0;
}

/* 0 once the opener runs. */
static int start_opener(const char *path)
{
    int report[2];
    if (pipe(report) != 0)
        return -1;
    pid_t child = fork();
    if (child == 0) {
        close(report[0]);
        leave_opener(path, report[1]);
    }
    close(report[1]);
    int ran = child > 0 && opener_runs(report[0], child);
    close(report[0]);
    return ran ? 0 : -1;
}

AttachResult attach_open(Api *api, const Attachment *f, const char *dir, char **path, sb_t *error)
{
    int show = f->ext && has_display();
    *path = show ? cached(api, f, error) : attach_save(api, f, NULL, dir, error);
    if (!*path)
        return ATTACH_FAILED;
    if (!show)
        return ATTACH_SAVED;
    if (!starts_like(*path, f->ext))
        return save_instead(api, f, dir, path, error);
    return start_opener(*path) == 0 ? ATTACH_OPENED : ATTACH_NOT_OPENED;
}
