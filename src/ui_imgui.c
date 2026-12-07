#include "ui_imgui.h"
#include "game_v141.h"
#include "hook.h"
#include "coop_log.h"
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

typedef struct { float x, y; } ImVec2;

// Exported by SuperOdysseyRecomp.exe (Itanium C++ ABI via MinGW/Clang)
typedef void (*pfn_ImGui_NewFrame)(void);
typedef void (*pfn_ImGui_Render)(void);
typedef void *(*pfn_ImGui_GetIO)(void);
typedef bool (*pfn_ImGui_Begin)(const char *name, bool *p_open, int flags);
typedef void (*pfn_ImGui_End)(void);
typedef void (*pfn_ImGui_Text)(const char *fmt, ...);
typedef void (*pfn_ImGui_Separator)(void);
typedef bool (*pfn_ImGui_Button)(const char *label, const ImVec2 *size);
typedef void (*pfn_ImGui_SameLine)(float offset_from_start_x, float spacing);
typedef void (*pfn_ImGui_SetNextWindowPos)(const ImVec2 *pos, int cond, const ImVec2 *pivot);
typedef void (*pfn_ImGui_SetNextWindowSize)(const ImVec2 *size, int cond);
typedef void (*pfn_ImGui_SetNextWindowBgAlpha)(float alpha);

typedef bool (*pfn_menu_bool)(void);
typedef void (*pfn_menu_render)(void *a1, void *a2, uint32_t a3, uint32_t a4);
typedef bool (*pfn_menu_handle_event)(const void *sdl_event);

static pfn_ImGui_NewFrame orig_ImGui_NewFrame = NULL;
static pfn_ImGui_Render orig_ImGui_Render = NULL;
static pfn_ImGui_GetIO fn_GetIO = NULL;
static pfn_ImGui_Begin fn_Begin = NULL;
static pfn_ImGui_End fn_End = NULL;
static pfn_ImGui_Text fn_Text = NULL;
static pfn_ImGui_Separator fn_Separator = NULL;
static pfn_ImGui_Button fn_Button = NULL;
static pfn_ImGui_SameLine fn_SameLine = NULL;
static pfn_ImGui_SetNextWindowPos fn_SetNextWindowPos = NULL;
static pfn_ImGui_SetNextWindowSize fn_SetNextWindowSize = NULL;
static pfn_ImGui_SetNextWindowBgAlpha fn_SetNextWindowBgAlpha = NULL;

static pfn_menu_bool orig_menu_stats_visible = NULL;
static pfn_menu_bool orig_menu_input_captured = NULL;
static pfn_menu_bool orig_menu_overlay_lockfree = NULL;
static pfn_menu_render orig_menu_render = NULL;
static pfn_menu_handle_event orig_menu_handle_event = NULL;

// Dynamically decoded globals from exported SuperOdysseyRecomp.exe functions
static uint8_t **g_settings_ptr = NULL; // points to g_settings struct (show_fps at +0xa1)
static uint8_t *g_menu_open_ptr = NULL; // SuperOdysseyRecomp's internal F1 menu g_open flag

// Temporary flag during menu_render to trigger ImGui frame without drawing built-in FPS counter
static volatile bool g_spoofing_fps = false;
static uint8_t g_saved_fps_byte = 0;

static bool g_menu_open = false;
static bool g_f2_was_down = false;
static uint64_t g_render_frames = 0;

void ui_imgui_toggle_menu(void) { g_menu_open = !g_menu_open; }
bool ui_imgui_is_menu_open(void) { return g_menu_open; }

// ImGuiWindowFlags constants (Dear ImGui 1.9x)
enum {
    IMGUI_WIN_NO_TITLEBAR       = 1 << 0,
    IMGUI_WIN_NO_RESIZE         = 1 << 1,
    IMGUI_WIN_NO_MOVE           = 1 << 2,
    IMGUI_WIN_NO_SCROLLBAR      = 1 << 3,
    IMGUI_WIN_NO_COLLAPSE       = 1 << 5,
    IMGUI_WIN_ALWAYS_AUTO_RESIZE= 1 << 6,
    IMGUI_WIN_NO_SAVED_SETTINGS = 1 << 8,
    IMGUI_WIN_NO_INPUTS         = (1 << 18) | (1 << 19),
    IMGUI_COND_ALWAYS           = 1 << 0,
    IMGUI_COND_FIRST_USE_EVER   = 1 << 2,
};

