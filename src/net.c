#include "net.h"
#include "upnp.h"
#include "stun.h"
#include "relay.h"
#include "config.h"
#include "coop_log.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define COOP_MAGIC   0x5043444FU /* "ODCP" */
#define COOP_PROTO_V 3           /* v0.4.0: adds Costumes, Captures, Scenario sync */

enum {
    PKT_HELLO      = 1,
    PKT_WELCOME    = 2,
    PKT_POSE       = 3,
    PKT_EVENT      = 4,
    PKT_ACK        = 5,
    PKT_PING       = 6,
    PKT_PONG       = 7,
    PKT_PEER_INFO  = 8,
    PKT_BYE        = 9,
    PKT_LAN_BEACON = 10,
    PKT_WORLD_SYNC = 11,
};

enum {
    EVT_STAGE_CHANGE   = 1,
    EVT_SHINE_GOT      = 2,
    EVT_CHECKPOINT_GOT = 3,
    EVT_STAGE_SWITCH   = 4,
    EVT_ACTOR_DEAD     = 5,
    EVT_BOSS_NERVE     = 6,
    EVT_COIN_ADD       = 7,
    EVT_COIN_COLLECT   = 8,
    EVT_COSTUME_CHANGE = 9,
};

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  type;
    uint8_t  peer_id;
    uint8_t  flags;
    uint32_t seq;
} PktHeader;

typedef struct {
    PktHeader h;
    char name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
    int8_t scenario_no;
    uint8_t pad[3];
    char body_name[COOP_COSTUME_LEN];
    char cap_name[COOP_COSTUME_LEN];
} PktHello;

typedef struct {
    PktHeader h;
    uint8_t assigned_id;
    int8_t host_scenario_no;
    uint8_t reserved[2];
    char host_name[COOP_NAME_LEN];
    char host_stage[COOP_STAGE_LEN];
    char host_body[COOP_COSTUME_LEN];
    char host_cap[COOP_COSTUME_LEN];
} PktWelcome;

typedef struct {
    PktHeader h;
    uint32_t stage_hash;
    float pos[3];
    float quat[4];
    char anim[COOP_ANIM_LEN];
    uint8_t cap_active;
    uint8_t pad[3];
    float cap_pos[3];
    float cap_quat[4];
    char capture[COOP_CAPTURE_LEN];
} PktPose;

typedef struct {
    PktHeader h;
    uint8_t evt_type;
    uint8_t origin_id;
    uint8_t bool_val;
    uint8_t reserved;
    uint32_t u32_val; // switch_no, nerve_rva, or coin amount
    char stage[COOP_STAGE_LEN];
    char obj_id[COOP_OBJID_LEN];
    char from_name[COOP_NAME_LEN];
} PktEvent;

typedef struct {
    PktHeader h;
    uint32_t ack_seq;
} PktAck;

typedef struct {
    PktHeader h;
    uint64_t timestamp_us;
} PktPingPong;

typedef struct {
    PktHeader h;
    uint8_t target_id;
    uint8_t alive;
    uint16_t rtt_ms;
    int8_t scenario_no;
    uint8_t pad[3];
    char name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
    char body_name[COOP_COSTUME_LEN];
    char cap_name[COOP_COSTUME_LEN];
} PktPeerInfo;

typedef struct {
    PktHeader h;
    uint16_t host_port;
    uint8_t player_count;
    uint8_t reserved;
    char host_name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
} PktLanBeacon;

typedef struct {
    PktHeader h;
    uint32_t stage_hash;
    uint8_t count;
    uint8_t pad[3];
    NetActorSyncItem items[COOP_MAX_SYNC_ACTORS];
} PktWorldSync;
#pragma pack(pop)

#define POSE_HISTORY 4
typedef struct {
    double recv_time;
    float pos[3];
    float quat[4];
    char anim[COOP_ANIM_LEN];
    char capture[COOP_CAPTURE_LEN];
    bool cap_active;
    float cap_pos[3];
    float cap_quat[4];
    uint32_t stage_hash;
} PoseSample;

#define MAX_PENDING_RELIABLE 32
typedef struct {
    bool active;
    uint32_t seq;
    double last_send;
    int retries;
    uint8_t target_peer;
    PktEvent pkt;
} ReliableOut;

#define DEDUP_CAP 64
typedef struct {
    uint8_t origin_id;
    uint32_t seq;
} SeenEvent;

typedef struct {
    bool active;
    uint8_t peer_id;
    uint8_t relay_slot;
    struct sockaddr_in addr;
    char name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
    int32_t scenario_no;
    char body_name[COOP_COSTUME_LEN];
    char cap_name[COOP_COSTUME_LEN];
    uint32_t rtt_ms;
    double last_seen;
    uint32_t last_pose_seq;
    PoseSample samples[POSE_HISTORY];
    int sample_count;
    int sample_head;
} RemotePeer;

static CRITICAL_SECTION g_net_cs;
static volatile LONG g_cs_ready = 0;
static bool g_wsa_ok = false;
static SOCKET g_sock = INVALID_SOCKET;
static SOCKET g_lan_sock = INVALID_SOCKET;

static NetRole g_role = NET_ROLE_OFFLINE;
static NetTransport g_transport = NET_TRANSPORT_NONE;
static bool g_client_connected = false;
static uint8_t g_local_id = 0;
static uint16_t g_port = COOP_DEFAULT_PORT;
static uint32_t g_local_ipv4 = 0x7F000001U;
static uint32_t g_stun_ipv4 = 0;
static uint16_t g_stun_port = 0;
static char g_room_code[COOP_ROOM_CODE_LEN] = "";
static struct sockaddr_in g_host_addr;

static char g_local_name[COOP_NAME_LEN] = "Mario";
static char g_last_stage[COOP_STAGE_LEN] = "";
static int32_t g_last_scenario = -1;
static char g_local_body[COOP_COSTUME_LEN] = "Mario";
static char g_local_cap[COOP_COSTUME_LEN] = "Mario";
static char g_status[96] = "Offline";
static char g_toast[128] = "";
static double g_toast_time = 0.0;

static uint32_t g_pose_seq = 0;
static uint32_t g_rel_seq = 0;
static uint32_t g_tx_pkts = 0;
static uint32_t g_rx_pkts = 0;
static uint32_t g_client_rtt_ms = 0;
static uint32_t g_synced_shines = 0;
static uint32_t g_synced_checkpoints = 0;
static uint32_t g_synced_switches = 0;
static uint32_t g_synced_actors_killed = 0;
static uint32_t g_synced_coins = 0;

static double g_last_pose_send = 0.0;
static double g_last_ping_send = 0.0;
static double g_last_hello_send = 0.0;
static double g_last_beacon_send = 0.0;
static double g_last_peerinfo_send = 0.0;
static double g_last_stun_send = 0.0;
static double g_host_last_seen = 0.0;

static RemotePeer g_peers[COOP_MAX_REMOTE_PEERS];
static NetLanHost g_lan_hosts[COOP_MAX_LAN_HOSTS];
static ReliableOut g_rel_out[MAX_PENDING_RELIABLE];
static SeenEvent g_seen[DEDUP_CAP];
static int g_seen_head = 0;

static LARGE_INTEGER g_qpc_freq;
static LARGE_INTEGER g_qpc_start;

static void ensure_net_cs(void) {
    if (InterlockedCompareExchange(&g_cs_ready, 1, 0) == 0) {
        InitializeCriticalSection(&g_net_cs);
        QueryPerformanceFrequency(&g_qpc_freq);
        QueryPerformanceCounter(&g_qpc_start);
        InterlockedExchange(&g_cs_ready, 2);
    } else {
        while (InterlockedCompareExchange(&g_cs_ready, 2, 2) != 2) Sleep(0);
    }
}

double net_now_sec(void) {
    ensure_net_cs();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - g_qpc_start.QuadPart) / (double)g_qpc_freq.QuadPart;
}

uint32_t net_hash_str(const char *s) {
    uint32_t h = 2166136261U;
    if (!s) return h;
    while (*s) {
        h ^= (uint8_t)(*s++);
        h *= 16777619U;
    }
    return h;
}

static void set_toast_locked(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_toast, sizeof(g_toast), fmt, ap);
    va_end(ap);
    g_toast_time = net_now_sec();
    coop_log("[net] %s", g_toast);
}

// ---------- Crockford Base32 Join Codes & 6-Char Room Codes ----------
static const char B32_ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
static const char ROOM_ALPHABET[] = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";

static int b32_val(char ch) {
    ch = (char)toupper((unsigned char)ch);
    if (ch == 'O') ch = '0';
    if (ch == 'I' || ch == 'L') ch = '1';
    for (int i = 0; i < 32; i++) {
        if (B32_ALPHABET[i] == ch) return i;
    }
    return -1;
}

void net_encode_join_code(uint32_t ipv4, uint16_t port, char out[16]) {
    uint64_t payload = ((uint64_t)ipv4 << 16) | (uint64_t)port;
    uint32_t sum = ((ipv4 >> 24) ^ (ipv4 >> 16) ^ (ipv4 >> 8) ^ ipv4 ^ (port >> 8) ^ port) & 0xFFU;
    uint64_t chk = ((sum ^ (sum >> 2) ^ (sum >> 4) ^ (sum >> 6)) & 3U);
    uint64_t bits = (payload << 2) | chk;

    char raw[11];
    for (int i = 9; i >= 0; i--) {
        raw[i] = B32_ALPHABET[bits & 31U];
        bits >>= 5;
    }
    raw[10] = '\0';
    snprintf(out, 16, "%.4s-%.4s-%.2s", raw, raw + 4, raw + 8);
}

