// unlockfps_agent.dll -- early-loaded in-process feature agent.
//
// Loaded by the launcher through NtQueueApcThread(LoadLibraryW) while the
// game is still CREATE_SUSPENDED, mirroring FufuLauncher's early-bird timing.
// It reads settings from the named control page created by the launcher and
// provides:
//   * FPS unlock: writes the game FPS global on change (signature-resolved)
//   * FPS getter clamp: hides high FPS from game UI/telemetry (mode 1 cap 120,
//     mode 2 uses the 60/45/30 tier clamp seen in FufuLauncher.UnlockerIsland)
//   * FOV override via the Camera.set_fieldOfView hook
//   * burst camera movement disable via the EventCamera hook
//
// Patterns and the MinHook library are based on the MIT-licensed
// YuanShen-UnlockerLite and the published FufuLauncher plugin sources.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <string>

#include "MinHook.h"
#include "agent_protocol.h"

namespace {

HMODULE g_self = nullptr;
volatile agent::Control* g_ctl = nullptr;
volatile LONG* g_fps_var = nullptr;

using GetterFn = int(WINAPI*)();
using FovFn = void(WINAPI*)(void*, float);
using EventCameraFn = bool(WINAPI*)(void*, void*);
using RenderFn = void(*)(void*, void*);

GetterFn g_orig_getter = nullptr;
FovFn g_orig_fov = nullptr;
EventCameraFn g_orig_event = nullptr;
RenderFn g_orig_render = nullptr;
bool g_getter_hooked = false;
bool g_fov_hooked = false;
bool g_event_hooked = false;
bool g_render_hooked = false;

uint8_t* g_main_base = nullptr;
size_t g_main_size = 0;
uint8_t* g_text = nullptr;
size_t g_text_size = 0;

struct CodeRange {
    uint8_t* ptr;
    size_t size;
};
CodeRange g_ranges[16]{};
int g_range_count = 0;

void AgentLog(const char* fmt, ...) {
    char dir[MAX_PATH]{};
    if (g_self) GetModuleFileNameA(g_self, dir, MAX_PATH);
    std::string path(dir);
    const size_t slash = path.find_last_of("\\/");
    path = (slash == std::string::npos ? "." : path.substr(0, slash));
    path += "\\GIorger.log";
    FILE* f = std::fopen(path.c_str(), "a");
    if (!f) return;
    std::fprintf(f, "[agent %lu] ", GetCurrentProcessId());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fprintf(f, "\n");
    std::fclose(f);
}

bool ParsePattern(const char* s, std::vector<int>& out) {
    out.clear();
    while (*s) {
        while (*s == ' ') ++s;
        if (!*s) break;
        if (*s == '?') {
            while (*s == '?') ++s;
            out.push_back(-1);
            continue;
        }
        char* end = nullptr;
        long v = std::strtol(s, &end, 16);
        if (end == s) return false;
        out.push_back(static_cast<int>(v & 0xFF));
        s = end;
    }
    return !out.empty();
}

uint8_t* FindPattern(uint8_t* start, uint8_t* end, const char* sig, uint8_t* from = nullptr) {
    std::vector<int> pat;
    if (!ParsePattern(sig, pat)) return nullptr;
    uint8_t* p = from ? from : start;
    if (p < start || p + pat.size() > end) return nullptr;
    for (; p + pat.size() <= end; ++p) {
        bool ok = true;
        for (size_t j = 0; j < pat.size(); ++j) {
            if (pat[j] != -1 && p[j] != static_cast<uint8_t>(pat[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return p;
    }
    return nullptr;
}

bool RefreshMainImage() {
    HMODULE h = GetModuleHandleW(nullptr);
    if (!h) return false;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(h);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(
        reinterpret_cast<uint8_t*>(h) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    g_main_base = reinterpret_cast<uint8_t*>(h);
    g_main_size = nt->OptionalHeader.SizeOfImage;
    g_text = nullptr;
    g_text_size = 0;
    g_range_count = 0;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        const size_t size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        if (size == 0 || !(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        if (std::memcmp(sec->Name, ".text", 5) == 0) {
            g_text = g_main_base + sec->VirtualAddress;
            g_text_size = size;
        }
        if (g_range_count < static_cast<int>(sizeof(g_ranges) / sizeof(g_ranges[0]))) {
            g_ranges[g_range_count++] = {g_main_base + sec->VirtualAddress, size};
        }
    }
    return g_range_count > 0;
}

uint8_t* FindPatternInCode(const char* sig) {
    if (!RefreshMainImage()) return nullptr;
    for (int i = 0; i < g_range_count; ++i) {
        uint8_t* hit = FindPattern(g_ranges[i].ptr, g_ranges[i].ptr + g_ranges[i].size, sig);
        if (hit) return hit;
    }
    return nullptr;
}

uint8_t* FindUniquePatternInCode(const char* sig) {
    if (!RefreshMainImage()) return nullptr;
    uint8_t* found = nullptr;
    for (int i = 0; i < g_range_count; ++i) {
        const CodeRange& r = g_ranges[i];
        uint8_t* next = r.ptr;
        while (next && next < r.ptr + r.size) {
            uint8_t* hit = FindPattern(r.ptr, r.ptr + r.size, sig, next);
            if (!hit) break;
            if (found) return nullptr; // ambiguous: refuse to hook the wrong function
            found = hit;
            next = hit + 1;
        }
    }
    return found;
}

uint8_t* FindNextPatternInCode(const char* sig, uint8_t* previous) {
    if (!previous) return nullptr;
    for (int i = 0; i < g_range_count; ++i) {
        const CodeRange& r = g_ranges[i];
        if (previous >= r.ptr && previous < r.ptr + r.size) {
            uint8_t* hit = FindPattern(r.ptr, r.ptr + r.size, sig, previous + 1);
            if (hit) return hit;
        }
    }
    return nullptr;
}

bool InMain(const void* p, size_t bytes = 1) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return g_main_base && a >= reinterpret_cast<uintptr_t>(g_main_base) &&
           a + bytes <= reinterpret_cast<uintptr_t>(g_main_base) + g_main_size;
}

bool IsWritableTarget(const void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD)) return false;
    const DWORD good = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE |
                       PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & good) != 0;
}

uint8_t* ResolveFpsGlobal() {
    if (!RefreshMainImage()) return nullptr;
    // 7.3 SSE frame-pacer read: movd xmm1, dword ptr [rip+disp32]
    const char* sse = "66 0F 6E 0D ? ? ? ? 0F 57 C0 0F 5B C9";
    uint8_t* hit = FindPattern(g_text, g_text + g_text_size, sse);
    while (hit) {
        int32_t disp = 0;
        std::memcpy(&disp, hit + 4, 4);
        uint8_t* target = hit + 8 + disp;
        if (InMain(target, 4) && IsWritableTarget(target)) return target;
        hit = FindPattern(g_text, g_text + g_text_size, sse, hit + 1);
    }

    // Legacy getter shape: 8B 05 <disp32> C3 [1..32 CC] 89 0D <disp32> C3
    for (uint8_t* p = g_text; p + 16 <= g_text + g_text_size; ++p) {
        if (p[0] != 0x8B || p[1] != 0x05 || p[6] != 0xC3) continue;
        size_t k = 7;
        while (p + k < g_text + g_text_size && p[k] == 0xCC && k < 40) ++k;
        if (k == 7 || p + k + 7 > g_text + g_text_size) continue;
        if (p[k] != 0x89 || p[k + 1] != 0x0D || p[k + 6] != 0xC3) continue;
        int32_t disp = 0;
        std::memcpy(&disp, p + 2, 4);
        uint8_t* target = p + 6 + disp;
        if (InMain(target, 4) && IsWritableTarget(target)) return target;
    }
    return nullptr;
}

// Call site from FufuLite Patterns::Sig::TargetFrameRateGetterCall, also
// used as GetFrameCount in FufuLauncher.UnlockerIsland.
uint8_t* ResolveGetter() {
    if (!RefreshMainImage()) return nullptr;
    // 7.3 CN/OS: GetFrameCount is a 5-byte thunk followed by CC padding.
    // Values from FufuLauncher's Game73 table (CN 7.3.0 and OS 7.3).
    const char* thunk_cn = "E9 6B 8F D4 00 CC CC CC";
    const char* thunk_os = "E9 4B 43 D4 00 CC CC CC";
    if (uint8_t* hit = FindPatternInCode(thunk_cn)) return hit;
    if (uint8_t* hit = FindPatternInCode(thunk_os)) return hit;

    const char* sig = "E8 ? ? ? ? 85 C0 7E 0E E8 ? ? ? ? 0F 57 C0 F3 0F 2A C0 EB 08";
    uint8_t* hit = FindPatternInCode(sig);
    while (hit) {
        int32_t rel = 0;
        std::memcpy(&rel, hit + 1, 4);
        uint8_t* target = hit + 5 + rel;
        if (InMain(target, 16)) return target;
        hit = FindNextPatternInCode(sig, hit);
    }
    return nullptr;
}

uint8_t* ResolveFov() {
    if (!RefreshMainImage()) return nullptr;
    const char* sig = "40 53 48 83 EC 60 0F 29 74 24 ? 48 8B D9 0F 28 F1 E8 ? ? ? ? 48 85 C0 0F 84 ? ? ? ? E8 ? ? ? ? 48 8B C8";
    return FindPatternInCode(sig);
}

uint8_t* ResolveEventCamera() {
    if (!RefreshMainImage()) return nullptr;
    // CN/OS 7.3.0 entry (Fufu Game73 EventCamera, CN RVA 0x0CD8EA80 / OS 0x0CD78BC0).
    // The prologue alone is shared by 29 functions in 7.3 (the old first-match
    // hook therefore landed on an unrelated function at ~0x06CABD40 and burst
    // camera disable appeared to do nothing). Match the longer unique body.
    const char* sig73 =
        "41 57 41 56 56 57 55 53 48 83 EC 38 48 89 D7 48 89 CE "
        "80 3D ? ? ? ? 01 0F 84 ? ? ? ? 80 3D ? ? ? ? 01 0F 84 ? ? ? ? "
        "48 8B 96 E0 04 00 00 48 85 D2 74 17 80 3D ? ? ? ? 01 0F 84 ? ? ? ? "
        "80 7A 68 01 0F 84 ? ? ? ?";
    if (uint8_t* hit = FindUniquePatternInCode(sig73)) return hit;
    // Older 7.x layout used by the original UnlockerIsland pattern.
    const char* sig_old = "41 57 41 56 56 57 55 53 48 83 EC 48 48 89 D7 49 89 CE 80 3D ? ? ? ? 00 0F 85 ? ? ? ? 80";
    return FindUniquePatternInCode(sig_old);
}

uint8_t* ResolveRenderScale() {
    if (!RefreshMainImage()) return nullptr;
    // Fufu Game73 UpdateInnerTarget (CN RVA 0x06F193A0 / OS 0x06F17430).
    // Extend past the shared prologue so this stays unique in the il2cpp section.
    const char* sig73 =
        "41 57 41 56 56 57 55 53 48 81 EC C8 00 00 00 44 0F 29 84 24 B0 00 00 00 "
        "0F 29 BC 24 A0 00 00 00 0F 29 B4 24 90 00 00 00 48 89 CE";
    if (uint8_t* hit = FindUniquePatternInCode(sig73)) return hit;
    // Older 7.x layout fallback.
    const char* sig_old = "56 57 55 53 48 81 EC C8 00 00 00 44 0F 29 84 24 ? ? ? ? 0F 29 BC 24 ? ? ? ? 0F 29 B4 24 ? ? ? ? 48 89 CE 80 B9 ? ? ? ? ? 74 ?";
    return FindUniquePatternInCode(sig_old);
}

int WINAPI DetourGetter() {
    int value = g_orig_getter ? g_orig_getter() : 120;
    if (value <= 0) value = 999;
    const volatile agent::Control* c = g_ctl;
    if (c) {
        const LONG mode = c->fps_clamp_mode;
        if (mode == 1) {
            if (value > 120) value = 120;
        } else if (mode == 2) {
            if (value >= 60) value = 60;
            else if (value >= 45) value = 45;
            else if (value >= 30) value = 30;
        }
    }
    return value;
}

bool IsUiOrUnfocused() {
    static volatile LONG last_tick = 0;
    static volatile LONG cached = 0;
    const DWORD now = GetTickCount();
    if (static_cast<LONG>(now - last_tick) >= 16 || last_tick == 0) {
        bool ui = false;
        CURSORINFO ci{};
        ci.cbSize = sizeof(ci);
        if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING)) ui = true;
        HWND fg = GetForegroundWindow();
        if (fg) {
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            if (pid != 0 && pid != GetCurrentProcessId()) ui = true;
        }
        cached = ui ? 1 : 0;
        last_tick = static_cast<LONG>(now);
    }
    return cached != 0;
}

void WINAPI DetourFov(void* self, float value) {
    const volatile agent::Control* c = g_ctl;
    if (c && c->fov_enabled) {
        float target = c->fov_target;
        if (target < 30.0f) target = 30.0f;
        if (target > 179.0f) target = 179.0f;
        const bool recover = c->fov_recover && IsUiOrUnfocused();
        if (!recover && value > 30.0f && value <= target) value = target;
    }
    if (g_orig_fov) g_orig_fov(self, value);
}

bool WINAPI DetourEventCamera(void* a, void* b) {
    const volatile agent::Control* c = g_ctl;
    if (c && c->burst_camera_disable) return true;
    return g_orig_event ? g_orig_event(a, b) : true;
}

void DetourRenderScale(void* self, void* method) {
    const volatile agent::Control* c = g_ctl;
    if (c && c->render_scale_enabled && self) {
        float value = c->render_scale;
        if (!(value >= 0.01f)) value = 0.8f;
        if (value > 3.0f) value = 3.0f;
        const uintptr_t p = reinterpret_cast<uintptr_t>(self);
        *reinterpret_cast<float*>(p + 0x88) = value;
        *reinterpret_cast<__int64*>(p + 0x94) = 0;
        *reinterpret_cast<__int64*>(p + 0x9C) = 0;
    }
    if (g_orig_render) g_orig_render(self, method);
}

bool InstallHook(uint8_t* target, void* detour, void** original, bool& installed) {
    if (installed || !target) return installed;
    const MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s != MH_OK) {
        AgentLog("MH_CreateHook(%p) failed: %d", target, static_cast<int>(s));
        installed = true; // don't retry a failed target forever
        return false;
    }
    if (MH_EnableHook(target) != MH_OK) {
        AgentLog("MH_EnableHook(%p) failed", target);
        installed = true;
        return false;
    }
    installed = true;
    return true;
}

