#include "stun.h"
#include "coop_log.h"
#include <ws2tcpip.h>
#include <string.h>

// RFC 5389 constants
#define STUN_BINDING_REQUEST  0x0001
#define STUN_BINDING_RESPONSE 0x0101
#define STUN_MAGIC_COOKIE     0x2112A442U
#define STUN_ATTR_MAPPED      0x0001
#define STUN_ATTR_XOR_MAPPED  0x0020

static bool g_stun_resolved = false;
static struct sockaddr_in g_stun_addrs[2];
static int g_stun_count = 0;

static void resolve_stun_servers(void) {
    if (g_stun_resolved) return;
    g_stun_resolved = true;

    static const struct { const char *host; const char *port; } servers[2] = {
        { "stun.cloudflare.com", "3478" },
        { "stun.l.google.com",   "19302" },
    };

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    for (int i = 0; i < 2; i++) {
        struct addrinfo *res = NULL;
        if (getaddrinfo(servers[i].host, servers[i].port, &hints, &res) == 0 && res) {
            if (res->ai_addrlen >= (int)sizeof(struct sockaddr_in)) {
                memcpy(&g_stun_addrs[g_stun_count], res->ai_addr, sizeof(struct sockaddr_in));
                g_stun_count++;
            }
            freeaddrinfo(res);
        }
    }
}

void stun_send_probe(SOCKET sock) {
    if (sock == INVALID_SOCKET) return;
    resolve_stun_servers();
    if (g_stun_count == 0) return;

    uint8_t req[20];
    memset(req, 0, sizeof(req));
    req[0] = 0x00; req[1] = 0x01; // Binding Request
    req[2] = 0x00; req[3] = 0x00; // Message Length = 0
    req[4] = 0x21; req[5] = 0x12; req[6] = 0xA4; req[7] = 0x42; // Magic Cookie
    // 96-bit transaction ID ("ODYSSEY_STUN")
    memcpy(req + 8, "ODYSSEY_STUN", 12);

    for (int i = 0; i < g_stun_count; i++) {
        sendto(sock, (const char *)req, sizeof(req), 0,
               (const struct sockaddr *)&g_stun_addrs[i], sizeof(g_stun_addrs[i]));
    }
}

bool stun_is_packet(const uint8_t *buf, int len) {
    if (!buf || len < 20) return false;
    return buf[4] == 0x21 && buf[5] == 0x12 && buf[6] == 0xA4 && buf[7] == 0x42;
}

bool stun_parse_binding_response(const uint8_t *buf, int len, uint32_t *out_ipv4_host, uint16_t *out_port_host) {
    if (!stun_is_packet(buf, len)) return false;
    uint16_t mtype = ((uint16_t)buf[0] << 8) | buf[1];
    if (mtype != STUN_BINDING_RESPONSE) return false;

    uint16_t mlen = ((uint16_t)buf[2] << 8) | buf[3];
    int end = 20 + mlen;
    if (end > len) end = len;

    int off = 20;
    while (off + 4 <= end) {
        uint16_t atype = ((uint16_t)buf[off] << 8) | buf[off + 1];
        uint16_t alen  = ((uint16_t)buf[off + 2] << 8) | buf[off + 3];
        off += 4;
        if (off + alen > end) break;

        if ((atype == STUN_ATTR_XOR_MAPPED || atype == STUN_ATTR_MAPPED) && alen >= 8) {
            uint8_t family = buf[off + 1];
            if (family == 0x01) { // IPv4
                uint16_t port = ((uint16_t)buf[off + 2] << 8) | buf[off + 3];
                uint32_t ip   = ((uint32_t)buf[off + 4] << 24) |
                                ((uint32_t)buf[off + 5] << 16) |
                                ((uint32_t)buf[off + 6] << 8)  |
                                (uint32_t)buf[off + 7];
                if (atype == STUN_ATTR_XOR_MAPPED) {
                    port ^= (uint16_t)(STUN_MAGIC_COOKIE >> 16);
                    ip   ^= STUN_MAGIC_COOKIE;
                }
                if (ip != 0 && port != 0) {
                    if (out_ipv4_host) *out_ipv4_host = ip;
                    if (out_port_host) *out_port_host = port;
                    return true;
                }
            }
        }
        off += (alen + 3) & ~3; // 4-byte padded
    }
    return false;
}