bool net_decode_join_code(const char *code, uint32_t *out_ipv4, uint16_t *out_port) {
    if (!code) return false;
    uint64_t bits = 0;
    int count = 0;
    for (const char *p = code; *p; p++) {
        if (*p == '-' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') continue;
        int v = b32_val(*p);
        if (v < 0) return false;
        if (count >= 10) return false;
        bits = (bits << 5) | (uint64_t)v;
        count++;
    }
    if (count != 10) return false;

    uint64_t chk = bits & 3U;
    uint64_t payload = bits >> 2;
    uint32_t ipv4 = (uint32_t)(payload >> 16);
    uint16_t port = (uint16_t)(payload & 0xFFFFU);
    uint32_t sum = ((ipv4 >> 24) ^ (ipv4 >> 16) ^ (ipv4 >> 8) ^ ipv4 ^ (port >> 8) ^ port) & 0xFFU;
    uint64_t expect = ((sum ^ (sum >> 2) ^ (sum >> 4) ^ (sum >> 6)) & 3U);
    if (chk != expect || port == 0) return false;

    if (out_ipv4) *out_ipv4 = ipv4;
    if (out_port) *out_port = port;
    return true;
}

bool net_normalize_room_code(const char *input, char out[COOP_ROOM_CODE_LEN]) {
    if (!input || !out) return false;
    int n = 0;
    for (const char *p = input; *p; p++) {
        if (*p == '-' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') continue;
        char c = (char)toupper((unsigned char)*p);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
        if (n >= 8) return false;
        out[n++] = c;
    }
    out[n] = '\0';
    return (n >= 4 && n <= 8);
}

void net_generate_room_code(char out[COOP_ROOM_CODE_LEN]) {
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    uint64_t seed = (uint64_t)qpc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 17) ^ GetTickCount64();
    size_t alpha_len = strlen(ROOM_ALPHABET);
    for (int i = 0; i < 6; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        out[i] = ROOM_ALPHABET[(seed >> 33) % alpha_len];
    }
    out[6] = '\0';
}

bool net_parse_address_or_code(const char *input, uint32_t *out_ipv4, uint16_t *out_port) {
    if (!input) return false;
    while (*input == ' ' || *input == '\t') input++;
    if (!*input) return false;

    if (!strchr(input, '.') && !strchr(input, ':')) {
        if (net_decode_join_code(input, out_ipv4, out_port)) return true;
    }

    char buf[128];
    strncpy(buf, input, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\r' || buf[len - 1] == '\n')) {
        buf[--len] = '\0';
    }

    uint16_t port = COOP_DEFAULT_PORT;
    char *colon = strchr(buf, ':');
    if (colon) {
        *colon = '\0';
        int p = atoi(colon + 1);
        if (p <= 0 || p > 65535) return false;
        port = (uint16_t)p;
    }

    struct in_addr ina;
    if (inet_pton(AF_INET, buf, &ina) != 1) {
        if (_stricmp(buf, "localhost") == 0) {
            ina.s_addr = htonl(0x7F000001U);
        } else {
            return false;
        }
    }

    if (out_ipv4) *out_ipv4 = ntohl(ina.s_addr);
    if (out_port) *out_port = port;
    return true;
}

static uint32_t detect_local_ipv4(void) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0x7F000001U;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    uint32_t ip = 0x7F000001U;
    if (connect(s, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
        struct sockaddr_in local;
        int slen = sizeof(local);
        if (getsockname(s, (struct sockaddr *)&local, &slen) == 0) {
            ip = ntohl(local.sin_addr.s_addr);
        }
    }
    closesocket(s);
    return ip ? ip : 0x7F000001U;
}

static void set_nonblocking(SOCKET s) {
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}

static void open_lan_socket(void) {
    if (g_lan_sock != INVALID_SOCKET) return;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    BOOL yes = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&yes, sizeof(yes));
    set_nonblocking(s);

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(COOP_LAN_DISCOVERY_PORT);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(s, (struct sockaddr *)&bind_addr, sizeof(bind_addr));
    g_lan_sock = s;
}

static void send_to_host_locked(const void *buf, int len) {
    if (g_transport == NET_TRANSPORT_UDP) {
        if (g_sock == INVALID_SOCKET) return;
        sendto(g_sock, (const char *)buf, len, 0, (const struct sockaddr *)&g_host_addr, sizeof(g_host_addr));
        g_tx_pkts++;
    } else if (g_transport == NET_TRANSPORT_RELAY) {
        if (relay_send(buf, len)) g_tx_pkts++;
    }
}

static void send_to_peer_locked(const RemotePeer *p, const void *buf, int len) {
    if (!p || !p->active) return;
    if (g_transport == NET_TRANSPORT_UDP) {
        if (g_sock == INVALID_SOCKET) return;
        sendto(g_sock, (const char *)buf, len, 0, (const struct sockaddr *)&p->addr, sizeof(p->addr));
        g_tx_pkts++;
    } else if (g_transport == NET_TRANSPORT_RELAY) {
        if (len <= 0 || len > 500) return;
        uint8_t frame[512];
        frame[0] = p->relay_slot;
        memcpy(frame + 1, buf, (size_t)len);
        if (relay_send(frame, len + 1)) g_tx_pkts++;
    }
}

static void send_to_origin_locked(const struct sockaddr_in *udp_from, uint8_t relay_slot, const void *buf, int len) {
    if (g_transport == NET_TRANSPORT_UDP && udp_from) {
        if (g_sock == INVALID_SOCKET) return;
        sendto(g_sock, (const char *)buf, len, 0, (const struct sockaddr *)udp_from, sizeof(*udp_from));
        g_tx_pkts++;
    } else if (g_transport == NET_TRANSPORT_RELAY && relay_slot != 0) {
        if (len <= 0 || len > 500) return;
        uint8_t frame[512];
        frame[0] = relay_slot;
        memcpy(frame + 1, buf, (size_t)len);
        if (relay_send(frame, len + 1)) g_tx_pkts++;
    }
}

static bool sockaddr_eq(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static RemotePeer *find_peer_by_id(uint8_t id) {
    for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
        if (g_peers[i].active && g_peers[i].peer_id == id) return &g_peers[i];
    }
    return NULL;
}

static RemotePeer *find_peer_by_origin(const struct sockaddr_in *addr, uint8_t relay_slot) {
    for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
        if (!g_peers[i].active) continue;
        if (g_transport == NET_TRANSPORT_RELAY) {
            if (g_peers[i].relay_slot == relay_slot) return &g_peers[i];
        } else if (addr && sockaddr_eq(&g_peers[i].addr, addr)) {
            return &g_peers[i];
        }
    }
    return NULL;
}

static RemotePeer *alloc_peer(uint8_t forced_id) {
    for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
        if (!g_peers[i].active) {
            memset(&g_peers[i], 0, sizeof(g_peers[i]));
            g_peers[i].active = true;
            if (forced_id) {
                g_peers[i].peer_id = forced_id;
            } else {
                for (uint8_t cand = 2; cand < 250; cand++) {
                    if (!find_peer_by_id(cand)) {
                        g_peers[i].peer_id = cand;
                        break;
                    }
                }
            }
            return &g_peers[i];
        }
    }
    return NULL;
}

static void push_pose_sample(RemotePeer *p, double now, const PktPose *pkt) {
    if (pkt->h.seq != 0 && pkt->h.seq <= p->last_pose_seq && (p->last_pose_seq - pkt->h.seq) < 1000) {
        return;
    }
    p->last_pose_seq = pkt->h.seq;
    PoseSample *s = &p->samples[p->sample_head];
    s->recv_time = now;
    memcpy(s->pos, pkt->pos, sizeof(s->pos));
    memcpy(s->quat, pkt->quat, sizeof(s->quat));
    strncpy(s->anim, pkt->anim, COOP_ANIM_LEN - 1);
    s->anim[COOP_ANIM_LEN - 1] = '\0';
    strncpy(s->capture, pkt->capture, COOP_CAPTURE_LEN - 1);
    s->capture[COOP_CAPTURE_LEN - 1] = '\0';
    s->cap_active = (pkt->cap_active != 0);
    memcpy(s->cap_pos, pkt->cap_pos, sizeof(s->cap_pos));
    memcpy(s->cap_quat, pkt->cap_quat, sizeof(s->cap_quat));
    s->stage_hash = pkt->stage_hash;

    p->sample_head = (p->sample_head + 1) % POSE_HISTORY;
    if (p->sample_count < POSE_HISTORY) p->sample_count++;
}

static void quat_slerp(const float a[4], const float b[4], float t, float out[4]) {
    float dot = a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
    float b2[4] = { b[0], b[1], b[2], b[3] };
    if (dot < 0.0f) {
        dot = -dot;
        b2[0] = -b2[0]; b2[1] = -b2[1]; b2[2] = -b2[2]; b2[3] = -b2[3];
    }
    float k0, k1;
    if (dot > 0.9995f) {
        k0 = 1.0f - t;
        k1 = t;
    } else {
        float theta = acosf(dot);
        float sin_t = sinf(theta);
        k0 = sinf((1.0f - t) * theta) / sin_t;
        k1 = sinf(t * theta) / sin_t;
    }
    float x = k0*a[0] + k1*b2[0];
    float y = k0*a[1] + k1*b2[1];
    float z = k0*a[2] + k1*b2[2];
    float w = k0*a[3] + k1*b2[3];
    float inv = sqrtf(x*x + y*y + z*z + w*w);
    if (inv > 1e-6f) { inv = 1.0f / inv; x *= inv; y *= inv; z *= inv; w *= inv; }
    else { x = 0; y = 0; z = 0; w = 1; }
    out[0] = x; out[1] = y; out[2] = z; out[3] = w;
}

