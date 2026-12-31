#pragma once
#include <windows.h>

// Portable panel model. The same drawing/input code is compiled into the
// standalone launcher and into unlockfps_panel.dll (embedded in a toolbox).
struct UnlockPanelState {
    int target_fps = 120;
    int applied_fps = 0;
    long long heartbeat = 0;
    int state = 0;
    int fov_enabled = 1;
    int fov_target = 70;
    int fov_recover = 1;
    int burst_camera_disable = 0;
    int fps_clamp_mode = 1;
    int background_limit = 0;
    int render_scale_enabled = 1;
    float render_scale = 0.80f;
    int challenge_guard = 0;
    int fps_var_found = 0;
    int getter_hooked = 0;
    int fov_hooked = 0;
    int render_hooked = 0;
    int burst_hooked = 0;
    int agent_ready = 0;
    int mode = 0; // 0 = waiting/disconnected, 1 = agent, 2 = shellcode, 3 = pipe core
};

struct UnlockPanelBackend {
    void* ctx = nullptr;
    void (*apply)(void* ctx, const UnlockPanelState* state) = nullptr;
    void (*query)(void* ctx, UnlockPanelState* state) = nullptr;
};

// parent == nullptr -> top-level borderless panel (close hides, F8 toggles).
// parent != nullptr -> child window suitable for embedding in another app.
__declspec(dllexport) HWND UnlockPanelCreate(HINSTANCE hinst, HWND parent,
                                             int x, int y, int width, int height,
                                             const UnlockPanelBackend* backend);
__declspec(dllexport) void UnlockPanelDestroy(HWND hwnd);
__declspec(dllexport) void UnlockPanelRefresh(HWND hwnd);
