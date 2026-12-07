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
#define SMO141_SHINE_INIT             (SMO141_MAIN_BASE + 0x1b21e0ULL)
#define SMO141_SHINE_EXE_GOT          (SMO141_MAIN_BASE + 0x1b7970ULL)
#define SMO141_SET_GOT_SHINE          (SMO141_MAIN_BASE + 0x4d2c50ULL)
#define SMO141_CHECKPOINT_INIT        (SMO141_MAIN_BASE + 0x21c8e0ULL)
#define SMO141_CHECKPOINT_EXE_GET     (SMO141_MAIN_BASE + 0x21d020ULL)
#define SMO141_CHECKPOINT_NRV_GET     (SMO141_MAIN_BASE + 0x122a668ULL)
#define SMO141_AL_SET_NERVE           (SMO141_MAIN_BASE + 0x6c7b20ULL)
#define SMO141_AL_IS_FIRST_STEP       (SMO141_MAIN_BASE + 0x6c7cc0ULL)
#define SMO141_INIT_MARIO_MODEL_ACTOR (SMO141_MAIN_BASE + 0x3e6700ULL)
#define SMO141_LIVE_ACTOR_CTOR        (SMO141_MAIN_BASE + 0x67f170ULL)
#define SMO141_OPERATOR_NEW           (SMO141_MAIN_BASE + 0x93e810ULL)
#define SMO141_START_ACTION           (SMO141_MAIN_BASE + 0x656c30ULL)
#define SMO141_TRY_START_ACTION       (SMO141_MAIN_BASE + 0x656e20ULL)
#define SMO141_GET_SKL_ANIM_NAME      (SMO141_MAIN_BASE + 0x6596f0ULL)
#define SMO141_LIVE_ACTOR_MAKE_ALIVE  (SMO141_MAIN_BASE + 0x67f280ULL)
#define SMO141_LIVE_ACTOR_KILL        (SMO141_MAIN_BASE + 0x67f3e0ULL)
#define SMO141_LIVE_ACTOR_MAKE_DEAD   (SMO141_MAIN_BASE + 0x67f3f0ULL)
#define SMO141_LIVE_ACTOR_MOVEMENT    (SMO141_MAIN_BASE + 0x67f550ULL)
#define SMO141_LIVE_ACTOR_CALC_ANIM   (SMO141_MAIN_BASE + 0x67f700ULL)
#define SMO141_STR_MARIO              (SMO141_MAIN_BASE + 0xe58ee7ULL)

#define COOP_MAX_PUPPETS 4

typedef struct {
    bool in_stage;
    char stage_name[64];
    char anim_name[32];
    float pos[3];
    float quat[4];
    uint64_t ticks;
    uint64_t stage_scene;
    uint64_t player_actor;
    uint64_t actor_init_info;
    int puppets_ready;
    int puppets_active;
} GameSnapshot;

typedef struct {
    bool active;
    float pos[3];
    float quat[4];
    char anim_name[32];
} PuppetTarget;

bool game_v141_init(const GameLibTables *tables);
void game_v141_get_snapshot(GameSnapshot *out);
void game_v141_set_puppet(int slot, const PuppetTarget *target);
void game_v141_request_teleport(const float pos[3]);
