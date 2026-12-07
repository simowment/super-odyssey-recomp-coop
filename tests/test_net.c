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

    // Typo-forgiving normalization (lowercase, spaces, O->0, I/L->1)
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

    // Flip last char -> checksum should reject
    c0[11] = (c0[11] == '0') ? '1' : '0';
    CHECK(!net_decode_join_code(c0, &ip3, &port3), "corrupt checksum rejected");

    // IP:Port parsing
    uint32_t ip4 = 0;
    uint16_t port4 = 0;
    CHECK(net_parse_address_or_code("127.0.0.1:47915", &ip4, &port4), "parse ip:port");
    CHECK(ip4 == 0x7F000001U && port4 == 47915, "ip:port values");
    CHECK(net_parse_address_or_code("localhost", &ip4, &port4), "parse localhost default port");
    CHECK(ip4 == 0x7F000001U && port4 == COOP_DEFAULT_PORT, "localhost default port");
    // Room code normalization & generation
    char rcode[COOP_ROOM_CODE_LEN];
    CHECK(net_normalize_room_code(" k7m-4p2 ", rcode) && strcmp(rcode, "K7M4P2") == 0, "normalize room code");
    CHECK(!net_normalize_room_code("R2M0-30NV-4S", rcode), "10-char direct join code is not a 6-char room code");
    net_generate_room_code(rcode);
    CHECK(strlen(rcode) == 6, "generated room code length 6");

    // RFC 5389 STUN XOR-MAPPED-ADDRESS response parsing
    // Example: 203.0.113.42:47910 XORed with magic cookie 0x2112A442
    uint32_t test_ip = 0xCB00712AU;
    uint16_t test_port = 47910;
    uint32_t xip = test_ip ^ 0x2112A442U;
    uint16_t xport = test_port ^ 0x2112U;
    uint8_t stun_pkt[32] = {
        0x01, 0x01, 0x00, 0x0C, // Binding Response, length 12
        0x21, 0x12, 0xA4, 0x42, // Magic cookie
        'O','D','Y','S','S','E','Y','_','S','T','U','N',
        0x00, 0x20, 0x00, 0x08, // XOR-MAPPED-ADDRESS, len 8
        0x00, 0x01,             // IPv4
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

// Loopback test: spawn a second UDP socket mimicking a remote client talking to net_host_start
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

    // Send HELLO packet
    #pragma pack(push, 1)
    struct { uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq; char name[24]; char stage[48]; } hello;
    struct { uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq; uint32_t sh; float pos[3]; float quat[4]; char anim[24]; } pose;
    struct { uint32_t magic; uint8_t v, type, pid, flags; uint32_t seq; uint8_t etype, oid; uint16_t res; char stage[48]; char obj[48]; char from[24]; } ev;
    #pragma pack(pop)

    memset(&hello, 0, sizeof(hello));
    hello.magic = 0x5043444FU; hello.v = 1; hello.type = 1;
    strcpy(hello.name, "LoopClient");
    strcpy(hello.stage, "CapWorldHomeStage");
    sendto(cli, (const char *)&hello, sizeof(hello), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    NetLocalState loc;
    memset(&loc, 0, sizeof(loc));
    loc.in_stage = true;
    strcpy(loc.stage, "CapWorldHomeStage");
    strcpy(loc.anim, "Wait");
    loc.pos[0] = 200.0f; loc.pos[1] = -900.0f; loc.pos[2] = 29050.0f;
    loc.quat[3] = 1.0f;

    NetCallbacks cb = { on_shine, on_cp, NULL };

    // Tick host -> should receive HELLO and reply WELCOME
    Sleep(10);
    net_tick(&loc, &cb);

    uint8_t rbuf[256];
    int got_welcome = 0;
    for (int i = 0; i < 10; i++) {
        int r = recv(cli, (char *)rbuf, sizeof(rbuf), 0);
        if (r >= 12 && rbuf[5] == 2) { got_welcome = 1; break; }
        Sleep(5);
    }
    CHECK(got_welcome == 1, "host replied with WELCOME");

    // Send 2 poses + 1 SHINE_GOT + duplicate SHINE_GOT (verify dedup)
    memset(&pose, 0, sizeof(pose));
    pose.magic = 0x5043444FU; pose.v = 1; pose.type = 3; pose.seq = 1;
    pose.pos[0] = 500.0f; pose.pos[1] = -900.0f; pose.pos[2] = 29050.0f; pose.quat[3] = 1.0f;
    strcpy(pose.anim, "Run");
    sendto(cli, (const char *)&pose, sizeof(pose), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));

    memset(&ev, 0, sizeof(ev));
    ev.magic = 0x5043444FU; ev.v = 1; ev.type = 4; ev.seq = 7; ev.etype = 2; ev.oid = 2;
    strcpy(ev.stage, "CapWorldHomeStage");
    strcpy(ev.obj, "obj123");
    strcpy(ev.from, "LoopClient");
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa));
    sendto(cli, (const char *)&ev, sizeof(ev), 0, (struct sockaddr *)&host_sa, sizeof(host_sa)); // duplicate!

    Sleep(15);
    net_tick(&loc, &cb);

    NetSnapshot snap;
    net_get_snapshot(&snap);
    CHECK(snap.remote_count == 1, "host sees 1 remote peer");
    CHECK(strcmp(snap.peers[0].name, "LoopClient") == 0, "peer name matches");
    CHECK(snap.peers[0].has_pose && fabsf(snap.peers[0].pos[0] - 500.0f) < 1.0f, "peer pose received");
    CHECK(strcmp(snap.peers[0].anim, "Run") == 0, "peer anim received");
    CHECK(g_got_shine == 1, "SHINE_GOT delivered exactly once (dedup works)");
    CHECK(strcmp(g_last_obj, "obj123") == 0, "SHINE_GOT obj_id matches");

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
