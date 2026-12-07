#include "hook.h"
#include "coop_log.h"
#include <windows.h>
#include <string.h>

// Simple near-page bump allocator for trampolines (keeps trampolines within +-1.5 GB of target).
typedef struct TrampPage {
    uint8_t *base;
    size_t used;
    size_t cap;
    struct TrampPage *next;
} TrampPage;

static TrampPage *g_pages = NULL;

static int64_t iabs64(int64_t v) { return v < 0 ? -v : v; }

static uint8_t *alloc_near(void *target, size_t size) {
    size = (size + 15) & ~(size_t)15;
    uintptr_t t = (uintptr_t)target;
    const int64_t MAX_DIST = 0x60000000LL; // 1.5 GB

    for (TrampPage *p = g_pages; p; p = p->next) {
        uintptr_t cand = (uintptr_t)(p->base + p->used);
        if (p->used + size <= p->cap && iabs64((int64_t)cand - (int64_t)t) < MAX_DIST) {
            uint8_t *ret = p->base + p->used;
            p->used += size;
            return ret;
        }
    }

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    uintptr_t start = (t & ~(gran - 1));

    // Search upward then downward around target in 64KB steps
    for (uintptr_t step = gran; step < (uintptr_t)MAX_DIST; step += gran) {
        uintptr_t addrs[2] = { start + step, (start > step) ? (start - step) : 0 };
        for (int k = 0; k < 2; k++) {
            if (addrs[k] < 0x10000) continue;
            void *mem = VirtualAlloc((void *)addrs[k], gran, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (mem) {
                TrampPage *np = (TrampPage *)HeapAlloc(GetProcessHeap(), 0, sizeof(TrampPage));
                np->base = (uint8_t *)mem;
                np->used = size;
                np->cap = gran;
                np->next = g_pages;
                g_pages = np;
                return np->base;
            }
        }
    }
    return NULL;
}

// Decode one x86-64 instruction's length and RIP-relative displacement offset (if any).
// Returns instruction length in bytes, or 0 if unsupported.
typedef struct {
    int len;
    int rip_disp_off; // offset of rel32/disp32 field inside instruction, or -1
    bool is_rel_branch;
} DecodedInsn;

static int decode_modrm(const uint8_t *p, int off, int *rip_off) {
    uint8_t modrm = p[off++];
    uint8_t mod = (modrm >> 6) & 3;
    uint8_t rm = modrm & 7;
    if (mod == 3) return off;
    if (rm == 4) {
        uint8_t sib = p[off++];
        uint8_t base = sib & 7;
        if (mod == 0 && base == 5) off += 4;
        else if (mod == 1) off += 1;
        else if (mod == 2) off += 4;
    } else if (mod == 0 && rm == 5) {
        if (rip_off) *rip_off = off;
        off += 4;
    } else if (mod == 1) {
        off += 1;
    } else if (mod == 2) {
        off += 4;
    }
    return off;
}

static DecodedInsn decode_x64(const uint8_t *p) {
    DecodedInsn d = {0, -1, false};
    int i = 0;
    bool op66 = false, rex_w = false;

    // Legacy prefixes
    while (i < 6) {
        uint8_t b = p[i];
        if (b == 0x66) { op66 = true; i++; }
        else if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 ||
                 b == 0x2E || b == 0x3E || b == 0x26 || b == 0x36 || b == 0x64 || b == 0x65) { i++; }
        else break;
    }
    // REX prefix
    if ((p[i] & 0xF0) == 0x40) {
        rex_w = (p[i] & 0x08) != 0;
        i++;
    }

    uint8_t op = p[i++];
    if (op == 0x0F) {
        uint8_t op2 = p[i++];
        if (op2 == 0x1E || op2 == 0x1F) { // ENDBR64 / multi-byte NOP
            i = decode_modrm(p, i, &d.rip_disp_off);
            d.len = i;
            return d;
        }
        if ((op2 & 0xF0) == 0x80) { // Jcc rel32
            d.rip_disp_off = i;
            d.is_rel_branch = true;
            d.len = i + 4;
            return d;
        }
        if (op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 ||
            op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF ||
            op2 == 0xAF || (op2 & 0xF0) == 0x40) {
            i = decode_modrm(p, i, &d.rip_disp_off);
            d.len = i;
            return d;
        }
        if (op2 == 0xBA) { // BT/BTS/BTR/BTC r/m, imm8
            i = decode_modrm(p, i, &d.rip_disp_off);
            d.len = i + 1;
            return d;
        }
        return d;
    }

    // 1-byte opcodes
    if ((op >= 0x50 && op <= 0x5F) || op == 0x90 || op == 0xC3 || op == 0xCC) {
        d.len = i;
        return d;
    }
    if (op == 0x68) { d.len = i + 4; return d; } // push imm32
    if (op == 0x6A) { d.len = i + 1; return d; } // push imm8
    if (op == 0xE8 || op == 0xE9) { // call/jmp rel32
        d.rip_disp_off = i;
        d.is_rel_branch = true;
        d.len = i + 4;
        return d;
    }
    if (op >= 0xB0 && op <= 0xB7) { d.len = i + 1; return d; } // mov r8, imm8
    if (op >= 0xB8 && op <= 0xBF) { // mov r, imm
        d.len = i + (rex_w ? 8 : (op66 ? 2 : 4));
        return d;
    }
    if (op == 0x80 || op == 0x83 || op == 0xC0 || op == 0xC1 || op == 0xC6) {
        i = decode_modrm(p, i, &d.rip_disp_off);
        d.len = i + 1;
        return d;
    }
    if (op == 0x81 || op == 0xC7) {
        i = decode_modrm(p, i, &d.rip_disp_off);
        d.len = i + (op66 ? 2 : 4);
        return d;
    }
    if (op == 0xF6 || op == 0xF7) {
        uint8_t reg = (p[i] >> 3) & 7;
        i = decode_modrm(p, i, &d.rip_disp_off);
        if (reg == 0 || reg == 1) i += (op == 0xF6) ? 1 : (op66 ? 2 : 4);
        d.len = i;
        return d;
    }
    // ALU / MOV / LEA / TEST / CMP / MOVSXD with ModRM and no immediate
    if ((op <= 0x3B && (op & 7) <= 3) ||
        op == 0x63 || op == 0x84 || op == 0x85 || op == 0x88 || op == 0x89 ||
        op == 0x8A || op == 0x8B || op == 0x8D || op == 0xFF) {
        i = decode_modrm(p, i, &d.rip_disp_off);
        d.len = i;
        return d;
    }
    // ALU AL/AX/EAX/RAX, imm
    if ((op <= 0x3D && (op & 7) == 4) || op == 0xA8) { d.len = i + 1; return d; }
    if ((op <= 0x3D && (op & 7) == 5) || op == 0xA9) { d.len = i + (op66 ? 2 : 4); return d; }

    return d;
}

