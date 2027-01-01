#include "api.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "util.h"

struct Api {
    Config config;
    const char *hint;
};

Api *api_new(const Config *c)
{
    Api *a = xmalloc(sizeof *a);
    a->config = *c;
    a->hint = "Ejecuta: sermo login";
    size_t n = strlen(a->config.base_url);
    while (n && a->config.base_url[n - 1] == '/')
        a->config.base_url[--n] = '\0';
    return a;
}

void api_free(Api *a)
{
    free(a);
}

void api_set_hint(Api *a, const char *hint)
{
    a->hint = hint;
}

/* Sends req, filled but for the URL and the credential, to path. */
static int send_request(Api *a, const char *path, HttpRequest *req, char **resp_body)
{
    sb_t url = {0};
    sb_appendf(&url, "%s%s", a->config.base_url, path);
    const char *credential = config_credential(&a->config);
    req->path_or_url = url.data;
    req->auth_bearer = credential[0] ? credential : NULL;
    HttpResponse res;
    int rc = http_request(req, &res);
    sb_free(&url);
    free(res.cookies);
    *resp_body = res.data;
    return rc == 0 ? (int)res.status : rc;
}

int api_call(Api *a, const char *method, const char *path, const char *json_body, char **resp_body)
{
    HttpRequest req = {
        .method = method,
        .body = json_body,
        .content_type = json_body ? "application/json" : NULL,
    };
    return send_request(a, path, &req, resp_body);
}

int api_download(Api *a, const char *path, int fd, long long size, char **resp_body)
{
    HttpRequest req = {.method = "GET", .has_sink = 1, .sink = fd, .sink_size = size};
    return send_request(a, path, &req, resp_body);
}

void api_error(const Api *a, int status, const char *body, sb_t *error)
{
    if (status == -2) { /* the download could not be written: not the connection's fault */
        sb_append(error, http_last_error());
        return;
    }
    if (status < 0) {
        sb_appendf(error, "Error de conexión: %s", http_last_error());
        return;
    }
    if (status == 401 && config_credential(&a->config)[0]) {
        sb_appendf(error, "%s. %s",
                   a->config.token[0] ? "La sesión ha terminado o caducado" : "Clave API inválida o revocada", a->hint);
        return;
    }
    Json *j = body ? json_parse(body, strlen(body)) : NULL;
    char *message = str_oneline(json_str(json_get(json_get(j, "error"), "message")));
    sb_appendf(error, "Error del servidor (%d)%s%s", status, message[0] ? ": " : "", message);
    free(message);
    json_free(j);
}

Json *api_get_json_status(Api *a, const char *path, int *status, sb_t *error)
{
    char *body = NULL;
    *status = api_call(a, "GET", path, NULL, &body);
    Json *j = NULL;
    if (*status != 200) {
        api_error(a, *status, body, error);
    } else {
        j = json_parse(body, strlen(body));
        if (!j)
            sb_append(error, "Respuesta no válida del servidor");
    }
    free(body);
    return j;
}

Json *api_get_json(Api *a, const char *path, sb_t *error)
{
    int status;
    return api_get_json_status(a, path, &status, error);
}

const char *api_thread_date(const Json *thread)
{
    /* The live API leaves bumpedAt null on most threads. */
    const char *date = json_str(json_get(thread, "bumpedAt"));
    if (!date)
        date = json_str(json_get(json_get(thread, "lastPost"), "postedAt"));
    return date ? date : json_str(json_get(thread, "createdAt"));
}

long long api_pages(const Json *list, long long fallback_total, long long limit)
{
    const Json *reported = json_get(list, "total");
    long long total = json_type(reported) == JSON_NUMBER ? json_int(reported) : fallback_total;
    return total > 0 ? (total - 1) / limit + 1 : 1;
}

long long api_thread_places(const Json *thread)
{
    const Json *last = json_get(json_get(thread, "lastPost"), "position");
    long long n = json_int(json_type(last) == JSON_NUMBER ? last : json_get(thread, "replyCount"));
    return n < LLONG_MAX ? n + 1 : n;
}

const char *api_author(const Json *author)
{
    const char *name = json_str(json_get(author, "username"));
    if (!name)
        name = json_str(json_get(author, "name"));
    return name ? name : "Invitado"; /* guests and deleted members have no name */
}

const Json *api_chat_excerpt(const Json *conversation)
{
    const Json *excerpt = json_get(json_get(conversation, "newestMessage"), "preview");
    return excerpt ? excerpt : json_get(json_get(conversation, "lastMessage"), "excerpt");
}