static uint8_t *get_settings(void) {
    return g_settings_ptr ? *g_settings_ptr : NULL;
}

static bool hooked_menu_stats_visible(void) {
    // Always keep Vulkan overlay pass active so our Co-op HUD pill renders every frame
    return true;
}

static bool hooked_menu_input_captured(void) {
    if (g_menu_open) return true;
    return orig_menu_input_captured ? orig_menu_input_captured() : false;
}

static bool hooked_menu_overlay_lockfree(void) {
    if (g_menu_open) return false;
    return orig_menu_overlay_lockfree ? orig_menu_overlay_lockfree() : false;
}

static bool hooked_menu_handle_event(const void *sdl_event) {
    if (!orig_menu_handle_event) return false;
    if (g_menu_open && g_menu_open_ptr && !(*g_menu_open_ptr) && sdl_event) {
        uint32_t ev_type = *(const uint32_t *)sdl_event;
        // Forward mouse (0x400..0x403), keyboard (0x300..0x301), and text input (0x303)
        // to SuperOdysseyRecomp's internal ImGui event queue while our F2 menu is open.
        bool is_imgui_ev = (ev_type >= 0x400 && ev_type <= 0x403) ||
                           ev_type == 0x303 ||
                           ev_type == 0x300 || ev_type == 0x301;
        // Never spoof F1 (scancode 58) or F2 (scancode 59) so F1 menu does not toggle
        if ((ev_type == 0x300 || ev_type == 0x301)) {
            uint32_t scancode = *(const uint32_t *)((const uint8_t *)sdl_event + 0x18);
            if (scancode == 58 || scancode == 59) {
                is_imgui_ev = false;
            }
        }
        if (is_imgui_ev) {
            *g_menu_open_ptr = 1;
            bool consumed = orig_menu_handle_event(sdl_event);
            *g_menu_open_ptr = 0;
            return consumed;
        }
    }
    return orig_menu_handle_event(sdl_event);
}

static void hooked_menu_render(void *a1, void *a2, uint32_t a3, uint32_t a4) {
    if (!orig_menu_render) return;

    uint8_t *settings = get_settings();
    bool spoofed = false;
    if (settings && settings[0xa1] == 0 && settings[0xa2] == 0) {
        g_saved_fps_byte = settings[0xa1];
        settings[0xa1] = 1;
        g_spoofing_fps = true;
        spoofed = true;
    }

    orig_menu_render(a1, a2, a3, a4);

    if (spoofed && g_spoofing_fps) {
        settings[0xa1] = g_saved_fps_byte;
        g_spoofing_fps = false;
    }
}

static void hooked_ImGui_NewFrame(void) {
    if (orig_ImGui_NewFrame) orig_ImGui_NewFrame();

    // Restore show_fps immediately after ImGui::NewFrame so menu_render skips its built-in FPS box
    if (g_spoofing_fps) {
        uint8_t *settings = get_settings();
        if (settings) settings[0xa1] = g_saved_fps_byte;
        g_spoofing_fps = false;
    }

    // Draw software cursor when our F2 Co-op menu is open
    if (g_menu_open && fn_GetIO) {
        uint8_t *io = (uint8_t *)fn_GetIO();
        if (io) io[0x57] = 1; // ImGuiIO::MouseDrawCursor
    }
}

