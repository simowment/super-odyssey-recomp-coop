#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool active;
    bool attempted;
    uint16_t mapped_port;
    uint32_t external_ipv4; // host byte order, 0 if unknown
    char status[64];
} UpnpState;

// Starts asynchronous UPnP UDP port mapping on a worker thread.
void upnp_map_async(uint16_t udp_port, uint32_t local_ipv4);

// Removes any active UPnP mapping (safe to call even if none active).
void upnp_unmap(void);

// Thread-safe snapshot of current UPnP state.
void upnp_get_state(UpnpState *out);
