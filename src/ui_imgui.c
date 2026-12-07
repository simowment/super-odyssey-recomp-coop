#include "ui_imgui.h"
#include "game_v141.h"
#include "net.h"
#include "upnp.h"
#include "config.h"
#include "hook.h"
#include "coop_log.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct { float x, y; } ImVec2;

// Exported by SuperOdysseyRecomp.exe (Itanium C++ ABI via MinGW/Clang)
typedef void (*pfn_ImGui_NewFrame)(void);
typedef void (*pfn_ImGui_Render)(void);
typedef void *(*pfn_ImGui_GetIO)(void);
typedef void *(*pfn_ImGui_GetDrawList)(void);
typedef bool (*pfn_ImGui_Begin)(const char *name, bool *p_open, int flags);
typedef void (*pfn_ImGui_End)(void);
typedef void (*pfn_ImGui_Text)(const char *fmt, ...);
typedef void (*pfn_ImGui_Separator)(void);
typedef bool (*pfn_ImGui_Button)(const char *label, const ImVec2 *size);
typedef bool (*pfn_ImGui_Checkbox)(const char *label, bool *v);
typedef bool (*pfn_ImGui_InputText)(const char *label, char *buf, size_t buf_size, int flags, void *cb, void *user_data);
typedef void (*pfn_ImGui_SameLine)(float offset_from_start_x, float spacing);
typedef void (*pfn_ImGui_SetNextWindowPos)(const ImVec2 *pos, int cond, const ImVec2 *pivot);
typedef void (*pfn_ImGui_SetNextWindowSize)(const ImVec2 *size, int cond);
typedef void (*pfn_ImGui_SetNextWindowBgAlpha)(float alpha);
typedef void (*pfn_ImGui_PushID)(int int_id);
typedef void (*pfn_ImGui_PopID)(void);

typedef void (*pfn_DL_AddText)(void *dl, const ImVec2 *pos, uint32_t col, const char *text_begin, const char *text_end);
typedef void (*pfn_DL_AddCircleFilled)(void *dl, const ImVec2 *center, float radius, uint32_t col, int num_seg);
typedef void (*pfn_DL_AddCircle)(void *dl, const ImVec2 *center, float radius, uint32_t col, int num_seg, float thickness);
typedef void (*pfn_DL_AddRectFilled)(void *dl, const ImVec2 *p_min, const ImVec2 *p_max, uint32_t col, float rounding, int flags);
typedef void (*pfn_DL_AddRect)(void *dl, const ImVec2 *p_min, const ImVec2 *p_max, uint32_t col, float rounding, int flags, float thickness);
typedef void (*pfn_DL_AddTriangleFilled)(void *dl, const ImVec2 *p1, const ImVec2 *p2, const ImVec2 *p3, uint32_t col);

typedef bool (*pfn_menu_bool)(void);
typedef void (*pfn_menu_render)(void *a1, void *a2, uint32_t a3, uint32_t a4);
typedef bool (*pfn_menu_handle_event)(const void *sdl_event);

static pfn_ImGui_NewFrame orig_ImGui_NewFrame = NULL;
static pfn_ImGui_Render orig_ImGui_Render = NULL;
static pfn_ImGui_GetIO fn_GetIO = NULL;
static pfn_ImGui_GetDrawList fn_GetBgDrawList = NULL;
static pfn_ImGui_GetDrawList fn_GetFgDrawList = NULL;
static pfn_ImGui_Begin fn_Begin = NULL;
static pfn_ImGui_End fn_End = NULL;
static pfn_ImGui_Text fn_Text = NULL;
static pfn_ImGui_Separator fn_Separator = NULL;
static pfn_ImGui_Button fn_Button = NULL;
static pfn_ImGui_Checkbox fn_Checkbox = NULL;
static pfn_ImGui_InputText fn_InputText = NULL;
static pfn_ImGui_SameLine fn_SameLine = NULL;
static pfn_ImGui_SetNextWindowPos fn_SetNextWindowPos = NULL;
static pfn_ImGui_SetNextWindowSize fn_SetNextWindowSize = NULL;
static pfn_ImGui_SetNextWindowBgAlpha fn_SetNextWindowBgAlpha = NULL;
static pfn_ImGui_PushID fn_PushID = NULL;
static pfn_ImGui_PopID fn_PopID = NULL;

static pfn_DL_AddText fn_DL_AddText = NULL;
static pfn_DL_AddCircleFilled fn_DL_AddCircleFilled = NULL;
static pfn_DL_AddCircle fn_DL_AddCircle = NULL;
static pfn_DL_AddRectFilled fn_DL_AddRectFilled = NULL;
static pfn_DL_AddRect fn_DL_AddRect = NULL;
static pfn_DL_AddTriangleFilled fn_DL_AddTriangleFilled = NULL;

static pfn_menu_bool orig_menu_stats_visible = NULL;
static pfn_menu_bool orig_menu_input_captured = NULL;
static pfn_menu_bool orig_menu_overlay_lockfree = NULL;
static pfn_menu_render orig_menu_render = NULL;
static pfn_menu_handle_event orig_menu_handle_event = NULL;

