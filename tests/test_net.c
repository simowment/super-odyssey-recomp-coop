#include "net.h"
#include "stun.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <windows.h>

static int g_fails = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
        g_fails++; \
    } \
} while (0)

static void test_join_codes(void) {
    struct { uint32_t ip; uint16_t port; } cases[] = {
        { 0x7F000001U, 47910 },
        { 0xC0A8012AU, 47910 },
        { 0x0A000005U, 12345 },
        { 0xCB007101U, 65535 },
        { 0x01020304U, 1 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char code[16];
        net_encode_join_code(cases[i].ip, cases[i].port, code);
        uint32_t ip2 = 0;
        uint16_t port2 = 0;
        CHECK(net_decode_join_code(code, &ip2, &port2), "decode valid join code");
        CHECK(ip2 == cases[i].ip, "roundtrip ipv4");
        CHECK(port2 == cases[i].port, "roundtrip port");
    }

    char c0[16];
    net_encode_join_code(0x01000001U, 47910, c0);
    char mangled[32];
    size_t j = 0;
    for (size_t i = 0; c0[i]; i++) {
        char ch = c0[i];
        if (ch == '0') ch = 'o';
        else if (ch == '1') ch = 'l';
        else if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        if (ch == '-') ch = ' ';
        mangled[j++] = ch;
    }
    mangled[j] = '\0';
    uint32_t ip3 = 0;
    uint16_t port3 = 0;
    CHECK(net_decode_join_code(mangled, &ip3, &port3), "decode mangled typo code");
    CHECK(ip3 == 0x01000001U && port3 == 47910, "mangled code values match");

    c0[11] = (c0[11] == '0') ? '1' : '0';
    CHECK(!net_decode_join_code(c0, &ip3, &port3), "corrupt checksum rejected");

    uint32_t ip4 = 0;
    uint16_t port4 = 0;
    CHECK(net_parse_address_or_code("127.0.0.1:47915", &ip4, &port4), "parse ip:port");
    CHECK(ip4 == 0x7F000001U && port4 == 47915, "ip:port values");
    CHECK(net_parse_address_or_code("localhost", &ip4, &port4), "parse localhost default port");
    CHECK(ip4 == 0x7F000001U && port4 == COOP_DEFAULT_PORT, "localhost default port");

    char rcode[COOP_ROOM_CODE_LEN];
    CHECK(net_normalize_room_code(" k7m-4p2 ", rcode) && strcmp(rcode, "K7M4P2") == 0, "normalize room code");
    CHECK(!net_normalize_room_code("R2M0-30NV-4S", rcode), "10-char direct join code is not a 6-char room code");
    net_generate_room_code(rcode);
    CHECK(strlen(rcode) == 6, "generated room code length 6");

    uint32_t test_ip = 0xCB00712AU;
    uint16_t test_port = 47910;
    uint32_t xip = test_ip ^ 0x2112A442U;
    uint16_t xport = test_port ^ 0x2112U;
    uint8_t stun_pkt[32] = {
        0x01, 0x01, 0x00, 0x0C,
        0x21, 0x12, 0xA4, 0x42,
        'O','D','Y','S','S','E','Y','_','S','T','U','N',
        0x00, 0x20, 0x00, 0x08,
        0x00, 0x01,
        (uint8_t)(xport >> 8), (uint8_t)(xport & 0xFF),
        (uint8_t)(xip >> 24), (uint8_t)((xip >> 16) & 0xFF),
        (uint8_t)((xip >> 8) & 0xFF), (uint8_t)(xip & 0xFF),
    };
    uint32_t sip = 0; uint16_t sport = 0;
    CHECK(stun_is_packet(stun_pkt, sizeof(stun_pkt)), "stun packet detected");
    CHECK(stun_parse_binding_response(stun_pkt, sizeof(stun_pkt), &sip, &sport), "stun parse succeeded");
    CHECK(sip == test_ip && sport == test_port, "stun XOR-MAPPED IP & port match");
}

static int g_got_shine = 0;
static int g_got_cp = 0;
static int g_got_sw = 0;
static int32_t g_last_sw_no = -1;
static bool g_last_sw_on = false;
static int g_got_dead = 0;
static int g_got_boss_nerve = 0;
static uint32_t g_last_boss_rva = 0;
static int g_got_coin_total = 0;
static int g_got_joined_stage = 0;
static char g_last_obj[64] = {0};

static void on_shine(const char *stage, const char *obj_id, const char *from_name, void *user) {
    (void)stage; (void)from_name; (void)user;
    g_got_shine++;
    strncpy(g_last_obj, obj_id, sizeof(g_last_obj) - 1);
}
static void on_cp(const char *stage, const char *obj_id, const char *from_name, void *user) {
    (void)stage; (void)from_name; (void)user;
    g_got_cp++;
    strncpy(g_last_obj, obj_id, sizeof(g_last_obj) - 1);
}
static void on_sw(const char *stage, int32_t sw_no, bool is_on, const char *from_name, void *user) {
    (void)stage; (void)from_name; (void)user;
    g_got_sw++;
    g_last_sw_no = sw_no;
    g_last_sw_on = is_on;
}
static void on_dead(const char *stage, const char *obj_id, const char *from_name, void *user) {
    (void)stage; (void)from_name; (void)user;
    g_got_dead++;
    strncpy(g_last_obj, obj_id, sizeof(g_last_obj) - 1);
}
static void on_boss_nerve(const char *stage, const char *obj_id, uint32_t nerve_rva, const char *from_name, void *user) {
    (void)stage; (void)obj_id; (void)from_name; (void)user;
    g_got_boss_nerve++;
    g_last_boss_rva = nerve_rva;
}
static void on_coin(int32_t amount, const char *from_name, void *user) {
    (void)from_name; (void)user;
    g_got_coin_total += amount;
}
static void on_peer_joined_stage(const char *stage, void *user) {
    (void)stage; (void)user;
    g_got_joined_stage++;
}

static void test_host_loopback(void) {
    CHECK(net_init(), "net_init");
    CHECK(net_host_start(47922, "UnitHost", false), "net_host_start on 47922");

    SOCKET cli = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(cli != INVALID_SOCKET, "client udp socket");
    u_long nb = 1;
    ioctlsocket(cli, FIONBIO, &nb);

    struct sockaddr_in host_sa;
    memset(&host_sa, 0, sizeof(host_sa));
    host_sa.sin_family = AF_INET;
    host_sa.sin_port = htons(47922);
    host_sa.sin_addr.s_addr = htonl(0x7F000001U);

    #pragma pack(push, 1)
    struct {
        uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq;
        char name[24]; char stage[48];
        int8_t scenario_no; uint8_t pad[3];
        char body_name[24]; char cap_name[24];
    } hello;
    struct {
        uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq;
        uint32_t sh; float pos[3]; float quat[4]; char anim[24];
        uint8_t cap_active; uint8_t pad[3]; float cap_pos[3]; float cap_quat[4];
        char capture[24];
    } pose;
    struct {
        uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq;
        uint8_t etype, oid, bval, res; uint32_t u32;
        char stage[48]; char obj[48]; char from[24];
    } ev;
    struct {
        uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq;
        uint32_t sh; uint8_t count; uint8_t pad[3];
        NetActorSyncItem items[COOP_MAX_SYNC_ACTORS];
    } ws;
    #pragma pack(pop)

    memset(&hello, 0, sizeof(hello));
    hello.magic = 0x5043444FU; hello.v = 3; hello.type = 1;
    strcpy(hello.name, "LoopClient");
    strcpy(hello.stage, "CapWorldHomeStage");
    hello.scenario_no = 2;
    strcpy(hello.body_name, "MarioMechanic");
    strcpy(hello.cap_name, "MarioMechanic");
    sendto(cli, (const char *)&hello, sizeof(hello), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    NetLocalState loc;
    memset(&loc, 0, sizeof(loc));
    loc.in_stage = true;
    strcpy(loc.stage, "CapWorldHomeStage");
    strcpy(loc.anim, "Wait");
    loc.pos[0] = 200.0f; loc.pos[1] = -900.0f; loc.pos[2] = 29050.0f;
    loc.quat[3] = 1.0f;

    NetCallbacks cb = {
        on_shine, on_cp, on_sw, on_dead, on_boss_nerve, on_coin,
        NULL, NULL, on_peer_joined_stage, NULL
    };

    Sleep(10);
    net_tick(&loc, &cb);

    uint8_t rbuf[512];
    int got_welcome = 0;
    for (int i = 0; i < 10; i++) {
        int r = recv(cli, (char *)rbuf, sizeof(rbuf), 0);
        if (r >= 12 && rbuf[5] == 2) { got_welcome = 1; break; }
        Sleep(5);
    }
    CHECK(got_welcome == 1, "host replied with WELCOME (proto v2)");
    CHECK(g_got_joined_stage == 1, "on_peer_joined_stage fired for late-join sync");

    // Pose with thrown Cappy + active Capture
    memset(&pose, 0, sizeof(pose));
    pose.magic = 0x5043444FU; pose.v = 3; pose.type = 3; pose.seq = 1;
    pose.sh = net_hash_str("CapWorldHomeStage");
    pose.pos[0] = 500.0f; pose.pos[1] = -900.0f; pose.pos[2] = 29050.0f; pose.quat[3] = 1.0f;
    strcpy(pose.anim, "Run");
    pose.cap_active = 1;
    pose.cap_pos[0] = 650.0f; pose.cap_pos[1] = -850.0f; pose.cap_pos[2] = 29050.0f;
    pose.cap_quat[3] = 1.0f;
    strcpy(pose.capture, "Frog");
    sendto(cli, (const char *)&pose, sizeof(pose), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    // SHINE_GOT + duplicate (verify dedup)
    memset(&ev, 0, sizeof(ev));
    ev.magic = 0x5043444FU; ev.v = 3; ev.type = 4; ev.seq = 7; ev.etype = 2; ev.oid = 2;
    strcpy(ev.stage, "CapWorldHomeStage");
    strcpy(ev.obj, "obj123");
    strcpy(ev.from, "LoopClient");
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    // EVT_STAGE_SWITCH (#42 = ON)
    ev.seq = 8; ev.etype = 4; ev.bval = 1; ev.u32 = 42; ev.obj[0] = '\0';
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    // EVT_ACTOR_DEAD (Kuribo obj555)
    ev.seq = 9; ev.etype = 5; ev.bval = 0; ev.u32 = 0; strcpy(ev.obj, "obj555");
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    // EVT_BOSS_NERVE (Topper damage nerve rva=0x1234560)
    ev.seq = 10; ev.etype = 6; ev.u32 = 0x1234560U; strcpy(ev.obj, "boss01");
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    // EVT_COIN_ADD (+10 coins)
    ev.seq = 11; ev.etype = 7; ev.u32 = 10; ev.obj[0] = '\0';
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    Sleep(15);
    net_tick(&loc, &cb);

    NetSnapshot snap;
    net_get_snapshot(&snap);
    CHECK(snap.remote_count == 1, "host sees 1 remote peer");
    CHECK(strcmp(snap.peers[0].name, "LoopClient") == 0, "peer name matches");
    CHECK(snap.peers[0].has_pose && fabsf(snap.peers[0].pos[0] - 500.0f) < 1.0f, "peer pose received");
    CHECK(snap.peers[0].cap_active && fabsf(snap.peers[0].cap_pos[0] - 650.0f) < 1.0f, "peer Cappy pose received");
    CHECK(strcmp(snap.peers[0].anim, "Run") == 0, "peer anim received");
    CHECK(strcmp(snap.peers[0].capture, "Frog") == 0, "peer capture received");
    CHECK(snap.peers[0].scenario_no == 2, "peer scenario_no received");
    CHECK(strcmp(snap.peers[0].body_name, "MarioMechanic") == 0 && strcmp(snap.peers[0].cap_name, "MarioMechanic") == 0, "peer costume received");
    CHECK(g_got_shine == 1, "SHINE_GOT delivered exactly once (dedup works)");
    CHECK(g_got_sw == 1 && g_last_sw_no == 42 && g_last_sw_on, "EVT_STAGE_SWITCH delivered");
    CHECK(g_got_dead == 1 && strcmp(g_last_obj, "obj555") == 0, "EVT_ACTOR_DEAD delivered");
    CHECK(g_got_boss_nerve == 1 && g_last_boss_rva == 0x1234560U, "EVT_BOSS_NERVE delivered");
    CHECK(g_got_coin_total == 10, "EVT_COIN_ADD delivered");
    CHECK(snap.synced_switches == 1 && snap.synced_actors_killed == 1 && snap.synced_coins == 10, "snapshot v0.3 counters");

    // Test Host -> Client PKT_WORLD_SYNC broadcast
    NetActorSyncItem item;
    memset(&item, 0, sizeof(item));
    item.id_hash = net_hash_str("boss01");
    item.is_boss = 1;
    item.pos[0] = 1234.0f; item.pos[1] = 50.0f; item.pos[2] = -300.0f;
    item.quat[3] = 1.0f;
    item.nerve_rva = 0x1234560U;
    net_host_broadcast_world_sync("CapWorldHomeStage", &item, 1);

    int got_ws = 0;
    for (int i = 0; i < 20; i++) {
        int r = recv(cli, (char *)&ws, sizeof(ws), 0);
        if (r >= 20 && ws.type == 11) {
            got_ws = 1;
            CHECK(ws.sh == net_hash_str("CapWorldHomeStage"), "PKT_WORLD_SYNC stage_hash matches");
            CHECK(ws.count == 1 && ws.items[0].id_hash == item.id_hash, "PKT_WORLD_SYNC item matches");
            CHECK(ws.items[0].nerve_rva == 0x1234560U && fabsf(ws.items[0].pos[0] - 1234.0f) < 0.1f, "PKT_WORLD_SYNC boss pose+nerve");
            break;
        }
        Sleep(5);
    }
    CHECK(got_ws == 1, "client received PKT_WORLD_SYNC from host");

    closesocket(cli);
    net_shutdown();
}

int main(void) {
    test_join_codes();
    test_host_loopback();
    if (g_fails == 0) {
        printf("ALL NET TESTS PASSED\n");
        return 0;
    }
    fprintf(stderr, "%d TEST(S) FAILED\n", g_fails);
    return 1;
}
