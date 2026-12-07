#include "game_v141.h"
#include "hook.h"
#include "coop_log.h"
#include <windows.h>
#include <string.h>

typedef const char *(*pfn_odyssey_stage_name)(void);
typedef bool (*pfn_odyssey_player_position)(float out[3]);

static pfn_odyssey_stage_name fn_stage_name = NULL;
static pfn_odyssey_player_position fn_player_pos = NULL;

static GuestFn orig_StageScene_init = NULL;
static GuestFn orig_StageScene_control = NULL;
static GuestFn orig_StageScene_kill = NULL;
static GuestFn orig_Player_init = NULL;

static CRITICAL_SECTION g_state_cs;
static GameSnapshot g_snap;

static uint64_t get_player_from_scene(uint64_t scene) {
    if (!scene || scene < 0x10000000ULL) return 0;
    uint64_t kit = *(const uint64_t *)(uintptr_t)(scene + 0x90);
    if (!kit || kit < 0x10000000ULL) return 0;
    uint64_t holder = *(const uint64_t *)(uintptr_t)(kit + 0x98);
    if (!holder || holder < 0x10000000ULL) return 0;
    uint32_t count = *(const uint32_t *)(uintptr_t)(holder + 0x08);
    if (count == 0 || count > 16) return 0;
    uint64_t arr = *(const uint64_t *)(uintptr_t)(holder + 0x00);
    if (!arr || arr < 0x10000000ULL) return 0;
    return *(const uint64_t *)(uintptr_t)(arr);
}

static bool read_actor_pose(uint64_t actor, float out_pos[3], float out_quat[4]) {
    if (!actor || actor < 0x10000000ULL) return false;
    uint64_t pose_keeper = *(const uint64_t *)(uintptr_t)(actor + 0x50);
    if (!pose_keeper || pose_keeper < 0x10000000ULL) return false;
    // ActorPoseKeeperBase: +0x08 = trans (Vec3f), ActorPoseKeeperTQGSV: +0x14 = quat (Quatf)
    const float *trans = (const float *)(uintptr_t)(pose_keeper + 0x08);
    const float *quat  = (const float *)(uintptr_t)(pose_keeper + 0x14);
    out_pos[0] = trans[0];
    out_pos[1] = trans[1];
    out_pos[2] = trans[2];
    out_quat[0] = quat[0];
    out_quat[1] = quat[1];
    out_quat[2] = quat[2];
    out_quat[3] = quat[3];
    return true;
}

static void hook_Player_init(Cpu *c) {
    uint64_t player = c->x[0];
    uint64_t info   = c->x[1];
    orig_Player_init(c);

    EnterCriticalSection(&g_state_cs);
    g_snap.player_actor = player;
    g_snap.actor_init_info = info;
    LeaveCriticalSection(&g_state_cs);

    coop_log("[game] PlayerActorHakoniwa::initPlayer player=%#llx info=%#llx",
             (unsigned long long)player, (unsigned long long)info);
}

static void hook_StageScene_init(Cpu *c) {
    uint64_t scene = c->x[0];
    EnterCriticalSection(&g_state_cs);
    g_snap.stage_scene = scene;
    g_snap.in_stage = false;
    g_snap.ticks = 0;
    LeaveCriticalSection(&g_state_cs);

    orig_StageScene_init(c);

    uint64_t fallback_player = get_player_from_scene(scene);
    const char *sname = fn_stage_name ? fn_stage_name() : NULL;
    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = true;
    if (!g_snap.player_actor && fallback_player) {
        g_snap.player_actor = fallback_player;
    }
    if (sname && sname[0]) {
        strncpy(g_snap.stage_name, sname, sizeof(g_snap.stage_name) - 1);
        g_snap.stage_name[sizeof(g_snap.stage_name) - 1] = '\0';
    }
    uint64_t p_now = g_snap.player_actor;
    LeaveCriticalSection(&g_state_cs);

    coop_log("[game] StageScene::init done scene=%#llx stage='%s' player=%#llx holder_player=%#llx",
             (unsigned long long)scene,
             sname ? sname : "",
             (unsigned long long)p_now,
             (unsigned long long)fallback_player);
}

