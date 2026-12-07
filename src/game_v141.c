#include "game_v141.h"
#include "net.h"
#include "config.h"
#include "hook.h"
#include "coop_log.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef const char *(*pfn_odyssey_stage_name)(void);
typedef bool (*pfn_odyssey_player_position)(float out[3]);
typedef bool (*pfn_odyssey_map_open)(void);

static pfn_odyssey_stage_name fn_stage_name = NULL;
static pfn_odyssey_player_position fn_player_pos = NULL;
static pfn_odyssey_map_open fn_map_open = NULL;

static GuestFn orig_StageScene_init = NULL;
static GuestFn orig_StageScene_control = NULL;
static GuestFn orig_StageScene_kill = NULL;
static GuestFn orig_Player_init = NULL;
static GuestFn orig_HackCap_init = NULL;
static GuestFn orig_Shine_init = NULL;
static GuestFn orig_SetGotShine = NULL;
static GuestFn orig_Checkpoint_init = NULL;
static GuestFn orig_Checkpoint_exeGet = NULL;
static GuestFn orig_Switch_on = NULL;
static GuestFn orig_Switch_off = NULL;
static GuestFn orig_CreatePlacementActor = NULL;
static GuestFn orig_AddCoin = NULL;
static GuestFn orig_AddCoinCollect = NULL;
static GuestFn orig_MapUpdateIconPos = NULL;

// Guest helpers invoked on the game main thread via saved Cpu state
static GuestFn fn_operator_new = NULL;
static GuestFn fn_heap_get_cur = NULL;
static GuestFn fn_heap_set_cur = NULL;
static GuestFn fn_live_actor_ctor = NULL;
static GuestFn fn_init_mario_model = NULL;
static GuestFn fn_init_actor_archive = NULL;
static GuestFn fn_make_actor_alive = NULL;
static GuestFn fn_make_actor_dead = NULL;
static GuestFn fn_live_actor_movement = NULL;
static GuestFn fn_live_actor_calc_anim = NULL;
static GuestFn fn_start_action = NULL;
static GuestFn fn_try_start_action_ret = NULL;
static GuestFn fn_try_start_action = NULL;
static GuestFn fn_start_mcl_anim = NULL;
static GuestFn fn_is_mcl_anim = NULL;
static GuestFn fn_get_skl_anim_name = NULL;
static GuestFn fn_hide_model = NULL;
static GuestFn fn_show_model = NULL;
static GuestFn fn_is_exist_shape = NULL;
static GuestFn fn_set_shape_vis = NULL;
static GuestFn fn_try_get_sub_actor = NULL;
static GuestFn fn_al_set_nerve = NULL;
static GuestFn fn_al_is_first_step = NULL;
static GuestFn fn_byaml_try_get_str = NULL;
static GuestFn fn_get_game_data_holder = NULL;
static GuestFn fn_get_scenario_no = NULL;
static GuestFn fn_is_got_shine = NULL;
static GuestFn fn_change_stage_info_ctor = NULL;
static GuestFn fn_try_change_next_stage = NULL;
static GuestFn fn_get_view_mtx = NULL;
static GuestFn fn_get_proj_mtx = NULL;
static GuestFn fn_al_set_velocity = NULL;
static GuestFn fn_player_get_body_name = NULL;
static GuestFn fn_player_get_cap_name = NULL;

static CRITICAL_SECTION g_state_cs;
static volatile LONG g_state_cs_init = 0;
static GameSnapshot g_snap;

static void ensure_state_cs(void) {
    if (InterlockedCompareExchange(&g_state_cs_init, 1, 0) == 0) {
        InitializeCriticalSection(&g_state_cs);
        InterlockedExchange(&g_state_cs_init, 2);
    } else {
        while (InterlockedCompareExchange(&g_state_cs_init, 2, 2) != 2) Sleep(0);
    }
}

typedef struct {
    uint64_t actor;
    uint64_t luigi_actor;
    bool using_luigi;
    bool is_alive;
    bool wearing_cap;
    char last_anim[32];
    char cur_body[24];
    char cur_cap[24];
    uint64_t cap_actor;
    bool cap_alive;
    PuppetTarget target;
} PuppetSlot;

static PuppetSlot g_puppets[COOP_MAX_PUPPETS];

// Guest-heap 512-byte scratch buffer layout:
//   [0..127]   transient C strings (anim name, warp stage name)
//   [128..159] "Id" key string for ByamlIter
//   [160..167] uint64_t out_ptr for ByamlIter::tryGetStringByKey
//   [192..207] sead::SafeString { vtable_ptr, "MarioCap" } for initActorWithArchiveName
//   [256..319] remote puppet body_name string
//   [320..383] remote puppet cap_name string
//   [384..399] float vel[3] for al::setVelocity
static uint64_t g_str_buf = 0;
static uint64_t g_warp_info_buf = 0;
static uint64_t g_saved_init_info = 0;
static uint64_t g_scene_heap = 0;

static bool g_test_puppet_env = false;
static float g_spawn_offset_x = 0.0f;
static bool g_spawn_offset_applied = false;

static bool g_opt_auto_follow = true;
static bool g_opt_player_bounce = true;

// Local costume & movement tracking
static char g_local_body[24] = "Mario";
static char g_local_cap[24] = "Mario";
static bool g_has_prev_pos = false;
static float g_prev_pos[3] = {0, 0, 0};
static double g_last_bounce_time = 0.0;

// Track live stage Shines & CheckpointFlags
#define MAX_STAGE_SHINES 96
#define MAX_STAGE_FLAGS  32
static uint64_t g_stage_shines[MAX_STAGE_SHINES];
static int g_stage_shine_count = 0;
static uint64_t g_stage_flags[MAX_STAGE_FLAGS];
static int g_stage_flag_count = 0;

// Track placed Enemies, Bosses, and Purple Coins (CoinCollect)
#define MAX_PLACED_ACTORS 256
typedef struct {
    uint64_t actor;
    uint32_t id_hash;
    char obj_id[COOP_OBJID_LEN];
    char unit_name[32];
    bool is_boss;
    bool is_enemy;
    bool is_coin_collect;
    bool was_alive;
    bool reported_dead;
    uint64_t last_nerve;
    uint32_t last_remote_nerve_rva;
} PlacedActor;

static PlacedActor g_placed[MAX_PLACED_ACTORS];
static int g_placed_count = 0;
static int g_boss_count = 0;
static int g_enemy_count = 0;

static uint64_t g_game_data_holder = 0;
static uint64_t g_switch_director = 0;
static uint64_t g_local_hackcap = 0;
static bool g_applying_remote = false;
static double g_last_world_sync_tx = 0.0;
static double g_last_map_update_sec = 0.0;

// Teleport, Cross-Stage Warp, Post-Warp Auto-TP & Auto-Follow Host
static bool g_tp_pending = false;
static float g_tp_pos[3] = {0, 0, 0};
static bool g_warp_pending = false;
static char g_warp_stage[COOP_STAGE_LEN] = {0};
static int32_t g_warp_scenario = -1;
static uint8_t g_post_warp_peer_id = 0;
static int g_post_warp_ticks = 0;
static char g_last_autofollow_stage[COOP_STAGE_LEN] = {0};
static double g_last_autofollow_time = 0.0;

static inline bool is_valid_ptr(uint64_t p) {
    return p >= 0x10000000ULL && p < 0x0000800000000000ULL;
}

static bool safe_copy_guest_cstr(uint64_t ptr, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!is_valid_ptr(ptr)) return false;
    const char *s = (const char *)(uintptr_t)ptr;
    size_t i = 0;
    for (; i + 1 < cap && s[i] >= 0x20 && s[i] <= 0x7e; i++) {
        out[i] = s[i];
    }
    out[i] = '\0';
    return i > 0;
}

static uint64_t call_guest7(Cpu *c, GuestFn fn,
                            uint64_t x0, uint64_t x1, uint64_t x2,
                            uint64_t x3, uint64_t x4, uint64_t x5, uint64_t x6) {
    if (!c || !fn) return 0;
    Cpu saved = *c;
    c->sp = saved.sp & ~15ULL;
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[4] = x4;
    c->x[5] = x5;
    c->x[6] = x6;
    fn(c);
    uint64_t ret = c->x[0];
    *c = saved;
    return ret;
}

static uint64_t call_guest(Cpu *c, GuestFn fn,
                           uint64_t x0, uint64_t x1, uint64_t x2,
                           uint64_t x3, uint64_t x4, uint64_t x5) {
    return call_guest7(c, fn, x0, x1, x2, x3, x4, x5, 0);
}

static uint64_t get_heap_mgr(void) {
    uint64_t got_addr = *(const uint64_t *)(uintptr_t)SMO141_HEAP_MGR_GOT;
    if (!is_valid_ptr(got_addr)) return 0;
    uint64_t mgr = *(const uint64_t *)(uintptr_t)got_addr;
    return is_valid_ptr(mgr) ? mgr : 0;
}

static uint64_t push_scene_heap(Cpu *c, bool *out_switched) {
    if (out_switched) *out_switched = false;
    if (!c || !is_valid_ptr(g_scene_heap) || !fn_heap_set_cur) return 0;
    uint64_t mgr = get_heap_mgr();
    if (!mgr) return 0;
    uint64_t prev = call_guest(c, fn_heap_set_cur, mgr, g_scene_heap, 0, 0, 0, 0);
    if (out_switched) *out_switched = true;
    return prev;
}

static void pop_scene_heap(Cpu *c, uint64_t prev_heap, bool switched) {
    if (!switched || !c || !fn_heap_set_cur) return;
    uint64_t mgr = get_heap_mgr();
    if (!mgr) return;
    call_guest(c, fn_heap_set_cur, mgr, prev_heap, 0, 0, 0, 0);
}

static bool ensure_str_buf(Cpu *c) {
    if (is_valid_ptr(g_str_buf)) return true;
    if (!fn_operator_new) return false;
    bool sw = false;
    uint64_t prev_h = push_scene_heap(c, &sw);
    g_str_buf = call_guest(c, fn_operator_new, 512, 0, 0, 0, 0, 0);
    pop_scene_heap(c, prev_h, sw);
    if (!is_valid_ptr(g_str_buf)) {
        g_str_buf = 0;
        return false;
    }
    memset((void *)(uintptr_t)g_str_buf, 0, 512);
    memcpy((void *)(uintptr_t)(g_str_buf + 128), "Id", 3);
    return true;
}

static bool is_actor_dead(uint64_t actor) {
    if (!is_valid_ptr(actor)) return true;
    uint64_t flags = *(const uint64_t *)(uintptr_t)(actor + 0x100);
    if (!is_valid_ptr(flags)) return true;
    return (*(const uint8_t *)(uintptr_t)flags) != 0;
}

static uint64_t get_actor_nerve(uint64_t actor) {
    if (!is_valid_ptr(actor)) return 0;
    uint64_t nk = *(const uint64_t *)(uintptr_t)(actor + 0x90);
    if (!is_valid_ptr(nk)) return 0;
    uint64_t cur = *(const uint64_t *)(uintptr_t)(nk + 0x08);
    return is_valid_ptr(cur) ? cur : 0;
}

static bool is_boss_sync_nerve(uint64_t nerve) {
    if (!is_valid_ptr(nerve)) return false;
    if (nerve < SMO141_MAIN_BASE || nerve >= SMO141_MAIN_BASE + 0x02000000ULL) return false;
    uint64_t vt = *(const uint64_t *)(uintptr_t)nerve;
    if (!is_valid_ptr(vt)) return false;
    uint64_t ti = *(const uint64_t *)(uintptr_t)(vt - 8);
    if (!is_valid_ptr(ti)) return false;
    uint64_t name_ptr = *(const uint64_t *)(uintptr_t)(ti + 8);
    char rtti[96];
    if (!safe_copy_guest_cstr(name_ptr, rtti, sizeof(rtti))) return false;
    return (strstr(rtti, "Damage") != NULL) ||
           (strstr(rtti, "BlowDown") != NULL) ||
           (strstr(rtti, "Dead") != NULL) ||
           (strstr(rtti, "EndDemo") != NULL) ||
           (strstr(rtti, "Break") != NULL) ||
           (strstr(rtti, "Swoon") != NULL) ||
           (strstr(rtti, "Stun") != NULL);
}