static uint8_t **g_settings_ptr = NULL;
static uint8_t *g_menu_open_ptr = NULL;

static volatile bool g_spoofing_fps = false;
static uint8_t g_saved_fps_byte = 0;

static bool g_menu_open = false;
static bool g_f2_was_down = false;
static uint64_t g_render_frames = 0;

// Persistent user settings & clean form buffers
static CoopConfig g_cfg;
static char g_port_buf[16] = "47910";
static char g_join_buf[160] = "";
static char g_ui_feedback[128] = "";
static double g_ui_feedback_time = 0.0;
static bool g_show_advanced = false;
static bool g_has_saved_pos = false;
static float g_saved_pos[3] = {0, 0, 0};

// Distinct ABGR colors for up to 4 remote peers
static const uint32_t kPeerColors[4] = {
    0xFFFFD848U, // Sky Cyan
    0xFF7AFF5EU, // Luigi Green
    0xFF48D6FFU, // Gold
    0xFFE06EFFU, // Peach Pink
};

void ui_imgui_toggle_menu(void) { g_menu_open = !g_menu_open; }
bool ui_imgui_is_menu_open(void) { return g_menu_open; }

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

static void get_display_size(float *out_w, float *out_h) {
    float w = 1920.0f, h = 1080.0f;
    if (fn_GetIO) {
        const float *ds = (const float *)((const uint8_t *)fn_GetIO() + 0x08);
        if (ds && ds[0] >= 320.0f && ds[0] <= 8192.0f && ds[1] >= 240.0f && ds[1] <= 8192.0f) {
            w = ds[0];
            h = ds[1];
        }
    }
    *out_w = w;
    *out_h = h;
}

static void set_feedback(const char *msg) {
    snprintf(g_ui_feedback, sizeof(g_ui_feedback), "%s", msg ? msg : "");
    g_ui_feedback_time = net_now_sec();
}

static bool copy_to_clipboard(const char *text) {
    if (!text || !text[0]) return false;
    if (!OpenClipboard(NULL)) return false;
    EmptyClipboard();
    size_t len = strlen(text) + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, len);
    bool ok = false;
    if (mem) {
        void *dst = GlobalLock(mem);
        if (dst) {
            memcpy(dst, text, len);
            GlobalUnlock(mem);
            ok = (SetClipboardData(CF_TEXT, mem) != NULL);
        }
    }
    CloseClipboard();
    return ok;
}