static void hook_StageScene_control(Cpu *c) {
    orig_StageScene_control(c);

    float pos[3] = {0, 0, 0};
    float quat[4] = {0, 0, 0, 1};
    uint64_t player = g_snap.player_actor;
    bool got = read_actor_pose(player, pos, quat);
    if (!got && fn_player_pos) {
        got = fn_player_pos(pos);
    }

    const char *sname = fn_stage_name ? fn_stage_name() : NULL;
    uint64_t ticks_now = 0;

    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = true;
    g_snap.ticks++;
    ticks_now = g_snap.ticks;
    if (sname && sname[0]) {
        strncpy(g_snap.stage_name, sname, sizeof(g_snap.stage_name) - 1);
        g_snap.stage_name[sizeof(g_snap.stage_name) - 1] = '\0';
    }
    if (got) {
        memcpy(g_snap.pos, pos, sizeof(pos));
        memcpy(g_snap.quat, quat, sizeof(quat));
    }
    LeaveCriticalSection(&g_state_cs);

    if (ticks_now == 1 || ticks_now == 30 || (ticks_now % 180) == 0) {
        coop_log("[game] tick=%llu stage='%s' pos=(%.1f, %.1f, %.1f) quat=(%.2f, %.2f, %.2f, %.2f)",
                 (unsigned long long)ticks_now,
                 g_snap.stage_name,
                 pos[0], pos[1], pos[2],
                 quat[0], quat[1], quat[2], quat[3]);
    }
}

static void hook_StageScene_kill(Cpu *c) {
    coop_log("[game] StageScene::kill scene=%#llx stage='%s'",
             (unsigned long long)c->x[0], g_snap.stage_name);
    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = false;
    g_snap.player_actor = 0;
    g_snap.actor_init_info = 0;
    LeaveCriticalSection(&g_state_cs);
    orig_StageScene_kill(c);
}

bool game_v141_init(const GameLibTables *tables) {
    InitializeCriticalSection(&g_state_cs);
    memset(&g_snap, 0, sizeof(g_snap));
    g_snap.quat[3] = 1.0f;

    HMODULE exe = GetModuleHandleA(NULL);
    if (exe) {
        fn_stage_name = (pfn_odyssey_stage_name)GetProcAddress(exe, "odyssey_stage_name");
        fn_player_pos = (pfn_odyssey_player_position)GetProcAddress(exe, "odyssey_player_position");
    }

    GuestFn f_stage_init = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_INIT);
    GuestFn f_stage_ctrl = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_CONTROL);
    GuestFn f_stage_kill = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_KILL);
    GuestFn f_player_init = hook_find_guest_fn(tables, "main", SMO141_PLAYER_INIT);

    if (!f_stage_init || !f_stage_ctrl || !f_stage_kill || !f_player_init) {
        coop_log("[game] missing guest fns (init=%p ctrl=%p kill=%p player=%p)",
                 (void *)f_stage_init, (void *)f_stage_ctrl,
                 (void *)f_stage_kill, (void *)f_player_init);
        return false;
    }

    bool ok = true;
    ok &= hook_install((void *)f_player_init, (void *)hook_Player_init, (void **)&orig_Player_init, "PlayerActorHakoniwa::init");
    ok &= hook_install((void *)f_stage_init, (void *)hook_StageScene_init, (void **)&orig_StageScene_init, "StageScene::init");
    ok &= hook_install((void *)f_stage_ctrl, (void *)hook_StageScene_control, (void **)&orig_StageScene_control, "StageScene::control");
    ok &= hook_install((void *)f_stage_kill, (void *)hook_StageScene_kill, (void **)&orig_StageScene_kill, "StageScene::kill");
    return ok;
}

void game_v141_get_snapshot(GameSnapshot *out) {
    if (!out) return;
    EnterCriticalSection(&g_state_cs);
    *out = g_snap;
    LeaveCriticalSection(&g_state_cs);
}
