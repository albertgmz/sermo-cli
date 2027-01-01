#ifndef CONFIG_H
#define CONFIG_H

#define CONFIG_DEFAULT_BASE_URL "https://fcuba.net"

typedef struct {
    char api_key[256];
    char base_url[256];
    char token[256]; /* of the device login */
    char api_key_server[256]; /* the base_url each credential belongs to */
    char token_server[256];
} Config;

/* 0 found, 1 absent, <0 error. SERMO_BASE_URL overrides base_url; one that does not fit is an error. A credential
 * of another server is left empty here and stays in the file. */
int config_load(Config *c);
/* The credential the requests carry: the device token if there is one, else the API key, else "". */
const char *config_credential(const Config *c);
/* 0 ok. Creates the directory with 0700 and the file with 0600. Drops the device token of that server. */
int config_save_key(const char *key, const char *server);
/* Like config_save_key; the API key stays. */
int config_save_token(const char *token, const char *server);
/* 0 removed, 1 none of that server, <0 error. */
int config_clear_key(const char *server);
int config_clear_token(const char *server);
/* NULL if neither XDG_CONFIG_HOME nor HOME is usable. */
const char *config_path(void);

#endif
