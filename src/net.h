#pragma once
#include <stdint.h>
#include <stdbool.h>

#define COOP_DEFAULT_PORT       47910
#define COOP_LAN_DISCOVERY_PORT 47911
#define COOP_MAX_REMOTE_PEERS   4
#define COOP_MAX_LAN_HOSTS      8
#define COOP_MAX_SYNC_ACTORS    8
#define COOP_NAME_LEN           24
#define COOP_STAGE_LEN          48
#define COOP_OBJID_LEN          48
#define COOP_ANIM_LEN           24
#define COOP_COSTUME_LEN        24
#define COOP_CAPTURE_LEN        24
#define COOP_ROOM_CODE_LEN      16

typedef enum {
    NET_ROLE_OFFLINE = 0,
    NET_ROLE_HOST    = 1,
    NET_ROLE_CLIENT  = 2
} NetRole;

typedef enum {
    NET_TRANSPORT_NONE  = 0,
    NET_TRANSPORT_UDP   = 1,
    NET_TRANSPORT_RELAY = 2
} NetTransport;

typedef struct {
    bool connected;
    uint8_t peer_id;
    char name[COOP_NAME_LEN];
    char stage[COOP_STAGE_LEN];
    int32_t scenario_no;
    char body_name[COOP_COSTUME_LEN];
    char cap_name[COOP_COSTUME_LEN];
    char capture[COOP_CAPTURE_LEN];
    char anim[COOP_ANIM_LEN];
    float pos[3];
    float quat[4];
    bool cap_active;
    float cap_pos[3];
    float cap_quat[4];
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
    uint32_t id_hash;
    uint8_t  is_boss;
    uint8_t  is_dead;
    uint16_t reserved;
    float    pos[3];
    float    quat[4];
    uint32_t nerve_rva; // boss nerve offset from SMO141_MAIN_BASE (0 if unused)
} NetActorSyncItem;

typedef struct {
    NetRole role;
    NetTransport transport;
    bool client_connected;
    bool relay_ready;
    uint8_t local_peer_id;
    uint16_t port;
    uint32_t local_ipv4;
    uint32_t advertised_ipv4;
    uint16_t advertised_port;
    bool public_ip_detected;
    char nat_status[64];
    char local_name[COOP_NAME_LEN];
    char join_code[24];
    char status[96];
    char last_toast[128];
    double last_toast_time;
    uint32_t rtt_ms;
    uint32_t tx_packets;
    uint32_t rx_packets;
    uint32_t synced_shines;
    uint32_t synced_checkpoints;
    uint32_t synced_switches;
    uint32_t synced_actors_killed;
    uint32_t synced_coins;
    int remote_count;
    NetPeerView peers[COOP_MAX_REMOTE_PEERS];
    int lan_count;
    NetLanHost lan_hosts[COOP_MAX_LAN_HOSTS];
} NetSnapshot;

typedef struct {
    bool in_stage;
    char stage[COOP_STAGE_LEN];
    int32_t scenario_no;
    char body_name[COOP_COSTUME_LEN];
    char cap_name[COOP_COSTUME_LEN];
    char capture[COOP_CAPTURE_LEN];
    char anim[COOP_ANIM_LEN];
    float pos[3];
    float quat[4];
    bool cap_active;
    float cap_pos[3];
    float cap_quat[4];
} NetLocalState;

typedef struct {
    void (*on_remote_shine)(const char *stage, const char *obj_id, const char *from_name, void *user);
    void (*on_remote_checkpoint)(const char *stage, const char *obj_id, const char *from_name, void *user);
    void (*on_remote_switch)(const char *stage, int32_t switch_no, bool is_on, const char *from_name, void *user);
    void (*on_remote_actor_dead)(const char *stage, const char *obj_id, const char *from_name, void *user);
    void (*on_remote_boss_nerve)(const char *stage, const char *obj_id, uint32_t nerve_rva, const char *from_name, void *user);
    void (*on_remote_coin_add)(int32_t amount, const char *from_name, void *user);
    void (*on_remote_coin_collect)(const char *stage, const char *obj_id, const char *from_name, void *user);
    void (*on_remote_world_sync)(uint32_t stage_hash, const NetActorSyncItem *items, int count, void *user);
    void (*on_peer_joined_stage)(const char *stage, void *user);
    void *user;
} NetCallbacks;

// Deterministic 32-bit FNV-1a hash shared across net & game actor registry
uint32_t net_hash_str(const char *s);

// Join Code & Room Code codecs
void net_encode_join_code(uint32_t ipv4_host_order, uint16_t port, char out[16]);
bool net_decode_join_code(const char *code, uint32_t *out_ipv4_host_order, uint16_t *out_port);
bool net_parse_address_or_code(const char *input, uint32_t *out_ipv4_host_order, uint16_t *out_port);
bool net_normalize_room_code(const char *input, char out[COOP_ROOM_CODE_LEN]);
void net_generate_room_code(char out[COOP_ROOM_CODE_LEN]);

// Lifecycle & session control
bool net_init(void);
void net_shutdown(void);
void net_check_env_autoconnect(void);

bool net_host_start(uint16_t port, const char *player_name, bool enable_upnp);
bool net_host_room(const char *relay_url, const char *room_code_opt, const char *player_name);
bool net_client_join(const char *code_or_addr, const char *player_name);
bool net_client_join_smart(const char *input, const char *relay_url, const char *player_name);
void net_disconnect(void);

// Reliable gameplay & world-state broadcasts (called from game main thread)
void net_broadcast_shine(const char *stage, const char *obj_id);
void net_broadcast_checkpoint(const char *stage, const char *obj_id);
void net_broadcast_switch(const char *stage, int32_t switch_no, bool is_on);
void net_broadcast_actor_dead(const char *stage, const char *obj_id);
void net_broadcast_boss_nerve(const char *stage, const char *obj_id, uint32_t nerve_rva);
void net_broadcast_coin_add(int32_t amount);
void net_broadcast_coin_collect(const char *stage, const char *obj_id);
void net_broadcast_costume(const char *body_name, const char *cap_name);

// Host 10 Hz unreliable broadcast of active Boss + nearby Enemy poses
void net_host_broadcast_world_sync(const char *stage, const NetActorSyncItem *items, int count);

// Per-frame tick (MUST be called from the game's main loop, not from Present/ImGui)
void net_tick(const NetLocalState *local, const NetCallbacks *cb);

// Thread-safe snapshot for HUD / F2 menu / puppet driver
void net_get_snapshot(NetSnapshot *out);
double net_now_sec(void);