static bool str_starts_with(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool classify_unit_name(const char *u, bool *out_boss, bool *out_enemy, bool *out_coin_collect) {
    *out_boss = false;
    *out_enemy = false;
    *out_coin_collect = false;
    if (!u || !u[0]) return false;

    if (str_starts_with(u, "CoinCollect") && !strstr(u, "Empty")) {
        *out_coin_collect = true;
        return true;
    }

    if (strstr(u, "Bullet") || strstr(u, "Beam") || strstr(u, "ShockWave") || strstr(u, "Parts")) {
        return false;
    }

    static const char *const kBossPrefixes[] = {
        "Boss", "Koopa", "Breeda", "Mofumofu", "Topper", "Hariet", "Spewart",
        "Rango", "RoboBrood", "Gamagama", "GiantWanderBoss", "ElectricDragon",
        NULL
    };
    for (int i = 0; kBossPrefixes[i]; i++) {
        if (str_starts_with(u, kBossPrefixes[i])) {
            *out_boss = true;
            return true;
        }
    }

    static const char *const kEnemyPrefixes[] = {
        "Kuribo", "Nokonoko", "Pakkun", "Packun", "Wanwan", "Killer",
        "HammerBros", "FireBros", "Jugem", "Togezo", "Patapata", "Gesso",
        "Pukupuku", "Bubble", "Senobi", "Tank", "Megane", "Tsukkun",
        "Karon", "Buru", "Gamane", "Mummy", "Byugo", "Metbo", "TogeMetbo",
        "Hosui", "TRex", "Frog", "BombHei", "Chorobon", "Choropoo",
        "Dossun", "Hanachan", "Kameck", "Sanbo", "Teresa", "TropicalWiggler",
        "BazookaElectric", "FireBlower", "IceBlower", "Fukankun", "Fugumannen",
        NULL
    };
    for (int i = 0; kEnemyPrefixes[i]; i++) {
        if (str_starts_with(u, kEnemyPrefixes[i])) {
            *out_enemy = true;
            return true;
        }
    }
    return false;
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
    if (out_quat) {
        out_quat[0] = quat[0];
        out_quat[1] = quat[1];
        out_quat[2] = quat[2];
        out_quat[3] = quat[3];
    }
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
    uint64_t model_holder = *(const uint64_t *)(uintptr_t)(player + 0x158);
    if (!is_valid_ptr(model_holder)) return;
    uint64_t entry = *(const uint64_t *)(uintptr_t)(model_holder + 0x10);
    if (!is_valid_ptr(entry)) return;
    uint64_t model_actor = *(const uint64_t *)(uintptr_t)(entry + 0x98);
    if (!is_valid_ptr(model_actor)) return;
    uint64_t model_keeper = *(const uint64_t *)(uintptr_t)(model_actor + 0x88);
    if (!is_valid_ptr(model_keeper)) return;

    uint64_t name_ptr = call_guest(c, fn_get_skl_anim_name, model_actor, 0, 0, 0, 0, 0);
    safe_copy_guest_cstr(name_ptr, out_anim, 32);
}

static void hide_actor_model_safe(Cpu *c, uint64_t actor) {
    if (!is_valid_ptr(actor) || !fn_hide_model) return;
    uint64_t mk = *(const uint64_t *)(uintptr_t)(actor + 0x88);
    if (!is_valid_ptr(mk)) return;
    uint64_t mc = *(const uint64_t *)(uintptr_t)(mk + 0x10);
    if (!is_valid_ptr(mc)) return;
    call_guest(c, fn_hide_model, actor, 0, 0, 0, 0, 0);
}

static void show_actor_model_safe(Cpu *c, uint64_t actor) {
    if (!is_valid_ptr(actor) || !fn_show_model) return;
    uint64_t mk = *(const uint64_t *)(uintptr_t)(actor + 0x88);
    if (!is_valid_ptr(mk)) return;
    uint64_t mc = *(const uint64_t *)(uintptr_t)(mk + 0x10);
    if (!is_valid_ptr(mc)) return;
    call_guest(c, fn_show_model, actor, 0, 0, 0, 0, 0);
}

static void set_shape_vis_if_exist(Cpu *c, uint64_t sub, uint64_t name_addr, bool vis) {
    if (!is_valid_ptr(sub) || !fn_is_exist_shape || !fn_set_shape_vis) return;
    if (!is_valid_ptr(*(const uint64_t *)(uintptr_t)(sub + 0x88))) return;
    if ((call_guest(c, fn_is_exist_shape, sub, name_addr, 0, 0, 0, 0) & 1ULL) != 0) {
        call_guest(c, fn_set_shape_vis, sub, name_addr, vis ? 1ULL : 0ULL, 0, 0, 0);
    }
}

static void apply_mario_cap_visibility(Cpu *c, uint64_t actor, bool wearing_cap) {
    if (!is_valid_ptr(actor) || !fn_try_get_sub_actor) return;
    uint64_t head = call_guest(c, fn_try_get_sub_actor, actor, SMO141_STR_SUB_HEAD, 0, 0, 0, 0);
    uint64_t hair = call_guest(c, fn_try_get_sub_actor, actor, SMO141_STR_SUB_HAIR, 0, 0, 0, 0);
    bool has_hair_sub = is_valid_ptr(hair);

    if (is_valid_ptr(head)) {
        // Exact PlayerModelChanger logic (0x3e9230 & 0x3e9280):
        // hide capless fluffy "Hair" when wearing the cap so it never clips through the hat!
        set_shape_vis_if_exist(c, head, SMO141_STR_SHAPE_CAP,      wearing_cap);
        set_shape_vis_if_exist(c, head, SMO141_STR_SHAPE_CAP_HAIR, has_hair_sub ? false : wearing_cap);
        set_shape_vis_if_exist(c, head, SMO141_STR_SHAPE_HAIR,     has_hair_sub ? false : !wearing_cap);
    }
    if (has_hair_sub) {
        set_shape_vis_if_exist(c, hair, SMO141_STR_SHAPE_CAP_HAIR, wearing_cap);
        set_shape_vis_if_exist(c, hair, SMO141_STR_SHAPE_HAIR,     !wearing_cap);
    }
}

static void kill_all_sub_actors_rec(Cpu *c, uint64_t actor, int depth) {
    if (!is_valid_ptr(actor) || depth > 3) return;
    uint64_t keeper = *(const uint64_t *)(uintptr_t)(actor + 0xe8);
    if (!is_valid_ptr(keeper)) return;
    int32_t count = *(const int32_t *)(uintptr_t)(keeper + 0x0c);
    uint64_t arr = *(const uint64_t *)(uintptr_t)(keeper + 0x10);
    if (count <= 0 || count > 32 || !is_valid_ptr(arr)) return;
    for (int k = 0; k < count; k++) {
        uint64_t info = *(const uint64_t *)(uintptr_t)(arr + (uint64_t)k * 8ULL);
        if (!is_valid_ptr(info)) continue;
        uint64_t sub = *(const uint64_t *)(uintptr_t)(info);
        if (is_valid_ptr(sub)) {
            kill_all_sub_actors_rec(c, sub, depth + 1);
            if (fn_make_actor_dead) {
                call_guest(c, fn_make_actor_dead, sub, 0, 0, 0, 0, 0);
            }
            hide_actor_model_safe(c, sub);
        }
    }
}

static void kill_all_sub_actors(Cpu *c, uint64_t actor) {
    kill_all_sub_actors_rec(c, actor, 0);
}

static bool is_locomotion_anim(const char *anim) {
    if (!anim || !anim[0]) return true;
    return strncmp(anim, "Run", 3) == 0 ||
           strncmp(anim, "Walk", 4) == 0 ||
           strncmp(anim, "Dash", 4) == 0 ||
           strncmp(anim, "Move", 4) == 0 ||
           strcmp(anim, "Wait") == 0;
}

static void start_mario_sub_actions(Cpu *c, uint64_t actor, const char *anim) {
    if (!is_valid_ptr(actor) || !is_valid_ptr(g_str_buf)) return;
    const char *safe_anim = (anim && anim[0]) ? anim : "Wait";
    char *dst = (char *)(uintptr_t)g_str_buf;
    strncpy(dst, safe_anim, 31);
    dst[31] = '\0';

    if (fn_try_start_action) {
        call_guest(c, fn_try_start_action, actor, g_str_buf, 0, 0, 0, 0);
    }

    if (!fn_try_get_sub_actor) return;
    bool keep_neutral_face = is_locomotion_anim(safe_anim);
    static const uint64_t kSubNames[5] = {
        SMO141_STR_SUB_FACE,
        SMO141_STR_SUB_EYE,
        SMO141_STR_SUB_HEAD,
        SMO141_STR_SUB_HANDL,
        SMO141_STR_SUB_HANDR,
    };
    for (int k = 0; k < 5; k++) {
        uint64_t sub = call_guest(c, fn_try_get_sub_actor, actor, kSubNames[k], 0, 0, 0, 0);
        if (!is_valid_ptr(sub)) continue;
        bool is_face_or_eye = (kSubNames[k] == SMO141_STR_SUB_FACE || kSubNames[k] == SMO141_STR_SUB_EYE);
        if (is_face_or_eye && keep_neutral_face) {
            // Match PlayerAnimator::updateAnim (0x3cdf70): keep Face/Eye neutral ("Wait") during Run/Walk/Dash
            // so Mario/Luigi doesn't open his mouth wide while jogging!
            if (fn_start_action) {
                call_guest(c, fn_start_action, sub, SMO141_STR_WAIT, 0, 0, 0, 0);
            }
        } else {
            bool started = false;
            if (fn_try_start_action_ret) {
                started = (call_guest(c, fn_try_start_action_ret, sub, g_str_buf, 0, 0, 0, 0) & 1ULL) != 0;
            } else if (fn_try_start_action) {
                call_guest(c, fn_try_start_action, sub, g_str_buf, 0, 0, 0, 0);
                started = true;
            }
            if (!started && fn_start_action) {
                call_guest(c, fn_start_action, sub, SMO141_STR_WAIT, 0, 0, 0, 0);
            }
        }
        if (kSubNames[k] == SMO141_STR_SUB_EYE && fn_is_mcl_anim && fn_start_mcl_anim) {
            uint64_t mk = *(const uint64_t *)(uintptr_t)(sub + 0x88);
            if (is_valid_ptr(mk) && is_valid_ptr(*(const uint64_t *)(uintptr_t)(mk + 0x30))) {
                if ((call_guest(c, fn_is_mcl_anim, sub, SMO141_STR_EYE_MOVE, 0, 0, 0, 0) & 1ULL) != 0) {
                    call_guest(c, fn_start_mcl_anim, sub, SMO141_STR_EYE_RESET, 0, 0, 0, 0);
                }
            }
        }
    }
}

static bool is_safe_costume_name(const char *s);

static uint64_t create_mario_puppet_actor(Cpu *c, uint64_t info, const char *body_name, const char *cap_name) {
    if (!fn_operator_new || !fn_live_actor_ctor || !fn_init_mario_model || !is_valid_ptr(info) || !ensure_str_buf(c)) {
        return 0;
    }
    const char *bn = is_safe_costume_name(body_name) ? body_name : "Mario";
    const char *cn = is_safe_costume_name(cap_name) ? cap_name : "Mario";
    char *b_dst = (char *)(uintptr_t)(g_str_buf + 256);
    char *c_dst = (char *)(uintptr_t)(g_str_buf + 320);
    strncpy(b_dst, bn, 63); b_dst[63] = '\0';
    strncpy(c_dst, cn, 63); c_dst[63] = '\0';

    uint64_t actor = call_guest(c, fn_operator_new, 0x108, 0, 0, 0, 0, 0);
    if (!is_valid_ptr(actor)) return 0;
    call_guest(c, fn_live_actor_ctor, actor, SMO141_STR_MARIO, 0, 0, 0, 0);
    call_guest(c, fn_init_mario_model, actor, info,
               g_str_buf + 256, g_str_buf + 320, 0, 0);
    start_mario_sub_actions(c, actor, "Wait");
    if (fn_make_actor_dead) {
        call_guest(c, fn_make_actor_dead, actor, 0, 0, 0, 0, 0);
    }
    kill_all_sub_actors(c, actor);
    return actor;
}

static void spawn_puppet_pool(Cpu *c, uint64_t info) {
    if (!fn_operator_new || !fn_live_actor_ctor || !fn_init_mario_model || !is_valid_ptr(info)) {
        return;
    }

    ensure_str_buf(c);
    if (!is_valid_ptr(g_warp_info_buf)) {
        uint64_t wb = call_guest(c, fn_operator_new, 0x278, 0, 0, 0, 0, 0);
        if (is_valid_ptr(wb)) g_warp_info_buf = wb;
    }

    bool can_spawn_caps = false;
    if (fn_init_actor_archive && is_valid_ptr(g_str_buf)) {
        uint64_t got_val = *(const uint64_t *)(uintptr_t)SMO141_SAFE_STRING_VT_GOT;
        if (is_valid_ptr(got_val)) {
            uint64_t *ss = (uint64_t *)(uintptr_t)(g_str_buf + 192);
            ss[0] = got_val + 0x10ULL;
            ss[1] = SMO141_STR_MARIO_CAP;
            can_spawn_caps = true;
        }
    }

    // Check currently connected peers so any friend already in-session gets their exact SMO costume on load
    NetSnapshot ns;
    net_get_snapshot(&ns);

    int ready = 0;
    int cap_ready = 0;
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        const char *want_body = "Mario";
        const char *want_cap  = "Mario";
        if (i < ns.remote_count && ns.peers[i].connected) {
            if (is_safe_costume_name(ns.peers[i].body_name)) want_body = ns.peers[i].body_name;
            if (is_safe_costume_name(ns.peers[i].cap_name))  want_cap  = ns.peers[i].cap_name;
        }

        uint64_t actor = create_mario_puppet_actor(c, info, want_body, want_cap);
        if (!is_valid_ptr(actor)) break;

        // Pre-spawn a standby Luigi actor for slot 0 while SceneResourceHeap is open so Luigi joins
        // mid-stage (e.g. BotLuigi or Player 2) swap instantly with zero mid-stage heap allocation.
        uint64_t luigi = 0;
        if (i == 0 && (strcmp(want_body, "MarioColorLuigi") != 0 || strcmp(want_cap, "MarioColorLuigi") != 0)) {
            luigi = create_mario_puppet_actor(c, info, "MarioColorLuigi", "MarioColorLuigi");
        }

        uint64_t cap = 0;
        if (can_spawn_caps) {
            cap = call_guest(c, fn_operator_new, 0x108, 0, 0, 0, 0, 0);
            if (is_valid_ptr(cap)) {
                call_guest(c, fn_live_actor_ctor, cap, SMO141_STR_MARIO_CAP, 0, 0, 0, 0);
                call_guest(c, fn_init_actor_archive, cap, info, g_str_buf + 192, SMO141_STR_DISPLAY, 0, 0);
                if (fn_make_actor_dead) {
                    call_guest(c, fn_make_actor_dead, cap, 0, 0, 0, 0, 0);
                }
                kill_all_sub_actors(c, cap);
                cap_ready++;
            } else {
                cap = 0;
            }
        }

        EnterCriticalSection(&g_state_cs);
        g_puppets[i].actor = actor;
        g_puppets[i].luigi_actor = luigi;
        g_puppets[i].using_luigi = false;
        g_puppets[i].is_alive = false;
        g_puppets[i].last_anim[0] = '\0';
        strncpy(g_puppets[i].cur_body, want_body, sizeof(g_puppets[i].cur_body) - 1);
        g_puppets[i].cur_body[sizeof(g_puppets[i].cur_body) - 1] = '\0';
        strncpy(g_puppets[i].cur_cap, want_cap, sizeof(g_puppets[i].cur_cap) - 1);
        g_puppets[i].cur_cap[sizeof(g_puppets[i].cur_cap) - 1] = '\0';
        g_puppets[i].cap_actor = cap;
        g_puppets[i].cap_alive = false;
        LeaveCriticalSection(&g_state_cs);
        ready++;
    }

    EnterCriticalSection(&g_state_cs);
    g_snap.puppets_ready = ready;
    g_snap.cap_puppets_ready = cap_ready;
    LeaveCriticalSection(&g_state_cs);

    coop_log("[puppet] spawned %d Mario puppets (+luigi0=%#llx) + %d Cappy puppets (slot0=%#llx cap0=%#llx)",
             ready,
             (unsigned long long)g_puppets[0].luigi_actor,
             cap_ready,
             (unsigned long long)g_puppets[0].actor,
             (unsigned long long)g_puppets[0].cap_actor);
}

