#include "api.h"

#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "util.h"

struct Api {
    Config config;
};

Api *api_new(const Config *c)
{
    Api *a = xmalloc(sizeof *a);
    a->config = *c;
    size_t n = strlen(a->config.base_url);
    while (n && a->config.base_url[n - 1] == '/')
        a->config.base_url[--n] = '\0';
    return a;
}

void api_free(Api *a)
{
    free(a);
}

int api_call(Api *a, const char *method, const char *path, const char *json_body, char **resp_body)
{
    sb_t url = {0};
    sb_appendf(&url, "%s%s", a->config.base_url, path);
    HttpRequest req = {
        .method = method,
        .path_or_url = url.data,
        .body = json_body,
        .content_type = json_body ? "application/json" : NULL,
        .auth_bearer = a->config.api_key[0] ? a->config.api_key : NULL,
    };
    HttpResponse res;
    int rc = http_request(&req, &res);
    sb_free(&url);
    *resp_body = res.data;
    return rc == 0 ? (int)res.status : -1;
}
