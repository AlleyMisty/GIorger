#pragma once
#include <windows.h>
#include <cstdint>

// Shared control page between unlockfps_stealth.exe and the early-loaded
// unlockfps_agent.dll. It is a named pagefile mapping ("Local\\...") created
// by the launcher before resuming the game; the agent opens it by its own PID.
namespace agent {

constexpr wchar_t kMapPrefix[] = L"Local\\UnlockfpsStealthCtl_";
constexpr uint32_t kMagic = 0x55465331; // 'UFS1'

struct Control {
    volatile LONG magic;                 // 0x00
    volatile LONG target_fps;            // 0x04 user-requested FPS
    volatile LONG effective_fps;         // 0x08 value the agent should write (background limit applied)
    volatile LONG applied_fps;           // 0x0c last effective value applied by the agent
    volatile LONG heartbeat;             // 0x10 incremented by the agent worker
    volatile LONG fov_enabled;           // 0x14
    volatile float fov_target;           // 0x18 [30, 179]
    volatile LONG fov_recover;           // 0x1c skip FOV mapping while UI/cursor visible or unfocused
    volatile LONG burst_camera_disable;  // 0x20 make EventCamera return true (disable burst camera move)
    volatile LONG fps_clamp_mode;        // 0x24 0=off, 1=cap getter at 120, 2=Fufu tier clamp 60/45/30
    volatile LONG background_limit;      // 0x28 limit to 10 FPS while game is unfocused
    volatile LONG agent_ready;           // 0x2c
    volatile LONG fps_var_found;         // 0x30
    volatile LONG fov_hooked;            // 0x34
    volatile LONG burst_hooked;          // 0x38
    volatile LONG getter_hooked;         // 0x3c
    volatile LONG agent_pid;             // 0x40
    volatile LONG reserved0;             // 0x44
    volatile ULONG64 game_fps_var;       // 0x48
    volatile LONG render_scale_enabled;  // 0x50
    volatile float render_scale;         // 0x54 (0.10 .. 2.00, default 0.80)
    volatile LONG render_hooked;         // 0x58
    volatile LONG reserved1;             // 0x5c
    BYTE pad[0x1000 - 0x60];
};

static_assert(sizeof(Control) == 0x1000, "agent control page must be 0x1000 bytes");
static_assert(offsetof(Control, game_fps_var) == 0x48, "agent protocol layout");
static_assert(offsetof(Control, render_scale) == 0x54, "agent protocol render scale layout");

} // namespace agent