static bool is_safe_costume_name(const char *s) {
    if (!s || !s[0]) return false;
    if (strncmp(s, "Mario", 5) != 0) return false;
    for (const char *p = s; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) {
            return false;
        }
    }
    return true;
}

// ---------- Remote Gameplay & World-State Application (game main thread) ----------

static void on_remote_shine_cb(const char *stage, const char *obj_id, const char *from_name, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || !obj_id || !obj_id[0]) return;
    coop_log("[sync] remote SHINE_GOT from '%s': stage='%s' obj='%s'",
             from_name ? from_name : "?", stage ? stage : "?", obj_id);

    g_applying_remote = true;
    for (int i = 0; i < g_stage_shine_count; i++) {
        uint64_t shine = g_stage_shines[i];
        if (!is_valid_ptr(shine)) continue;
        uint64_t sinfo = *(const uint64_t *)(uintptr_t)(shine + 0x1b8);
        if (!is_valid_ptr(sinfo)) continue;
        uint64_t obj_ptr = *(const uint64_t *)(uintptr_t)(sinfo + 0xa0);
        char cur_obj[COOP_OBJID_LEN];
        if (safe_copy_guest_cstr(obj_ptr, cur_obj, sizeof(cur_obj)) && strcmp(cur_obj, obj_id) == 0) {
            if (is_valid_ptr(g_game_data_holder) && orig_SetGotShine) {
                call_guest(c, orig_SetGotShine, g_game_data_holder, sinfo, 0, 0, 0, 0);
            }
            if (fn_make_actor_dead) {
                call_guest(c, fn_make_actor_dead, shine, 0, 0, 0, 0, 0);
            }
            coop_log("[sync] applied remote Moon '%s' in-world (shine=%#llx)", obj_id, (unsigned long long)shine);
            break;
        }
    }
    g_applying_remote = false;
}

static void on_remote_checkpoint_cb(const char *stage, const char *obj_id, const char *from_name, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || !obj_id || !obj_id[0]) return;
    coop_log("[sync] remote CHECKPOINT_GOT from '%s': stage='%s' obj='%s'",
             from_name ? from_name : "?", stage ? stage : "?", obj_id);

    g_applying_remote = true;
    for (int i = 0; i < g_stage_flag_count; i++) {
        uint64_t flag = g_stage_flags[i];
        if (!is_valid_ptr(flag)) continue;
        uint64_t obj_ptr = *(const uint64_t *)(uintptr_t)(flag + 0x128);
        char cur_obj[COOP_OBJID_LEN];
        if (safe_copy_guest_cstr(obj_ptr, cur_obj, sizeof(cur_obj)) && strcmp(cur_obj, obj_id) == 0) {
            uint8_t already = *(const uint8_t *)(uintptr_t)(flag + 0x134);
            if (!already && fn_al_set_nerve) {
                call_guest(c, fn_al_set_nerve, flag, SMO141_CHECKPOINT_NRV_GET, 0, 0, 0, 0);
                coop_log("[sync] activated remote CheckpointFlag '%s' (flag=%#llx)", obj_id, (unsigned long long)flag);
            }
            break;
        }
    }
    g_applying_remote = false;
}

static void on_remote_switch_cb(const char *stage, int32_t switch_no, bool is_on, const char *from_name, void *user) {
    (void)user;
    if (!is_valid_ptr(g_switch_director) || switch_no < 0) return;
    if (stage && stage[0] && g_snap.stage_name[0] && strcmp(stage, g_snap.stage_name) != 0) return;

    int32_t max_sw = *(const int32_t *)(uintptr_t)(g_switch_director + 0x14);
    uint64_t arr = *(const uint64_t *)(uintptr_t)(g_switch_director + 0x08);
    if (switch_no >= max_sw || !is_valid_ptr(arr)) return;

    uint8_t *slot = (uint8_t *)(uintptr_t)(arr + (uint64_t)switch_no * 16ULL + 8ULL);
    uint8_t want = is_on ? 1 : 0;
    if (*slot != want) {
        *slot = want;
        coop_log("[sync] applied remote StageSwitch #%d=%d from '%s'",
                 switch_no, (int)want, from_name ? from_name : "?");
    }
}

static void on_remote_actor_dead_cb(const char *stage, const char *obj_id, const char *from_name, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || !obj_id || !obj_id[0] || !fn_make_actor_dead) return;
    if (stage && stage[0] && g_snap.stage_name[0] && strcmp(stage, g_snap.stage_name) != 0) return;

    uint32_t h = net_hash_str(obj_id);
    g_applying_remote = true;
    for (int i = 0; i < g_placed_count; i++) {
        PlacedActor *a = &g_placed[i];
        if (a->id_hash == h && strcmp(a->obj_id, obj_id) == 0) {
            a->reported_dead = true;
            if (!is_actor_dead(a->actor)) {
                call_guest(c, fn_make_actor_dead, a->actor, 0, 0, 0, 0, 0);
                coop_log("[sync] killed remote %s '%s' (%s) from '%s'",
                         a->is_boss ? "boss" : "enemy", a->unit_name, a->obj_id,
                         from_name ? from_name : "?");
            }
            break;
        }
    }
    g_applying_remote = false;
}

static void on_remote_boss_nerve_cb(const char *stage, const char *obj_id, uint32_t nerve_rva, const char *from_name, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || !obj_id || !obj_id[0] || !fn_al_set_nerve) return;
    if (nerve_rva == 0 || nerve_rva >= 0x02000000U) return;
    if (stage && stage[0] && g_snap.stage_name[0] && strcmp(stage, g_snap.stage_name) != 0) return;

    uint64_t target_nerve = SMO141_MAIN_BASE + (uint64_t)nerve_rva;
    uint32_t h = net_hash_str(obj_id);
    g_applying_remote = true;
    for (int i = 0; i < g_placed_count; i++) {
        PlacedActor *a = &g_placed[i];
        if (a->is_boss && a->id_hash == h && strcmp(a->obj_id, obj_id) == 0) {
            if (!is_actor_dead(a->actor) && get_actor_nerve(a->actor) != target_nerve) {
                call_guest(c, fn_al_set_nerve, a->actor, target_nerve, 0, 0, 0, 0);
                a->last_nerve = target_nerve;
                a->last_remote_nerve_rva = nerve_rva;
                coop_log("[sync] applied remote boss nerve rva=%#x on '%s' from '%s'",
                         nerve_rva, a->unit_name, from_name ? from_name : "?");
            }
            break;
        }
    }
    g_applying_remote = false;
}

static void on_remote_coin_add_cb(int32_t amount, const char *from_name, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || amount <= 0 || amount > 100) return;
    if (!is_valid_ptr(g_game_data_holder) || !orig_AddCoin) return;
    g_applying_remote = true;
    call_guest(c, orig_AddCoin, g_game_data_holder, (uint64_t)(uint32_t)amount, 0, 0, 0, 0);
    g_applying_remote = false;
    (void)from_name;
}

static void on_remote_coin_collect_cb(const char *stage, const char *obj_id, const char *from_name, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || !obj_id || !obj_id[0]) return;
    if (stage && stage[0] && g_snap.stage_name[0] && strcmp(stage, g_snap.stage_name) != 0) return;

    uint32_t h = net_hash_str(obj_id);
    g_applying_remote = true;
    for (int i = 0; i < g_placed_count; i++) {
        PlacedActor *a = &g_placed[i];
        if (a->is_coin_collect && a->id_hash == h && strcmp(a->obj_id, obj_id) == 0) {
            if (!is_actor_dead(a->actor)) {
                uint64_t pid = *(const uint64_t *)(uintptr_t)(a->actor + 0x118);
                if (is_valid_ptr(pid) && is_valid_ptr(g_game_data_holder) && orig_AddCoinCollect) {
                    uint64_t cid_ptr = *(const uint64_t *)(uintptr_t)(pid + 0x18);
                    uint64_t mid_ptr = *(const uint64_t *)(uintptr_t)(pid + 0x00);
                    char chk[COOP_OBJID_LEN];
                    bool pid_ok = (safe_copy_guest_cstr(cid_ptr, chk, sizeof(chk)) && strcmp(chk, obj_id) == 0) ||
                                  (safe_copy_guest_cstr(mid_ptr, chk, sizeof(chk)) && strcmp(chk, obj_id) == 0);
                    if (pid_ok) {
                        call_guest(c, orig_AddCoinCollect, g_game_data_holder, pid, 0, 0, 0, 0);
                    }
                }
                if (fn_make_actor_dead) {
                    call_guest(c, fn_make_actor_dead, a->actor, 0, 0, 0, 0, 0);
                }
                coop_log("[sync] collected remote Purple Coin '%s' from '%s'",
                         obj_id, from_name ? from_name : "?");
            }
            break;
        }
    }
    g_applying_remote = false;
}

static void on_remote_world_sync_cb(uint32_t stage_hash, const NetActorSyncItem *items, int count, void *user) {
    Cpu *c = (Cpu *)user;
    if (!c || !items || count <= 0 || !g_snap.stage_name[0]) return;
    if (stage_hash != net_hash_str(g_snap.stage_name)) return;

    g_applying_remote = true;
    for (int k = 0; k < count; k++) {
        const NetActorSyncItem *it = &items[k];
        for (int i = 0; i < g_placed_count; i++) {
            PlacedActor *a = &g_placed[i];
            if (a->id_hash != it->id_hash) continue;
            if (!a->is_boss && !a->is_enemy) break;

            if (it->is_dead) {
                a->reported_dead = true;
                if (!is_actor_dead(a->actor) && fn_make_actor_dead) {
                    call_guest(c, fn_make_actor_dead, a->actor, 0, 0, 0, 0, 0);
                }
                break;
            }

            if (is_actor_dead(a->actor)) break;

            float cur_pos[3], cur_quat[4];
            if (read_actor_pose(a->actor, cur_pos, cur_quat)) {
                float dx = it->pos[0] - cur_pos[0];
                float dy = it->pos[1] - cur_pos[1];
                float dz = it->pos[2] - cur_pos[2];
                float d2 = dx * dx + dy * dy + dz * dz;
                float blended[3];
                if (d2 > 600.0f * 600.0f) {
                    blended[0] = it->pos[0];
                    blended[1] = it->pos[1];
                    blended[2] = it->pos[2];
                } else {
                    float alpha = a->is_boss ? 0.40f : 0.30f;
                    blended[0] = cur_pos[0] + dx * alpha;
                    blended[1] = cur_pos[1] + dy * alpha;
                    blended[2] = cur_pos[2] + dz * alpha;
                }
                write_actor_pose(a->actor, blended, it->quat);
            }

            if (a->is_boss && it->nerve_rva != 0 && it->nerve_rva < 0x02000000U &&
                it->nerve_rva != a->last_remote_nerve_rva && fn_al_set_nerve) {
                uint64_t target_nerve = SMO141_MAIN_BASE + (uint64_t)it->nerve_rva;
                if (get_actor_nerve(a->actor) != target_nerve) {
                    call_guest(c, fn_al_set_nerve, a->actor, target_nerve, 0, 0, 0, 0);
                    a->last_nerve = target_nerve;
                }
                a->last_remote_nerve_rva = it->nerve_rva;
            }
            break;
        }
    }
    g_applying_remote = false;
}

