#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "guest_cpu.h"

// Install a 5-byte near-trampoline inline detour at `target` -> `detour`.
// On success writes original-call trampoline pointer to `*out_orig` and returns true.
bool hook_install(void *target, void *detour, void **out_orig, const char *name);

// Lookup a recompiled ARM64 guest function pointer from gamelib_tables() by module name ("main")
// and guest address (0x7000000000 + offset).
GuestFn hook_find_guest_fn(const GameLibTables *tables, const char *mod_name, uint64_t guest_addr);