static bool sample_interpolated_pose(const RemotePeer *p, double now,
                                     float out_pos[3], float out_quat[4],
                                     char out_anim[COOP_ANIM_LEN], char out_capture[COOP_CAPTURE_LEN],
                                     bool *out_cap_active, float out_cap_pos[3], float out_cap_quat[4]) {
    int n = p->sample_count;
    if (n <= 0 || n > POSE_HISTORY) return false;

    const PoseSample *ordered[POSE_HISTORY] = {0};
    int oldest = (p->sample_head - n + POSE_HISTORY) % POSE_HISTORY;
    for (int i = 0; i < n; i++) {
        ordered[i] = &p->samples[(oldest + i) % POSE_HISTORY];
    }

    const PoseSample *latest = ordered[n - 1];
    strncpy(out_anim, latest->anim, COOP_ANIM_LEN - 1);
    out_anim[COOP_ANIM_LEN - 1] = '\0';
    strncpy(out_capture, latest->capture, COOP_CAPTURE_LEN - 1);
    out_capture[COOP_CAPTURE_LEN - 1] = '\0';
    *out_cap_active = latest->cap_active;
    memcpy(out_cap_pos, latest->cap_pos, 12);
    memcpy(out_cap_quat, latest->cap_quat, 16);

    if (n == 1) {
        memcpy(out_pos, latest->pos, 12);
        memcpy(out_quat, latest->quat, 16);
        return true;
    }

    double render_t = now - 0.080;
    if (render_t >= latest->recv_time) {
        memcpy(out_pos, latest->pos, 12);
        memcpy(out_quat, latest->quat, 16);
        return true;
    }
    if (render_t <= ordered[0]->recv_time) {
        memcpy(out_pos, ordered[0]->pos, 12);
        memcpy(out_quat, ordered[0]->quat, 16);
        return true;
    }

    for (int i = 0; i < n - 1; i++) {
        const PoseSample *a = ordered[i];
        const PoseSample *b = ordered[i + 1];
        if (render_t >= a->recv_time && render_t <= b->recv_time) {
            double dt = b->recv_time - a->recv_time;
            float t = (dt > 1e-4) ? (float)((render_t - a->recv_time) / dt) : 1.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float dx = b->pos[0] - a->pos[0];
            float dy = b->pos[1] - a->pos[1];
            float dz = b->pos[2] - a->pos[2];
            if (dx*dx + dy*dy + dz*dz > 1500.0f * 1500.0f) {
                memcpy(out_pos, b->pos, 12);
                memcpy(out_quat, b->quat, 16);
            } else {
                out_pos[0] = a->pos[0] + dx * t;
                out_pos[1] = a->pos[1] + dy * t;
                out_pos[2] = a->pos[2] + dz * t;
                quat_slerp(a->quat, b->quat, t, out_quat);
            }
            if (a->cap_active && b->cap_active) {
                out_cap_pos[0] = a->cap_pos[0] + (b->cap_pos[0] - a->cap_pos[0]) * t;
                out_cap_pos[1] = a->cap_pos[1] + (b->cap_pos[1] - a->cap_pos[1]) * t;
                out_cap_pos[2] = a->cap_pos[2] + (b->cap_pos[2] - a->cap_pos[2]) * t;
                quat_slerp(a->cap_quat, b->cap_quat, t, out_cap_quat);
            }
            return true;
        }
    }

    memcpy(out_pos, latest->pos, 12);
    memcpy(out_quat, latest->quat, 16);
    return true;
}

static bool event_already_seen(uint8_t origin_id, uint32_t seq) {
    for (int i = 0; i < DEDUP_CAP; i++) {
        if (g_seen[i].origin_id == origin_id && g_seen[i].seq == seq && seq != 0) {
            return true;
        }
    }
    g_seen[g_seen_head].origin_id = origin_id;
    g_seen[g_seen_head].seq = seq;
    g_seen_head = (g_seen_head + 1) % DEDUP_CAP;
    return false;
}

static void enqueue_reliable_locked(uint8_t target_peer, const PktEvent *evt, double now) {
    int slot = -1;
    for (int i = 0; i < MAX_PENDING_RELIABLE; i++) {
        if (!g_rel_out[i].active) { slot = i; break; }
    }
    if (slot < 0) slot = 0;
    g_rel_out[slot].active = true;
    g_rel_out[slot].seq = evt->h.seq;
    g_rel_out[slot].last_send = now;
    g_rel_out[slot].retries = 0;
    g_rel_out[slot].target_peer = target_peer;
    g_rel_out[slot].pkt = *evt;

    if (g_role == NET_ROLE_CLIENT) {
        send_to_host_locked(evt, sizeof(*evt));
    } else if (g_role == NET_ROLE_HOST) {
        RemotePeer *p = find_peer_by_id(target_peer);
        if (p) send_to_peer_locked(p, evt, sizeof(*evt));
    }
}

static void broadcast_event_locked(uint8_t evt_type, const char *stage, const char *obj_id,
                                   uint8_t bool_val, uint32_t u32_val,
                                   uint8_t origin_override, const char *from_name_override) {
    if (g_role == NET_ROLE_OFFLINE) return;
    double now = net_now_sec();

    PktEvent evt;
    memset(&evt, 0, sizeof(evt));
    evt.h.magic = COOP_MAGIC;
    evt.h.version = COOP_PROTO_V;
    evt.h.type = PKT_EVENT;
    evt.h.peer_id = g_local_id;
    evt.h.seq = ++g_rel_seq;
    evt.evt_type = evt_type;
    evt.origin_id = origin_override ? origin_override : g_local_id;
    evt.bool_val = bool_val;
    evt.u32_val = u32_val;
    if (stage) strncpy(evt.stage, stage, sizeof(evt.stage) - 1);
    if (obj_id) strncpy(evt.obj_id, obj_id, sizeof(evt.obj_id) - 1);
    strncpy(evt.from_name, from_name_override ? from_name_override : g_local_name, sizeof(evt.from_name) - 1);

    if (g_role == NET_ROLE_CLIENT && g_client_connected) {
        enqueue_reliable_locked(1, &evt, now);
    } else if (g_role == NET_ROLE_HOST) {
        for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
            if (g_peers[i].active && g_peers[i].peer_id != evt.origin_id) {
                evt.h.seq = ++g_rel_seq;
                enqueue_reliable_locked(g_peers[i].peer_id, &evt, now);
            }
        }
    }
}

bool net_init(void) {
    ensure_net_cs();
    if (!g_wsa_ok) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            coop_log("[net] WSAStartup failed");
            return false;
        }
        g_wsa_ok = true;
    }
    g_local_ipv4 = detect_local_ipv4();
    open_lan_socket();
    coop_log("[net] initialized (local IPv4 %u.%u.%u.%u)",
             (g_local_ipv4 >> 24) & 0xFF, (g_local_ipv4 >> 16) & 0xFF,
             (g_local_ipv4 >> 8) & 0xFF, g_local_ipv4 & 0xFF);
    return true;
}

void net_shutdown(void) {
    net_disconnect();
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_lan_sock != INVALID_SOCKET) {
        closesocket(g_lan_sock);
        g_lan_sock = INVALID_SOCKET;
    }
    LeaveCriticalSection(&g_net_cs);
    if (g_wsa_ok) {
        WSACleanup();
        g_wsa_ok = false;
    }
}

void net_disconnect(void) {
    ensure_net_cs();
    bool was_relay = false;
    EnterCriticalSection(&g_net_cs);
    was_relay = (g_transport == NET_TRANSPORT_RELAY);
    if (g_role != NET_ROLE_OFFLINE) {
        PktHeader bye = { COOP_MAGIC, COOP_PROTO_V, PKT_BYE, g_local_id, 0, 0 };
        if (g_role == NET_ROLE_CLIENT && g_client_connected) {
            send_to_host_locked(&bye, sizeof(bye));
        } else if (g_role == NET_ROLE_HOST) {
            for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
                if (g_peers[i].active) send_to_peer_locked(&g_peers[i], &bye, sizeof(bye));
            }
        }
    }
    if (g_sock != INVALID_SOCKET) {
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
    }
    g_role = NET_ROLE_OFFLINE;
    g_transport = NET_TRANSPORT_NONE;
    g_client_connected = false;
    g_local_id = 0;
    g_client_rtt_ms = 0;
    g_stun_ipv4 = 0;
    g_stun_port = 0;
    g_room_code[0] = '\0';
    memset(g_peers, 0, sizeof(g_peers));
    memset(g_rel_out, 0, sizeof(g_rel_out));
    memset(g_seen, 0, sizeof(g_seen));
    snprintf(g_status, sizeof(g_status), "Offline");
    LeaveCriticalSection(&g_net_cs);

    if (was_relay) relay_disconnect();
    upnp_unmap();
}

static void reset_session_counters_locked(void) {
    g_pose_seq = 0;
    g_rel_seq = 0;
    g_tx_pkts = 0;
    g_rx_pkts = 0;
    g_synced_shines = 0;
    g_synced_checkpoints = 0;
    g_synced_switches = 0;
    g_synced_actors_killed = 0;
    g_synced_coins = 0;
}

