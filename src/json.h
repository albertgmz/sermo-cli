#ifndef JSON_H
#define JSON_H

#include <stddef.h>

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct Json Json;

/* NULL on invalid input. */
Json *json_parse(const char *text, size_t len);
void json_free(Json *j);

/* All accessors accept NULL. */
JsonType json_type(const Json *j);
size_t json_len(const Json *j);                       /* array or object size */
const Json *json_at(const Json *j, size_t i);         /* i-th element or member value */
const char *json_key(const Json *j, size_t i);        /* i-th member name */
const Json *json_get(const Json *j, const char *key); /* member value */
const char *json_str(const Json *j);                  /* NULL if not a string */
long long json_int(const Json *j);                    /* 0 if not a number */
int json_bool(const Json *j);                         /* 0 if not true */

#endif
