#pragma once
#include <stdint.h>
#include <stdbool.h>

#define COOP_DEFAULT_PORT      47910
#define COOP_LAN_DISCOVERY_PORT 47911
#define COOP_MAX_REMOTE_PEERS  4
#define COOP_MAX_LAN_HOSTS     8
#define COOP_NAME_LEN          24
#define COOP_STAGE_LEN         48
#define COOP_OBJID_LEN         48
#define COOP_ANIM_LEN          24

typedef enum {
    NET_ROLE_OFFLINE = 0,
    NET_ROLE_HOST    = 1,
    NET_ROLE_CLIENT  = 2
} NetRole;

typedef struct {
    bool connected;
    uint8_t peer_id;
    char name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
    char anim[COOP_ANIM_LEN];
    float pos[3];
    float quat[4];
    bool has_pose;
    uint32_t rtt_ms;
    double last_seen;
} NetPeerView;

typedef struct {
    bool valid;
    char host_name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
    uint32_t ipv4; // host byte order
    uint16_t port;
    uint8_t player_count;
    double last_seen;
} NetLanHost;

typedef struct {
    NetRole role;
    bool client_connected;
    uint8_t local_peer_id;
    uint16_t port;
    uint32_t local_ipv4;
    uint32_t advertised_ipv4;
    char local_name[COOP_NAME_LEN];
    char join_code[16];
    char status[96];
    char last_toast[128];
    double last_toast_time;
    uint32_t rtt_ms;
    uint32_t tx_packets;
    uint32_t rx_packets;
    uint32_t synced_shines;
    uint32_t synced_checkpoints;
    int remote_count;
    NetPeerView peers[COOP_MAX_REMOTE_PEERS];
    int lan_count;
    NetLanHost lan_hosts[COOP_MAX_LAN_HOSTS];
} NetSnapshot;

typedef struct {
    bool in_stage;
    char stage[COOP_STAGE_LEN];
    char anim[COOP_ANIM_LEN];
    float pos[3];
    float quat[4];
} NetLocalState;

typedef struct {
    void (*on_remote_shine)(const char *stage, const char *obj_id, const char *from_name, void *user);
    void (*on_remote_checkpoint)(const char *stage, const char *obj_id, const char *from_name, void *user);
    void *user;
} NetCallbacks;

// Join Code codec (10-char Crockford Base32 XXXX-XXXX-XX encoding IPv4 + Port + 2-bit checksum)
void net_encode_join_code(uint32_t ipv4_host_order, uint16_t port, char out[16]);
bool net_decode_join_code(const char *code, uint32_t *out_ipv4_host_order, uint16_t *out_port);
bool net_parse_address_or_code(const char *input, uint32_t *out_ipv4_host_order, uint16_t *out_port);

// Lifecycle & session control (thread-safe; safe to call from ImGui or main thread)
bool net_init(void);
void net_shutdown(void);
void net_check_env_autoconnect(void);

bool net_host_start(uint16_t port, const char *player_name, bool enable_upnp);
bool net_client_join(const char *code_or_addr, const char *player_name);
void net_disconnect(void);

// Reliable gameplay event broadcasts (called from game main thread)
void net_broadcast_shine(const char *stage, const char *obj_id);
void net_broadcast_checkpoint(const char *stage, const char *obj_id);

// Per-frame tick (MUST be called from the game's main loop, not from Present/ImGui)
void net_tick(const NetLocalState *local, const NetCallbacks *cb);

// Thread-safe snapshot for HUD / F2 menu / puppet driver
void net_get_snapshot(NetSnapshot *out);
double net_now_sec(void);
