#include "game_v141.h"
#include "hook.h"
#include "coop_log.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

typedef const char *(*pfn_odyssey_stage_name)(void);
typedef bool (*pfn_odyssey_player_position)(float out[3]);

static pfn_odyssey_stage_name fn_stage_name = NULL;
static pfn_odyssey_player_position fn_player_pos = NULL;

static GuestFn orig_StageScene_init = NULL;
static GuestFn orig_StageScene_control = NULL;
static GuestFn orig_StageScene_kill = NULL;
static GuestFn orig_Player_init = NULL;

// Guest helpers invoked on the game main thread via saved Cpu state
static GuestFn fn_operator_new = NULL;
static GuestFn fn_live_actor_ctor = NULL;
static GuestFn fn_init_mario_model = NULL;
static GuestFn fn_make_actor_alive = NULL;
static GuestFn fn_make_actor_dead = NULL;
static GuestFn fn_live_actor_movement = NULL;
static GuestFn fn_live_actor_calc_anim = NULL;
static GuestFn fn_try_start_action = NULL;
static GuestFn fn_get_skl_anim_name = NULL;

static CRITICAL_SECTION g_state_cs;
static GameSnapshot g_snap;

typedef struct {
    uint64_t actor;
    bool is_alive;
    char last_anim[32];
    PuppetTarget target;
} PuppetSlot;

static PuppetSlot g_puppets[COOP_MAX_PUPPETS];
static uint64_t g_str_buf = 0; // guest-heap 256-byte scratch buffer for C strings
static bool g_test_puppet_env = false;

static bool g_tp_pending = false;
static float g_tp_pos[3] = {0, 0, 0};

static inline bool is_valid_ptr(uint64_t p) {
    return p >= 0x10000000ULL && p < 0x0000800000000000ULL;
}

static uint64_t call_guest(Cpu *c, GuestFn fn,
                           uint64_t x0, uint64_t x1, uint64_t x2,
                           uint64_t x3, uint64_t x4, uint64_t x5) {
    if (!c || !fn) return 0;
    Cpu saved = *c;
    c->sp = saved.sp & ~15ULL;
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[4] = x4;
    c->x[5] = x5;
    fn(c);
    uint64_t ret = c->x[0];
    *c = saved;
    return ret;
}

static uint64_t get_player_from_scene(uint64_t scene) {
    if (!is_valid_ptr(scene)) return 0;
    uint64_t kit = *(const uint64_t *)(uintptr_t)(scene + 0x90);
    if (!is_valid_ptr(kit)) return 0;
    uint64_t holder = *(const uint64_t *)(uintptr_t)(kit + 0x98);
    if (!is_valid_ptr(holder)) return 0;
    uint32_t count = *(const uint32_t *)(uintptr_t)(holder + 0x08);
    if (count == 0 || count > 16) return 0;
    uint64_t arr = *(const uint64_t *)(uintptr_t)(holder + 0x00);
    if (!is_valid_ptr(arr)) return 0;
    return *(const uint64_t *)(uintptr_t)(arr);
}