static void on_peer_joined_stage_cb(const char *stage, void *user) {
    Cpu *c = (Cpu *)user;
    if (!stage || !stage[0] || !g_snap.stage_name[0] || strcmp(stage, g_snap.stage_name) != 0) return;

    // 1. Late-join active StageSwitch catch-up
    int sent_sw = 0;
    if (is_valid_ptr(g_switch_director)) {
        int32_t max_sw = *(const int32_t *)(uintptr_t)(g_switch_director + 0x14);
        uint64_t arr = *(const uint64_t *)(uintptr_t)(g_switch_director + 0x08);
        if (max_sw > 0 && max_sw <= 512 && is_valid_ptr(arr)) {
            for (int32_t sw = 0; sw < max_sw && sent_sw < 64; sw++) {
                uint8_t on = *(const uint8_t *)(uintptr_t)(arr + (uint64_t)sw * 16ULL + 8ULL);
                if (on) {
                    net_broadcast_switch(stage, sw, true);
                    sent_sw++;
                }
            }
        }
    }

    // 2. Late-join collected Power Moons catch-up in this stage
    int sent_moons = 0;
    if (c && is_valid_ptr(g_game_data_holder) && fn_is_got_shine) {
        for (int i = 0; i < g_stage_shine_count && sent_moons < 32; i++) {
            uint64_t shine = g_stage_shines[i];
            if (!is_valid_ptr(shine)) continue;
            uint64_t sinfo = *(const uint64_t *)(uintptr_t)(shine + 0x1b8);
            if (!is_valid_ptr(sinfo)) continue;
            if ((call_guest(c, fn_is_got_shine, g_game_data_holder, sinfo, 0, 0, 0, 0) & 1ULL) != 0) {
                uint64_t obj_ptr = *(const uint64_t *)(uintptr_t)(sinfo + 0xa0);
                char oid[COOP_OBJID_LEN];
                if (safe_copy_guest_cstr(obj_ptr, oid, sizeof(oid))) {
                    net_broadcast_shine(stage, oid);
                    sent_moons++;
                }
            }
        }
    }

    // 3. Late-join activated CheckpointFlags catch-up in this stage
    int sent_flags = 0;
    for (int i = 0; i < g_stage_flag_count && sent_flags < 16; i++) {
        uint64_t flag = g_stage_flags[i];
        if (!is_valid_ptr(flag)) continue;
        if (*(const uint8_t *)(uintptr_t)(flag + 0x134) != 0) {
            uint64_t obj_ptr = *(const uint64_t *)(uintptr_t)(flag + 0x128);
            char oid[COOP_OBJID_LEN];
            if (safe_copy_guest_cstr(obj_ptr, oid, sizeof(oid))) {
                net_broadcast_checkpoint(stage, oid);
                sent_flags++;
            }
        }
    }

    if (sent_sw || sent_moons || sent_flags) {
        coop_log("[sync] late-join catch-up for '%s': %d switches, %d moons, %d flags",
                 stage, sent_sw, sent_moons, sent_flags);
    }
}

// ---------- Puppets, Player Bounce & World-State Polling ----------

static void sync_puppets_from_net(const char *local_stage) {
    if (g_test_puppet_env) return;
    NetSnapshot ns;
    net_get_snapshot(&ns);

    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        PuppetTarget tgt;
        memset(&tgt, 0, sizeof(tgt));
        tgt.quat[3] = 1.0f;
        tgt.cap_quat[3] = 1.0f;

        if (i < ns.remote_count && ns.peers[i].connected && ns.peers[i].has_pose) {
            bool same_stage = (ns.peers[i].stage[0] == '\0') ||
                              (local_stage && local_stage[0] && strcmp(ns.peers[i].stage, local_stage) == 0);
            if (same_stage) {
                tgt.active = true;
                memcpy(tgt.pos, ns.peers[i].pos, sizeof(tgt.pos));
                memcpy(tgt.quat, ns.peers[i].quat, sizeof(tgt.quat));
                strncpy(tgt.anim_name, ns.peers[i].anim[0] ? ns.peers[i].anim : "Wait", sizeof(tgt.anim_name) - 1);
                strncpy(tgt.body_name, ns.peers[i].body_name[0] ? ns.peers[i].body_name : "Mario", sizeof(tgt.body_name) - 1);
                strncpy(tgt.cap_name, ns.peers[i].cap_name[0] ? ns.peers[i].cap_name : "Mario", sizeof(tgt.cap_name) - 1);
                strncpy(tgt.capture_name, ns.peers[i].capture, sizeof(tgt.capture_name) - 1);
                tgt.cap_active = ns.peers[i].cap_active;
                memcpy(tgt.cap_pos, ns.peers[i].cap_pos, sizeof(tgt.cap_pos));
                memcpy(tgt.cap_quat, ns.peers[i].cap_quat, sizeof(tgt.cap_quat));
            }
        }
        game_v141_set_puppet(i, &tgt);
    }
}

static void revive_mario_parts(Cpu *c, uint64_t actor) {
    if (!is_valid_ptr(actor) || !fn_make_actor_alive || !fn_try_get_sub_actor) return;
    static const uint64_t kSubNames[6] = {
        SMO141_STR_SUB_FACE,
        SMO141_STR_SUB_EYE,
        SMO141_STR_SUB_HEAD,
        SMO141_STR_SUB_HAIR,
        SMO141_STR_SUB_HANDL,
        SMO141_STR_SUB_HANDR,
    };
    for (int k = 0; k < 6; k++) {
        uint64_t sub = call_guest(c, fn_try_get_sub_actor, actor, kSubNames[k], 0, 0, 0, 0);
        if (is_valid_ptr(sub)) {
            if (is_actor_dead(sub)) {
                call_guest(c, fn_make_actor_alive, sub, 0, 0, 0, 0, 0);
            }
            show_actor_model_safe(c, sub);
            // Keep nested sub-actors on Head (CapManHeroEyes) hidden so Cappy eyes never detach or float
            if (kSubNames[k] == SMO141_STR_SUB_HEAD) {
                kill_all_sub_actors_rec(c, sub, 1);
            }
        }
    }
}

static void update_puppets(Cpu *c, const float local_pos[3], const float local_quat[4], const char *local_anim) {
    int active_count = 0;

    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        PuppetTarget tgt;
        uint64_t actor = 0;
        uint64_t luigi_actor = 0;
        bool using_luigi = false;
        uint64_t cap_actor = 0;
        bool was_alive = false;
        bool was_wearing_cap = true;
        bool cap_was_alive = false;
        char cur_body[24], cur_cap[24], last_anim[32];

        EnterCriticalSection(&g_state_cs);
        actor = g_puppets[i].actor;
        luigi_actor = g_puppets[i].luigi_actor;
        using_luigi = g_puppets[i].using_luigi;
        was_alive = g_puppets[i].is_alive;
        was_wearing_cap = g_puppets[i].wearing_cap;
        cap_actor = g_puppets[i].cap_actor;
        cap_was_alive = g_puppets[i].cap_alive;
        strncpy(cur_body, g_puppets[i].cur_body, sizeof(cur_body) - 1); cur_body[sizeof(cur_body) - 1] = '\0';
        strncpy(cur_cap, g_puppets[i].cur_cap, sizeof(cur_cap) - 1); cur_cap[sizeof(cur_cap) - 1] = '\0';
        strncpy(last_anim, g_puppets[i].last_anim, sizeof(last_anim) - 1); last_anim[sizeof(last_anim) - 1] = '\0';
        if (i == 0 && g_test_puppet_env) {
            memset(&tgt, 0, sizeof(tgt));
            tgt.active = true;
            tgt.pos[0] = local_pos[0] + 180.0f;
            tgt.pos[1] = local_pos[1];
            tgt.pos[2] = local_pos[2];
            memcpy(tgt.quat, local_quat, sizeof(tgt.quat));
            strncpy(tgt.anim_name, (local_anim && local_anim[0]) ? local_anim : "Wait", sizeof(tgt.anim_name) - 1);
            strncpy(tgt.body_name, "Mario", sizeof(tgt.body_name) - 1);
            strncpy(tgt.cap_name, "Mario", sizeof(tgt.cap_name) - 1);
        } else {
            tgt = g_puppets[i].target;
        }
        LeaveCriticalSection(&g_state_cs);

        // Switch seamlessly to pre-spawned standby Luigi actor when peer wears Luigi mid-stage
        // (zero mid-stage SceneResourceHeap allocation, zero crash!)
        bool want_luigi = is_valid_ptr(luigi_actor) &&
                          (strcmp(tgt.body_name, "MarioColorLuigi") == 0 ||
                           strcmp(tgt.cap_name, "MarioColorLuigi") == 0);
        uint64_t active_actor = using_luigi ? luigi_actor : actor;
        if (want_luigi != using_luigi) {
            if (was_alive && is_valid_ptr(active_actor) && fn_make_actor_dead) {
                call_guest(c, fn_make_actor_dead, active_actor, 0, 0, 0, 0, 0);
                kill_all_sub_actors(c, active_actor);
            }
            using_luigi = want_luigi;
            active_actor = using_luigi ? luigi_actor : actor;
            was_alive = false;
            last_anim[0] = '\0';
            EnterCriticalSection(&g_state_cs);
            g_puppets[i].using_luigi = using_luigi;
            g_puppets[i].is_alive = false;
            g_puppets[i].last_anim[0] = '\0';
            LeaveCriticalSection(&g_state_cs);
            coop_log("[puppet] slot %d switched actor -> %s (body='%s' cap='%s')",
                     i, using_luigi ? "MarioColorLuigi" : cur_body, tgt.body_name, tgt.cap_name);
        }
        actor = active_actor;

        bool show_mario = tgt.active && (tgt.capture_name[0] == '\0');
        if (is_valid_ptr(actor)) {
            if (show_mario) {
                active_count++;
                const char *anim = tgt.anim_name[0] ? tgt.anim_name : "Wait";
                bool want_wearing_cap = !tgt.cap_active;
                if (!was_alive && fn_make_actor_alive) {
                    write_actor_pose(actor, tgt.pos, tgt.quat);
                    call_guest(c, fn_make_actor_alive, actor, 0, 0, 0, 0, 0);
                    revive_mario_parts(c, actor);
                    start_mario_sub_actions(c, actor, anim);
                    apply_mario_cap_visibility(c, actor, want_wearing_cap);
                    EnterCriticalSection(&g_state_cs);
                    g_puppets[i].is_alive = true;
                    g_puppets[i].wearing_cap = want_wearing_cap;
                    strncpy(g_puppets[i].last_anim, anim, sizeof(g_puppets[i].last_anim) - 1);
                    LeaveCriticalSection(&g_state_cs);
                    coop_log("[puppet] slot %d alive @ (%.1f, %.1f, %.1f) anim='%s' costume='%s'",
                             i, tgt.pos[0], tgt.pos[1], tgt.pos[2], anim,
                             using_luigi ? "MarioColorLuigi" : cur_body);
                } else {
                    write_actor_pose(actor, tgt.pos, tgt.quat);
                    if (strcmp(last_anim, anim) != 0) {
                        start_mario_sub_actions(c, actor, anim);
                        apply_mario_cap_visibility(c, actor, want_wearing_cap);
                        EnterCriticalSection(&g_state_cs);
                        strncpy(g_puppets[i].last_anim, anim, sizeof(g_puppets[i].last_anim) - 1);
                        g_puppets[i].wearing_cap = want_wearing_cap;
                        LeaveCriticalSection(&g_state_cs);
                    } else if (was_wearing_cap != want_wearing_cap) {
                        apply_mario_cap_visibility(c, actor, want_wearing_cap);
                        EnterCriticalSection(&g_state_cs);
                        g_puppets[i].wearing_cap = want_wearing_cap;
                        LeaveCriticalSection(&g_state_cs);
                    }
                }
            } else if (was_alive && fn_make_actor_dead) {
                call_guest(c, fn_make_actor_dead, actor, 0, 0, 0, 0, 0);
                kill_all_sub_actors(c, actor);
                EnterCriticalSection(&g_state_cs);
                g_puppets[i].is_alive = false;
                g_puppets[i].last_anim[0] = '\0';
                LeaveCriticalSection(&g_state_cs);
                coop_log("[puppet] slot %d hidden%s", i, tgt.capture_name[0] ? " (capturing)" : "");
            }
        }

        // Thrown Cappy 3D puppet (keep lock-on CapEyes sub-actor dead so eyes never float!)
        if (is_valid_ptr(cap_actor)) {
            bool want_cap = tgt.active && tgt.cap_active;
            if (want_cap) {
                if (!cap_was_alive && fn_make_actor_alive) {
                    write_actor_pose(cap_actor, tgt.cap_pos, tgt.cap_quat);
                    call_guest(c, fn_make_actor_alive, cap_actor, 0, 0, 0, 0, 0);
                    kill_all_sub_actors(c, cap_actor);
                    EnterCriticalSection(&g_state_cs);
                    g_puppets[i].cap_alive = true;
                    LeaveCriticalSection(&g_state_cs);
                } else {
                    write_actor_pose(cap_actor, tgt.cap_pos, tgt.cap_quat);
                }
            } else if (cap_was_alive && fn_make_actor_dead) {
                call_guest(c, fn_make_actor_dead, cap_actor, 0, 0, 0, 0, 0);
                kill_all_sub_actors(c, cap_actor);
                EnterCriticalSection(&g_state_cs);
                g_puppets[i].cap_alive = false;
                LeaveCriticalSection(&g_state_cs);
            }
        }
    }

    EnterCriticalSection(&g_state_cs);
    g_snap.puppets_active = active_count;
    LeaveCriticalSection(&g_state_cs);
}

