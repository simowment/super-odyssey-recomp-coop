#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "guest_cpu.h"

// Super Mario Odyssey v1.4.1 main base & verified offsets (build b424be150a8e7d78701cbe7a439d9ebf)
#define SMO141_MAIN_BASE              0x7000000000ULL
#define SMO141_STAGE_SCENE_INIT       (SMO141_MAIN_BASE + 0x46e7a0ULL)
#define SMO141_STAGE_SCENE_CONTROL    (SMO141_MAIN_BASE + 0x472af0ULL)
#define SMO141_STAGE_SCENE_KILL       (SMO141_MAIN_BASE + 0x472ee0ULL)
#define SMO141_PLAYER_INIT            (SMO141_MAIN_BASE + 0x3bdc20ULL)
#define SMO141_PLAYER_GET_BODY_NAME   (SMO141_MAIN_BASE + 0x513600ULL)
#define SMO141_PLAYER_GET_CAP_NAME    (SMO141_MAIN_BASE + 0x513760ULL)
#define SMO141_HACK_CAP_INIT          (SMO141_MAIN_BASE + 0x39f810ULL)
#define SMO141_SHINE_INIT             (SMO141_MAIN_BASE + 0x1b21e0ULL)
#define SMO141_SHINE_EXE_GOT          (SMO141_MAIN_BASE + 0x1b7970ULL)
#define SMO141_SET_GOT_SHINE          (SMO141_MAIN_BASE + 0x4d2c50ULL)
#define SMO141_IS_GOT_SHINE           (SMO141_MAIN_BASE + 0x4d3ae0ULL)
#define SMO141_GET_GAME_DATA_HOLDER   (SMO141_MAIN_BASE + 0x4d2bb0ULL)
#define SMO141_GET_SCENARIO_NO        (SMO141_MAIN_BASE + 0x4dcfc0ULL)
#define SMO141_TRY_CHANGE_NEXT_STAGE  (SMO141_MAIN_BASE + 0x4d2c90ULL)
#define SMO141_CHANGE_STAGE_INFO_CTOR (SMO141_MAIN_BASE + 0x21c040ULL)
#define SMO141_ADD_COIN               (SMO141_MAIN_BASE + 0x4d4ee0ULL)
#define SMO141_ADD_COIN_COLLECT       (SMO141_MAIN_BASE + 0x4d4d80ULL)
#define SMO141_CHECKPOINT_INIT        (SMO141_MAIN_BASE + 0x21c8e0ULL)
#define SMO141_CHECKPOINT_EXE_GET     (SMO141_MAIN_BASE + 0x21d020ULL)
#define SMO141_CHECKPOINT_NRV_GET     (SMO141_MAIN_BASE + 0x122a668ULL)
#define SMO141_SWITCH_ON              (SMO141_MAIN_BASE + 0x7a8550ULL)
#define SMO141_SWITCH_OFF             (SMO141_MAIN_BASE + 0x7a8580ULL)
#define SMO141_CREATE_PLACEMENT_ACTOR (SMO141_MAIN_BASE + 0x661320ULL)
#define SMO141_BYAML_TRY_GET_STR      (SMO141_MAIN_BASE + 0x7b54c0ULL)
#define SMO141_INIT_ACTOR_ARCHIVE     (SMO141_MAIN_BASE + 0x660990ULL)
#define SMO141_MAP_UPDATE_ICON_POS    (SMO141_MAIN_BASE + 0x1cf6b0ULL)
#define SMO141_AL_GET_VIEW_MTX        (SMO141_MAIN_BASE + 0x5b3c80ULL)
#define SMO141_AL_GET_PROJ_MTX        (SMO141_MAIN_BASE + 0x5b3d20ULL)
#define SMO141_AL_SET_VELOCITY        (SMO141_MAIN_BASE + 0x6653f0ULL)
#define SMO141_AL_SET_NERVE           (SMO141_MAIN_BASE + 0x6c7b20ULL)
#define SMO141_AL_IS_FIRST_STEP       (SMO141_MAIN_BASE + 0x6c7cc0ULL)
#define SMO141_INIT_MARIO_MODEL_ACTOR (SMO141_MAIN_BASE + 0x3e6700ULL)
#define SMO141_LIVE_ACTOR_CTOR        (SMO141_MAIN_BASE + 0x67f170ULL)
#define SMO141_OPERATOR_NEW           (SMO141_MAIN_BASE + 0x93e810ULL)
#define SMO141_HEAP_MGR_GOT           (SMO141_MAIN_BASE + 0x1365c58ULL)
#define SMO141_HEAP_MGR_GET_CUR       (SMO141_MAIN_BASE + 0x9564a0ULL)
#define SMO141_HEAP_MGR_SET_CUR       (SMO141_MAIN_BASE + 0x9564f0ULL)
#define SMO141_START_ACTION           (SMO141_MAIN_BASE + 0x656c30ULL)
#define SMO141_TRY_START_ACTION_RET   (SMO141_MAIN_BASE + 0x656d50ULL)
#define SMO141_TRY_START_ACTION       (SMO141_MAIN_BASE + 0x656e20ULL)
#define SMO141_START_MCL_ANIM         (SMO141_MAIN_BASE + 0x658880ULL)
#define SMO141_IS_MCL_ANIM            (SMO141_MAIN_BASE + 0x6589e0ULL)
#define SMO141_GET_SKL_ANIM_NAME      (SMO141_MAIN_BASE + 0x6596f0ULL)
#define SMO141_HIDE_MODEL             (SMO141_MAIN_BASE + 0x6632c0ULL)
#define SMO141_SHOW_MODEL             (SMO141_MAIN_BASE + 0x6632f0ULL)
#define SMO141_IS_EXIST_SHAPE         (SMO141_MAIN_BASE + 0x663670ULL)
#define SMO141_SET_SHAPE_VISIBLE      (SMO141_MAIN_BASE + 0x663b10ULL)
#define SMO141_TRY_GET_SUB_ACTOR      (SMO141_MAIN_BASE + 0x6804b0ULL)
#define SMO141_LIVE_ACTOR_MAKE_ALIVE  (SMO141_MAIN_BASE + 0x67f280ULL)
#define SMO141_LIVE_ACTOR_KILL        (SMO141_MAIN_BASE + 0x67f3e0ULL)
#define SMO141_LIVE_ACTOR_MAKE_DEAD   (SMO141_MAIN_BASE + 0x67f3f0ULL)
#define SMO141_LIVE_ACTOR_MOVEMENT    (SMO141_MAIN_BASE + 0x67f550ULL)
#define SMO141_LIVE_ACTOR_CALC_ANIM   (SMO141_MAIN_BASE + 0x67f700ULL)
#define SMO141_STR_MARIO              (SMO141_MAIN_BASE + 0xe58ee7ULL)
#define SMO141_STR_MARIO_CAP          (SMO141_MAIN_BASE + 0xe48de9ULL)
#define SMO141_STR_DISPLAY            (SMO141_MAIN_BASE + 0xe512b9ULL)
#define SMO141_STR_UNIT_CONFIG        (SMO141_MAIN_BASE + 0xe70946ULL)
#define SMO141_STR_EMPTY              (SMO141_MAIN_BASE + 0xe8c6a9ULL)
#define SMO141_STR_WAIT               (SMO141_MAIN_BASE + 0xe75a89ULL)
#define SMO141_STR_EYE_MOVE           (SMO141_MAIN_BASE + 0xe400aeULL)
#define SMO141_STR_EYE_RESET          (SMO141_MAIN_BASE + 0xe64e1eULL)
#define SMO141_STR_SUB_FACE           (SMO141_MAIN_BASE + 0xe84323ULL)
#define SMO141_STR_SUB_EYE            (SMO141_MAIN_BASE + 0xe462feULL)
#define SMO141_STR_SUB_HEAD           (SMO141_MAIN_BASE + 0xe6a9c9ULL)
#define SMO141_STR_SUB_HAIR           (SMO141_MAIN_BASE + 0xe86ca8ULL)
#define SMO141_STR_SUB_HANDL          (SMO141_MAIN_BASE + 0xe56bf5ULL)
#define SMO141_STR_SUB_HANDR          (SMO141_MAIN_BASE + 0xe436a3ULL)
#define SMO141_STR_SHAPE_CAP          (SMO141_MAIN_BASE + 0xe70008ULL)
#define SMO141_STR_SHAPE_HAIR         (SMO141_MAIN_BASE + 0xe7164bULL)
#define SMO141_STR_SHAPE_CAP_HAIR     (SMO141_MAIN_BASE + 0xe46e8aULL)
#define SMO141_STR_CAP_EYES           (SMO141_MAIN_BASE + 0xe95b4fULL)
#define SMO141_STR_DEPTH_SHADOW       (SMO141_MAIN_BASE + 0xe6b82cULL)
#define SMO141_SAFE_STRING_VT_GOT     (SMO141_MAIN_BASE + 0x1360750ULL)