bool net_host_start(uint16_t port, const char *player_name, bool enable_upnp) {
    if (!g_wsa_ok && !net_init()) return false;
    net_disconnect();

    if (port == 0) port = COOP_DEFAULT_PORT;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    BOOL yes = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    set_nonblocking(s);

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(port);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        closesocket(s);
        return false;
    }

    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    g_sock = s;
    g_role = NET_ROLE_HOST;
    g_transport = NET_TRANSPORT_UDP;
    g_local_id = 1;
    g_port = port;
    g_stun_ipv4 = 0;
    g_stun_port = 0;
    g_last_stun_send = 0.0;
    reset_session_counters_locked();
    if (player_name && player_name[0]) {
        strncpy(g_local_name, player_name, sizeof(g_local_name) - 1);
        g_local_name[sizeof(g_local_name) - 1] = '\0';
    }
    char code[16];
    net_encode_join_code(g_local_ipv4, port, code);
    snprintf(g_status, sizeof(g_status), "Hosting on UDP %u (Code %s)", (unsigned)port, code);
    set_toast_locked("Hosting Direct Co-op | Code: %s", code);
    LeaveCriticalSection(&g_net_cs);

    if (enable_upnp) {
        upnp_map_async(port, g_local_ipv4);
        stun_send_probe(s);
    }
    return true;
}

bool net_host_room(const char *relay_url, const char *room_code_opt, const char *player_name) {
    if (!g_wsa_ok && !net_init()) return false;
    if (!relay_url || !relay_url[0]) {
        ensure_net_cs();
        EnterCriticalSection(&g_net_cs);
        snprintf(g_status, sizeof(g_status), "Set a Relay URL in Advanced first (or use Direct Host)");
        LeaveCriticalSection(&g_net_cs);
        return false;
    }
    net_disconnect();

    char room[COOP_ROOM_CODE_LEN];
    if (room_code_opt && room_code_opt[0]) {
        if (!net_normalize_room_code(room_code_opt, room)) net_generate_room_code(room);
    } else {
        net_generate_room_code(room);
    }

    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    g_role = NET_ROLE_HOST;
    g_transport = NET_TRANSPORT_RELAY;
    g_local_id = 1;
    reset_session_counters_locked();
    snprintf(g_room_code, sizeof(g_room_code), "%s", room);
    if (player_name && player_name[0]) {
        strncpy(g_local_name, player_name, sizeof(g_local_name) - 1);
        g_local_name[sizeof(g_local_name) - 1] = '\0';
    }
    snprintf(g_status, sizeof(g_status), "Opening Online Room %s...", room);
    set_toast_locked("Room %s created! Send this 6-char code to friends.", room);
    LeaveCriticalSection(&g_net_cs);

    if (!relay_connect_async(relay_url, room, true)) {
        net_disconnect();
        return false;
    }
    return true;
}

bool net_client_join(const char *code_or_addr, const char *player_name) {
    return net_client_join_smart(code_or_addr, NULL, player_name);
}

