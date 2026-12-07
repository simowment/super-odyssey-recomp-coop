#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include "coop_log.h"
#include "guest_cpu.h"
#include "game_v141.h"
#include "ui_imgui.h"
#include "net.h"

static HMODULE g_real_winmm = NULL;

static void ensure_real_winmm(void) {
    if (g_real_winmm) return;
    char sysdir[MAX_PATH];
    UINT n = GetSystemDirectoryA(sysdir, MAX_PATH);
    if (n > 0 && n + 12 < MAX_PATH) {
        lstrcatA(sysdir, "\\winmm.dll");
        g_real_winmm = LoadLibraryA(sysdir);
    }
}

#define FWD(ret, name, params, args) \
    typedef ret (WINAPI *pfn_##name) params; \
    static pfn_##name real_##name = NULL; \
    ret WINAPI coop_##name params { \
        ensure_real_winmm(); \
        if (!real_##name && g_real_winmm) \
            real_##name = (pfn_##name)GetProcAddress(g_real_winmm, #name); \
        return real_##name ? real_##name args : (ret)0; \
    }

FWD(MMRESULT, timeBeginPeriod, (UINT uPeriod), (uPeriod))
FWD(MMRESULT, timeEndPeriod, (UINT uPeriod), (uPeriod))
FWD(DWORD, timeGetTime, (void), ())
FWD(MMRESULT, timeGetDevCaps, (LPTIMECAPS ptc, UINT cbtc), (ptc, cbtc))
FWD(MMRESULT, timeKillEvent, (UINT uTimerID), (uTimerID))
FWD(MMRESULT, timeSetEvent, (UINT uDelay, UINT uResolution, LPTIMECALLBACK fptc, DWORD_PTR dwUser, UINT fuEvent), (uDelay, uResolution, fptc, dwUser, fuEvent))
FWD(BOOL, PlaySoundA, (LPCSTR pszSound, HMODULE hmod, DWORD fdwSound), (pszSound, hmod, fdwSound))
FWD(BOOL, PlaySoundW, (LPCWSTR pszSound, HMODULE hmod, DWORD fdwSound), (pszSound, hmod, fdwSound))

typedef const GameLibTables *(*pfn_gamelib_tables)(void);

static DWORD WINAPI coop_bootstrap_thread(LPVOID unused) {
    (void)unused;

    char log_path[MAX_PATH] = "odyssey_coop.log";
    DWORD env_n = GetEnvironmentVariableA("ODYSSEY_COOP_LOG", log_path, sizeof(log_path));
    if (env_n == 0 || env_n >= sizeof(log_path)) {
        lstrcpyA(log_path, "odyssey_coop.log");
    }
    coop_log_init(log_path);

    HMODULE exe = GetModuleHandleA(NULL);
    if (!exe) {
        coop_log("[boot] GetModuleHandleA(NULL) failed");
        return 0;
    }

    pfn_gamelib_tables fn_tables = (pfn_gamelib_tables)GetProcAddress(exe, "gamelib_tables");
    if (!fn_tables) {
        coop_log("[boot] gamelib_tables not found (not SuperOdysseyRecomp.exe); staying passive");
        return 0;
    }

    // Initialize networking & optional env-var auto-connect
    net_init();
    net_check_env_autoconnect();

    // Hook ImGui::Render right away so even config/early frames can render HUD
    bool ui_ok = ui_imgui_init();
    coop_log("[boot] ui_imgui_init -> %d", ui_ok ? 1 : 0);

    // Wait for odyssey_game.dll to finish loading (rebuilds can take ~30s)
    const GameLibTables *tables = NULL;
    for (int i = 0; i < 6000; i++) {
        tables = fn_tables();
        if (tables && tables->nmodules > 0) break;
        Sleep(50);
    }

    if (!tables) {
        coop_log("[boot] timed out waiting for gamelib_tables()");
        return 0;
    }

    coop_log("[boot] gamelib loaded: abi=%u id=%s modules=%u",
             tables->abi, tables->id ? tables->id : "?", tables->nmodules);
    for (uint32_t m = 0; m < tables->nmodules; m++) {
        coop_log("[boot]   module[%u] %s: %llu fns",
                 m, tables->modules[m].name,
                 (unsigned long long)(tables->modules[m].count ? *tables->modules[m].count : 0));
    }

    bool game_ok = game_v141_init(tables);
    coop_log("[boot] game_v141_init -> %d", game_ok ? 1 : 0);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        ensure_real_winmm();
        HANDLE th = CreateThread(NULL, 0, coop_bootstrap_thread, NULL, 0, NULL);
        if (th) CloseHandle(th);
    } else if (reason == DLL_PROCESS_DETACH) {
        net_shutdown();
        coop_log_close();
    }
    return TRUE;
}
