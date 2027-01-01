#include "config.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util.h"

const char *config_path(void)
{
    static char path[1024];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n;
    if (xdg && xdg[0] == '/')
        n = snprintf(path, sizeof path, "%s/sermo/config", xdg);
    else if (home && home[0])
        n = snprintf(path, sizeof path, "%s/.config/sermo/config", home);
    else
        return NULL;
    return n > 0 && (size_t)n < sizeof path ? path : NULL;
}

static void copy_value(char *dst, size_t size, const char *value)
{
    if (strlen(value) < size)
        strcpy(dst, value);
}

const char *config_credential(const Config *c)
{
    return c->token[0] ? c->token : c->api_key;
}

static void parse_line(Config *c, char *line)
{
    char *eq = strchr(line, '=');
    if (!eq)
        return;
    *eq = '\0';
    const char *name = trim(line);
    const char *value = trim(eq + 1);
    if (strcmp(name, "api_key") == 0)
        copy_value(c->api_key, sizeof c->api_key, value);
    else if (strcmp(name, "base_url") == 0)
        copy_value(c->base_url, sizeof c->base_url, value);
    else if (strcmp(name, "token") == 0)
        copy_value(c->token, sizeof c->token, value);
}

/* Reads only the file: 0 found, 1 absent, <0 error. */
static int read_file(Config *c)
{
    *c = (Config){0};
    const char *path = config_path();
    if (!path)
        return -1;
    FILE *f = fopen(path, "r");
    if (!f)
        return errno == ENOENT ? 1 : -1;
    char line[1024];
    while (fgets(line, sizeof line, f))
        parse_line(c, line);
    int failed = ferror(f);
    fclose(f);
    return failed ? -1 : 0;
}

int config_load(Config *c)
{
    int rc = read_file(c);
    const char *env = getenv("SERMO_BASE_URL");
    if (env && env[0])
        copy_value(c->base_url, sizeof c->base_url, env);
    else if (!c->base_url[0])
        strcpy(c->base_url, CONFIG_DEFAULT_BASE_URL);
    return rc;
}

/* mkdir -p with mode 0700 for every directory that has to be created. */
static int make_dirs(const char *dir)
{
    char *copy = xstrdup(dir);
    int rc = 0;
    for (char *p = copy + 1; rc == 0; p++) {
        if (*p != '/' && *p != '\0')
            continue;
        char saved = *p;
        *p = '\0';
        if (mkdir(copy, 0700) != 0 && errno != EEXIST)
            rc = -1;
        *p = saved;
        if (!saved)
            break;
    }
    free(copy);
    return rc;
}

/* An empty value is left out of the file. */
static int put_field(FILE *f, const char *name, const char *value)
{
    return !value[0] || fprintf(f, "%s=%s\n", name, value) > 0;
}

static int write_temp(int fd, const Config *c)
{
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        return -1;
    }
    int ok = put_field(f, "api_key", c->api_key) && put_field(f, "base_url", c->base_url) &&
             put_field(f, "token", c->token);
    ok = fflush(f) == 0 && fsync(fd) == 0 && ok;
    return fclose(f) == 0 && ok ? 0 : -1;
}

/* Atomic replace through a 0600 temporary file in the same directory. */
static int write_file(const Config *c)
{
    const char *path = config_path();
    if (!path)
        return -1;
    char *dir = xstrdup(path);
    *strrchr(dir, '/') = '\0';
    int rc = make_dirs(dir);
    if (rc == 0)
        rc = chmod(dir, 0700);
    free(dir);
    if (rc != 0)
        return -1;

    sb_t temp = {0};
    sb_appendf(&temp, "%s.XXXXXX", path);
    int fd = mkstemp(temp.data); /* creates with 0600 */
    rc = fd < 0 ? -1 : write_temp(fd, c);
    if (rc == 0)
        rc = rename(temp.data, path);
    if (rc != 0 && fd >= 0)
        unlink(temp.data);
    sb_free(&temp);
    return rc;
}

static int save(const char *key, const char *token)
{
    Config c;
    if (read_file(&c) < 0 || (key && strlen(key) >= sizeof c.api_key) || (token && strlen(token) >= sizeof c.token))
        return -1;
    if (key) {
        strcpy(c.api_key, key);
        c.token[0] = '\0';
    }
    if (token)
        strcpy(c.token, token);
    return write_file(&c);
}

int config_save_key(const char *key)
{
    return save(key, NULL);
}

int config_save_token(const char *token)
{
    return save(NULL, token);
}

/* Empties one of the credentials of the file; with nothing left the file goes. */
static int clear(int token)
{
    Config c;
    int rc = read_file(&c);
    if (rc != 0)
        return rc;
    char *value = token ? c.token : c.api_key;
    if (!value[0])
        return 1;
    value[0] = '\0';
    if (c.api_key[0] || c.token[0] || c.base_url[0])
        return write_file(&c);
    return unlink(config_path()) == 0 ? 0 : -1;
}

int config_clear_key(void)
{
    return clear(0);
}

int config_clear_token(void)
{
    return clear(1);
}