#define COOP_MAX_PUPPETS 4

typedef struct {
    bool in_stage;
    char stage_name[64];
    int32_t scenario_no;
    char anim_name[32];
    char body_name[24];
    char cap_name[24];
    char capture_name[24];
    float pos[3];
    float quat[4];
    uint64_t ticks;
    uint64_t stage_scene;
    uint64_t player_actor;
    uint64_t actor_init_info;
    int puppets_ready;
    int puppets_active;
    int cap_puppets_ready;
    int tracked_enemies;
    int tracked_bosses;
    int tracked_switches;
    bool has_camera;
    float view_mtx[12]; // 3x4 row-major
    float proj_mtx[16]; // 4x4 row-major
    bool map_open;
    bool has_map_proj;
    float map_mtx[8];   // 2x4 row-major (World -> Map normalized, * 1024.0)
    float map_pan[2];
    float map_zoom;
} GameSnapshot;

typedef struct {
    bool active;
    float pos[3];
    float quat[4];
    char anim_name[32];
    char body_name[24];
    char cap_name[24];
    char capture_name[24];
    bool cap_active;
    float cap_pos[3];
    float cap_quat[4];
} PuppetTarget;

bool game_v141_init(const GameLibTables *tables);
void game_v141_get_snapshot(GameSnapshot *out);
void game_v141_set_puppet(int slot, const PuppetTarget *target);
void game_v141_set_options(bool auto_follow_host, bool player_bounce);
void game_v141_request_teleport(const float pos[3]);
void game_v141_request_stage_warp(const char *stage_name, int32_t scenario_no, uint8_t follow_peer_id);
