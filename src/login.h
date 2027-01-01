#ifndef LOGIN_H
#define LOGIN_H

#include "api.h"

/* The three ways in return 0, or -1 with a message for the user in error. On success the credential is saved
 * and put in c, the device login it replaces is ended, and user is the member's name (malloc'd). */

/* who is a username or an email. The password is not kept. */
int login_password(Config *c, const char *who, const char *password, char **user, sb_t *error);
/* show is told where to approve the code, then this waits for the approval. */
typedef void LoginShow(const char *url, const char *direct, const char *code);
int login_web(Config *c, LoginShow *show, char **user, sb_t *error);
int login_key(Config *c, const char *key, char **user, sb_t *error);
/* Ends the device login of c on the server; -1 when the forum could not be told. */
int login_end(const Config *c);
/* Name of the member the requests of a are made for (malloc'd), or NULL. */
char *login_user(Api *a, sb_t *error);

#endif