static bool read_actor_pose(uint64_t actor, float out_pos[3], float out_quat[4]) {
    if (!is_valid_ptr(actor)) return false;
    uint64_t pose_keeper = *(const uint64_t *)(uintptr_t)(actor + 0x50);
    if (!is_valid_ptr(pose_keeper)) return false;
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

static bool write_actor_pose(uint64_t actor, const float pos[3], const float quat[4]) {
    if (!is_valid_ptr(actor)) return false;
    uint64_t pose_keeper = *(const uint64_t *)(uintptr_t)(actor + 0x50);
    if (!is_valid_ptr(pose_keeper)) return false;
    float *trans = (float *)(uintptr_t)(pose_keeper + 0x08);
    trans[0] = pos[0];
    trans[1] = pos[1];
    trans[2] = pos[2];
    if (quat) {
        float *q = (float *)(uintptr_t)(pose_keeper + 0x14);
        q[0] = quat[0];
        q[1] = quat[1];
        q[2] = quat[2];
        q[3] = quat[3];
    }
    return true;
}

static void read_player_anim(Cpu *c, uint64_t player, char out_anim[32]) {
    out_anim[0] = '\0';
    if (!is_valid_ptr(player) || !fn_get_skl_anim_name) return;
    // PlayerActorHakoniwa+0x158 -> PlayerModelHolder, +0x10 -> Entry*, +0x98 -> LiveActor*
    uint64_t model_holder = *(const uint64_t *)(uintptr_t)(player + 0x158);
    if (!is_valid_ptr(model_holder)) return;
    uint64_t entry = *(const uint64_t *)(uintptr_t)(model_holder + 0x10);
    if (!is_valid_ptr(entry)) return;
    uint64_t model_actor = *(const uint64_t *)(uintptr_t)(entry + 0x98);
    if (!is_valid_ptr(model_actor)) return;
    uint64_t model_keeper = *(const uint64_t *)(uintptr_t)(model_actor + 0x88);
    if (!is_valid_ptr(model_keeper)) return;

    uint64_t name_ptr = call_guest(c, fn_get_skl_anim_name, model_actor, 0, 0, 0, 0, 0);
    if (!is_valid_ptr(name_ptr)) return;
    const char *s = (const char *)(uintptr_t)name_ptr;
    size_t i = 0;
    for (; i < 31 && s[i] >= 0x20 && s[i] <= 0x7e; i++) {
        out_anim[i] = s[i];
    }
    out_anim[i] = '\0';
}

static void spawn_puppet_pool(Cpu *c, uint64_t info) {
    if (!fn_operator_new || !fn_live_actor_ctor || !fn_init_mario_model || !is_valid_ptr(info)) {
        return;
    }

    g_str_buf = call_guest(c, fn_operator_new, 256, 0, 0, 0, 0, 0);
    int ready = 0;
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        uint64_t actor = call_guest(c, fn_operator_new, 0x108, 0, 0, 0, 0, 0);
        if (!is_valid_ptr(actor)) break;
        call_guest(c, fn_live_actor_ctor, actor, SMO141_STR_MARIO, 0, 0, 0, 0);
        call_guest(c, fn_init_mario_model, actor, info,
                   SMO141_STR_MARIO, SMO141_STR_MARIO, 0, 0);

        EnterCriticalSection(&g_state_cs);
        g_puppets[i].actor = actor;
        g_puppets[i].is_alive = false;
        g_puppets[i].last_anim[0] = '\0';
        LeaveCriticalSection(&g_state_cs);
        ready++;
    }

    EnterCriticalSection(&g_state_cs);
    g_snap.puppets_ready = ready;
    LeaveCriticalSection(&g_state_cs);

    coop_log("[puppet] spawned %d Mario puppets (slot0=%#llx, str_buf=%#llx)",
             ready, (unsigned long long)g_puppets[0].actor, (unsigned long long)g_str_buf);
}

static void update_puppets(Cpu *c, const float local_pos[3], const float local_quat[4], const char *local_anim) {
    int active_count = 0;

    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        PuppetTarget tgt;
        uint64_t actor = 0;
        bool was_alive = false;

        EnterCriticalSection(&g_state_cs);
        actor = g_puppets[i].actor;
        was_alive = g_puppets[i].is_alive;
        if (i == 0 && g_test_puppet_env) {
            tgt.active = true;
            tgt.pos[0] = local_pos[0] + 180.0f;
            tgt.pos[1] = local_pos[1];
            tgt.pos[2] = local_pos[2];
            memcpy(tgt.quat, local_quat, sizeof(tgt.quat));
            strncpy(tgt.anim_name, (local_anim && local_anim[0]) ? local_anim : "Wait", sizeof(tgt.anim_name) - 1);
            tgt.anim_name[sizeof(tgt.anim_name) - 1] = '\0';
        } else {
            tgt = g_puppets[i].target;
        }
        LeaveCriticalSection(&g_state_cs);

        if (!is_valid_ptr(actor)) continue;

        if (tgt.active) {
            active_count++;
            if (!was_alive && fn_make_actor_alive) {
                write_actor_pose(actor, tgt.pos, tgt.quat);
                call_guest(c, fn_make_actor_alive, actor, 0, 0, 0, 0, 0);
                EnterCriticalSection(&g_state_cs);
                g_puppets[i].is_alive = true;
                g_puppets[i].last_anim[0] = '\0';
                LeaveCriticalSection(&g_state_cs);
                coop_log("[puppet] slot %d alive @ (%.1f, %.1f, %.1f) anim='%s'",
                         i, tgt.pos[0], tgt.pos[1], tgt.pos[2], tgt.anim_name);
            } else {
                write_actor_pose(actor, tgt.pos, tgt.quat);
            }

            const char *anim = tgt.anim_name[0] ? tgt.anim_name : "Wait";
            if (fn_try_start_action && is_valid_ptr(g_str_buf)) {
                char *dst = (char *)(uintptr_t)g_str_buf;
                strncpy(dst, anim, 31);
                dst[31] = '\0';
                call_guest(c, fn_try_start_action, actor, g_str_buf, 0, 0, 0, 0);
            }

            if (fn_live_actor_calc_anim) {
                call_guest(c, fn_live_actor_calc_anim, actor, 0, 0, 0, 0, 0);
            }
        } else if (was_alive && fn_make_actor_dead) {
            call_guest(c, fn_make_actor_dead, actor, 0, 0, 0, 0, 0);
            EnterCriticalSection(&g_state_cs);
            g_puppets[i].is_alive = false;
            g_puppets[i].last_anim[0] = '\0';
            LeaveCriticalSection(&g_state_cs);
            coop_log("[puppet] slot %d hidden", i);
        }
    }

    EnterCriticalSection(&g_state_cs);
    g_snap.puppets_active = active_count;
    LeaveCriticalSection(&g_state_cs);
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

    // Spawn 3D Mario puppets while ActorInitInfo & LiveActorKit heaps are active
    spawn_puppet_pool(c, info);
}