DWORD WINAPI AgentThread(LPVOID) {
    // Let DllMain return before doing anything heavy.
    Sleep(10);

    wchar_t name[128]{};
    swprintf(name, 128, L"%ls%lu", agent::kMapPrefix, GetCurrentProcessId());
    HANDLE map = nullptr;
    for (int i = 0; i < 100 && !map; ++i) {
        map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
        if (!map) Sleep(20);
    }
    if (!map) {
        AgentLog("control mapping not found");
        return 0;
    }
    g_ctl = reinterpret_cast<volatile agent::Control*>(
        MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(agent::Control)));
    if (!g_ctl || g_ctl->magic != static_cast<LONG>(agent::kMagic)) {
        AgentLog("control mapping invalid");
        return 0;
    }
    g_ctl->agent_pid = static_cast<LONG>(GetCurrentProcessId());

    if (MH_Initialize() != MH_OK) {
        AgentLog("MH_Initialize failed");
        g_ctl->agent_ready = -1;
        return 0;
    }
    g_ctl->agent_ready = 1;
    AgentLog("agent loaded, pid=%lu", GetCurrentProcessId());

    int hook_attempts = 0;
    int fps_attempts = 0;
    DWORD last_hook_try = 0;
    DWORD last_fps_try = 0;
    for (;;) {
        if (g_ctl->magic != static_cast<LONG>(agent::kMagic)) break;
        InterlockedIncrement(&g_ctl->heartbeat);

        const DWORD now = GetTickCount();
        if (!g_fps_var && fps_attempts < 50 &&
            (last_fps_try == 0 || now - last_fps_try >= 200)) {
            last_fps_try = now;
            ++fps_attempts;
            uint8_t* resolved = ResolveFpsGlobal();
            if (resolved) {
                g_fps_var = reinterpret_cast<volatile LONG*>(resolved);
                g_ctl->game_fps_var = reinterpret_cast<ULONG64>(resolved);
                g_ctl->fps_var_found = 1;
                AgentLog("fps global resolved: %p", resolved);
            }
        }

        if (hook_attempts < 20 && (last_hook_try == 0 || now - last_hook_try >= 250)) {
            last_hook_try = now;
            ++hook_attempts;
            if (!g_getter_hooked) {
                uint8_t* target = ResolveGetter();
                if (InstallHook(target, reinterpret_cast<void*>(DetourGetter),
                                reinterpret_cast<void**>(&g_orig_getter), g_getter_hooked)) {
                    g_ctl->getter_hooked = 1;
                    AgentLog("getter hook installed @ %p", target);
                }
            }
            if (!g_fov_hooked) {
                uint8_t* target = ResolveFov();
                if (InstallHook(target, reinterpret_cast<void*>(DetourFov),
                                reinterpret_cast<void**>(&g_orig_fov), g_fov_hooked)) {
                    g_ctl->fov_hooked = 1;
                    AgentLog("fov hook installed @ %p", target);
                }
            }
            if (!g_event_hooked) {
                uint8_t* target = ResolveEventCamera();
                if (InstallHook(target, reinterpret_cast<void*>(DetourEventCamera),
                                reinterpret_cast<void**>(&g_orig_event), g_event_hooked)) {
                    g_ctl->burst_hooked = 1;
                    AgentLog("event camera hook installed @ %p", target);
                }
            }
            if (!g_render_hooked) {
                uint8_t* target = ResolveRenderScale();
                if (InstallHook(target, reinterpret_cast<void*>(DetourRenderScale),
                                reinterpret_cast<void**>(&g_orig_render), g_render_hooked)) {
                    g_ctl->render_hooked = 1;
                    AgentLog("render scale hook installed @ %p", target);
                }
            }
        }

        if (g_fps_var) {
            const LONG target = g_ctl->effective_fps;
            if (target >= 60 && target <= 1000) {
                if (*g_fps_var != target) *g_fps_var = target;
                g_ctl->applied_fps = target;
            }
        }
        Sleep(10);
    }
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(nullptr, 0, AgentThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
