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

/* Trailing slashes do not count. */
static int same_server(const char *a, const char *b)
{
    size_t n = strlen(a), m = strlen(b);
    while (n && a[n - 1] == '/')
        n--;
    while (m && b[m - 1] == '/')
        m--;
    return n == m && memcmp(a, b, n) == 0;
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
    else if (strcmp(name, "api_key_server") == 0)
        copy_value(c->api_key_server, sizeof c->api_key_server, value);
    else if (strcmp(name, "token_server") == 0)
        copy_value(c->token_server, sizeof c->token_server, value);
}

/* A file from before the server lines: its credentials belong to its own base_url, or to the default. */
static void adopt(const Config *c, const char *credential, char *server)
{
    if (credential[0] && !server[0])
        strcpy(server, c->base_url[0] ? c->base_url : CONFIG_DEFAULT_BASE_URL);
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
    adopt(c, c->api_key, c->api_key_server);
    adopt(c, c->token, c->token_server);
    return failed ? -1 : 0;
}

int config_load(Config *c)
{
    int rc = read_file(c);
    const char *env = getenv("SERMO_BASE_URL");
    if (env && strlen(env) >= sizeof c->base_url)
        return -1;
    if (env && env[0])
        copy_value(c->base_url, sizeof c->base_url, env);
    else if (!c->base_url[0])
        strcpy(c->base_url, CONFIG_DEFAULT_BASE_URL);
    if (!same_server(c->api_key_server, c->base_url))
        c->api_key[0] = '\0';
    if (!same_server(c->token_server, c->base_url))
        c->token[0] = '\0';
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
    int ok = put_field(f, "api_key", c->api_key) && put_field(f, "api_key_server", c->api_key_server) &&
             put_field(f, "base_url", c->base_url) && put_field(f, "token", c->token) &&
             put_field(f, "token_server", c->token_server);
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

/* Puts one credential and its server in c; -1 when they do not fit. */
static int put_credential(char *value, char *owner, const char *credential, const char *server)
{
    if (strlen(credential) >= sizeof((Config *)0)->token || strlen(server) >= sizeof((Config *)0)->token_server)
        return -1;
    strcpy(value, credential);
    strcpy(owner, server);
    return 0;
}

int config_save_key(const char *key, const char *server)
{
    Config c;
    if (read_file(&c) < 0 || put_credential(c.api_key, c.api_key_server, key, server) != 0)
        return -1;
    if (same_server(c.token_server, server))
        c.token[0] = c.token_server[0] = '\0';
    return write_file(&c);
}

int config_save_token(const char *token, const char *server)
{
    Config c;
    if (read_file(&c) < 0 || put_credential(c.token, c.token_server, token, server) != 0)
        return -1;
    return write_file(&c);
}

/* Empties one of the credentials of the file if it is of server; with nothing left the file goes. */
static int clear(int token, const char *server)
{
    Config c;
    int rc = read_file(&c);
    if (rc != 0)
        return rc;
    char *value = token ? c.token : c.api_key;
    char *owner = token ? c.token_server : c.api_key_server;
    if (!value[0] || !same_server(owner, server))
        return 1;
    value[0] = owner[0] = '\0';
    if (c.api_key[0] || c.token[0] || c.base_url[0])
        return write_file(&c);
    return unlink(config_path()) == 0 ? 0 : -1;
}

int config_clear_key(const char *server)
{
    return clear(0, server);
}

int config_clear_token(const char *server)
{
    return clear(1, server);
}
