#ifndef API_H
#define API_H

#include "config.h"

typedef struct Api Api;

Api *api_new(const Config *c);
void api_free(Api *a);
/* HTTP status, or <0 on transport error. *resp_body is malloc'd (NULL on error). */
int api_call(Api *a, const char *method, const char *path, const char *json_body, char **resp_body);

#endif
