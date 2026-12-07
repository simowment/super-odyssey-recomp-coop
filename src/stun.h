#pragma once
#include <winsock2.h>
#include <stdint.h>
#include <stdbool.h>

// Minimal RFC 5389 STUN client operating on the game's already-bound UDP socket.
// Discovers real external IPv4 + NAT-mapped UDP port and keeps NAT pinhole alive.

void stun_send_probe(SOCKET sock);
bool stun_is_packet(const uint8_t *buf, int len);
bool stun_parse_binding_response(const uint8_t *buf, int len, uint32_t *out_ipv4_host, uint16_t *out_port_host);