static void hook_StageScene_init(Cpu *c) {
    uint64_t scene = c->x[0];
    EnterCriticalSection(&g_state_cs);
    g_snap.stage_scene = scene;
    g_snap.in_stage = false;
    g_snap.ticks = 0;
    g_snap.puppets_ready = 0;
    g_snap.puppets_active = 0;
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        g_puppets[i].actor = 0;
        g_puppets[i].is_alive = false;
        g_puppets[i].last_anim[0] = '\0';
    }
    g_str_buf = 0;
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
    int pready = g_snap.puppets_ready;
    LeaveCriticalSection(&g_state_cs);

    coop_log("[game] StageScene::init done scene=%#llx stage='%s' player=%#llx puppets=%d",
             (unsigned long long)scene,
             sname ? sname : "",
             (unsigned long long)p_now,
             pready);
}

static void hook_StageScene_control(Cpu *c) {
    orig_StageScene_control(c);

    uint64_t player = g_snap.player_actor;

    // Apply any pending local teleport request on the game main thread
    bool do_tp = false;
    float tp[3] = {0, 0, 0};
    EnterCriticalSection(&g_state_cs);
    if (g_tp_pending) {
        do_tp = true;
        memcpy(tp, g_tp_pos, sizeof(tp));
        g_tp_pending = false;
    }
    LeaveCriticalSection(&g_state_cs);
    if (do_tp && is_valid_ptr(player)) {
        write_actor_pose(player, tp, NULL);
        coop_log("[game] teleported local Mario to (%.1f, %.1f, %.1f)", tp[0], tp[1], tp[2]);
    }

    float pos[3] = {0, 0, 0};
    float quat[4] = {0, 0, 0, 1};
    bool got = read_actor_pose(player, pos, quat);
    if (!got && fn_player_pos) {
        got = fn_player_pos(pos);
    }

    char anim[32] = {0};
    read_player_anim(c, player, anim);

    update_puppets(c, pos, quat, anim);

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
    if (anim[0]) {
        strncpy(g_snap.anim_name, anim, sizeof(g_snap.anim_name) - 1);
        g_snap.anim_name[sizeof(g_snap.anim_name) - 1] = '\0';
    }
    if (got) {
        memcpy(g_snap.pos, pos, sizeof(pos));
        memcpy(g_snap.quat, quat, sizeof(quat));
    }
    LeaveCriticalSection(&g_state_cs);

    if (ticks_now == 1 || ticks_now == 30 || (ticks_now % 180) == 0) {
        coop_log("[game] tick=%llu stage='%s' pos=(%.1f, %.1f, %.1f) anim='%s' puppets=%d/%d",
                 (unsigned long long)ticks_now,
                 g_snap.stage_name,
                 pos[0], pos[1], pos[2],
                 anim,
                 g_snap.puppets_active, g_snap.puppets_ready);
    }
}

