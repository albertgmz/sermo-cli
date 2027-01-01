#ifndef ATTACH_H
#define ATTACH_H

#include <stddef.h>

#include "api.h"
#include "json.h"
#include "util.h"

typedef struct {
    long long id, size;
    const char *ext; /* extension of a type that may be opened, else NULL */
    char *name;      /* safe as a file name */
} Attachment;

typedef enum {
    ATTACH_OPENED,     /* the opener has the cached file */
    ATTACH_SAVED,      /* not to be opened: saved in the directory */
    ATTACH_NOT_OPENED, /* the opener did not run, or the file does not start like its type: it is at *path */
    ATTACH_FAILED      /* the reason is in error */
} AttachResult;

/* The name of a file as given by the server, safe to use: never empty, at most 120 bytes. malloc'd. */
char *attach_name(const char *server_name, long long id);
void attach_size(long long bytes, char *out, size_t size);
/* "name (size)". */
void attach_label(const Attachment *f, sb_t *out);
/* The attachments of a post or message: how many, and the malloc'd array (NULL if none). */
size_t attach_list(const Json *message, Attachment **files);
void attach_list_free(Attachment *files, size_t n);
/* The facts of one file, to be freed with attach_clear; 0, or -1 with the reason in error. */
int attach_fetch(Api *api, long long id, Attachment *f, sb_t *error);
void attach_clear(Attachment *f);
/* Saves as out, or (out NULL) under its name in dir (NULL: the current directory), numbering a taken name.
 * Never replaces a file. Returns the malloc'd path written, or NULL with the reason in error. */
char *attach_save(Api *api, const Attachment *f, const char *out, const char *dir, sb_t *error);
/* Hands the file to the desktop opener, or saves it in dir when it cannot be opened. *path is malloc'd. */
AttachResult attach_open(Api *api, const Attachment *f, const char *dir, char **path, sb_t *error);

#endif