static void draw_coop_overlay(void) {
    if (!fn_Begin || !fn_End || !fn_Text) return;

    g_render_frames++;
    if (g_render_frames == 1) {
        coop_log("[ui] first ImGui overlay frame rendered!");
    }

    // Poll F2 key edge to toggle menu
    bool f2_down = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    if (f2_down && !g_f2_was_down) {
        g_menu_open = !g_menu_open;
    }
    g_f2_was_down = f2_down;

    GameSnapshot snap;
    game_v141_get_snapshot(&snap);

    // Compact top-left status badge (always visible)
    ImVec2 pos = { 14.0f, 14.0f };
    ImVec2 pivot = { 0.0f, 0.0f };
    if (fn_SetNextWindowPos) fn_SetNextWindowPos(&pos, IMGUI_COND_ALWAYS, &pivot);
    if (fn_SetNextWindowBgAlpha) fn_SetNextWindowBgAlpha(0.72f);

    int hud_flags = IMGUI_WIN_NO_TITLEBAR | IMGUI_WIN_NO_RESIZE | IMGUI_WIN_NO_MOVE |
                    IMGUI_WIN_NO_SCROLLBAR | IMGUI_WIN_ALWAYS_AUTO_RESIZE |
                    IMGUI_WIN_NO_SAVED_SETTINGS | IMGUI_WIN_NO_INPUTS;
    if (fn_Begin("##OdysseyCoopHUD", NULL, hud_flags)) {
        if (snap.in_stage) {
            fn_Text("Odyssey Co-op | %s | (%.0f, %.0f, %.0f) | F2 Menu",
                    snap.stage_name[0] ? snap.stage_name : "?",
                    snap.pos[0], snap.pos[1], snap.pos[2]);
        } else {
            fn_Text("Odyssey Co-op | Ready | F2 Menu");
        }
    }
    fn_End();

    if (g_menu_open) {
        ImVec2 mpos = { 14.0f, 56.0f };
        ImVec2 msize = { 420.0f, 300.0f };
        if (fn_SetNextWindowPos) fn_SetNextWindowPos(&mpos, IMGUI_COND_FIRST_USE_EVER, &pivot);
        if (fn_SetNextWindowSize) fn_SetNextWindowSize(&msize, IMGUI_COND_FIRST_USE_EVER);
        if (fn_SetNextWindowBgAlpha) fn_SetNextWindowBgAlpha(0.90f);
        if (fn_Begin("Super Odyssey Co-op & Debug (F2)", &g_menu_open, IMGUI_WIN_NO_COLLAPSE)) {
            fn_Text("Stage: %s", snap.stage_name[0] ? snap.stage_name : "(none)");
            fn_Text("Mario: (%.1f, %.1f, %.1f)  Quat: (%.2f, %.2f, %.2f, %.2f)",
                    snap.pos[0], snap.pos[1], snap.pos[2],
                    snap.quat[0], snap.quat[1], snap.quat[2], snap.quat[3]);
            fn_Text("Stage Ticks: %llu | Actor: %p",
                    (unsigned long long)snap.ticks, (void *)(uintptr_t)snap.player_actor);
            if (fn_Separator) fn_Separator();
            fn_Text("Networking & 3D Puppets: initializing next slice...");
        }
        fn_End();
    }
}

static void hooked_ImGui_Render(void) {
    draw_coop_overlay();
    if (orig_ImGui_Render) orig_ImGui_Render();
}

static void decode_exe_globals(HMODULE exe) {
    const uint8_t *fn_stats = (const uint8_t *)GetProcAddress(exe, "menu_stats_visible");
    if (fn_stats && fn_stats[0] == 0x48 && fn_stats[1] == 0x8b && fn_stats[2] == 0x0d) {
        int32_t disp = 0;
        memcpy(&disp, fn_stats + 3, 4);
        g_settings_ptr = (uint8_t **)(uintptr_t)(fn_stats + 7 + disp);
        coop_log("[ui] decoded g_settings_ptr=%p (val=%p)",
                 (void *)g_settings_ptr, (void *)get_settings());
    } else {
        coop_log("[ui] WARN: could not decode g_settings from menu_stats_visible");
    }

    const uint8_t *fn_open = (const uint8_t *)GetProcAddress(exe, "menu_is_open");
    if (fn_open && fn_open[0] == 0x0f && fn_open[1] == 0xb6 && fn_open[2] == 0x05) {
        int32_t disp = 0;
        memcpy(&disp, fn_open + 3, 4);
        g_menu_open_ptr = (uint8_t *)(uintptr_t)(fn_open + 7 + disp);
        coop_log("[ui] decoded g_menu_open_ptr=%p", (void *)g_menu_open_ptr);
    } else {
        coop_log("[ui] WARN: could not decode g_open from menu_is_open");
    }
}

