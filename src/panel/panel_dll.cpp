#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "ui/unlock_panel.h"

namespace {

const wchar_t* kPipeName = L"\\\\.\\pipe\\GIorgerCtl";

bool PipeCall(const std::string& request, std::string& response) {
    response.clear();
    HANDLE pipe = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0, read = 0;
    char buf[1024]{};
    BOOL ok = WriteFile(pipe, request.data(), static_cast<DWORD>(request.size()), &written, nullptr);
    if (ok) FlushFileBuffers(pipe);
    if (ok && written == request.size()) {
        ok = ReadFile(pipe, buf, sizeof(buf) - 1, &read, nullptr);
    }
    CloseHandle(pipe);
    if (!ok || read == 0) return false;
    buf[read] = 0;
    response = buf;
    return true;
}

bool ReadInt(const std::string& line, const char* key, int& out) {
    std::string pat = std::string(" ") + key + "=";
    const size_t pos = line.find(pat);
    if (pos == std::string::npos) return false;
    return std::sscanf(line.c_str() + pos + pat.size(), "%d", &out) == 1;
}

bool ReadLongLong(const std::string& line, const char* key, long long& out) {
    std::string pat = std::string(" ") + key + "=";
    const size_t pos = line.find(pat);
    if (pos == std::string::npos) return false;
    return std::sscanf(line.c_str() + pos + pat.size(), "%lld", &out) == 1;
}

bool ReadFloat(const std::string& line, const char* key, float& out) {
    std::string pat = std::string(" ") + key + "=";
    const size_t pos = line.find(pat);
    if (pos == std::string::npos) return false;
    return std::sscanf(line.c_str() + pos + pat.size(), "%f", &out) == 1;
}

void BackendQuery(void*, UnlockPanelState* s) {
    *s = UnlockPanelState{};
    std::string resp;
    if (!PipeCall("STATUS", resp) || resp.rfind("STATUS ", 0) != 0) {
        s->mode = 0;
        return;
    }
    s->mode = 3;
    int v = 0;
    if (ReadInt(resp, "target", v)) s->target_fps = v;
    if (ReadInt(resp, "applied", v)) s->applied_fps = v;
    long long ll = 0;
    if (ReadLongLong(resp, "heartbeat", ll)) s->heartbeat = ll;
    if (ReadInt(resp, "fov_enabled", v)) s->fov_enabled = v;
    if (ReadInt(resp, "fov_target", v)) s->fov_target = v;
    if (ReadInt(resp, "fov_recover", v)) s->fov_recover = v;
    if (ReadInt(resp, "burst", v)) s->burst_camera_disable = v;
    if (ReadInt(resp, "clamp", v)) s->fps_clamp_mode = v;
    if (ReadInt(resp, "bg", v)) s->background_limit = v;
    if (ReadInt(resp, "render_enabled", v)) s->render_scale_enabled = v;
    float fv = 0.8f;
    if (ReadFloat(resp, "render_scale", fv)) s->render_scale = fv;
    if (ReadInt(resp, "guard", v)) s->challenge_guard = v;
    if (ReadInt(resp, "fps_var", v)) s->fps_var_found = v;
    if (ReadInt(resp, "getter", v)) s->getter_hooked = v;
    if (ReadInt(resp, "fov_hook", v)) s->fov_hooked = v;
    if (ReadInt(resp, "render_hook", v)) s->render_hooked = v;
    if (ReadInt(resp, "burst_hook", v)) s->burst_hooked = v;
    s->agent_ready = 1;
}

void BackendApply(void*, const UnlockPanelState* s) {
    char req[256]{};
    std::snprintf(req, sizeof(req), "SETALL %d %d %d %d %d %d %d %d %.2f %d",
                  s->target_fps, s->fov_enabled ? 1 : 0, s->fov_target, s->fov_recover ? 1 : 0,
                  s->burst_camera_disable ? 1 : 0, s->fps_clamp_mode,
                  s->background_limit ? 1 : 0, s->render_scale_enabled ? 1 : 0,
                  s->render_scale, s->challenge_guard ? 1 : 0);
    std::string resp;
    PipeCall(req, resp);
}

} // namespace

extern "C" __declspec(dllexport) HWND UfPanelCreate(HWND parent, int x, int y,
                                                     int width, int height) {
    UnlockPanelBackend backend{};
    backend.apply = BackendApply;
    backend.query = BackendQuery;
    return UnlockPanelCreate(GetModuleHandleW(nullptr), parent, x, y, width, height, &backend);
}

extern "C" __declspec(dllexport) void UfPanelDestroy(HWND hwnd) {
    UnlockPanelDestroy(hwnd);
}

extern "C" __declspec(dllexport) void UfPanelRefresh(HWND hwnd) {
    UnlockPanelRefresh(hwnd);
}

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) { return TRUE; }
