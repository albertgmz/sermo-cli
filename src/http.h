#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>

#define HTTP_MAX_RESPONSE (8u * 1024u * 1024u)

typedef struct {
    const char *method;
    const char *path_or_url;
    const char *body;
    const char *content_type;
    const char *auth_bearer;
    const char *cookie;
    const char *origin;
    const char *user_agent; /* NULL means sermo/<version> */
    int secret;             /* the body carries a password or a code: as private as a key */
    int timeout_ms;         /* 0 means 20 s */
    /* With has_sink, the body of a 200 goes to the descriptor sink as it arrives: it needs a Content-Length, has
     * no size limit, and the timeout counts from the last byte received. A length other than sink_size is an error
     * before anything is written. */
    int has_sink;
    int sink;
    long long sink_size;
} HttpRequest;

typedef struct {
    char *data; /* NUL-terminated body */
    size_t len;
    long status;
    char *cookies; /* "name=value; ..." from the Set-Cookie headers that are still live, or NULL */
} HttpResponse;

int http_global_init(void);
void http_global_free(void);
/* 0 = response received (any status), -1 = transport error, -2 = the sink could not be written.
 * For a body sent to the sink, data is empty and len counts the bytes. */
int http_request(const HttpRequest *req, HttpResponse *out);
void http_response_free(HttpResponse *r);
struct addrinfo;
/* Connects to whichever address of the list answers first: a non-blocking socket, or -1 and errno. */
int http_connect(const struct addrinfo *list, int timeout_ms);
const char *http_last_error(void);

#endif