static void write_abs_jmp(uint8_t *dst, void *to) {
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    uint64_t addr = (uint64_t)(uintptr_t)to;
    memcpy(dst + 6, &addr, 8);
}

bool hook_install(void *target, void *detour, void **out_orig, const char *name) {
    if (!target || !detour) return false;
    uint8_t *src = (uint8_t *)target;

    // Decode whole instructions covering at least 5 bytes
    DecodedInsn insns[16];
    int ninsns = 0;
    int copied = 0;
    while (copied < 5 && ninsns < 16) {
        DecodedInsn d = decode_x64(src + copied);
        if (d.len <= 0) {
            coop_log("[hook] FAILED %s @ %p: unsupported opcode %02X %02X at +%d",
                     name ? name : "?", target, src[copied], src[copied + 1], copied);
            return false;
        }
        insns[ninsns++] = d;
        copied += d.len;
    }

    // Allocate near-trampoline block: [14B relay] [copied orig + 14B jmp back]
    uint8_t *block = alloc_near(target, 16 + copied + 16);
    if (!block) {
        coop_log("[hook] FAILED %s @ %p: alloc_near returned NULL", name ? name : "?", target);
        return false;
    }

    uint8_t *relay = block;
    uint8_t *tramp = block + 16;

    // Relay jumps to detour anywhere in 64-bit space
    write_abs_jmp(relay, detour);

    // Copy original instructions into tramp and fix up RIP-relative offsets
    memcpy(tramp, src, copied);
    int cur = 0;
    for (int k = 0; k < ninsns; k++) {
        if (insns[k].rip_disp_off >= 0) {
            int doff = cur + insns[k].rip_disp_off;
            int32_t old_disp = 0;
            memcpy(&old_disp, tramp + doff, 4);
            int64_t src_next = (int64_t)(uintptr_t)(src + cur + insns[k].len);
            int64_t dst_next = (int64_t)(uintptr_t)(tramp + cur + insns[k].len);
            int64_t new_disp = (int64_t)old_disp + (src_next - dst_next);
            if (new_disp < INT32_MIN || new_disp > INT32_MAX) {
                coop_log("[hook] FAILED %s: RIP relocation out of range", name ? name : "?");
                return false;
            }
            int32_t nd32 = (int32_t)new_disp;
            memcpy(tramp + doff, &nd32, 4);
        }
        cur += insns[k].len;
    }
    write_abs_jmp(tramp + copied, src + copied);

    // Patch target with 5-byte rel32 jmp to relay
    int64_t rel = (int64_t)(uintptr_t)relay - (int64_t)(uintptr_t)(src + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        coop_log("[hook] FAILED %s: relay out of rel32 range", name ? name : "?");
        return false;
    }
    DWORD old_prot = 0;
    if (!VirtualProtect(src, copied, PAGE_EXECUTE_READWRITE, &old_prot)) {
        coop_log("[hook] FAILED %s: VirtualProtect err %lu", name ? name : "?", GetLastError());
        return false;
    }
    src[0] = 0xE9;
    int32_t rel32 = (int32_t)rel;
    memcpy(src + 1, &rel32, 4);
    for (int k = 5; k < copied; k++) src[k] = 0x90;
    VirtualProtect(src, copied, old_prot, &old_prot);
    FlushInstructionCache(GetCurrentProcess(), src, copied);

    if (out_orig) *out_orig = tramp;
    coop_log("[hook] installed %s @ %p (copied %dB, tramp=%p)", name ? name : "?", target, copied, tramp);
    return true;
}

GuestFn hook_find_guest_fn(const GameLibTables *tables, const char *mod_name, uint64_t guest_addr) {
    if (!tables || !mod_name) return NULL;
    for (uint32_t m = 0; m < tables->nmodules; m++) {
        const GameLibModule *mod = &tables->modules[m];
        if (!mod->name || strcmp(mod->name, mod_name) != 0) continue;
        uint64_t count = mod->count ? *mod->count : 0;
        uint64_t lo = 0, hi = count;
        while (lo < hi) {
            uint64_t mid = lo + (hi - lo) / 2;
            if (mod->addrs[mid] < guest_addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < count && mod->addrs[lo] == guest_addr) {
            return mod->fns[lo];
        }
    }
    return NULL;
}
