#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef struct __attribute__((aligned(16))) Cpu {
    uint64_t x[32];
    uint64_t sp;
    uint64_t pc;
    uint64_t nzcv;
    uint64_t tpidr;
    uint64_t tpidrro;
    uint64_t excl_addr;
    uint64_t excl_val;
    void *thread;
    uint64_t fpcr;
    uint64_t fpsr;
    uint8_t _pad[512 - 336];
    __uint128_t v[32];
} Cpu;

_Static_assert(offsetof(Cpu, sp) == 256, "sp");
_Static_assert(offsetof(Cpu, pc) == 264, "pc");
_Static_assert(offsetof(Cpu, nzcv) == 272, "nzcv");
_Static_assert(offsetof(Cpu, v) == 512, "v");

typedef void (*GuestFn)(Cpu *);

#define GAMELIB_MAX_MODULES 4

typedef struct {
    const char *name;
    const uint64_t *addrs;
    const GuestFn *fns;
    const uint64_t *count;
} GameLibModule;

typedef struct {
    uint32_t abi;
    const char *id;
    uint32_t nmodules;
    GameLibModule modules[GAMELIB_MAX_MODULES];
} GameLibTables;
