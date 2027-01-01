#ifndef CONFIG_H
#define CONFIG_H

#define CONFIG_DEFAULT_BASE_URL "https://fcuba.net"

typedef struct {
    char api_key[256];
    char base_url[256];
} Config;

/* 0 found, 1 absent, <0 error. SERMO_CLI_BASE_URL overrides base_url. */
int config_load(Config *c);
/* 0 ok. Creates the directory with 0700 and the file with 0600. */
int config_save_key(const char *key);
/* 0 removed, 1 absent, <0 error. */
int config_clear_key(void);
/* NULL if neither XDG_CONFIG_HOME nor HOME is usable. */
const char *config_path(void);

#endif
