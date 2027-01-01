#ifndef CONFIG_H
#define CONFIG_H

#define CONFIG_DEFAULT_BASE_URL "https://fcuba.net"

typedef struct {
    char api_key[256];
    char base_url[256];
    char token[256]; /* of the device login */
} Config;

/* 0 found, 1 absent, <0 error. SERMO_BASE_URL overrides base_url. */
int config_load(Config *c);
/* The credential the requests carry: the device token if there is one, else the API key, else "". */
const char *config_credential(const Config *c);
/* 0 ok. Creates the directory with 0700 and the file with 0600. Drops the device token. */
int config_save_key(const char *key);
/* Like config_save_key; the API key stays. */
int config_save_token(const char *token);
/* 0 removed, 1 absent, <0 error. */
int config_clear_key(void);
int config_clear_token(void);
/* NULL if neither XDG_CONFIG_HOME nor HOME is usable. */
const char *config_path(void);

#endif
