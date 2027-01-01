#ifndef WRITE_H
#define WRITE_H

#include "api.h"

/* Server limits, in UTF-16 units. */
#define BODY_MAX 10000
#define TITLE_MAX 150

/* NULL when text (len bytes, NUL-terminated) can be sent, otherwise why not. */
const char *write_check(const char *text, size_t len, size_t max);
/* Appends s as a quoted JSON string. */
void write_string(sb_t *out, const char *s);
/* Request body (malloc'd); title may be NULL and recipient 0 to leave them out. */
char *write_json(const char *title, long long recipient, const char *body);
/* Sends one write, once. >0 on success, 0 with a message in error. With id_from NULL success is 1; with "" or
 * a member name the id of the response (or of that member) is returned. */
long long write_send(Api *a, const char *method, const char *path, const char *json, const char *id_from,
                     sb_t *error);
/* Id of the member with exactly that username (any case); 0 with a message in error. */
long long write_find_user(Api *a, const char *name, sb_t *error);
/* Appends the quote of a post (GET /posts/{id}) or message (GET /conversation-messages/{id}/quote); 0 if it carries no source. */
int write_quote(sb_t *out, const Json *post);
/* Appends server BB code without control characters other than newline and tab. */
void write_source(sb_t *out, const char *source);

#endif