static void hook_StageScene_kill(Cpu *c) {
    coop_log("[game] StageScene::kill scene=%#llx stage='%s'",
             (unsigned long long)c->x[0], g_snap.stage_name);
    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = false;
    g_snap.player_actor = 0;
    g_snap.actor_init_info = 0;
    g_snap.puppets_ready = 0;
    g_snap.puppets_active = 0;
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        g_puppets[i].actor = 0;
        g_puppets[i].is_alive = false;
        g_puppets[i].last_anim[0] = '\0';
    }
    g_str_buf = 0;
    LeaveCriticalSection(&g_state_cs);
    orig_StageScene_kill(c);
}

bool game_v141_init(const GameLibTables *tables) {
    InitializeCriticalSection(&g_state_cs);
    memset(&g_snap, 0, sizeof(g_snap));
    memset(g_puppets, 0, sizeof(g_puppets));
    g_snap.quat[3] = 1.0f;

    const char *tp = getenv("ODYSSEY_COOP_TEST_PUPPET");
    g_test_puppet_env = (tp && tp[0] == '1');

    HMODULE exe = GetModuleHandleA(NULL);
    if (exe) {
        fn_stage_name = (pfn_odyssey_stage_name)GetProcAddress(exe, "odyssey_stage_name");
        fn_player_pos = (pfn_odyssey_player_position)GetProcAddress(exe, "odyssey_player_position");
    }

    GuestFn f_stage_init  = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_INIT);
    GuestFn f_stage_ctrl  = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_CONTROL);
    GuestFn f_stage_kill  = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_KILL);
    GuestFn f_player_init = hook_find_guest_fn(tables, "main", SMO141_PLAYER_INIT);

    fn_operator_new        = hook_find_guest_fn(tables, "main", SMO141_OPERATOR_NEW);
    fn_live_actor_ctor     = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_CTOR);
    fn_init_mario_model    = hook_find_guest_fn(tables, "main", SMO141_INIT_MARIO_MODEL_ACTOR);
    fn_make_actor_alive    = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_MAKE_ALIVE);
    fn_make_actor_dead     = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_MAKE_DEAD);
    fn_live_actor_movement = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_MOVEMENT);
    fn_live_actor_calc_anim= hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_CALC_ANIM);
    fn_try_start_action    = hook_find_guest_fn(tables, "main", SMO141_TRY_START_ACTION);
    fn_get_skl_anim_name   = hook_find_guest_fn(tables, "main", SMO141_GET_SKL_ANIM_NAME);

    coop_log("[game] puppet fns: new=%p ctor=%p initMario=%p alive=%p dead=%p calcAnim=%p tryAct=%p getAnim=%p",
             (void *)fn_operator_new, (void *)fn_live_actor_ctor,
             (void *)fn_init_mario_model, (void *)fn_make_actor_alive,
             (void *)fn_make_actor_dead, (void *)fn_live_actor_calc_anim,
             (void *)fn_try_start_action, (void *)fn_get_skl_anim_name);

    if (!f_stage_init || !f_stage_ctrl || !f_stage_kill || !f_player_init) {
        coop_log("[game] missing guest fns (init=%p ctrl=%p kill=%p player=%p)",
                 (void *)f_stage_init, (void *)f_stage_ctrl,
                 (void *)f_stage_kill, (void *)f_player_init);
        return false;
    }

    bool ok = true;
    ok &= hook_install((void *)f_player_init, (void *)hook_Player_init, (void **)&orig_Player_init, "PlayerActorHakoniwa::initPlayer");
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

void game_v141_set_puppet(int slot, const PuppetTarget *target) {
    if (slot < 0 || slot >= COOP_MAX_PUPPETS || !target) return;
    EnterCriticalSection(&g_state_cs);
    g_puppets[slot].target = *target;
    LeaveCriticalSection(&g_state_cs);
}

void game_v141_request_teleport(const float pos[3]) {
    if (!pos) return;
    EnterCriticalSection(&g_state_cs);
    g_tp_pos[0] = pos[0];
    g_tp_pos[1] = pos[1];
    g_tp_pos[2] = pos[2];
    g_tp_pending = true;
    LeaveCriticalSection(&g_state_cs);
}