bool ui_imgui_init(void) {
    HMODULE exe = GetModuleHandleA(NULL);
    if (!exe) return false;

    // Decode exe globals BEFORE hooking menu_stats_visible / menu_is_open
    decode_exe_globals(exe);

    void *newframe_addr = (void *)GetProcAddress(exe, "_ZN5ImGui8NewFrameEv");
    void *render_addr   = (void *)GetProcAddress(exe, "_ZN5ImGui6RenderEv");
    fn_GetIO            = (pfn_ImGui_GetIO)GetProcAddress(exe, "_ZN5ImGui5GetIOEv");
    fn_Begin            = (pfn_ImGui_Begin)GetProcAddress(exe, "_ZN5ImGui5BeginEPKcPbi");
    fn_End              = (pfn_ImGui_End)GetProcAddress(exe, "_ZN5ImGui3EndEv");
    fn_Text             = (pfn_ImGui_Text)GetProcAddress(exe, "_ZN5ImGui4TextEPKcz");
    fn_Separator        = (pfn_ImGui_Separator)GetProcAddress(exe, "_ZN5ImGui9SeparatorEv");
    fn_Button           = (pfn_ImGui_Button)GetProcAddress(exe, "_ZN5ImGui6ButtonEPKcRK6ImVec2");
    fn_SameLine         = (pfn_ImGui_SameLine)GetProcAddress(exe, "_ZN5ImGui8SameLineEff");
    fn_SetNextWindowPos = (pfn_ImGui_SetNextWindowPos)GetProcAddress(exe, "_ZN5ImGui16SetNextWindowPosERK6ImVec2iS2_");
    fn_SetNextWindowSize= (pfn_ImGui_SetNextWindowSize)GetProcAddress(exe, "_ZN5ImGui17SetNextWindowSizeERK6ImVec2i");
    fn_SetNextWindowBgAlpha = (pfn_ImGui_SetNextWindowBgAlpha)GetProcAddress(exe, "_ZN5ImGui20SetNextWindowBgAlphaEf");

    void *p_menu_render   = (void *)GetProcAddress(exe, "menu_render");
    void *p_menu_stats    = (void *)GetProcAddress(exe, "menu_stats_visible");
    void *p_menu_captured = (void *)GetProcAddress(exe, "menu_input_captured");
    void *p_menu_lockfree = (void *)GetProcAddress(exe, "menu_overlay_lockfree");
    void *p_menu_event    = (void *)GetProcAddress(exe, "menu_handle_event");

    if (!render_addr || !newframe_addr || !fn_Begin || !fn_End || !fn_Text) {
        coop_log("[ui] missing ImGui exports");
        return false;
    }

    bool ok = true;
    ok &= hook_install(newframe_addr, (void *)hooked_ImGui_NewFrame, (void **)&orig_ImGui_NewFrame, "ImGui::NewFrame");
    ok &= hook_install(render_addr, (void *)hooked_ImGui_Render, (void **)&orig_ImGui_Render, "ImGui::Render");
    if (p_menu_render) {
        ok &= hook_install(p_menu_render, (void *)hooked_menu_render, (void **)&orig_menu_render, "menu_render");
    }
    if (p_menu_stats) {
        ok &= hook_install(p_menu_stats, (void *)hooked_menu_stats_visible, (void **)&orig_menu_stats_visible, "menu_stats_visible");
    }
    if (p_menu_captured) {
        ok &= hook_install(p_menu_captured, (void *)hooked_menu_input_captured, (void **)&orig_menu_input_captured, "menu_input_captured");
    }
    if (p_menu_lockfree) {
        ok &= hook_install(p_menu_lockfree, (void *)hooked_menu_overlay_lockfree, (void **)&orig_menu_overlay_lockfree, "menu_overlay_lockfree");
    }
    if (p_menu_event) {
        ok &= hook_install(p_menu_event, (void *)hooked_menu_handle_event, (void **)&orig_menu_handle_event, "menu_handle_event");
    }
    return ok;
}