static void tick_player_bounce(Cpu *c, uint64_t player, const float pos[3], bool is_capturing) {
    if (!g_opt_player_bounce || is_capturing || !is_valid_ptr(player) || !fn_al_set_velocity) {
        g_has_prev_pos = false;
        return;
    }
    if (!g_has_prev_pos) {
        memcpy(g_prev_pos, pos, sizeof(g_prev_pos));
        g_has_prev_pos = true;
        return;
    }

    float vx = pos[0] - g_prev_pos[0];
    float vy = pos[1] - g_prev_pos[1];
    float vz = pos[2] - g_prev_pos[2];
    memcpy(g_prev_pos, pos, sizeof(g_prev_pos));

    double now = net_now_sec();
    if (vy >= 1.5f || (now - g_last_bounce_time) < 0.35) return;

    float bounce_y = 0.0f;
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        PuppetTarget tgt;
        EnterCriticalSection(&g_state_cs);
        tgt = g_puppets[i].target;
        LeaveCriticalSection(&g_state_cs);
        if (!tgt.active) continue;

        // Remote Cappy-Bounce (higher priority & generous radius)
        if (tgt.cap_active) {
            float dx = pos[0] - tgt.cap_pos[0];
            float dy = pos[1] - tgt.cap_pos[1];
            float dz = pos[2] - tgt.cap_pos[2];
            if (dx * dx + dz * dz < 95.0f * 95.0f && dy >= -35.0f && dy <= 115.0f) {
                bounce_y = 30.0f;
                break;
            }
        }

        // Mario Head-Bounce
        if (!tgt.capture_name[0]) {
            float dx = pos[0] - tgt.pos[0];
            float dy = pos[1] - tgt.pos[1];
            float dz = pos[2] - tgt.pos[2];
            if (dx * dx + dz * dz < 75.0f * 75.0f && dy >= 85.0f && dy <= 185.0f) {
                bounce_y = 28.0f;
                break;
            }
        }
    }

    if (bounce_y > 0.0f && ensure_str_buf(c)) {
        float *vel = (float *)(uintptr_t)(g_str_buf + 384);
        vel[0] = vx;
        vel[1] = bounce_y;
        vel[2] = vz;
        call_guest(c, fn_al_set_velocity, player, g_str_buf + 384, 0, 0, 0, 0);
        g_last_bounce_time = now;
    }
}

static void tick_placed_actors_sync(const char *cur_stage, const float local_pos[3]) {
    if (!cur_stage || !cur_stage[0] || g_placed_count == 0) return;

    NetSnapshot ns;
    net_get_snapshot(&ns);
    if (ns.role == NET_ROLE_OFFLINE || ns.remote_count == 0) return;

    for (int i = 0; i < g_placed_count; i++) {
        PlacedActor *a = &g_placed[i];
        if (!a->is_boss && !a->is_enemy) continue;

        bool dead = is_actor_dead(a->actor);
        if (!dead) {
            a->was_alive = true;
            if (a->is_boss) {
                uint64_t cur_n = get_actor_nerve(a->actor);
                if (cur_n != 0 && cur_n != a->last_nerve) {
                    if (a->last_nerve != 0 && is_boss_sync_nerve(cur_n)) {
                        uint32_t rva = (uint32_t)(cur_n - SMO141_MAIN_BASE);
                        if (rva != a->last_remote_nerve_rva) {
                            coop_log("[sync] local boss '%s' nerve transition rva=%#x", a->unit_name, rva);
                            net_broadcast_boss_nerve(cur_stage, a->obj_id, rva);
                        }
                    }
                    a->last_nerve = cur_n;
                }
            }
        } else if (a->was_alive && !a->reported_dead) {
            a->reported_dead = true;
            coop_log("[sync] local %s defeated: '%s' (%s)",
                     a->is_boss ? "boss" : "enemy", a->unit_name, a->obj_id);
            net_broadcast_actor_dead(cur_stage, a->obj_id);
        }
    }

    if (ns.role != NET_ROLE_HOST) return;
    double now = net_now_sec();
    if (now - g_last_world_sync_tx < 0.10) return;
    g_last_world_sync_tx = now;

    NetActorSyncItem items[COOP_MAX_SYNC_ACTORS];
    float dists[COOP_MAX_SYNC_ACTORS];
    int n = 0;

    for (int i = 0; i < g_placed_count && n < COOP_MAX_SYNC_ACTORS; i++) {
        PlacedActor *a = &g_placed[i];
        if (!a->is_boss) continue;
        bool dead = is_actor_dead(a->actor);
        if (dead && !a->was_alive) continue;
        NetActorSyncItem it;
        memset(&it, 0, sizeof(it));
        it.id_hash = a->id_hash;
        it.is_boss = 1;
        it.is_dead = dead ? 1 : 0;
        if (!dead) {
            read_actor_pose(a->actor, it.pos, it.quat);
            uint64_t nv = get_actor_nerve(a->actor);
            if (nv >= SMO141_MAIN_BASE && nv < SMO141_MAIN_BASE + 0x02000000ULL) {
                it.nerve_rva = (uint32_t)(nv - SMO141_MAIN_BASE);
            }
        }
        items[n] = it;
        dists[n] = -1.0f;
        n++;
    }

    const float max_d2 = 3000.0f * 3000.0f;
    for (int i = 0; i < g_placed_count; i++) {
        PlacedActor *a = &g_placed[i];
        if (!a->is_enemy || is_actor_dead(a->actor)) continue;
        float pos[3], quat[4];
        if (!read_actor_pose(a->actor, pos, quat)) continue;
        float dx = pos[0] - local_pos[0];
        float dy = pos[1] - local_pos[1];
        float dz = pos[2] - local_pos[2];
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > max_d2) continue;

        int slot = -1;
        if (n < COOP_MAX_SYNC_ACTORS) {
            slot = n++;
        } else {
            float worst = d2;
            for (int k = 0; k < n; k++) {
                if (dists[k] > worst) {
                    worst = dists[k];
                    slot = k;
                }
            }
        }
        if (slot >= 0) {
            memset(&items[slot], 0, sizeof(items[slot]));
            items[slot].id_hash = a->id_hash;
            items[slot].is_boss = 0;
            items[slot].is_dead = 0;
            memcpy(items[slot].pos, pos, sizeof(pos));
            memcpy(items[slot].quat, quat, sizeof(quat));
            dists[slot] = d2;
        }
    }

    if (n > 0) {
        net_host_broadcast_world_sync(cur_stage, items, n);
    }
}

// ---------- Guest Hooks ----------

static void hook_MapUpdateIconPos(Cpu *c) {
    uint64_t map = c->x[0];
    orig_MapUpdateIconPos(c);

    if (!is_valid_ptr(map)) return;
    if (*(const uint8_t *)(uintptr_t)(map + 0x248) == 0) return;

    uint64_t map2d = *(const uint64_t *)(uintptr_t)(map + 0x168);
    if (!is_valid_ptr(map2d)) return;
    uint64_t mtx_ptr = *(const uint64_t *)(uintptr_t)(map2d + 0x130);
    if (!is_valid_ptr(mtx_ptr)) return;

    const float *mtx = (const float *)(uintptr_t)mtx_ptr;
    float pan_x = *(const float *)(uintptr_t)(map + 0x24c);
    float pan_y = *(const float *)(uintptr_t)(map + 0x250);
    float zoom  = *(const float *)(uintptr_t)(map + 0x26c);

    if (zoom > 0.01f && zoom < 20.0f) {
        g_last_map_update_sec = net_now_sec();
        ensure_state_cs();
        EnterCriticalSection(&g_state_cs);
        g_snap.has_map_proj = true;
        memcpy(g_snap.map_mtx, mtx, sizeof(g_snap.map_mtx));
        g_snap.map_pan[0] = pan_x;
        g_snap.map_pan[1] = pan_y;
        g_snap.map_zoom = zoom;
        LeaveCriticalSection(&g_state_cs);
    }
}

static void hook_Switch_on(Cpu *c) {
    uint64_t dir = c->x[0];
    uint64_t acc = c->x[1];
    uint8_t prev = 0;
    int32_t sw = -1;
    if (is_valid_ptr(dir)) {
        g_switch_director = dir;
        if (is_valid_ptr(acc)) {
            sw = *(const int32_t *)(uintptr_t)(acc + 0x20);
            int32_t max_sw = *(const int32_t *)(uintptr_t)(dir + 0x14);
            uint64_t arr = *(const uint64_t *)(uintptr_t)(dir + 0x08);
            if (sw >= 0 && sw < max_sw && is_valid_ptr(arr)) {
                prev = *(const uint8_t *)(uintptr_t)(arr + (uint64_t)sw * 16ULL + 8ULL);
            } else {
                sw = -1;
            }
        }
    }
    orig_Switch_on(c);
    if (!g_applying_remote && sw >= 0 && prev == 0 && g_snap.in_stage && g_snap.stage_name[0]) {
        net_broadcast_switch(g_snap.stage_name, sw, true);
    }
}

static void hook_Switch_off(Cpu *c) {
    uint64_t dir = c->x[0];
    uint64_t acc = c->x[1];
    uint8_t prev = 0;
    int32_t sw = -1;
    if (is_valid_ptr(dir)) {
        g_switch_director = dir;
        if (is_valid_ptr(acc)) {
            sw = *(const int32_t *)(uintptr_t)(acc + 0x20);
            int32_t max_sw = *(const int32_t *)(uintptr_t)(dir + 0x14);
            uint64_t arr = *(const uint64_t *)(uintptr_t)(dir + 0x08);
            if (sw >= 0 && sw < max_sw && is_valid_ptr(arr)) {
                prev = *(const uint8_t *)(uintptr_t)(arr + (uint64_t)sw * 16ULL + 8ULL);
            } else {
                sw = -1;
            }
        }
    }
    orig_Switch_off(c);
    if (!g_applying_remote && sw >= 0 && prev != 0 && g_snap.in_stage && g_snap.stage_name[0]) {
        net_broadcast_switch(g_snap.stage_name, sw, false);
    }
}