static bool read_from_clipboard(char *out, size_t cap) {
    if (!out || cap < 2) return false;
    out[0] = '\0';
    if (!IsClipboardFormatAvailable(CF_TEXT) || !OpenClipboard(NULL)) return false;
    HANDLE h = GetClipboardData(CF_TEXT);
    bool ok = false;
    if (h) {
        const char *src = (const char *)GlobalLock(h);
        if (src) {
            while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
            size_t i = 0;
            while (src[i] && src[i] != '\r' && src[i] != '\n' && i + 1 < cap) {
                out[i] = src[i];
                i++;
            }
            while (i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\t')) i--;
            out[i] = '\0';
            ok = (i > 0);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return ok;
}

static void save_current_config(void) {
    int p = atoi(g_port_buf);
    if (p > 0 && p <= 65535) g_cfg.port = (uint16_t)p;
    game_v141_set_options(g_cfg.auto_follow_host, g_cfg.player_bounce);
    coop_config_save(&g_cfg);
}

static bool ui_button(const char *label) {
    if (!fn_Button) return false;
    ImVec2 sz = { 0.0f, 0.0f };
    return fn_Button(label, &sz);
}

static bool ui_button_wide(const char *label, float w, float h) {
    if (!fn_Button) return false;
    ImVec2 sz = { w, h };
    return fn_Button(label, &sz);
}

static bool hooked_menu_stats_visible(void) {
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
        bool is_imgui_ev = (ev_type >= 0x400 && ev_type <= 0x403) ||
                           ev_type == 0x303 ||
                           ev_type == 0x300 || ev_type == 0x301;
        if (ev_type == 0x300 || ev_type == 0x301) {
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

    if (g_spoofing_fps) {
        uint8_t *settings = get_settings();
        if (settings) settings[0xa1] = g_saved_fps_byte;
        g_spoofing_fps = false;
    }

    if (g_menu_open && fn_GetIO) {
        uint8_t *io = (uint8_t *)fn_GetIO();
        if (io) io[0x57] = 1; // ImGuiIO::MouseDrawCursor
    }
}

static void do_join_input(const char *input) {
    if (!input || !input[0]) {
        set_feedback("Copy a friend's invite code first, then click Paste & Join.");
        return;
    }
    snprintf(g_join_buf, sizeof(g_join_buf), "%s", input);
    snprintf(g_cfg.last_join, sizeof(g_cfg.last_join), "%s", input);
    save_current_config();
    if (!net_client_join_smart(input, g_cfg.relay_url, g_cfg.player_name)) {
        NetSnapshot tmp;
        net_get_snapshot(&tmp);
        set_feedback(tmp.status);
    } else {
        set_feedback("Connecting...");
    }
}

// ---------- 3D Floating Name Tags & Off-Screen Direction Arrows ----------

static void draw_pill_label(void *dl, float cx, float cy, const char *text, uint32_t accent_col) {
    if (!dl || !fn_DL_AddText || !fn_DL_AddRectFilled || !text || !text[0]) return;
    float tw = (float)strlen(text) * 9.2f;
    float pad_x = 10.0f, pad_y = 5.0f;
    ImVec2 pmin = { cx - tw * 0.5f - pad_x, cy - 10.0f - pad_y };
    ImVec2 pmax = { cx + tw * 0.5f + pad_x, cy + 10.0f + pad_y };
    fn_DL_AddRectFilled(dl, &pmin, &pmax, 0xCC10141CU, 6.0f, 0);
    if (fn_DL_AddRect) {
        fn_DL_AddRect(dl, &pmin, &pmax, accent_col, 6.0f, 0, 1.8f);
    }
    ImVec2 tpos = { cx - tw * 0.5f, cy - 9.0f };
    fn_DL_AddText(dl, &tpos, 0xFFFFFFFFU, text, NULL);
}

static void draw_world_name_tags(const GameSnapshot *snap, const NetSnapshot *ns, float disp_w, float disp_h) {
    if (!g_cfg.show_name_tags || !snap->in_stage || !snap->has_camera || snap->map_open) return;
    if (ns->remote_count <= 0 || !fn_GetBgDrawList || !fn_DL_AddText) return;

    void *dl = fn_GetBgDrawList();
    if (!dl) return;

    const float *V = snap->view_mtx;
    const float *P = snap->proj_mtx;

    for (int i = 0; i < ns->remote_count; i++) {
        const NetPeerView *p = &ns->peers[i];
        if (!p->connected || !p->has_pose) continue;
        if (p->stage[0] && snap->stage_name[0] && strcmp(p->stage, snap->stage_name) != 0) continue;

        float wx = p->pos[0];
        float wy = p->pos[1] + 185.0f;
        float wz = p->pos[2];

        float dx = p->pos[0] - snap->pos[0];
        float dy = p->pos[1] - snap->pos[1];
        float dz = p->pos[2] - snap->pos[2];
        float dist_m = sqrtf(dx * dx + dy * dy + dz * dz) / 100.0f;

        char label[64];
        if (p->capture[0]) {
            snprintf(label, sizeof(label), "%s [%s] %.0fm", p->name, p->capture, dist_m);
        } else if (dist_m >= 6.0f) {
            snprintf(label, sizeof(label), "%s (%.0fm)", p->name, dist_m);
        } else {
            snprintf(label, sizeof(label), "%s", p->name);
        }

        float vx = wx * V[0] + wy * V[1] + wz * V[2] + V[3];
        float vy = wx * V[4] + wy * V[5] + wz * V[6] + V[7];
        float vz = wx * V[8] + wy * V[9] + wz * V[10] + V[11];

        float cx = vx * P[0] + vy * P[1] + vz * P[2] + P[3];
        float cy = vx * P[4] + vy * P[5] + vz * P[6] + P[7];
        float cw = vx * P[12] + vy * P[13] + vz * P[14] + P[15];

        uint32_t col = kPeerColors[i % 4];
        bool in_front = (cw > 0.05f);
        float ndc_x = in_front ? (cx / cw) : (-cx / (fabsf(cw) + 0.05f));
        float ndc_y = in_front ? (cy / cw) : (-cy / (fabsf(cw) + 0.05f));

        if (in_front && fabsf(ndc_x) <= 0.96f && fabsf(ndc_y) <= 0.94f) {
            float sx = (ndc_x * 0.5f + 0.5f) * disp_w;
            float sy = (0.5f - ndc_y * 0.5f) * disp_h;
            draw_pill_label(dl, sx, sy - 14.0f, label, col);
            if (fn_DL_AddTriangleFilled) {
                ImVec2 t1 = { sx - 5.0f, sy - 2.0f };
                ImVec2 t2 = { sx + 5.0f, sy - 2.0f };
                ImVec2 t3 = { sx,        sy + 5.0f };
                fn_DL_AddTriangleFilled(dl, &t1, &t2, &t3, col);
            }
        } else {
            // Off-screen edge directional arrow
            float sx_dir = ndc_x;
            float sy_dir = -ndc_y;
            float len = sqrtf(sx_dir * sx_dir + sy_dir * sy_dir);
            if (len < 1e-4f) { sx_dir = 0.0f; sy_dir = -1.0f; }
            else { sx_dir /= len; sy_dir /= len; }

            float half_w = disp_w * 0.5f - 54.0f;
            float half_h = disp_h * 0.5f - 44.0f;
            float tx = (fabsf(sx_dir) > 1e-4f) ? (half_w / fabsf(sx_dir)) : 1e9f;
            float ty = (fabsf(sy_dir) > 1e-4f) ? (half_h / fabsf(sy_dir)) : 1e9f;
            float t = (tx < ty) ? tx : ty;

            float ex = disp_w * 0.5f + sx_dir * t;
            float ey = disp_h * 0.5f + sy_dir * t;

            if (fn_DL_AddTriangleFilled) {
                float px = -sy_dir, py = sx_dir;
                ImVec2 tip   = { ex + sx_dir * 12.0f, ey + sy_dir * 12.0f };
                ImVec2 left  = { ex - sx_dir * 6.0f + px * 7.0f, ey - sy_dir * 6.0f + py * 7.0f };
                ImVec2 right = { ex - sx_dir * 6.0f - px * 7.0f, ey - sy_dir * 6.0f - py * 7.0f };
                fn_DL_AddTriangleFilled(dl, &tip, &left, &right, col);
            }
            draw_pill_label(dl, ex - sx_dir * 26.0f, ey - sy_dir * 16.0f, label, col);
        }
    }
}

// ---------- In-Game Kingdom Map Friend Pins ----------

static void draw_map_friend_pins(const GameSnapshot *snap, const NetSnapshot *ns, float disp_w, float disp_h) {
    if (!g_cfg.show_map_pins || !snap->in_stage || !snap->map_open) return;
    if (ns->remote_count <= 0) return;

    void *dl = fn_GetFgDrawList ? fn_GetFgDrawList() : (fn_GetBgDrawList ? fn_GetBgDrawList() : NULL);
    if (!dl || !fn_DL_AddCircleFilled || !fn_DL_AddText) return;

    int other_stage_count = 0;

    if (snap->has_map_proj) {
        const float *m = snap->map_mtx;
        double pulse = 0.5 + 0.5 * sin(net_now_sec() * 5.0);

        for (int i = 0; i < ns->remote_count; i++) {
            const NetPeerView *p = &ns->peers[i];
            if (!p->connected || !p->has_pose) continue;
            bool same_stage = (p->stage[0] == '\0') ||
                              (snap->stage_name[0] && strcmp(p->stage, snap->stage_name) == 0);
            if (!same_stage) {
                other_stage_count++;
                continue;
            }

            // Exact SMO MapLayout::updateIconPos world->layout projection (1280x720 centered, +Y up)
            double mx = (double)p->pos[0] * m[0] + (double)p->pos[1] * m[1] + (double)p->pos[2] * m[2] + (double)m[3];
            double my = (double)p->pos[0] * m[4] + (double)p->pos[1] * m[5] + (double)p->pos[2] * m[6] + (double)m[7];
            float lx = (float)((mx * 1024.0 + (double)snap->map_pan[0]) * (double)snap->map_zoom);
            float ly = (float)((my * 1024.0 + (double)snap->map_pan[1]) * (double)snap->map_zoom);
            float sx = (lx / 1280.0f + 0.5f) * disp_w;
            float sy = (0.5f - ly / 720.0f) * disp_h;

            if (sx < 16.0f || sx > disp_w - 16.0f || sy < 16.0f || sy > disp_h - 16.0f) continue;

            uint32_t col = kPeerColors[i % 4];
            ImVec2 ctr = { sx, sy };

            // Pulsing beacon ring + dark outline + colored Mario pin
            if (fn_DL_AddCircle) {
                fn_DL_AddCircle(dl, &ctr, (float)(12.0 + pulse * 5.0), col, 24, 2.5f);
            }
            fn_DL_AddCircleFilled(dl, &ctr, 9.5f, 0xFF10141CU, 20);
            fn_DL_AddCircleFilled(dl, &ctr, 7.0f, col, 20);
            fn_DL_AddCircleFilled(dl, &ctr, 2.8f, 0xFFFFFFFFU, 12);

            char label[64];
            if (p->capture[0]) {
                snprintf(label, sizeof(label), "%s [%s]", p->name, p->capture);
            } else {
                snprintf(label, sizeof(label), "%s", p->name);
            }
            draw_pill_label(dl, sx, sy - 22.0f, label, col);
        }
    } else {
        for (int i = 0; i < ns->remote_count; i++) {
            if (ns->peers[i].connected && ns->peers[i].stage[0] &&
                strcmp(ns->peers[i].stage, snap->stage_name) != 0) {
                other_stage_count++;
            }
        }
    }

    // Compact legend box in bottom-right corner of Map screen for friends in other kingdoms
    if (other_stage_count > 0 && fn_DL_AddRectFilled) {
        float box_w = 320.0f;
        float box_h = 26.0f + (float)other_stage_count * 20.0f;
        ImVec2 pmin = { disp_w - box_w - 20.0f, disp_h - box_h - 20.0f };
        ImVec2 pmax = { disp_w - 20.0f,         disp_h - 20.0f };
        fn_DL_AddRectFilled(dl, &pmin, &pmax, 0xD010141CU, 6.0f, 0);
        if (fn_DL_AddRect) fn_DL_AddRect(dl, &pmin, &pmax, 0xFF66B8FFU, 6.0f, 0, 1.5f);
        ImVec2 hdr = { pmin.x + 10.0f, pmin.y + 6.0f };
        fn_DL_AddText(dl, &hdr, 0xFF66D8FFU, "Friends in Other Stages (F2 to Warp):", NULL);
        float y = pmin.y + 24.0f;
        for (int i = 0; i < ns->remote_count; i++) {
            const NetPeerView *p = &ns->peers[i];
            if (!p->connected || !p->stage[0] || strcmp(p->stage, snap->stage_name) == 0) continue;
            char line[96];
            snprintf(line, sizeof(line), "  %s -> %s", p->name, p->stage);
            ImVec2 lpos = { pmin.x + 10.0f, y };
            fn_DL_AddText(dl, &lpos, kPeerColors[i % 4], line, NULL);
            y += 20.0f;
        }
    }
}

static void draw_coop_overlay(void) {
    if (!fn_Begin || !fn_End || !fn_Text) return;

    g_render_frames++;
    if (g_render_frames == 1) {
        coop_log("[ui] first ImGui overlay frame rendered!");
    }

    bool f2_down = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    if (f2_down && !g_f2_was_down) {
        g_menu_open = !g_menu_open;
    }
    g_f2_was_down = f2_down;

    GameSnapshot snap;
    game_v141_get_snapshot(&snap);
    NetSnapshot ns;
    net_get_snapshot(&ns);
    UpnpState upnp;
    upnp_get_state(&upnp);
    double now = net_now_sec();

    float disp_w = 1920.0f, disp_h = 1080.0f;
    get_display_size(&disp_w, &disp_h);

    // Draw 3D Name Tags / Off-Screen Arrows & Kingdom Map Friend Pins
    draw_world_name_tags(&snap, &ns, disp_w, disp_h);
    draw_map_friend_pins(&snap, &ns, disp_w, disp_h);

    // Compact top-left status badge
    ImVec2 pos = { 14.0f, 14.0f };
    ImVec2 pivot = { 0.0f, 0.0f };
    if (fn_SetNextWindowPos) fn_SetNextWindowPos(&pos, IMGUI_COND_ALWAYS, &pivot);
    if (fn_SetNextWindowBgAlpha) fn_SetNextWindowBgAlpha(0.74f);

    int hud_flags = IMGUI_WIN_NO_TITLEBAR | IMGUI_WIN_NO_RESIZE | IMGUI_WIN_NO_MOVE |
                    IMGUI_WIN_NO_SCROLLBAR | IMGUI_WIN_ALWAYS_AUTO_RESIZE |
                    IMGUI_WIN_NO_SAVED_SETTINGS | IMGUI_WIN_NO_INPUTS;
    if (fn_Begin("##OdysseyCoopHUD", NULL, hud_flags)) {
        if (ns.role == NET_ROLE_HOST) {
            const char *mode_lbl = (ns.transport == NET_TRANSPORT_RELAY) ? "ROOM" : "HOST";
            fn_Text("Odyssey Co-op | %s (%d/%d) | Code: %s | %s | F2 Menu",
                    mode_lbl,
                    ns.remote_count + 1, COOP_MAX_REMOTE_PEERS + 1,
                    ns.join_code,
                    snap.stage_name[0] ? snap.stage_name : "Lobby");
        } else if (ns.role == NET_ROLE_CLIENT && ns.client_connected) {
            fn_Text("Odyssey Co-op | CO-OP (%d/%d) %ums | %s | F2 Menu",
                    ns.remote_count + 1, COOP_MAX_REMOTE_PEERS + 1,
                    (unsigned)ns.rtt_ms,
                    snap.stage_name[0] ? snap.stage_name : "Lobby");
        } else if (ns.role == NET_ROLE_CLIENT) {
            fn_Text("Odyssey Co-op | Connecting... | %s | F2 Menu",
                    snap.stage_name[0] ? snap.stage_name : "Lobby");
        } else {
            fn_Text("Odyssey Co-op | %s | F2 Play Online",
                    snap.stage_name[0] ? snap.stage_name : "Ready");
        }

        if (ns.last_toast[0] && (now - ns.last_toast_time) < 5.0) {
            fn_Text(">> %s", ns.last_toast);
        }
    }
    fn_End();

    if (!g_menu_open) return;

    ImVec2 mpos = { 14.0f, 64.0f };
    ImVec2 msize = { 510.0f, g_show_advanced ? 595.0f : 445.0f };
    if (fn_SetNextWindowPos) fn_SetNextWindowPos(&mpos, IMGUI_COND_FIRST_USE_EVER, &pivot);
    if (fn_SetNextWindowSize) fn_SetNextWindowSize(&msize, IMGUI_COND_ALWAYS);
    if (fn_SetNextWindowBgAlpha) fn_SetNextWindowBgAlpha(0.93f);

    if (fn_Begin("Super Odyssey Online Co-op (F2)", &g_menu_open, IMGUI_WIN_NO_COLLAPSE)) {
        // Player Name (auto-saved)
        if (fn_InputText) {
            if (fn_InputText("Your Name", g_cfg.player_name, sizeof(g_cfg.player_name), 0, NULL, NULL)) {
                save_current_config();
            }
        }

        if (g_ui_feedback[0] && (now - g_ui_feedback_time) < 6.0) {
            fn_Text(">> %s", g_ui_feedback);
        }
        if (fn_Separator) fn_Separator();

        if (ns.role == NET_ROLE_OFFLINE) {
            fn_Text("Play with Friends:");
            if (g_cfg.relay_url[0]) {
                if (ui_button_wide("Create Online Room (6-Char Code, No Port Forward)", 475.0f, 32.0f)) {
                    save_current_config();
                    if (net_host_room(g_cfg.relay_url, NULL, g_cfg.player_name)) {
                        NetSnapshot tmp;
                        net_get_snapshot(&tmp);
                        copy_to_clipboard(tmp.join_code);
                        char msg[128];
                        snprintf(msg, sizeof(msg), "Room %s copied! Send it to your friend.", tmp.join_code);
                        set_feedback(msg);
                    }
                }
                if (ui_button("Host Direct (LAN / UPnP + STUN)")) {
                    save_current_config();
                    if (net_host_start(g_cfg.port, g_cfg.player_name, true)) {
                        NetSnapshot tmp;
                        net_get_snapshot(&tmp);
                        copy_to_clipboard(tmp.join_code);
                        set_feedback("Hosting! Invite code copied to clipboard.");
                    }
                }
            } else {
                if (ui_button_wide("Host Game (Auto Online UPnP + STUN + LAN)", 475.0f, 32.0f)) {
                    save_current_config();
                    if (net_host_start(g_cfg.port, g_cfg.player_name, true)) {
                        NetSnapshot tmp;
                        net_get_snapshot(&tmp);
                        copy_to_clipboard(tmp.join_code);
                        set_feedback("Hosting! Invite code copied - send to a friend.");
                    }
                }
                fn_Text("Tip: Behind strict Wi-Fi/CGNAT? Add a free Relay URL in Advanced.");
            }

            if (fn_Separator) fn_Separator();

            fn_Text("Join a Friend:");
            if (ui_button_wide("Paste Invite Code & Join (from Clipboard)", 475.0f, 32.0f)) {
                char clip[160];
                if (read_from_clipboard(clip, sizeof(clip))) {
                    do_join_input(clip);
                } else {
                    set_feedback("Clipboard is empty - copy your friend's code first.");
                }
            }

            if (fn_InputText) {
                fn_InputText("Or type code", g_join_buf, sizeof(g_join_buf), 0, NULL, NULL);
            }
            if (ui_button("Join")) {
                do_join_input(g_join_buf);
            }
            if (g_cfg.last_join[0]) {
                if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                char rbtn[80];
                snprintf(rbtn, sizeof(rbtn), "Rejoin Last (%.18s)", g_cfg.last_join);
                if (ui_button(rbtn)) {
                    do_join_input(g_cfg.last_join);
                }
            }

            if (ns.lan_count > 0) {
                if (fn_Separator) fn_Separator();
                fn_Text("Friends on Local Network (%d):", ns.lan_count);
                for (int i = 0; i < ns.lan_count; i++) {
                    const NetLanHost *lh = &ns.lan_hosts[i];
                    if (fn_PushID) fn_PushID(100 + i);
                    fn_Text("  %s (%u/5) - %s", lh->host_name, (unsigned)lh->player_count,
                            lh->stage[0] ? lh->stage : "Lobby");
                    if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                    if (ui_button("Join")) {
                        char addr[48];
                        snprintf(addr, sizeof(addr), "%u.%u.%u.%u:%u",
                                 (lh->ipv4 >> 24) & 0xFF, (lh->ipv4 >> 16) & 0xFF,
                                 (lh->ipv4 >> 8) & 0xFF, lh->ipv4 & 0xFF, (unsigned)lh->port);
                        do_join_input(addr);
                    }
                    if (fn_PopID) fn_PopID();
                }
            }
        } else {
            fn_Text("Status: %s", ns.status);
            if (ns.role == NET_ROLE_HOST) {
                fn_Text("Reachability: %s", ns.nat_status);
                fn_Text("Invite Code:  %s", ns.join_code);
                if (fn_SameLine) fn_SameLine(0.0f, 10.0f);
                if (ui_button("Copy Invite Code")) {
                    if (copy_to_clipboard(ns.join_code)) {
                        set_feedback("Invite code copied to clipboard!");
                    }
                }
                if (ns.transport == NET_TRANSPORT_RELAY && g_cfg.relay_url[0]) {
                    if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                    if (ui_button("Copy Full Link")) {
                        char full[200];
                        snprintf(full, sizeof(full), "%s/room/%s", g_cfg.relay_url, ns.join_code);
                        if (copy_to_clipboard(full)) {
                            set_feedback("Full room link copied!");
                        }
                    }
                }
            }

            if (ui_button("Leave Session")) {
                net_disconnect();
                set_feedback("Disconnected.");
            }

            if (fn_Separator) fn_Separator();
            fn_Text("Players in Session (%d/5)", ns.remote_count + 1);
            fn_Text("Synced: %u Moons | %u Switches | %u Enemies | %u Flags | %u Coins",
                    ns.synced_shines, ns.synced_switches, ns.synced_actors_killed,
                    ns.synced_checkpoints, ns.synced_coins);
            for (int i = 0; i < ns.remote_count; i++) {
                const NetPeerView *p = &ns.peers[i];
                if (fn_PushID) fn_PushID(200 + i);
                if (p->capture[0]) {
                    fn_Text("  %s [%s] @ %s  %ums", p->name, p->capture,
                            p->stage[0] ? p->stage : "Loading...", (unsigned)p->rtt_ms);
                } else {
                    fn_Text("  %s @ %s  %ums", p->name,
                            p->stage[0] ? p->stage : "Loading...", (unsigned)p->rtt_ms);
                }
                bool same_stage = p->has_pose && snap.in_stage &&
                                  (p->stage[0] == '\0' || strcmp(p->stage, snap.stage_name) == 0);
                if (same_stage) {
                    if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                    if (ui_button("TP to Friend")) {
                        float dest[3] = { p->pos[0], p->pos[1] + 80.0f, p->pos[2] };
                        game_v141_request_teleport(dest);
                    }
                } else if (snap.in_stage && p->stage[0]) {
                    if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                    if (ui_button("Warp to Friend")) {
                        game_v141_request_stage_warp(p->stage, p->scenario_no, p->peer_id);
                        char wmsg[128];
                        snprintf(wmsg, sizeof(wmsg), "Warping to %s (%s)...", p->name, p->stage);
                        set_feedback(wmsg);
                    }
                }
                if (fn_PopID) fn_PopID();
            }
        }

        // --- CO-OP EXPERIENCE TOGGLES ---
        if (fn_Checkbox) {
            if (fn_Separator) fn_Separator();
            bool changed = false;
            changed |= fn_Checkbox("Auto-Follow Host", &g_cfg.auto_follow_host);
            if (fn_SameLine) fn_SameLine(0.0f, 16.0f);
            changed |= fn_Checkbox("Head & Cappy Bounce", &g_cfg.player_bounce);
            changed |= fn_Checkbox("3D Name Tags", &g_cfg.show_name_tags);
            if (fn_SameLine) fn_SameLine(0.0f, 36.0f);
            changed |= fn_Checkbox("Kingdom Map Friend Pins", &g_cfg.show_map_pins);
            if (changed) save_current_config();
        }

        // --- COLLAPSIBLE ADVANCED & DEBUG ---
        if (fn_Separator) fn_Separator();
        if (ui_button(g_show_advanced ? "Hide Advanced & Debug" : "Show Advanced & Debug")) {
            g_show_advanced = !g_show_advanced;
        }
        if (g_show_advanced) {
            if (fn_InputText) {
                fn_InputText("Relay URL", g_cfg.relay_url, sizeof(g_cfg.relay_url), 0, NULL, NULL);
                fn_InputText("UDP Port", g_port_buf, sizeof(g_port_buf), 0, NULL, NULL);
            }
            if (ui_button("Save Settings")) {
                save_current_config();
                set_feedback("Saved to odyssey_coop.ini");
            }
            if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
            if (ui_button("Paste Relay URL")) {
                char clip[160];
                if (read_from_clipboard(clip, sizeof(clip))) {
                    snprintf(g_cfg.relay_url, sizeof(g_cfg.relay_url), "%s", clip);
                    save_current_config();
                    set_feedback("Relay URL pasted & saved!");
                }
            }
            if (upnp.attempted) {
                fn_Text("UPnP: %s", upnp.status);
            }
            fn_Text("Stage: %s (sc=%d) | Outfit: %s/%s | Cap: %s",
                    snap.stage_name[0] ? snap.stage_name : "(none)", snap.scenario_no,
                    snap.body_name[0] ? snap.body_name : "Mario",
                    snap.cap_name[0] ? snap.cap_name : "Mario",
                    snap.capture_name[0] ? snap.capture_name : "-");
            fn_Text("Puppets: %d/%d (Caps:%d) | World: %de %db %dsw | Cam:%d Map:%d | TX:%u RX:%u",
                    snap.puppets_active, snap.puppets_ready, snap.cap_puppets_ready,
                    snap.tracked_enemies, snap.tracked_bosses, snap.tracked_switches,
                    snap.has_camera ? 1 : 0, snap.map_open ? 1 : 0,
                    ns.tx_packets, ns.rx_packets);
            fn_Text("Pos: (%.1f, %.1f, %.1f)", snap.pos[0], snap.pos[1], snap.pos[2]);
            if (snap.in_stage) {
                if (ui_button("Save Pos")) {
                    memcpy(g_saved_pos, snap.pos, sizeof(g_saved_pos));
                    g_has_saved_pos = true;
                }
                if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                if (g_has_saved_pos && ui_button("Load Pos")) {
                    game_v141_request_teleport(g_saved_pos);
                }
                if (fn_SameLine) fn_SameLine(0.0f, 8.0f);
                if (ui_button("Hop +250 Y")) {
                    float hop[3] = { snap.pos[0], snap.pos[1] + 250.0f, snap.pos[2] };
                    game_v141_request_teleport(hop);
                }
            }
        }
    }
    fn_End();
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
    }

    const uint8_t *fn_open = (const uint8_t *)GetProcAddress(exe, "menu_is_open");
    if (fn_open && fn_open[0] == 0x0f && fn_open[1] == 0xb6 && fn_open[2] == 0x05) {
        int32_t disp = 0;
        memcpy(&disp, fn_open + 3, 4);
        g_menu_open_ptr = (uint8_t *)(uintptr_t)(fn_open + 7 + disp);
        coop_log("[ui] decoded g_menu_open_ptr=%p", (void *)g_menu_open_ptr);
    }
}

bool ui_imgui_init(void) {
    HMODULE exe = GetModuleHandleA(NULL);
    if (!exe) return false;

    coop_config_load(&g_cfg);
    game_v141_set_options(g_cfg.auto_follow_host, g_cfg.player_bounce);
    snprintf(g_port_buf, sizeof(g_port_buf), "%u", (unsigned)g_cfg.port);
    if (g_cfg.last_join[0]) {
        snprintf(g_join_buf, sizeof(g_join_buf), "%s", g_cfg.last_join);
    }

    decode_exe_globals(exe);

    void *newframe_addr = (void *)GetProcAddress(exe, "_ZN5ImGui8NewFrameEv");
    void *render_addr   = (void *)GetProcAddress(exe, "_ZN5ImGui6RenderEv");
    fn_GetIO            = (pfn_ImGui_GetIO)GetProcAddress(exe, "_ZN5ImGui5GetIOEv");
    fn_GetBgDrawList    = (pfn_ImGui_GetDrawList)GetProcAddress(exe, "_ZN5ImGui21GetBackgroundDrawListEv");
    fn_GetFgDrawList    = (pfn_ImGui_GetDrawList)GetProcAddress(exe, "_ZN5ImGui21GetForegroundDrawListEv");
    fn_Begin            = (pfn_ImGui_Begin)GetProcAddress(exe, "_ZN5ImGui5BeginEPKcPbi");
    fn_End              = (pfn_ImGui_End)GetProcAddress(exe, "_ZN5ImGui3EndEv");
    fn_Text             = (pfn_ImGui_Text)GetProcAddress(exe, "_ZN5ImGui4TextEPKcz");
    fn_Separator        = (pfn_ImGui_Separator)GetProcAddress(exe, "_ZN5ImGui9SeparatorEv");
    fn_Button           = (pfn_ImGui_Button)GetProcAddress(exe, "_ZN5ImGui6ButtonEPKcRK6ImVec2");
    fn_Checkbox         = (pfn_ImGui_Checkbox)GetProcAddress(exe, "_ZN5ImGui8CheckboxEPKcPb");
    fn_InputText        = (pfn_ImGui_InputText)GetProcAddress(exe, "_ZN5ImGui9InputTextEPKcPcyiPFiP26ImGuiInputTextCallbackDataEPv");
    fn_SameLine         = (pfn_ImGui_SameLine)GetProcAddress(exe, "_ZN5ImGui8SameLineEff");
    fn_SetNextWindowPos = (pfn_ImGui_SetNextWindowPos)GetProcAddress(exe, "_ZN5ImGui16SetNextWindowPosERK6ImVec2iS2_");
    fn_SetNextWindowSize= (pfn_ImGui_SetNextWindowSize)GetProcAddress(exe, "_ZN5ImGui17SetNextWindowSizeERK6ImVec2i");
    fn_SetNextWindowBgAlpha = (pfn_ImGui_SetNextWindowBgAlpha)GetProcAddress(exe, "_ZN5ImGui20SetNextWindowBgAlphaEf");
    fn_PushID           = (pfn_ImGui_PushID)GetProcAddress(exe, "_ZN5ImGui6PushIDEi");
    fn_PopID            = (pfn_ImGui_PopID)GetProcAddress(exe, "_ZN5ImGui5PopIDEv");

    fn_DL_AddText           = (pfn_DL_AddText)GetProcAddress(exe, "_ZN10ImDrawList7AddTextERK6ImVec2jPKcS4_");
    fn_DL_AddCircleFilled   = (pfn_DL_AddCircleFilled)GetProcAddress(exe, "_ZN10ImDrawList15AddCircleFilledERK6ImVec2fji");
    fn_DL_AddCircle         = (pfn_DL_AddCircle)GetProcAddress(exe, "_ZN10ImDrawList9AddCircleERK6ImVec2fjif");
    fn_DL_AddRectFilled     = (pfn_DL_AddRectFilled)GetProcAddress(exe, "_ZN10ImDrawList13AddRectFilledERK6ImVec2S2_jfi");
    fn_DL_AddRect           = (pfn_DL_AddRect)GetProcAddress(exe, "_ZN10ImDrawList7AddRectERK6ImVec2S2_jfif");
    fn_DL_AddTriangleFilled = (pfn_DL_AddTriangleFilled)GetProcAddress(exe, "_ZN10ImDrawList17AddTriangleFilledERK6ImVec2S2_S2_j");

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
