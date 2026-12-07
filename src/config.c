#include "config.h"
#include "coop_log.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void get_config_path(char out[MAX_PATH]) {
    DWORD n = GetEnvironmentVariableA("ODYSSEY_COOP_CONFIG", out, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return;
    snprintf(out, MAX_PATH, "odyssey_coop.ini");
}

static void trim_line(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

void coop_config_load(CoopConfig *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->port = 47910;
    out->enable_upnp = true;

    // Default player name from Windows username (friendly default instead of generic "Mario")
    char uname[64] = {0};
    DWORD ulen = sizeof(uname);
    if (GetUserNameA(uname, &ulen) && uname[0]) {
        snprintf(out->player_name, sizeof(out->player_name), "%s", uname);
    } else {
        snprintf(out->player_name, sizeof(out->player_name), "Mario");
    }

    char path[MAX_PATH];
    get_config_path(path);
    FILE *f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            trim_line(line);
            if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            const char *k = line;
            const char *v = eq + 1;
            if (strcmp(k, "player_name") == 0 && v[0]) {
                snprintf(out->player_name, sizeof(out->player_name), "%s", v);
            } else if (strcmp(k, "relay_url") == 0) {
                snprintf(out->relay_url, sizeof(out->relay_url), "%s", v);
            } else if (strcmp(k, "last_join") == 0) {
                snprintf(out->last_join, sizeof(out->last_join), "%s", v);
            } else if (strcmp(k, "port") == 0) {
                int p = atoi(v);
                if (p > 0 && p <= 65535) out->port = (uint16_t)p;
            } else if (strcmp(k, "enable_upnp") == 0) {
                out->enable_upnp = (atoi(v) != 0);
            }
        }
        fclose(f);
    }

    // Env-var overrides (for automated testing & quick launch)
    const char *env_name = getenv("ODYSSEY_COOP_NAME");
    if (env_name && env_name[0]) snprintf(out->player_name, sizeof(out->player_name), "%s", env_name);
    const char *env_relay = getenv("ODYSSEY_COOP_RELAY");
    if (env_relay && env_relay[0]) snprintf(out->relay_url, sizeof(out->relay_url), "%s", env_relay);
    const char *env_port = getenv("ODYSSEY_COOP_PORT");
    if (env_port && atoi(env_port) > 0) out->port = (uint16_t)atoi(env_port);
}

void coop_config_save(const CoopConfig *cfg) {
    if (!cfg) return;
    char path[MAX_PATH];
    get_config_path(path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "# Super Odyssey PC Recomp Co-op Settings\n");
    fprintf(f, "player_name=%s\n", cfg->player_name);
    fprintf(f, "relay_url=%s\n", cfg->relay_url);
    fprintf(f, "last_join=%s\n", cfg->last_join);
    fprintf(f, "port=%u\n", (unsigned)cfg->port);
    fprintf(f, "enable_upnp=%d\n", cfg->enable_upnp ? 1 : 0);
    fclose(f);
}