static void hook_CreatePlacementActor(Cpu *c) {
    uint64_t pinfo = c->x[1];
    orig_CreatePlacementActor(c);
    uint64_t actor = c->x[0];

    if (!is_valid_ptr(actor) || !is_valid_ptr(pinfo) || !fn_byaml_try_get_str) return;
    if (g_placed_count >= MAX_PLACED_ACTORS) return;
    if (!ensure_str_buf(c)) return;

    uint64_t out_slot = g_str_buf + 160;
    *(uint64_t *)(uintptr_t)out_slot = 0;
    uint64_t ok_u = call_guest(c, fn_byaml_try_get_str, pinfo, out_slot, SMO141_STR_UNIT_CONFIG, 0, 0, 0);
    if ((ok_u & 1ULL) == 0) return;

    char uname[32];
    if (!safe_copy_guest_cstr(*(const uint64_t *)(uintptr_t)out_slot, uname, sizeof(uname))) return;

    bool is_boss = false, is_enemy = false, is_cc = false;
    if (!classify_unit_name(uname, &is_boss, &is_enemy, &is_cc)) return;

    if ((is_boss || is_enemy) &&
        (!is_valid_ptr(*(const uint64_t *)(uintptr_t)(actor + 0x50)) ||
         !is_valid_ptr(*(const uint64_t *)(uintptr_t)(actor + 0x100)))) {
        return;
    }

    *(uint64_t *)(uintptr_t)out_slot = 0;
    uint64_t ok_id = call_guest(c, fn_byaml_try_get_str, pinfo, out_slot, g_str_buf + 128, 0, 0, 0);
    if ((ok_id & 1ULL) == 0) return;

    char oid[COOP_OBJID_LEN];
    if (!safe_copy_guest_cstr(*(const uint64_t *)(uintptr_t)out_slot, oid, sizeof(oid))) return;

    PlacedActor *slot = &g_placed[g_placed_count++];
    memset(slot, 0, sizeof(*slot));
    slot->actor = actor;
    slot->id_hash = net_hash_str(oid);
    strncpy(slot->obj_id, oid, sizeof(slot->obj_id) - 1);
    strncpy(slot->unit_name, uname, sizeof(slot->unit_name) - 1);
    slot->is_boss = is_boss;
    slot->is_enemy = is_enemy;
    slot->is_coin_collect = is_cc;
    slot->was_alive = !is_actor_dead(actor);
    if (is_boss) {
        slot->last_nerve = get_actor_nerve(actor);
        g_boss_count++;
    } else if (is_enemy) {
        g_enemy_count++;
    }
}

static void hook_AddCoin(Cpu *c) {
    uint64_t holder = c->x[0];
    int32_t amount = (int32_t)(uint32_t)c->x[1];
    if (is_valid_ptr(holder)) g_game_data_holder = holder;

    orig_AddCoin(c);

    if (!g_applying_remote && amount > 0 && amount <= 100 && g_snap.in_stage) {
        net_broadcast_coin_add(amount);
    }
}

static void hook_AddCoinCollect(Cpu *c) {
    uint64_t holder = c->x[0];
    uint64_t pid    = c->x[1];
    if (is_valid_ptr(holder)) g_game_data_holder = holder;

    orig_AddCoinCollect(c);

    if (!g_applying_remote && is_valid_ptr(pid) && g_snap.stage_name[0]) {
        uint64_t cid_ptr = *(const uint64_t *)(uintptr_t)(pid + 0x18);
        uint64_t mid_ptr = *(const uint64_t *)(uintptr_t)(pid + 0x00);
        char oid[COOP_OBJID_LEN];
        if (safe_copy_guest_cstr(cid_ptr, oid, sizeof(oid)) ||
            safe_copy_guest_cstr(mid_ptr, oid, sizeof(oid))) {
            coop_log("[sync] local Purple Coin '%s' in '%s'", oid, g_snap.stage_name);
            net_broadcast_coin_collect(g_snap.stage_name, oid);
        }
    }
}

static void hook_HackCap_init(Cpu *c) {
    uint64_t cap = c->x[0];
    orig_HackCap_init(c);
    if (is_valid_ptr(cap)) {
        g_local_hackcap = cap;
        coop_log("[game] HackCap::init cap=%#llx", (unsigned long long)cap);
    }
}

static void hook_Shine_init(Cpu *c) {
    uint64_t shine = c->x[0];
    orig_Shine_init(c);
    if (is_valid_ptr(shine) && g_stage_shine_count < MAX_STAGE_SHINES) {
        g_stage_shines[g_stage_shine_count++] = shine;
    }
}

static void hook_SetGotShine(Cpu *c) {
    uint64_t holder = c->x[0];
    uint64_t sinfo  = c->x[1];
    if (is_valid_ptr(holder)) g_game_data_holder = holder;

    orig_SetGotShine(c);

    if (!g_applying_remote && is_valid_ptr(sinfo)) {
        uint64_t stage_ptr = *(const uint64_t *)(uintptr_t)(sinfo + 0x08);
        uint64_t obj_ptr   = *(const uint64_t *)(uintptr_t)(sinfo + 0xa0);
        char st[COOP_STAGE_LEN], obj[COOP_OBJID_LEN];
        safe_copy_guest_cstr(stage_ptr, st, sizeof(st));
        if (safe_copy_guest_cstr(obj_ptr, obj, sizeof(obj))) {
            coop_log("[sync] local SHINE_GOT stage='%s' obj='%s'", st, obj);
            net_broadcast_shine(st[0] ? st : g_snap.stage_name, obj);
        }
    }
}

static void hook_Checkpoint_init(Cpu *c) {
    uint64_t flag = c->x[0];
    orig_Checkpoint_init(c);
    if (is_valid_ptr(flag) && g_stage_flag_count < MAX_STAGE_FLAGS) {
        g_stage_flags[g_stage_flag_count++] = flag;
    }
}

static void hook_Checkpoint_exeGet(Cpu *c) {
    uint64_t flag = c->x[0];
    bool first = false;
    if (!g_applying_remote && is_valid_ptr(flag) && fn_al_is_first_step) {
        first = (call_guest(c, fn_al_is_first_step, flag, 0, 0, 0, 0, 0) & 1ULL) != 0;
    }
    orig_Checkpoint_exeGet(c);

    if (first && !g_applying_remote && is_valid_ptr(flag)) {
        uint64_t obj_ptr = *(const uint64_t *)(uintptr_t)(flag + 0x128);
        char obj[COOP_OBJID_LEN];
        if (safe_copy_guest_cstr(obj_ptr, obj, sizeof(obj))) {
            coop_log("[sync] local CHECKPOINT_GOT stage='%s' obj='%s'", g_snap.stage_name, obj);
            net_broadcast_checkpoint(g_snap.stage_name, obj);
        }
    }
}

static void hook_Player_init(Cpu *c) {
    uint64_t player = c->x[0];
    uint64_t info   = c->x[1];
    uint64_t pinfo  = c->x[2];
    orig_Player_init(c);

    if (!is_valid_ptr(g_game_data_holder) && fn_get_game_data_holder && is_valid_ptr(player)) {
        uint64_t holder = call_guest(c, fn_get_game_data_holder, player + 0x20, 0, 0, 0, 0, 0);
        if (is_valid_ptr(holder)) g_game_data_holder = holder;
    }

    // Read local player's equipped costume (bodyName, capName) from PlayerInitInfo
    char body[24] = "Mario", cap[24] = "Mario";
    if (is_valid_ptr(pinfo)) {
        if (fn_player_get_body_name) {
            uint64_t bp = call_guest(c, fn_player_get_body_name, pinfo, 0, 0, 0, 0, 0);
            if (!safe_copy_guest_cstr(bp, body, sizeof(body))) strncpy(body, "Mario", sizeof(body) - 1);
        }
        if (fn_player_get_cap_name) {
            uint64_t cp = call_guest(c, fn_player_get_cap_name, pinfo, 0, 0, 0, 0, 0);
            if (!safe_copy_guest_cstr(cp, cap, sizeof(cap))) strncpy(cap, "Mario", sizeof(cap) - 1);
        }
    }
    strncpy(g_local_body, body, sizeof(g_local_body) - 1); g_local_body[sizeof(g_local_body) - 1] = '\0';
    strncpy(g_local_cap, cap, sizeof(g_local_cap) - 1);   g_local_cap[sizeof(g_local_cap) - 1] = '\0';

    // Capture SceneHeap while active during StageScene::init so runtime costume swaps & warps
    // can safely allocate on the scene heap during StageScene::control (when currentHeap is NULL).
    g_scene_heap = 0;
    if (fn_heap_get_cur) {
        uint64_t mgr = get_heap_mgr();
        if (mgr) {
            uint64_t h = call_guest(c, fn_heap_get_cur, mgr, 0, 0, 0, 0, 0);
            if (is_valid_ptr(h)) g_scene_heap = h;
        }
    }

    // Deep-copy stack-allocated ActorInitInfo (0x108B) + PlacementInfo (0x20B) onto guest heap
    // so runtime costume swaps in StageScene::control never dereference stale stack memory.
    g_saved_init_info = 0;
    if (is_valid_ptr(info) && fn_operator_new) {
        uint64_t copy = call_guest(c, fn_operator_new, 0x140, 0, 0, 0, 0, 0);
        if (is_valid_ptr(copy)) {
            memcpy((void *)(uintptr_t)copy, (const void *)(uintptr_t)info, 0x108);
            uint64_t orig_place = *(const uint64_t *)(uintptr_t)info;
            if (is_valid_ptr(orig_place)) {
                memcpy((void *)(uintptr_t)(copy + 0x110), (const void *)(uintptr_t)orig_place, 0x20);
                *(uint64_t *)(uintptr_t)copy = copy + 0x110;
            }
            g_saved_init_info = copy;
        }
    }

    EnterCriticalSection(&g_state_cs);
    g_snap.player_actor = player;
    g_snap.actor_init_info = g_saved_init_info ? g_saved_init_info : info;
    strncpy(g_snap.body_name, g_local_body, sizeof(g_snap.body_name) - 1);
    strncpy(g_snap.cap_name, g_local_cap, sizeof(g_snap.cap_name) - 1);
    LeaveCriticalSection(&g_state_cs);

    coop_log("[game] PlayerActorHakoniwa::initPlayer player=%#llx holder=%#llx init=%#llx costume=(%s, %s)",
             (unsigned long long)player, (unsigned long long)g_game_data_holder,
             (unsigned long long)g_saved_init_info,
             g_local_body, g_local_cap);

    spawn_puppet_pool(c, g_saved_init_info ? g_saved_init_info : info);
}

static void hook_StageScene_init(Cpu *c) {
    uint64_t scene = c->x[0];
    g_stage_shine_count = 0;
    g_stage_flag_count = 0;
    g_placed_count = 0;
    g_boss_count = 0;
    g_enemy_count = 0;
    g_switch_director = 0;
    g_local_hackcap = 0;
    g_spawn_offset_applied = false;
    g_has_prev_pos = false;
    g_str_buf = 0;
    g_warp_info_buf = 0;
    g_saved_init_info = 0;
    g_scene_heap = 0;

    EnterCriticalSection(&g_state_cs);
    g_snap.stage_scene = scene;
    g_snap.in_stage = false;
    g_snap.ticks = 0;
    g_snap.puppets_ready = 0;
    g_snap.puppets_active = 0;
    g_snap.cap_puppets_ready = 0;
    g_snap.tracked_enemies = 0;
    g_snap.tracked_bosses = 0;
    g_snap.tracked_switches = 0;
    g_snap.has_camera = false;
    g_snap.has_map_proj = false;
    g_snap.map_open = false;
    g_snap.capture_name[0] = '\0';
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        g_puppets[i].actor = 0;
        g_puppets[i].luigi_actor = 0;
        g_puppets[i].using_luigi = false;
        g_puppets[i].is_alive = false;
        g_puppets[i].last_anim[0] = '\0';
        g_puppets[i].cap_actor = 0;
        g_puppets[i].cap_alive = false;
    }
    LeaveCriticalSection(&g_state_cs);

    orig_StageScene_init(c);

    uint64_t fallback_player = get_player_from_scene(scene);
    const char *sname = fn_stage_name ? fn_stage_name() : NULL;
    int sw_count = 0;
    if (is_valid_ptr(g_switch_director)) {
        int32_t m = *(const int32_t *)(uintptr_t)(g_switch_director + 0x14);
        if (m > 0 && m <= 2048) sw_count = m;
    }

    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = true;
    if (!g_snap.player_actor && fallback_player) {
        g_snap.player_actor = fallback_player;
    }
    if (sname && sname[0]) {
        strncpy(g_snap.stage_name, sname, sizeof(g_snap.stage_name) - 1);
        g_snap.stage_name[sizeof(g_snap.stage_name) - 1] = '\0';
    }
    g_snap.tracked_enemies = g_enemy_count;
    g_snap.tracked_bosses = g_boss_count;
    g_snap.tracked_switches = sw_count;
    uint64_t p_now = g_snap.player_actor;
    int pready = g_snap.puppets_ready;
    int cready = g_snap.cap_puppets_ready;
    LeaveCriticalSection(&g_state_cs);

    coop_log("[game] StageScene::init done stage='%s' player=%#llx puppets=%d caps=%d shines=%d flags=%d enemies=%d bosses=%d switches=%d",
             sname ? sname : "",
             (unsigned long long)p_now,
             pready, cready, g_stage_shine_count, g_stage_flag_count,
             g_enemy_count, g_boss_count, sw_count);
}

