#pragma once
#include <stdint.h>
#include <stdbool.h>

// Native Windows WinHTTP WebSocket client for zero-port-forwarding Co-op Rooms.
// Connects on a background thread so game frames never block.

typedef enum {
    RELAY_DISCONNECTED = 0,
    RELAY_CONNECTING   = 1,
    RELAY_CONNECTED    = 2,
    RELAY_ERROR        = 3
} RelayState;

// Starts an async WebSocket connection to `<relay_url>/room/<room_code>?role=host|client`.
// relay_url examples: "wss://odyssey-coop-relay.example.workers.dev" or "ws://127.0.0.1:8787"
bool relay_connect_async(const char *relay_url, const char *room_code, bool is_host);
void relay_disconnect(void);

// Sends a binary WebSocket frame (thread-safe, non-blocking for small frames).
bool relay_send(const void *data, int len);

// Pops one received binary frame into `out_buf` (returns byte length, or 0 if queue empty).
int relay_pop_rx(uint8_t *out_buf, int cap);

RelayState relay_get_state(char out_status[96]);
