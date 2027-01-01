#ifndef API_H
#define API_H

#include "config.h"
#include "json.h"
#include "util.h"

typedef struct Api Api;

Api *api_new(const Config *c);
void api_free(Api *a);
/* What to tell someone whose credential was refused; "Ejecuta: sermo login" unless set. */
void api_set_hint(Api *a, const char *hint);
/* HTTP status, or <0 on transport error. *resp_body is malloc'd (NULL on error). */
int api_call(Api *a, const char *method, const char *path, const char *json_body, char **resp_body);
/* GET whose body, if the status is 200, goes to fd instead of *resp_body; otherwise like api_call. */
int api_download(Api *a, const char *path, int fd, long long size, char **resp_body);
/* Appends the message for a failed api_call or api_download (transport error or refusal). */
void api_error(const Api *a, int status, const char *body, sb_t *error);
/* GET returning parsed JSON; on failure NULL and a message for the user in error. */
Json *api_get_json(Api *a, const char *path, sb_t *error);
/* Like api_get_json, also giving the HTTP status. */
Json *api_get_json_status(Api *a, const char *path, int *status, sb_t *error);
/* Raw date of the latest activity of a listed thread: bump, else last post, else creation. May be NULL. */
const char *api_thread_date(const Json *thread);
/* How many post positions a thread spans: removed posts keep theirs, so replyCount may fall short. */
long long api_thread_places(const Json *thread);
/* Number of pages: list "total" when present, otherwise fallback_total. */
long long api_pages(const Json *list, long long fallback_total, long long limit);
/* Raw author name; never NULL. */
const char *api_author(const Json *author);
/* Last message of a conversation (may be NULL). */
const Json *api_chat_excerpt(const Json *conversation);

#endif