static void hook_StageScene_control(Cpu *c) {
    orig_StageScene_control(c);

    uint64_t player = g_snap.player_actor;
    if (!is_valid_ptr(g_game_data_holder) && fn_get_game_data_holder && is_valid_ptr(player)) {
        uint64_t holder = call_guest(c, fn_get_game_data_holder, player + 0x20, 0, 0, 0, 0, 0);
        if (is_valid_ptr(holder)) g_game_data_holder = holder;
    }

    // Optional spawn X-offset env var for automated two-instance visual tests
    if (!g_spawn_offset_applied && g_spawn_offset_x != 0.0f && is_valid_ptr(player)) {
        float p0[3], q0[4];
        if (read_actor_pose(player, p0, q0)) {
            p0[0] += g_spawn_offset_x;
            write_actor_pose(player, p0, NULL);
            g_spawn_offset_applied = true;
            coop_log("[game] applied spawn offset X=%+.1f -> (%.1f, %.1f, %.1f)",
                     g_spawn_offset_x, p0[0], p0[1], p0[2]);
        }
    }

    const char *sname = fn_stage_name ? fn_stage_name() : NULL;
    char cur_stage[64] = {0};
    if (sname && sname[0] && strcmp(sname, "none yet") != 0) {
        strncpy(cur_stage, sname, sizeof(cur_stage) - 1);
    }

    // Read current stage scenarioNo once stage name is known
    int32_t scenario_no = -1;
    if (cur_stage[0] && is_valid_ptr(g_game_data_holder) && fn_get_scenario_no && ensure_str_buf(c)) {
        char *dst = (char *)(uintptr_t)g_str_buf;
        strncpy(dst, cur_stage, 63); dst[63] = '\0';
        int32_t sc = (int32_t)(uint32_t)call_guest(c, fn_get_scenario_no, g_game_data_holder, g_str_buf, 0, 0, 0, 0);
        if (sc >= 1 && sc <= 30) scenario_no = sc;
    }

    // Post-Warp Auto-TP: once the new stage settles (~22 ticks), drop right next to the target friend!
    if (g_post_warp_peer_id != 0 && cur_stage[0] && is_valid_ptr(player)) {
        if (++g_post_warp_ticks >= 22) {
            NetSnapshot ns_pw;
            net_get_snapshot(&ns_pw);
            for (int i = 0; i < ns_pw.remote_count; i++) {
                if (ns_pw.peers[i].peer_id == g_post_warp_peer_id &&
                    ns_pw.peers[i].has_pose &&
                    strcmp(ns_pw.peers[i].stage, cur_stage) == 0) {
                    float dest[3] = { ns_pw.peers[i].pos[0], ns_pw.peers[i].pos[1] + 80.0f, ns_pw.peers[i].pos[2] };
                    write_actor_pose(player, dest, NULL);
                    coop_log("[game] post-warp TP right next to '%s' @ (%.1f, %.1f, %.1f)",
                             ns_pw.peers[i].name, dest[0], dest[1], dest[2]);
                    g_post_warp_peer_id = 0;
                    g_post_warp_ticks = 0;
                    break;
                }
            }
            if (g_post_warp_ticks >= 120) {
                g_post_warp_peer_id = 0;
                g_post_warp_ticks = 0;
            }
        }
    }

    // Auto-Follow Host: when Client & enabled, automatically warp if Host enters a different stage
    if (g_opt_auto_follow && cur_stage[0] && g_snap.ticks >= 45 && !g_warp_pending) {
        NetSnapshot ns_af;
        net_get_snapshot(&ns_af);
        if (ns_af.role == NET_ROLE_CLIENT && ns_af.client_connected) {
            for (int i = 0; i < ns_af.remote_count; i++) {
                if (ns_af.peers[i].peer_id == 1 && ns_af.peers[i].stage[0]) {
                    const char *hstage = ns_af.peers[i].stage;
                    double now_af = net_now_sec();
                    if (strcmp(hstage, cur_stage) != 0 &&
                        (strcmp(hstage, g_last_autofollow_stage) != 0 || (now_af - g_last_autofollow_time) > 6.0)) {
                        strncpy(g_last_autofollow_stage, hstage, sizeof(g_last_autofollow_stage) - 1);
                        g_last_autofollow_stage[sizeof(g_last_autofollow_stage) - 1] = '\0';
                        g_last_autofollow_time = now_af;
                        coop_log("[game] Auto-Follow Host -> warping to '%s' (scenario=%d)",
                                 hstage, ns_af.peers[i].scenario_no);
                        game_v141_request_stage_warp(hstage, ns_af.peers[i].scenario_no, 1);
                    }
                    break;
                }
            }
        }
    }

    // Apply pending cross-stage warp request on game main thread
    bool do_warp = false;
    char warp_target[COOP_STAGE_LEN] = {0};
    int32_t warp_sc = -1;
    EnterCriticalSection(&g_state_cs);
    if (g_warp_pending) {
        do_warp = true;
        strncpy(warp_target, g_warp_stage, sizeof(warp_target) - 1);
        warp_sc = g_warp_scenario;
        g_warp_pending = false;
    }
    LeaveCriticalSection(&g_state_cs);

    if (do_warp && warp_target[0] &&
        is_valid_ptr(g_game_data_holder) &&
        fn_change_stage_info_ctor && fn_try_change_next_stage &&
        ensure_str_buf(c) && is_valid_ptr(g_warp_info_buf)) {
        char *dst = (char *)(uintptr_t)g_str_buf;
        strncpy(dst, warp_target, 63);
        dst[63] = '\0';
        int32_t sc_arg = (warp_sc >= 1 && warp_sc <= 30) ? warp_sc : -1;
        memset((void *)(uintptr_t)g_warp_info_buf, 0, 0x278);
        call_guest7(c, fn_change_stage_info_ctor,
                    g_warp_info_buf, g_game_data_holder, SMO141_STR_EMPTY, g_str_buf,
                    0, (uint64_t)(int64_t)sc_arg, 0);
        uint64_t res = call_guest(c, fn_try_change_next_stage, g_game_data_holder, g_warp_info_buf, 0, 0, 0, 0);
        coop_log("[game] Warp to stage '%s' (sc=%d) -> tryChangeNextStage=%llu",
                 warp_target, sc_arg, (unsigned long long)(res & 1ULL));
    }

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

    // Detect active Capture via PlayerActorHakoniwa+0x208 -> PlayerHackKeeper (+0x70 = mCurrentHackActor, +0x78 = name holder)
    char capture_name[24] = {0};
    uint64_t hack_actor = 0;
    if (is_valid_ptr(player)) {
        uint64_t hk = *(const uint64_t *)(uintptr_t)(player + 0x208);
        if (is_valid_ptr(hk)) {
            uint64_t ha = *(const uint64_t *)(uintptr_t)(hk + 0x70);
            if (is_valid_ptr(ha)) {
                hack_actor = ha;
                uint64_t nh = *(const uint64_t *)(uintptr_t)(hk + 0x78);
                if (is_valid_ptr(nh)) {
                    uint64_t nptr = *(const uint64_t *)(uintptr_t)nh;
                    safe_copy_guest_cstr(nptr, capture_name, sizeof(capture_name));
                }
                if (!capture_name[0]) strncpy(capture_name, "Capture", sizeof(capture_name) - 1);
            }
        }
    }

    float pos[3] = {0, 0, 0};
    float quat[4] = {0, 0, 0, 1};
    bool got = false;
    if (is_valid_ptr(hack_actor)) {
        got = read_actor_pose(hack_actor, pos, quat);
    }
    if (!got) {
        got = read_actor_pose(player, pos, quat);
    }
    if (!got && fn_player_pos) {
        got = fn_player_pos(pos);
    }

    char anim[32] = {0};
    if (!is_valid_ptr(hack_actor)) {
        read_player_anim(c, player, anim);
    } else {
        strncpy(anim, "Wait", sizeof(anim) - 1);
    }

    // Read local thrown Cappy state via HackCap->mCapModelActor (+0x108)
    bool cap_active = false;
    float cap_pos[3] = {0, 0, 0};
    float cap_quat[4] = {0, 0, 0, 1};
    if (!is_valid_ptr(hack_actor) && is_valid_ptr(g_local_hackcap) && !is_actor_dead(g_local_hackcap)) {
        uint64_t cap_model = *(const uint64_t *)(uintptr_t)(g_local_hackcap + 0x108);
        if (is_valid_ptr(cap_model) && !is_actor_dead(cap_model)) {
            if (read_actor_pose(cap_model, cap_pos, cap_quat)) {
                cap_active = true;
            }
        }
    }

    // Capture live 3D Camera View & Projection matrices via player+0x30 (IUseCamera*)
    bool got_cam = false;
    float view_mtx[12], proj_mtx[16];
    if (is_valid_ptr(player) && fn_get_view_mtx && fn_get_proj_mtx) {
        uint64_t vm = call_guest(c, fn_get_view_mtx, player + 0x30, 0, 0, 0, 0, 0);
        uint64_t pm = call_guest(c, fn_get_proj_mtx, player + 0x30, 0, 0, 0, 0, 0);
        if (is_valid_ptr(vm) && is_valid_ptr(pm)) {
            memcpy(view_mtx, (const void *)(uintptr_t)vm, sizeof(view_mtx));
            memcpy(proj_mtx, (const void *)(uintptr_t)pm, sizeof(proj_mtx));
            got_cam = true;
        }
    }

    // Tick networking strictly on the game main loop (never inside Present/ImGui)
    NetLocalState local_net;
    memset(&local_net, 0, sizeof(local_net));
    local_net.in_stage = got && cur_stage[0] != '\0';
    strncpy(local_net.stage, cur_stage, sizeof(local_net.stage) - 1);
    local_net.scenario_no = scenario_no;
    strncpy(local_net.body_name, g_local_body, sizeof(local_net.body_name) - 1);
    strncpy(local_net.cap_name, g_local_cap, sizeof(local_net.cap_name) - 1);
    strncpy(local_net.capture, capture_name, sizeof(local_net.capture) - 1);
    strncpy(local_net.anim, anim[0] ? anim : "Wait", sizeof(local_net.anim) - 1);
    memcpy(local_net.pos, pos, sizeof(pos));
    memcpy(local_net.quat, quat, sizeof(quat));
    local_net.cap_active = cap_active;
    memcpy(local_net.cap_pos, cap_pos, sizeof(cap_pos));
    memcpy(local_net.cap_quat, cap_quat, sizeof(cap_quat));

    NetCallbacks net_cb = {
        on_remote_shine_cb,
        on_remote_checkpoint_cb,
        on_remote_switch_cb,
        on_remote_actor_dead_cb,
        on_remote_boss_nerve_cb,
        on_remote_coin_add_cb,
        on_remote_coin_collect_cb,
        on_remote_world_sync_cb,
        on_peer_joined_stage_cb,
        c
    };
    net_tick(&local_net, &net_cb);

    tick_placed_actors_sync(cur_stage, pos);
    sync_puppets_from_net(cur_stage);
    update_puppets(c, pos, quat, anim);
    tick_player_bounce(c, player, pos, is_valid_ptr(hack_actor));

    int sw_count = 0;
    if (is_valid_ptr(g_switch_director)) {
        int32_t m = *(const int32_t *)(uintptr_t)(g_switch_director + 0x14);
        if (m > 0 && m <= 2048) sw_count = m;
    }

    bool map_open_now = fn_map_open ? fn_map_open() : ((net_now_sec() - g_last_map_update_sec) < 0.25);

    uint64_t ticks_now = 0;
    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = true;
    g_snap.ticks++;
    ticks_now = g_snap.ticks;
    g_snap.scenario_no = scenario_no;
    g_snap.map_open = map_open_now;
    strncpy(g_snap.capture_name, capture_name, sizeof(g_snap.capture_name) - 1);
    g_snap.capture_name[sizeof(g_snap.capture_name) - 1] = '\0';
    if (cur_stage[0]) {
        strncpy(g_snap.stage_name, cur_stage, sizeof(g_snap.stage_name) - 1);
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
    if (got_cam) {
        g_snap.has_camera = true;
        memcpy(g_snap.view_mtx, view_mtx, sizeof(view_mtx));
        memcpy(g_snap.proj_mtx, proj_mtx, sizeof(proj_mtx));
    }
    g_snap.tracked_enemies = g_enemy_count;
    g_snap.tracked_bosses = g_boss_count;
    if (sw_count > 0) g_snap.tracked_switches = sw_count;
    int pactive = g_snap.puppets_active;
    int pready = g_snap.puppets_ready;
    LeaveCriticalSection(&g_state_cs);

    if (ticks_now == 1 || ticks_now == 30 || ticks_now == 90 || (ticks_now % 180) == 0) {
        NetSnapshot ns;
        net_get_snapshot(&ns);
        coop_log("[game] tick=%llu stage='%s' sc=%d pos=(%.1f, %.1f, %.1f) cam=%d map=%d puppets=%d/%d enemies=%d bosses=%d peers=%d tx=%u rx=%u",
                 (unsigned long long)ticks_now,
                 cur_stage, scenario_no,
                 pos[0], pos[1], pos[2],
                 got_cam ? 1 : 0, map_open_now ? 1 : 0,
                 pactive, pready, g_enemy_count, g_boss_count,
                 ns.remote_count, ns.tx_packets, ns.rx_packets);
    }
}

static void hook_StageScene_kill(Cpu *c) {
    coop_log("[game] StageScene::kill scene=%#llx stage='%s'",
             (unsigned long long)c->x[0], g_snap.stage_name);
    g_stage_shine_count = 0;
    g_stage_flag_count = 0;
    g_placed_count = 0;
    g_boss_count = 0;
    g_enemy_count = 0;
    g_switch_director = 0;
    g_local_hackcap = 0;
    g_has_prev_pos = false;
    g_str_buf = 0;
    g_warp_info_buf = 0;
    g_saved_init_info = 0;
    g_scene_heap = 0;

    EnterCriticalSection(&g_state_cs);
    g_snap.in_stage = false;
    g_snap.player_actor = 0;
    g_snap.actor_init_info = 0;
    g_snap.puppets_ready = 0;
    g_snap.puppets_active = 0;
    g_snap.cap_puppets_ready = 0;
    g_snap.tracked_enemies = 0;
    g_snap.tracked_bosses = 0;
    g_snap.tracked_switches = 0;
    g_snap.has_camera = false;
    g_snap.has_map_proj = false;
    g_snap.map_open = false;
    g_snap.capture_name[0] = '\0';
    for (int i = 0; i < COOP_MAX_PUPPETS; i++) {
        g_puppets[i].actor = 0;
        g_puppets[i].luigi_actor = 0;
        g_puppets[i].using_luigi = false;
        g_puppets[i].is_alive = false;
        g_puppets[i].last_anim[0] = '\0';
        g_puppets[i].cap_actor = 0;
        g_puppets[i].cap_alive = false;
    }
    LeaveCriticalSection(&g_state_cs);
    orig_StageScene_kill(c);
}

bool game_v141_init(const GameLibTables *tables) {
    ensure_state_cs();
    CoopConfig cfg;
    coop_config_load(&cfg);
    g_opt_auto_follow = cfg.auto_follow_host;
    g_opt_player_bounce = cfg.player_bounce;

    EnterCriticalSection(&g_state_cs);
    memset(&g_snap, 0, sizeof(g_snap));
    memset(g_puppets, 0, sizeof(g_puppets));
    g_snap.quat[3] = 1.0f;
    g_snap.scenario_no = -1;
    strncpy(g_snap.body_name, "Mario", sizeof(g_snap.body_name) - 1);
    strncpy(g_snap.cap_name, "Mario", sizeof(g_snap.cap_name) - 1);
    LeaveCriticalSection(&g_state_cs);

    const char *tp = getenv("ODYSSEY_COOP_TEST_PUPPET");
    g_test_puppet_env = (tp && tp[0] == '1');
    const char *sox = getenv("ODYSSEY_COOP_SPAWN_OFFSET_X");
    if (sox && sox[0]) g_spawn_offset_x = (float)atof(sox);

    HMODULE exe = GetModuleHandleA(NULL);
    if (exe) {
        fn_stage_name = (pfn_odyssey_stage_name)GetProcAddress(exe, "odyssey_stage_name");
        fn_player_pos = (pfn_odyssey_player_position)GetProcAddress(exe, "odyssey_player_position");
        fn_map_open   = (pfn_odyssey_map_open)GetProcAddress(exe, "odyssey_map_open");
    }

    GuestFn f_stage_init  = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_INIT);
    GuestFn f_stage_ctrl  = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_CONTROL);
    GuestFn f_stage_kill  = hook_find_guest_fn(tables, "main", SMO141_STAGE_SCENE_KILL);
    GuestFn f_player_init = hook_find_guest_fn(tables, "main", SMO141_PLAYER_INIT);
    GuestFn f_cap_init    = hook_find_guest_fn(tables, "main", SMO141_HACK_CAP_INIT);
    GuestFn f_shine_init  = hook_find_guest_fn(tables, "main", SMO141_SHINE_INIT);
    GuestFn f_set_shine   = hook_find_guest_fn(tables, "main", SMO141_SET_GOT_SHINE);
    GuestFn f_cp_init     = hook_find_guest_fn(tables, "main", SMO141_CHECKPOINT_INIT);
    GuestFn f_cp_get      = hook_find_guest_fn(tables, "main", SMO141_CHECKPOINT_EXE_GET);
    GuestFn f_sw_on       = hook_find_guest_fn(tables, "main", SMO141_SWITCH_ON);
    GuestFn f_sw_off      = hook_find_guest_fn(tables, "main", SMO141_SWITCH_OFF);
    GuestFn f_create_act  = hook_find_guest_fn(tables, "main", SMO141_CREATE_PLACEMENT_ACTOR);
    GuestFn f_add_coin    = hook_find_guest_fn(tables, "main", SMO141_ADD_COIN);
    GuestFn f_add_cc      = hook_find_guest_fn(tables, "main", SMO141_ADD_COIN_COLLECT);
    GuestFn f_map_update  = hook_find_guest_fn(tables, "main", SMO141_MAP_UPDATE_ICON_POS);

    fn_operator_new           = hook_find_guest_fn(tables, "main", SMO141_OPERATOR_NEW);
    fn_heap_get_cur           = hook_find_guest_fn(tables, "main", SMO141_HEAP_MGR_GET_CUR);
    fn_heap_set_cur           = hook_find_guest_fn(tables, "main", SMO141_HEAP_MGR_SET_CUR);
    fn_live_actor_ctor        = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_CTOR);
    fn_init_mario_model       = hook_find_guest_fn(tables, "main", SMO141_INIT_MARIO_MODEL_ACTOR);
    fn_init_actor_archive     = hook_find_guest_fn(tables, "main", SMO141_INIT_ACTOR_ARCHIVE);
    fn_make_actor_alive       = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_MAKE_ALIVE);
    fn_make_actor_dead        = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_MAKE_DEAD);
    fn_live_actor_movement    = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_MOVEMENT);
    fn_live_actor_calc_anim   = hook_find_guest_fn(tables, "main", SMO141_LIVE_ACTOR_CALC_ANIM);
    fn_start_action           = hook_find_guest_fn(tables, "main", SMO141_START_ACTION);
    fn_try_start_action_ret   = hook_find_guest_fn(tables, "main", SMO141_TRY_START_ACTION_RET);
    fn_try_start_action       = hook_find_guest_fn(tables, "main", SMO141_TRY_START_ACTION);
    fn_start_mcl_anim         = hook_find_guest_fn(tables, "main", SMO141_START_MCL_ANIM);
    fn_is_mcl_anim            = hook_find_guest_fn(tables, "main", SMO141_IS_MCL_ANIM);
    fn_get_skl_anim_name      = hook_find_guest_fn(tables, "main", SMO141_GET_SKL_ANIM_NAME);
    fn_hide_model             = hook_find_guest_fn(tables, "main", SMO141_HIDE_MODEL);
    fn_show_model             = hook_find_guest_fn(tables, "main", SMO141_SHOW_MODEL);
    fn_is_exist_shape         = hook_find_guest_fn(tables, "main", SMO141_IS_EXIST_SHAPE);
    fn_set_shape_vis          = hook_find_guest_fn(tables, "main", SMO141_SET_SHAPE_VISIBLE);
    fn_try_get_sub_actor      = hook_find_guest_fn(tables, "main", SMO141_TRY_GET_SUB_ACTOR);
    fn_al_set_nerve           = hook_find_guest_fn(tables, "main", SMO141_AL_SET_NERVE);
    fn_al_is_first_step       = hook_find_guest_fn(tables, "main", SMO141_AL_IS_FIRST_STEP);
    fn_byaml_try_get_str      = hook_find_guest_fn(tables, "main", SMO141_BYAML_TRY_GET_STR);
    fn_get_game_data_holder   = hook_find_guest_fn(tables, "main", SMO141_GET_GAME_DATA_HOLDER);
    fn_get_scenario_no        = hook_find_guest_fn(tables, "main", SMO141_GET_SCENARIO_NO);
    fn_is_got_shine           = hook_find_guest_fn(tables, "main", SMO141_IS_GOT_SHINE);
    fn_change_stage_info_ctor = hook_find_guest_fn(tables, "main", SMO141_CHANGE_STAGE_INFO_CTOR);
    fn_try_change_next_stage  = hook_find_guest_fn(tables, "main", SMO141_TRY_CHANGE_NEXT_STAGE);
    fn_get_view_mtx           = hook_find_guest_fn(tables, "main", SMO141_AL_GET_VIEW_MTX);
    fn_get_proj_mtx           = hook_find_guest_fn(tables, "main", SMO141_AL_GET_PROJ_MTX);
    fn_al_set_velocity        = hook_find_guest_fn(tables, "main", SMO141_AL_SET_VELOCITY);
    fn_player_get_body_name   = hook_find_guest_fn(tables, "main", SMO141_PLAYER_GET_BODY_NAME);
    fn_player_get_cap_name    = hook_find_guest_fn(tables, "main", SMO141_PLAYER_GET_CAP_NAME);

    if (!f_stage_init || !f_stage_ctrl || !f_stage_kill || !f_player_init) {
        coop_log("[game] missing core guest fns");
        return false;
    }

    bool ok = true;
    ok &= hook_install((void *)f_player_init, (void *)hook_Player_init, (void **)&orig_Player_init, "PlayerActorHakoniwa::initPlayer");
    ok &= hook_install((void *)f_stage_init, (void *)hook_StageScene_init, (void **)&orig_StageScene_init, "StageScene::init");
    ok &= hook_install((void *)f_stage_ctrl, (void *)hook_StageScene_control, (void **)&orig_StageScene_control, "StageScene::control");
    ok &= hook_install((void *)f_stage_kill, (void *)hook_StageScene_kill, (void **)&orig_StageScene_kill, "StageScene::kill");

    if (f_cap_init)   hook_install((void *)f_cap_init,   (void *)hook_HackCap_init,         (void **)&orig_HackCap_init,         "HackCap::init");
    if (f_shine_init) hook_install((void *)f_shine_init, (void *)hook_Shine_init,           (void **)&orig_Shine_init,           "Shine::init");
    if (f_set_shine)  hook_install((void *)f_set_shine,  (void *)hook_SetGotShine,          (void **)&orig_SetGotShine,          "GameDataFunction::setGotShine");
    if (f_cp_init)    hook_install((void *)f_cp_init,    (void *)hook_Checkpoint_init,      (void **)&orig_Checkpoint_init,      "CheckpointFlag::init");
    if (f_cp_get)     hook_install((void *)f_cp_get,     (void *)hook_Checkpoint_exeGet,    (void **)&orig_Checkpoint_exeGet,    "CheckpointFlag::exeGet");
    if (f_sw_on)      hook_install((void *)f_sw_on,      (void *)hook_Switch_on,            (void **)&orig_Switch_on,            "StageSwitchDirector::onSwitch");
    if (f_sw_off)     hook_install((void *)f_sw_off,     (void *)hook_Switch_off,           (void **)&orig_Switch_off,           "StageSwitchDirector::offSwitch");
    if (f_create_act) hook_install((void *)f_create_act, (void *)hook_CreatePlacementActor, (void **)&orig_CreatePlacementActor, "al::createPlacementActorFromFactory");
    if (f_add_coin)   hook_install((void *)f_add_coin,   (void *)hook_AddCoin,              (void **)&orig_AddCoin,              "GameDataFunction::addCoin");
    if (f_add_cc)     hook_install((void *)f_add_cc,     (void *)hook_AddCoinCollect,       (void **)&orig_AddCoinCollect,       "GameDataFunction::addCoinCollect");
    if (f_map_update) hook_install((void *)f_map_update, (void *)hook_MapUpdateIconPos,     (void **)&orig_MapUpdateIconPos,     "MapLayout::updateIconPos");
    return ok;
}

