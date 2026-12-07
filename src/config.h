#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    char player_name[24];
    char relay_url[160];
    char last_join[160];
    uint16_t port;
    bool enable_upnp;
} CoopConfig;

void coop_config_load(CoopConfig *out);
void coop_config_save(const CoopConfig *cfg);