bool net_client_join_smart(const char *input, const char *relay_url, const char *player_name) {
    if (!g_wsa_ok && !net_init()) return false;
    if (!input) return false;
    while (*input == ' ' || *input == '\t' || *input == '\r' || *input == '\n') input++;
    if (!*input) return false;

    if (_strnicmp(input, "ws://", 5) == 0 || _strnicmp(input, "wss://", 6) == 0 ||
        _strnicmp(input, "http://", 7) == 0 || _strnicmp(input, "https://", 8) == 0) {
        const char *rm = strstr(input, "/room/");
        if (rm) {
            char base[160] = {0};
            size_t blen = (size_t)(rm - input);
            if (blen >= sizeof(base)) blen = sizeof(base) - 1;
            memcpy(base, input, blen);
            char code[COOP_ROOM_CODE_LEN];
            const char *cstart = rm + 6;
            char raw_code[32] = {0};
            size_t k = 0;
            while (cstart[k] && cstart[k] != '?' && cstart[k] != '/' && k + 1 < sizeof(raw_code)) {
                raw_code[k] = cstart[k]; k++;
            }
            if (net_normalize_room_code(raw_code, code)) {
                relay_url = base;
                input = code;
                goto join_relay;
            }
        }
    }

    char room[COOP_ROOM_CODE_LEN];
    if (!strchr(input, '.') && !strchr(input, ':') && net_normalize_room_code(input, room)) {
        if (!relay_url || !relay_url[0]) {
            CoopConfig cfg;
            coop_config_load(&cfg);
            if (cfg.relay_url[0]) {
                static char cfg_relay_buf[160];
                snprintf(cfg_relay_buf, sizeof(cfg_relay_buf), "%s", cfg.relay_url);
                relay_url = cfg_relay_buf;
            }
        }
        if (!relay_url || !relay_url[0]) {
            ensure_net_cs();
            EnterCriticalSection(&g_net_cs);
            snprintf(g_status, sizeof(g_status), "6-char Room Code needs a Relay URL in Advanced");
            LeaveCriticalSection(&g_net_cs);
            return false;
        }
        input = room;
join_relay:
        net_disconnect();
        ensure_net_cs();
        EnterCriticalSection(&g_net_cs);
        g_role = NET_ROLE_CLIENT;
        g_transport = NET_TRANSPORT_RELAY;
        g_client_connected = false;
        g_local_id = 0;
        reset_session_counters_locked();
        g_last_hello_send = 0.0;
        g_host_last_seen = net_now_sec();
        snprintf(g_room_code, sizeof(g_room_code), "%s", input);
        if (player_name && player_name[0]) {
            strncpy(g_local_name, player_name, sizeof(g_local_name) - 1);
            g_local_name[sizeof(g_local_name) - 1] = '\0';
        }
        snprintf(g_status, sizeof(g_status), "Joining Online Room %s...", g_room_code);
        set_toast_locked("Joining Online Room %s...", g_room_code);
        LeaveCriticalSection(&g_net_cs);

        if (!relay_connect_async(relay_url, g_room_code, false)) {
            net_disconnect();
            return false;
        }
        return true;
    }

    uint32_t ip = 0;
    uint16_t port = 0;
    if (!net_parse_address_or_code(input, &ip, &port)) {
        ensure_net_cs();
        EnterCriticalSection(&g_net_cs);
        snprintf(g_status, sizeof(g_status), "Invalid Room Code, Join Code, or IP:Port");
        LeaveCriticalSection(&g_net_cs);
        return false;
    }

    net_disconnect();

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    set_nonblocking(s);

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = 0;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(s, (struct sockaddr *)&bind_addr, sizeof(bind_addr));

    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    g_sock = s;
    g_role = NET_ROLE_CLIENT;
    g_transport = NET_TRANSPORT_UDP;
    g_client_connected = false;
    g_local_id = 0;
    g_port = port;
    reset_session_counters_locked();
    g_last_hello_send = 0.0;
    g_host_last_seen = net_now_sec();
    memset(&g_host_addr, 0, sizeof(g_host_addr));
    g_host_addr.sin_family = AF_INET;
    g_host_addr.sin_port = htons(port);
    g_host_addr.sin_addr.s_addr = htonl(ip);
    if (player_name && player_name[0]) {
        strncpy(g_local_name, player_name, sizeof(g_local_name) - 1);
        g_local_name[sizeof(g_local_name) - 1] = '\0';
    }
    snprintf(g_status, sizeof(g_status), "Connecting to %u.%u.%u.%u:%u...",
             (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, (unsigned)port);
    set_toast_locked("Joining %u.%u.%u.%u:%u...",
                     (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, (unsigned)port);
    LeaveCriticalSection(&g_net_cs);
    return true;
}

void net_check_env_autoconnect(void) {
    CoopConfig cfg;
    coop_config_load(&cfg);
    const char *mode = getenv("ODYSSEY_COOP_MODE");
    if (!mode || !mode[0]) return;

    if (_stricmp(mode, "host") == 0) {
        const char *upnp_s = getenv("ODYSSEY_COOP_UPNP");
        bool do_upnp = !(upnp_s && upnp_s[0] == '0');
        net_host_start(cfg.port, cfg.player_name, do_upnp);
    } else if (_stricmp(mode, "host_room") == 0) {
        const char *room = getenv("ODYSSEY_COOP_ROOM");
        net_host_room(cfg.relay_url, room, cfg.player_name);
    } else if (_stricmp(mode, "join") == 0) {
        const char *addr = getenv("ODYSSEY_COOP_ADDR");
        if (addr && addr[0]) {
            net_client_join_smart(addr, cfg.relay_url, cfg.player_name);
        }
    }
}

void net_broadcast_shine(const char *stage, const char *obj_id) {
    if (!obj_id || !obj_id[0]) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        g_synced_shines++;
        broadcast_event_locked(EVT_SHINE_GOT, stage ? stage : g_last_stage, obj_id, 0, 0, 0, NULL);
        set_toast_locked("Shared Power Moon (%s)", obj_id);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_checkpoint(const char *stage, const char *obj_id) {
    if (!obj_id || !obj_id[0]) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        g_synced_checkpoints++;
        broadcast_event_locked(EVT_CHECKPOINT_GOT, stage ? stage : g_last_stage, obj_id, 0, 0, 0, NULL);
        set_toast_locked("Shared Checkpoint (%s)", obj_id);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_switch(const char *stage, int32_t switch_no, bool is_on) {
    if (switch_no < 0) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        g_synced_switches++;
        broadcast_event_locked(EVT_STAGE_SWITCH, stage ? stage : g_last_stage, "",
                               is_on ? 1 : 0, (uint32_t)switch_no, 0, NULL);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_actor_dead(const char *stage, const char *obj_id) {
    if (!obj_id || !obj_id[0]) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        g_synced_actors_killed++;
        broadcast_event_locked(EVT_ACTOR_DEAD, stage ? stage : g_last_stage, obj_id, 1, 0, 0, NULL);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_boss_nerve(const char *stage, const char *obj_id, uint32_t nerve_rva) {
    if (!obj_id || !obj_id[0] || !nerve_rva) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        broadcast_event_locked(EVT_BOSS_NERVE, stage ? stage : g_last_stage, obj_id, 0, nerve_rva, 0, NULL);
        set_toast_locked("Synced boss hit (%s)", obj_id);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_coin_add(int32_t amount) {
    if (amount <= 0) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        g_synced_coins += (uint32_t)amount;
        broadcast_event_locked(EVT_COIN_ADD, g_last_stage, "", 0, (uint32_t)amount, 0, NULL);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_coin_collect(const char *stage, const char *obj_id) {
    if (!obj_id || !obj_id[0]) return;
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role != NET_ROLE_OFFLINE) {
        g_synced_coins++;
        broadcast_event_locked(EVT_COIN_COLLECT, stage ? stage : g_last_stage, obj_id, 0, 0, 0, NULL);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_broadcast_costume(const char *body_name, const char *cap_name) {
    if (!body_name || !body_name[0]) body_name = "Mario";
    if (!cap_name || !cap_name[0]) cap_name = "Mario";
    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    strncpy(g_local_body, body_name, sizeof(g_local_body) - 1);
    g_local_body[sizeof(g_local_body) - 1] = '\0';
    strncpy(g_local_cap, cap_name, sizeof(g_local_cap) - 1);
    g_local_cap[sizeof(g_local_cap) - 1] = '\0';
    if (g_role != NET_ROLE_OFFLINE) {
        broadcast_event_locked(EVT_COSTUME_CHANGE, g_local_body, g_local_cap, 0, 0, 0, NULL);
    }
    LeaveCriticalSection(&g_net_cs);
}

void net_host_broadcast_world_sync(const char *stage, const NetActorSyncItem *items, int count) {
    if (!stage || !stage[0] || !items || count <= 0) return;
    if (count > COOP_MAX_SYNC_ACTORS) count = COOP_MAX_SYNC_ACTORS;

    ensure_net_cs();
    EnterCriticalSection(&g_net_cs);
    if (g_role == NET_ROLE_HOST) {
        PktWorldSync pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.h.magic = COOP_MAGIC;
        pkt.h.version = COOP_PROTO_V;
        pkt.h.type = PKT_WORLD_SYNC;
        pkt.h.peer_id = 1;
        pkt.h.seq = ++g_pose_seq;
        pkt.stage_hash = net_hash_str(stage);
        pkt.count = (uint8_t)count;
        memcpy(pkt.items, items, (size_t)count * sizeof(NetActorSyncItem));
        int pkt_len = (int)(sizeof(PktHeader) + 8 + (size_t)count * sizeof(NetActorSyncItem));
        for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
            if (g_peers[i].active) send_to_peer_locked(&g_peers[i], &pkt, pkt_len);
        }
    }
    LeaveCriticalSection(&g_net_cs);
}

static void poll_lan_discovery_locked(double now, const NetLocalState *local) {
    if (g_lan_sock == INVALID_SOCKET) return;

    if (g_role == NET_ROLE_HOST && g_transport == NET_TRANSPORT_UDP && (now - g_last_beacon_send) >= 1.5) {
        g_last_beacon_send = now;
        PktLanBeacon b;
        memset(&b, 0, sizeof(b));
        b.h.magic = COOP_MAGIC;
        b.h.version = COOP_PROTO_V;
        b.h.type = PKT_LAN_BEACON;
        b.host_port = g_port;
        int cnt = 1;
        for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) if (g_peers[i].active) cnt++;
        b.player_count = (uint8_t)cnt;
        strncpy(b.host_name, g_local_name, sizeof(b.host_name) - 1);
        if (local && local->stage[0]) strncpy(b.stage, local->stage, sizeof(b.stage) - 1);

        struct sockaddr_in bcast;
        memset(&bcast, 0, sizeof(bcast));
        bcast.sin_family = AF_INET;
        bcast.sin_port = htons(COOP_LAN_DISCOVERY_PORT);
        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        sendto(g_lan_sock, (const char *)&b, sizeof(b), 0, (struct sockaddr *)&bcast, sizeof(bcast));
    }

    for (int iter = 0; iter < 8; iter++) {
        PktLanBeacon b;
        struct sockaddr_in from;
        int fromlen = sizeof(from);
        int r = recvfrom(g_lan_sock, (char *)&b, sizeof(b), 0, (struct sockaddr *)&from, &fromlen);
        if (r < (int)sizeof(PktLanBeacon)) break;
        if (b.h.magic != COOP_MAGIC || b.h.type != PKT_LAN_BEACON) continue;
        uint32_t ip = ntohl(from.sin_addr.s_addr);
        if (g_role == NET_ROLE_HOST && g_transport == NET_TRANSPORT_UDP && ip == g_local_ipv4 && b.host_port == g_port) continue;

        int slot = -1;
        for (int i = 0; i < COOP_MAX_LAN_HOSTS; i++) {
            if (g_lan_hosts[i].valid && g_lan_hosts[i].ipv4 == ip && g_lan_hosts[i].port == b.host_port) {
                slot = i; break;
            }
            if (!g_lan_hosts[i].valid && slot < 0) slot = i;
        }
        if (slot >= 0) {
            g_lan_hosts[slot].valid = true;
            g_lan_hosts[slot].ipv4 = ip;
            g_lan_hosts[slot].port = b.host_port;
            g_lan_hosts[slot].player_count = b.player_count;
            g_lan_hosts[slot].last_seen = now;
            strncpy(g_lan_hosts[slot].host_name, b.host_name, COOP_NAME_LEN - 1);
            strncpy(g_lan_hosts[slot].stage, b.stage, COOP_STAGE_LEN - 1);
        }
    }

    for (int i = 0; i < COOP_MAX_LAN_HOSTS; i++) {
        if (g_lan_hosts[i].valid && (now - g_lan_hosts[i].last_seen) > 5.0) g_lan_hosts[i].valid = false;
    }
}

#define MAX_DISPATCH_BATCH 16
typedef struct {
    uint8_t evt_type;
    uint8_t bool_val;
    uint32_t u32_val;
    char stage[COOP_STAGE_LEN];
    char obj_id[COOP_OBJID_LEN];
    char from_name[COOP_NAME_LEN];
} PendingDispatch;

typedef struct {
    bool valid;
    uint32_t stage_hash;
    int count;
    NetActorSyncItem items[COOP_MAX_SYNC_ACTORS];
} PendingWorldSync;

static void record_dispatch(PendingDispatch dispatches[MAX_DISPATCH_BATCH], int *ndispatch,
                            const PktEvent *ev, const char *from_name) {
    if (*ndispatch >= MAX_DISPATCH_BATCH) return;
    int idx = (*ndispatch)++;
    dispatches[idx].evt_type = ev->evt_type;
    dispatches[idx].bool_val = ev->bool_val;
    dispatches[idx].u32_val  = ev->u32_val;
    strncpy(dispatches[idx].stage, ev->stage, COOP_STAGE_LEN - 1);
    dispatches[idx].stage[COOP_STAGE_LEN - 1] = '\0';
    strncpy(dispatches[idx].obj_id, ev->obj_id, COOP_OBJID_LEN - 1);
    dispatches[idx].obj_id[COOP_OBJID_LEN - 1] = '\0';
    strncpy(dispatches[idx].from_name, from_name ? from_name : "", COOP_NAME_LEN - 1);
    dispatches[idx].from_name[COOP_NAME_LEN - 1] = '\0';

    if (ev->evt_type == EVT_SHINE_GOT) g_synced_shines++;
    else if (ev->evt_type == EVT_CHECKPOINT_GOT) g_synced_checkpoints++;
    else if (ev->evt_type == EVT_STAGE_SWITCH) g_synced_switches++;
    else if (ev->evt_type == EVT_ACTOR_DEAD) g_synced_actors_killed++;
    else if (ev->evt_type == EVT_COIN_ADD) g_synced_coins += ev->u32_val;
    else if (ev->evt_type == EVT_COIN_COLLECT) g_synced_coins++;
}

static void handle_odcp_packet_locked(const uint8_t *buf, int r, double now,
                                      const struct sockaddr_in *udp_from, uint8_t relay_slot,
                                      PendingDispatch dispatches[MAX_DISPATCH_BATCH], int *ndispatch,
                                      PendingWorldSync *wsync,
                                      char joined_stage[COOP_STAGE_LEN]) {
    if (r < (int)sizeof(PktHeader)) return;
    const PktHeader *h = (const PktHeader *)buf;
    if (h->magic != COOP_MAGIC || h->version != COOP_PROTO_V) return;
    g_rx_pkts++;

    if (g_role == NET_ROLE_HOST) {
        if (h->type == PKT_HELLO && r >= (int)sizeof(PktHello)) {
            const PktHello *hello = (const PktHello *)buf;
            RemotePeer *p = find_peer_by_origin(udp_from, relay_slot);
            bool is_new = false;
            if (!p) { p = alloc_peer(0); is_new = true; }
            if (p) {
                if (udp_from) p->addr = *udp_from;
                p->relay_slot = relay_slot;
                p->last_seen = now;
                strncpy(p->name, hello->name[0] ? hello->name : "Guest", COOP_NAME_LEN - 1);
                strncpy(p->stage, hello->stage, COOP_STAGE_LEN - 1);
                p->scenario_no = (int32_t)hello->scenario_no;
                strncpy(p->body_name, hello->body_name[0] ? hello->body_name : "Mario", COOP_COSTUME_LEN - 1);
                strncpy(p->cap_name, hello->cap_name[0] ? hello->cap_name : "Mario", COOP_COSTUME_LEN - 1);

                PktWelcome w;
                memset(&w, 0, sizeof(w));
                w.h.magic = COOP_MAGIC;
                w.h.version = COOP_PROTO_V;
                w.h.type = PKT_WELCOME;
                w.h.peer_id = 1;
                w.assigned_id = p->peer_id;
                w.host_scenario_no = (int8_t)g_last_scenario;
                strncpy(w.host_name, g_local_name, COOP_NAME_LEN - 1);
                strncpy(w.host_stage, g_last_stage, COOP_STAGE_LEN - 1);
                strncpy(w.host_body, g_local_body, COOP_COSTUME_LEN - 1);
                strncpy(w.host_cap, g_local_cap, COOP_COSTUME_LEN - 1);
                send_to_origin_locked(udp_from, relay_slot, &w, sizeof(w));

                if (is_new) {
                    set_toast_locked("%s joined the session (peer #%u)", p->name, (unsigned)p->peer_id);
                    if (g_last_stage[0]) strncpy(joined_stage, g_last_stage, COOP_STAGE_LEN - 1);
                }
            }
        } else if (h->type == PKT_POSE && r >= (int)sizeof(PktPose)) {
            RemotePeer *p = find_peer_by_origin(udp_from, relay_slot);
            if (p) {
                p->last_seen = now;
                PktPose relay = *(const PktPose *)buf;
                relay.h.peer_id = p->peer_id;
                push_pose_sample(p, now, &relay);
                for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
                    if (g_peers[i].active && g_peers[i].peer_id != p->peer_id) {
                        send_to_peer_locked(&g_peers[i], &relay, sizeof(relay));
                    }
                }
            }
        } else if (h->type == PKT_EVENT && r >= (int)sizeof(PktEvent)) {
            RemotePeer *p = find_peer_by_origin(udp_from, relay_slot);
            if (p) {
                p->last_seen = now;
                const PktEvent *ev = (const PktEvent *)buf;
                PktAck ack = { { COOP_MAGIC, COOP_PROTO_V, PKT_ACK, 1, 0, 0 }, ev->h.seq };
                send_to_origin_locked(udp_from, relay_slot, &ack, sizeof(ack));

                if (!event_already_seen(p->peer_id, ev->h.seq)) {
                    if (ev->evt_type == EVT_STAGE_CHANGE) {
                        strncpy(p->stage, ev->stage, COOP_STAGE_LEN - 1);
                        p->scenario_no = (int32_t)ev->u32_val;
                        if (g_last_stage[0] && strcmp(ev->stage, g_last_stage) == 0) {
                            strncpy(joined_stage, g_last_stage, COOP_STAGE_LEN - 1);
                        }
                    } else if (ev->evt_type == EVT_COSTUME_CHANGE) {
                        strncpy(p->body_name, ev->stage[0] ? ev->stage : "Mario", COOP_COSTUME_LEN - 1);
                        strncpy(p->cap_name, ev->obj_id[0] ? ev->obj_id : "Mario", COOP_COSTUME_LEN - 1);
                    } else {
                        record_dispatch(dispatches, ndispatch, ev, p->name);
                    }
                    broadcast_event_locked(ev->evt_type, ev->stage, ev->obj_id,
                                           ev->bool_val, ev->u32_val, p->peer_id, p->name);
                }
            }
        } else if (h->type == PKT_ACK && r >= (int)sizeof(PktAck)) {
            const PktAck *ack = (const PktAck *)buf;
            for (int i = 0; i < MAX_PENDING_RELIABLE; i++) {
                if (g_rel_out[i].active && g_rel_out[i].seq == ack->ack_seq) g_rel_out[i].active = false;
            }
        } else if (h->type == PKT_PING && r >= (int)sizeof(PktPingPong)) {
            RemotePeer *p = find_peer_by_origin(udp_from, relay_slot);
            if (p) p->last_seen = now;
            PktPingPong pong = *(const PktPingPong *)buf;
            pong.h.type = PKT_PONG;
            pong.h.peer_id = 1;
            send_to_origin_locked(udp_from, relay_slot, &pong, sizeof(pong));
        } else if (h->type == PKT_BYE) {
            RemotePeer *p = find_peer_by_origin(udp_from, relay_slot);
            if (p) {
                set_toast_locked("%s left the session", p->name);
                p->active = false;
            }
        }
    } else if (g_role == NET_ROLE_CLIENT) {
        g_host_last_seen = now;
        if (h->type == PKT_WELCOME && r >= (int)sizeof(PktWelcome)) {
            const PktWelcome *w = (const PktWelcome *)buf;
            bool first = !g_client_connected;
            g_client_connected = true;
            g_local_id = w->assigned_id;
            RemotePeer *host_p = find_peer_by_id(1);
            if (!host_p) host_p = alloc_peer(1);
            if (host_p) {
                host_p->last_seen = now;
                strncpy(host_p->name, w->host_name[0] ? w->host_name : "Host", COOP_NAME_LEN - 1);
                strncpy(host_p->stage, w->host_stage, COOP_STAGE_LEN - 1);
                host_p->scenario_no = (int32_t)w->host_scenario_no;
                strncpy(host_p->body_name, w->host_body[0] ? w->host_body : "Mario", COOP_COSTUME_LEN - 1);
                strncpy(host_p->cap_name, w->host_cap[0] ? w->host_cap : "Mario", COOP_COSTUME_LEN - 1);
            }
            snprintf(g_status, sizeof(g_status), "Connected to %s (ID #%u)",
                     w->host_name[0] ? w->host_name : "Host", (unsigned)g_local_id);
            if (first) {
                set_toast_locked("Connected to %s!", w->host_name[0] ? w->host_name : "Host");
                if (g_last_stage[0]) {
                    broadcast_event_locked(EVT_STAGE_CHANGE, g_last_stage, "", 0, (uint32_t)g_last_scenario, 0, NULL);
                }
            }
        } else if (h->type == PKT_POSE && r >= (int)sizeof(PktPose)) {
            const PktPose *pose = (const PktPose *)buf;
            if (pose->h.peer_id != 0 && pose->h.peer_id != g_local_id) {
                RemotePeer *p = find_peer_by_id(pose->h.peer_id);
                if (!p) {
                    p = alloc_peer(pose->h.peer_id);
                    if (p) snprintf(p->name, COOP_NAME_LEN, "Player %u", (unsigned)pose->h.peer_id);
                }
                if (p) {
                    p->last_seen = now;
                    push_pose_sample(p, now, pose);
                }
            }
        } else if (h->type == PKT_WORLD_SYNC && r >= (int)(sizeof(PktHeader) + 8)) {
            const PktWorldSync *ws = (const PktWorldSync *)buf;
            int cnt = ws->count;
            if (cnt > COOP_MAX_SYNC_ACTORS) cnt = COOP_MAX_SYNC_ACTORS;
            int need = (int)(sizeof(PktHeader) + 8 + (size_t)cnt * sizeof(NetActorSyncItem));
            if (r >= need && cnt > 0 && wsync) {
                wsync->valid = true;
                wsync->stage_hash = ws->stage_hash;
                wsync->count = cnt;
                memcpy(wsync->items, ws->items, (size_t)cnt * sizeof(NetActorSyncItem));
            }
        } else if (h->type == PKT_PEER_INFO && r >= (int)sizeof(PktPeerInfo)) {
            const PktPeerInfo *pi = (const PktPeerInfo *)buf;
            if (pi->target_id != 0 && pi->target_id != g_local_id) {
                RemotePeer *p = find_peer_by_id(pi->target_id);
                if (!pi->alive) {
                    if (p) p->active = false;
                } else {
                    if (!p) p = alloc_peer(pi->target_id);
                    if (p) {
                        p->last_seen = now;
                        p->rtt_ms = pi->rtt_ms;
                        p->scenario_no = (int32_t)pi->scenario_no;
                        if (pi->name[0]) strncpy(p->name, pi->name, COOP_NAME_LEN - 1);
                        if (pi->stage[0]) strncpy(p->stage, pi->stage, COOP_STAGE_LEN - 1);
                        if (pi->body_name[0]) strncpy(p->body_name, pi->body_name, COOP_COSTUME_LEN - 1);
                        if (pi->cap_name[0]) strncpy(p->cap_name, pi->cap_name, COOP_COSTUME_LEN - 1);
                    }
                }
            }
        } else if (h->type == PKT_EVENT && r >= (int)sizeof(PktEvent)) {
            const PktEvent *ev = (const PktEvent *)buf;
            PktAck ack = { { COOP_MAGIC, COOP_PROTO_V, PKT_ACK, g_local_id, 0, 0 }, ev->h.seq };
            send_to_host_locked(&ack, sizeof(ack));
            if (!event_already_seen(ev->origin_id, ev->h.seq)) {
                if (ev->evt_type == EVT_STAGE_CHANGE) {
                    RemotePeer *p = find_peer_by_id(ev->origin_id);
                    if (p) {
                        strncpy(p->stage, ev->stage, COOP_STAGE_LEN - 1);
                        p->scenario_no = (int32_t)ev->u32_val;
                    }
                } else if (ev->evt_type == EVT_COSTUME_CHANGE) {
                    RemotePeer *p = find_peer_by_id(ev->origin_id);
                    if (p) {
                        strncpy(p->body_name, ev->stage[0] ? ev->stage : "Mario", COOP_COSTUME_LEN - 1);
                        strncpy(p->cap_name, ev->obj_id[0] ? ev->obj_id : "Mario", COOP_COSTUME_LEN - 1);
                    }
                } else {
                    record_dispatch(dispatches, ndispatch, ev, ev->from_name);
                }
            }
        } else if (h->type == PKT_ACK && r >= (int)sizeof(PktAck)) {
            const PktAck *ack = (const PktAck *)buf;
            for (int i = 0; i < MAX_PENDING_RELIABLE; i++) {
                if (g_rel_out[i].active && g_rel_out[i].seq == ack->ack_seq) g_rel_out[i].active = false;
            }
        } else if (h->type == PKT_PONG && r >= (int)sizeof(PktPingPong)) {
            const PktPingPong *pong = (const PktPingPong *)buf;
            uint64_t now_us = (uint64_t)(now * 1000000.0);
            if (now_us >= pong->timestamp_us) {
                g_client_rtt_ms = (uint32_t)((now_us - pong->timestamp_us) / 1000ULL);
                RemotePeer *hp = find_peer_by_id(1);
                if (hp) hp->rtt_ms = g_client_rtt_ms;
            }
        } else if (h->type == PKT_BYE) {
            g_client_connected = false;
            snprintf(g_status, sizeof(g_status), "Host closed the session");
            set_toast_locked("Host disconnected");
            memset(g_peers, 0, sizeof(g_peers));
        }
    }
}

void net_tick(const NetLocalState *local, const NetCallbacks *cb) {
    ensure_net_cs();
    double now = net_now_sec();

    PendingDispatch dispatches[MAX_DISPATCH_BATCH];
    int ndispatch = 0;
    PendingWorldSync wsync;
    memset(&wsync, 0, sizeof(wsync));
    char joined_stage[COOP_STAGE_LEN] = "";

    EnterCriticalSection(&g_net_cs);

    poll_lan_discovery_locked(now, local);

    if (g_role == NET_ROLE_OFFLINE) {
        LeaveCriticalSection(&g_net_cs);
        return;
    }

    bool transport_ready = false;
    if (g_transport == NET_TRANSPORT_UDP) {
        transport_ready = (g_sock != INVALID_SOCKET);
    } else if (g_transport == NET_TRANSPORT_RELAY) {
        char rstatus[96] = {0};
        RelayState rst = relay_get_state(rstatus);
        transport_ready = (rst == RELAY_CONNECTED);
        if (rst == RELAY_ERROR) {
            snprintf(g_status, sizeof(g_status), "%s", rstatus);
        } else if (rst == RELAY_CONNECTED && g_role == NET_ROLE_HOST) {
            snprintf(g_status, sizeof(g_status), "Online Room %s Ready!", g_room_code);
        }
    }

    if (!transport_ready) {
        LeaveCriticalSection(&g_net_cs);
        return;
    }

    if (g_role == NET_ROLE_HOST && g_transport == NET_TRANSPORT_UDP && (now - g_last_stun_send) >= 15.0) {
        g_last_stun_send = now;
        stun_send_probe(g_sock);
    }

    if (local && local->body_name[0]) {
        if (strcmp(g_local_body, local->body_name) != 0 ||
            (local->cap_name[0] && strcmp(g_local_cap, local->cap_name) != 0)) {
            strncpy(g_local_body, local->body_name, sizeof(g_local_body) - 1);
            g_local_body[sizeof(g_local_body) - 1] = '\0';
            if (local->cap_name[0]) {
                strncpy(g_local_cap, local->cap_name, sizeof(g_local_cap) - 1);
                g_local_cap[sizeof(g_local_cap) - 1] = '\0';
            }
            broadcast_event_locked(EVT_COSTUME_CHANGE, g_local_body, g_local_cap, 0, 0, 0, NULL);
        }
    }

    if (local && local->stage[0] &&
        (strcmp(g_last_stage, local->stage) != 0 || g_last_scenario != local->scenario_no)) {
        strncpy(g_last_stage, local->stage, sizeof(g_last_stage) - 1);
        g_last_stage[sizeof(g_last_stage) - 1] = '\0';
        g_last_scenario = local->scenario_no;
        broadcast_event_locked(EVT_STAGE_CHANGE, g_last_stage, "", 0, (uint32_t)g_last_scenario, 0, NULL);
    }

    if (g_role == NET_ROLE_CLIENT && !g_client_connected && (now - g_last_hello_send) >= 0.4) {
        g_last_hello_send = now;
        PktHello hello;
        memset(&hello, 0, sizeof(hello));
        hello.h.magic = COOP_MAGIC;
        hello.h.version = COOP_PROTO_V;
        hello.h.type = PKT_HELLO;
        strncpy(hello.name, g_local_name, sizeof(hello.name) - 1);
        if (local && local->stage[0]) strncpy(hello.stage, local->stage, sizeof(hello.stage) - 1);
        hello.scenario_no = (int8_t)(local ? local->scenario_no : -1);
        strncpy(hello.body_name, g_local_body, sizeof(hello.body_name) - 1);
        strncpy(hello.cap_name, g_local_cap, sizeof(hello.cap_name) - 1);
        send_to_host_locked(&hello, sizeof(hello));
    }

    uint8_t buf[512];
    if (g_transport == NET_TRANSPORT_UDP) {
        for (int iter = 0; iter < 64; iter++) {
            struct sockaddr_in from;
            int fromlen = sizeof(from);
            int r = recvfrom(g_sock, (char *)buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
            if (r <= 0) break;

            if (stun_is_packet(buf, r)) {
                uint32_t sip = 0; uint16_t sport = 0;
                if (stun_parse_binding_response(buf, r, &sip, &sport)) {
                    g_stun_ipv4 = sip;
                    g_stun_port = sport;
                }
                continue;
            }
            handle_odcp_packet_locked(buf, r, now, &from, 0, dispatches, &ndispatch, &wsync, joined_stage);
        }
    } else if (g_transport == NET_TRANSPORT_RELAY) {
        for (int iter = 0; iter < 64; iter++) {
            int r = relay_pop_rx(buf, sizeof(buf));
            if (r <= 0) break;
            if (g_role == NET_ROLE_HOST) {
                if (r < 1 + (int)sizeof(PktHeader)) continue;
                handle_odcp_packet_locked(buf + 1, r - 1, now, NULL, buf[0], dispatches, &ndispatch, &wsync, joined_stage);
            } else {
                handle_odcp_packet_locked(buf, r, now, NULL, 0, dispatches, &ndispatch, &wsync, joined_stage);
            }
        }
    }

    // 20 Hz pose + Cappy broadcast
    if (local && local->in_stage && (now - g_last_pose_send) >= 0.050) {
        if (g_role == NET_ROLE_HOST || (g_role == NET_ROLE_CLIENT && g_client_connected)) {
            g_last_pose_send = now;
            PktPose pkt;
            memset(&pkt, 0, sizeof(pkt));
            pkt.h.magic = COOP_MAGIC;
            pkt.h.version = COOP_PROTO_V;
            pkt.h.type = PKT_POSE;
            pkt.h.peer_id = g_local_id;
            pkt.h.seq = ++g_pose_seq;
            pkt.stage_hash = net_hash_str(local->stage);
            memcpy(pkt.pos, local->pos, sizeof(pkt.pos));
            memcpy(pkt.quat, local->quat, sizeof(pkt.quat));
            strncpy(pkt.anim, local->anim[0] ? local->anim : "Wait", COOP_ANIM_LEN - 1);
            pkt.cap_active = local->cap_active ? 1 : 0;
            memcpy(pkt.cap_pos, local->cap_pos, sizeof(pkt.cap_pos));
            memcpy(pkt.cap_quat, local->cap_quat, sizeof(pkt.cap_quat));
            strncpy(pkt.capture, local->capture, COOP_CAPTURE_LEN - 1);

            if (g_role == NET_ROLE_CLIENT) {
                send_to_host_locked(&pkt, sizeof(pkt));
            } else {
                for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
                    if (g_peers[i].active) send_to_peer_locked(&g_peers[i], &pkt, sizeof(pkt));
                }
            }
        }
    }

    // Host roster metadata every 1.0s
    if (g_role == NET_ROLE_HOST && (now - g_last_peerinfo_send) >= 1.0) {
        g_last_peerinfo_send = now;
        PktPeerInfo host_info;
        memset(&host_info, 0, sizeof(host_info));
        host_info.h.magic = COOP_MAGIC;
        host_info.h.version = COOP_PROTO_V;
        host_info.h.type = PKT_PEER_INFO;
        host_info.h.peer_id = 1;
        host_info.target_id = 1;
        host_info.alive = 1;
        host_info.scenario_no = (int8_t)g_last_scenario;
        strncpy(host_info.name, g_local_name, COOP_NAME_LEN - 1);
        strncpy(host_info.stage, g_last_stage, COOP_STAGE_LEN - 1);
        strncpy(host_info.body_name, g_local_body, COOP_COSTUME_LEN - 1);
        strncpy(host_info.cap_name, g_local_cap, COOP_COSTUME_LEN - 1);

        for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
            if (!g_peers[i].active) continue;
            send_to_peer_locked(&g_peers[i], &host_info, sizeof(host_info));
            for (int j = 0; j < COOP_MAX_REMOTE_PEERS; j++) {
                if (i == j || !g_peers[j].active) continue;
                PktPeerInfo pi;
                memset(&pi, 0, sizeof(pi));
                pi.h.magic = COOP_MAGIC;
                pi.h.version = COOP_PROTO_V;
                pi.h.type = PKT_PEER_INFO;
                pi.h.peer_id = 1;
                pi.target_id = g_peers[j].peer_id;
                pi.alive = 1;
                pi.rtt_ms = (uint16_t)g_peers[j].rtt_ms;
                pi.scenario_no = (int8_t)g_peers[j].scenario_no;
                strncpy(pi.name, g_peers[j].name, COOP_NAME_LEN - 1);
                strncpy(pi.stage, g_peers[j].stage, COOP_STAGE_LEN - 1);
                strncpy(pi.body_name, g_peers[j].body_name, COOP_COSTUME_LEN - 1);
                strncpy(pi.cap_name, g_peers[j].cap_name, COOP_COSTUME_LEN - 1);
                send_to_peer_locked(&g_peers[i], &pi, sizeof(pi));
            }
        }
    }

    if (g_role == NET_ROLE_CLIENT && g_client_connected && (now - g_last_ping_send) >= 1.0) {
        g_last_ping_send = now;
        PktPingPong ping;
        memset(&ping, 0, sizeof(ping));
        ping.h.magic = COOP_MAGIC;
        ping.h.version = COOP_PROTO_V;
        ping.h.type = PKT_PING;
        ping.h.peer_id = g_local_id;
        ping.timestamp_us = (uint64_t)(now * 1000000.0);
        send_to_host_locked(&ping, sizeof(ping));
    }

    for (int i = 0; i < MAX_PENDING_RELIABLE; i++) {
        if (!g_rel_out[i].active) continue;
        if ((now - g_rel_out[i].last_send) >= 0.15) {
            if (++g_rel_out[i].retries > 20) {
                g_rel_out[i].active = false;
            } else {
                g_rel_out[i].last_send = now;
                if (g_role == NET_ROLE_CLIENT && g_client_connected) {
                    send_to_host_locked(&g_rel_out[i].pkt, sizeof(g_rel_out[i].pkt));
                } else if (g_role == NET_ROLE_HOST) {
                    RemotePeer *p = find_peer_by_id(g_rel_out[i].target_peer);
                    if (p) send_to_peer_locked(p, &g_rel_out[i].pkt, sizeof(g_rel_out[i].pkt));
                    else g_rel_out[i].active = false;
                }
            }
        }
    }

    for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
        if (g_peers[i].active && (now - g_peers[i].last_seen) > 8.0) {
            set_toast_locked("%s timed out", g_peers[i].name);
            g_peers[i].active = false;
        }
    }
    if (g_role == NET_ROLE_CLIENT && g_client_connected && (now - g_host_last_seen) > 8.0) {
        g_client_connected = false;
        snprintf(g_status, sizeof(g_status), "Timed out - reconnecting...");
        set_toast_locked("Connection to host timed out");
    }

    LeaveCriticalSection(&g_net_cs);

    if (cb) {
        if (wsync.valid && cb->on_remote_world_sync) {
            cb->on_remote_world_sync(wsync.stage_hash, wsync.items, wsync.count, cb->user);
        }
        for (int i = 0; i < ndispatch; i++) {
            const PendingDispatch *d = &dispatches[i];
            if (d->evt_type == EVT_SHINE_GOT && cb->on_remote_shine) {
                cb->on_remote_shine(d->stage, d->obj_id, d->from_name, cb->user);
            } else if (d->evt_type == EVT_CHECKPOINT_GOT && cb->on_remote_checkpoint) {
                cb->on_remote_checkpoint(d->stage, d->obj_id, d->from_name, cb->user);
            } else if (d->evt_type == EVT_STAGE_SWITCH && cb->on_remote_switch) {
                cb->on_remote_switch(d->stage, (int32_t)d->u32_val, d->bool_val != 0, d->from_name, cb->user);
            } else if (d->evt_type == EVT_ACTOR_DEAD && cb->on_remote_actor_dead) {
                cb->on_remote_actor_dead(d->stage, d->obj_id, d->from_name, cb->user);
            } else if (d->evt_type == EVT_BOSS_NERVE && cb->on_remote_boss_nerve) {
                cb->on_remote_boss_nerve(d->stage, d->obj_id, d->u32_val, d->from_name, cb->user);
            } else if (d->evt_type == EVT_COIN_ADD && cb->on_remote_coin_add) {
                cb->on_remote_coin_add((int32_t)d->u32_val, d->from_name, cb->user);
            } else if (d->evt_type == EVT_COIN_COLLECT && cb->on_remote_coin_collect) {
                cb->on_remote_coin_collect(d->stage, d->obj_id, d->from_name, cb->user);
            }
        }
        if (joined_stage[0] && cb->on_peer_joined_stage) {
            cb->on_peer_joined_stage(joined_stage, cb->user);
        }
    }
}

void net_get_snapshot(NetSnapshot *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    ensure_net_cs();
    double now = net_now_sec();

    UpnpState upnp;
    upnp_get_state(&upnp);
    char rstatus[96] = {0};
    RelayState rst = relay_get_state(rstatus);

    EnterCriticalSection(&g_net_cs);
    out->role = g_role;
    out->transport = g_transport;
    out->client_connected = g_client_connected;
    out->relay_ready = (rst == RELAY_CONNECTED);
    out->local_peer_id = g_local_id;
    out->port = g_port;
    out->local_ipv4 = g_local_ipv4;
    strncpy(out->local_name, g_local_name, COOP_NAME_LEN - 1);

    if (g_transport == NET_TRANSPORT_RELAY) {
        snprintf(out->join_code, sizeof(out->join_code), "%s", g_room_code);
        out->public_ip_detected = (rst == RELAY_CONNECTED);
        snprintf(out->nat_status, sizeof(out->nat_status), "%s",
                 rst == RELAY_CONNECTED ? "Online Relay Ready (Works Behind Any Router)" : rstatus);
    } else {
        if (upnp.active && upnp.external_ipv4) {
            out->advertised_ipv4 = upnp.external_ipv4;
            out->advertised_port = g_port;
            out->public_ip_detected = true;
            snprintf(out->nat_status, sizeof(out->nat_status), "Online Ready (Auto UPnP Port Forward)");
        } else if (g_stun_ipv4 && g_stun_port) {
            out->advertised_ipv4 = g_stun_ipv4;
            out->advertised_port = g_stun_port;
            out->public_ip_detected = true;
            snprintf(out->nat_status, sizeof(out->nat_status), "Online Ready (Public IP via STUN)");
        } else {
            out->advertised_ipv4 = g_local_ipv4;
            out->advertised_port = g_port;
            out->public_ip_detected = false;
            snprintf(out->nat_status, sizeof(out->nat_status), "LAN Ready (Set Relay URL for strict routers)");
        }
        net_encode_join_code(out->advertised_ipv4, out->advertised_port, out->join_code);
    }

    strncpy(out->status, g_status, sizeof(out->status) - 1);
    strncpy(out->last_toast, g_toast, sizeof(out->last_toast) - 1);
    out->last_toast_time = g_toast_time;
    out->rtt_ms = g_client_rtt_ms;
    out->tx_packets = g_tx_pkts;
    out->rx_packets = g_rx_pkts;
    out->synced_shines = g_synced_shines;
    out->synced_checkpoints = g_synced_checkpoints;
    out->synced_switches = g_synced_switches;
    out->synced_actors_killed = g_synced_actors_killed;
    out->synced_coins = g_synced_coins;

    int rc = 0;
    for (int i = 0; i < COOP_MAX_REMOTE_PEERS; i++) {
        if (!g_peers[i].active) continue;
        NetPeerView *v = &out->peers[rc++];
        v->connected = true;
        v->peer_id = g_peers[i].peer_id;
        strncpy(v->name, g_peers[i].name, COOP_NAME_LEN - 1);
        strncpy(v->stage, g_peers[i].stage, COOP_STAGE_LEN - 1);
        v->scenario_no = g_peers[i].scenario_no;
        strncpy(v->body_name, g_peers[i].body_name[0] ? g_peers[i].body_name : "Mario", COOP_COSTUME_LEN - 1);
        strncpy(v->cap_name, g_peers[i].cap_name[0] ? g_peers[i].cap_name : "Mario", COOP_COSTUME_LEN - 1);
        v->rtt_ms = g_peers[i].rtt_ms;
        v->last_seen = g_peers[i].last_seen;
        v->has_pose = sample_interpolated_pose(&g_peers[i], now,
                                               v->pos, v->quat, v->anim, v->capture,
                                               &v->cap_active, v->cap_pos, v->cap_quat);
    }
    out->remote_count = rc;

    int lc = 0;
    for (int i = 0; i < COOP_MAX_LAN_HOSTS; i++) {
        if (g_lan_hosts[i].valid) out->lan_hosts[lc++] = g_lan_hosts[i];
    }
    out->lan_count = lc;
    LeaveCriticalSection(&g_net_cs);
}