void game_v141_get_snapshot(GameSnapshot *out) {
    if (!out) return;
    ensure_state_cs();
    EnterCriticalSection(&g_state_cs);
    *out = g_snap;
    LeaveCriticalSection(&g_state_cs);
}

void game_v141_set_puppet(int slot, const PuppetTarget *target) {
    if (slot < 0 || slot >= COOP_MAX_PUPPETS || !target) return;
    ensure_state_cs();
    EnterCriticalSection(&g_state_cs);
    g_puppets[slot].target = *target;
    LeaveCriticalSection(&g_state_cs);
}

void game_v141_set_options(bool auto_follow_host, bool player_bounce) {
    g_opt_auto_follow = auto_follow_host;
    g_opt_player_bounce = player_bounce;
}

void game_v141_request_teleport(const float pos[3]) {
    if (!pos) return;
    ensure_state_cs();
    EnterCriticalSection(&g_state_cs);
    g_tp_pos[0] = pos[0];
    g_tp_pos[1] = pos[1];
    g_tp_pos[2] = pos[2];
    g_tp_pending = true;
    LeaveCriticalSection(&g_state_cs);
}

void game_v141_request_stage_warp(const char *stage_name, int32_t scenario_no, uint8_t follow_peer_id) {
    if (!stage_name || !stage_name[0]) return;
    ensure_state_cs();
    EnterCriticalSection(&g_state_cs);
    strncpy(g_warp_stage, stage_name, sizeof(g_warp_stage) - 1);
    g_warp_stage[sizeof(g_warp_stage) - 1] = '\0';
    g_warp_scenario = scenario_no;
    g_warp_pending = true;
    g_post_warp_peer_id = follow_peer_id;
    g_post_warp_ticks = 0;
    LeaveCriticalSection(&g_state_cs);
}
