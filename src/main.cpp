#define KEY_TOGGLE VK_F9
#define KEY_INCREASE VK_UP
#define KEY_DECREASE VK_DOWN
#define KEY_INCREASE_COARSE VK_RIGHT
#define KEY_DECREASE_COARSE VK_LEFT
#define FPS_TARGET 120

#include <Windows.h>
#include <TlHelp32.h>
#include <CommCtrl.h>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <Psapi.h>

#include "inireader.h"
#include "syscalls.h"
#include "stealth.h"
#include "agent_protocol.h"
#include "ui/unlock_panel.h"

// [mingw portability] MSVC exposes printf_s in C++ mode; MinGW does not.
#ifdef __GNUC__
#define printf_s printf
#endif

static constexpr int kMinFps = 60;
static constexpr int kMaxFps = 1000;
static std::string g_pipeName = "\\\\.\\pipe\\GIorgerCtl";

static void InitPipeName() {
    const char* custom = std::getenv("UNLOCKFPS_PIPE_NAME");
    if (!custom || !*custom) return;
    std::string name(custom);
    if (name.size() > 120 || name.find_first_of("\\/") != std::string::npos) return;
    g_pipeName = "\\\\.\\pipe\\" + name;
}

std::string GamePath{};
int FpsValue = FPS_TARGET;
int HideValue = 0;
bool ShowConsole = true;

std::atomic<int> g_targetFps{FPS_TARGET};
std::atomic<int> g_lastActive{120};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_configDirty{false};
std::atomic<stealth::SharedBlock*> g_shared{nullptr};
std::atomic<agent::Control*> g_agent{nullptr};
HANDLE g_agentMap = nullptr;

// Agent feature settings (persisted in fps_config.ini [Setting]).
int FovEnabled = 1;
int FovTarget = 70;
int FovRecover = 1;
int BurstCameraDisable = 0;
int FpsClampMode = 1;       // 0=off, 1=cap at 120, 2=60/45/30 tier clamp
int BackgroundFpsLimit = 0;
int GuiEnabled = 1;
int ChallengeGuard = 0;      // 幽境危战安全模式（默认关闭）: actual FPS <=120 and getter tier clamp
int RenderScaleEnabled = 1;  // 渲染精度默认开启 0.80
float RenderScale = 0.80f;   // 0.10 .. 2.00

// GUI message/IDs (control panel for live FPS/FOV/burst-camera hot changes).
static constexpr UINT WM_APP_TOGGLE_PANEL = WM_APP + 1;
static std::atomic<HWND> g_guiHwnd{nullptr};

enum : int {
    IDC_FPS_EDIT = 1001,
    IDC_FPS_SLIDER,
    IDC_FOV_ENABLE,
    IDC_FOV_EDIT,
    IDC_FOV_SLIDER,
    IDC_FOV_RECOVER,
    IDC_BURST_DISABLE,
    IDC_CLAMP_COMBO,
    IDC_BG_LIMIT,
    IDC_STATUS_TEXT,
    IDC_HIDE_BUTTON,
    IDC_CHALLENGE_GUARD,
};

static int ClampFps(int fps) {
    if (fps < kMinFps) return kMinFps;
    if (fps > kMaxFps) return kMaxFps;
    return fps;
}

static void PrintFpsLine(int fps) {
    printf("\rFPS: %d - %s    ", fps, fps > 60 ? "ON" : "OFF");
    fflush(stdout);
}

// Update the live value everywhere: shared block -> payload -> game, and
// optionally mark the INI as dirty to be flushed by the monitor loop.
static int SetTargetFps(int fps, bool persist, bool print = true) {
    fps = ClampFps(fps);
    g_targetFps.store(fps, std::memory_order_relaxed);
    int effective = fps;
    if (ChallengeGuard && effective > 120) effective = 120;
    if (stealth::SharedBlock* sh = g_shared.load(std::memory_order_acquire)) {
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&sh->target_fps),
                            static_cast<LONG>(effective));
    }
    if (agent::Control* ac = g_agent.load(std::memory_order_acquire)) {
        InterlockedExchange(const_cast<volatile LONG*>(&ac->target_fps), static_cast<LONG>(fps));
        InterlockedExchange(const_cast<volatile LONG*>(&ac->effective_fps), static_cast<LONG>(effective));
    }
    if (persist) g_configDirty.store(true, std::memory_order_relaxed);
    if (print) PrintFpsLine(fps);
    return fps;
}

static void PushSettingsToAgent() {
    if (agent::Control* ac = g_agent.load(std::memory_order_acquire)) {
        InterlockedExchange(const_cast<volatile LONG*>(&ac->fov_enabled), FovEnabled);
        ac->fov_target = static_cast<float>(FovTarget);
        InterlockedExchange(const_cast<volatile LONG*>(&ac->fov_recover), FovRecover);
        InterlockedExchange(const_cast<volatile LONG*>(&ac->burst_camera_disable), BurstCameraDisable);
        InterlockedExchange(const_cast<volatile LONG*>(&ac->fps_clamp_mode),
                            ChallengeGuard ? 2 : FpsClampMode);
        InterlockedExchange(const_cast<volatile LONG*>(&ac->background_limit), BackgroundFpsLimit);
        InterlockedExchange(const_cast<volatile LONG*>(&ac->render_scale_enabled), RenderScaleEnabled);
        ac->render_scale = RenderScale;
    }
}

static void PanelQueryLocal(void*, UnlockPanelState* s) {
    *s = UnlockPanelState{};
    s->target_fps = g_targetFps.load();
    s->fov_enabled = FovEnabled;
    s->fov_target = FovTarget;
    s->fov_recover = FovRecover;
    s->burst_camera_disable = BurstCameraDisable;
    s->fps_clamp_mode = FpsClampMode;
    s->background_limit = BackgroundFpsLimit;
    s->render_scale_enabled = RenderScaleEnabled;
    s->render_scale = RenderScale;
    s->challenge_guard = ChallengeGuard;
    if (agent::Control* ac = g_agent.load(std::memory_order_acquire)) {
        s->mode = 1;
        s->applied_fps = ac->applied_fps;
        s->heartbeat = ac->heartbeat;
        s->state = ac->agent_ready;
        s->fps_var_found = ac->fps_var_found;
        s->getter_hooked = ac->getter_hooked;
        s->fov_hooked = ac->fov_hooked;
        s->render_hooked = ac->render_hooked;
        s->burst_hooked = ac->burst_hooked;
        s->agent_ready = ac->agent_ready;
    } else if (stealth::SharedBlock* sh = g_shared.load(std::memory_order_acquire)) {
        s->mode = 2;
        s->applied_fps = sh->applied_fps;
        s->heartbeat = sh->heartbeat;
        s->state = sh->state;
    }
}

static void PanelApplyLocal(void*, const UnlockPanelState* s) {
    FovEnabled = s->fov_enabled ? 1 : 0;
    FovTarget = s->fov_target;
    if (FovTarget < 30) FovTarget = 30;
    if (FovTarget > 179) FovTarget = 179;
    FovRecover = s->fov_recover ? 1 : 0;
    BurstCameraDisable = s->burst_camera_disable ? 1 : 0;
    FpsClampMode = s->fps_clamp_mode;
    if (FpsClampMode < 0) FpsClampMode = 0;
    if (FpsClampMode > 2) FpsClampMode = 2;
    BackgroundFpsLimit = s->background_limit ? 1 : 0;
    RenderScaleEnabled = s->render_scale_enabled ? 1 : 0;
    RenderScale = s->render_scale;
    if (RenderScale < 0.10f) RenderScale = 0.10f;
    if (RenderScale > 2.00f) RenderScale = 2.00f;
    ChallengeGuard = s->challenge_guard ? 1 : 0;
    SetTargetFps(ClampFps(s->target_fps), true, false);
    PushSettingsToAgent();
}

static void EnableDpiAwareness() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SetDpiContextFn = BOOL(WINAPI*)(HANDLE);
        auto setContext = reinterpret_cast<SetDpiContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (setContext && setContext(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)))) return;
    }
    SetProcessDPIAware();
}

static float SystemDpiScale() {
    HDC dc = GetDC(nullptr);
    const int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return (dpi > 0 ? dpi : 96) / 96.0f;
}

static DWORD WINAPI PanelHostThread(LPVOID) {
    UnlockPanelBackend backend{};
    backend.ctx = nullptr;
    backend.apply = PanelApplyLocal;
    backend.query = PanelQueryLocal;
    float scale = SystemDpiScale();
    int width = static_cast<int>(660 * scale + 0.5f);
    int height = static_cast<int>(760 * scale + 0.5f);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int ww = work.right - work.left, wh = work.bottom - work.top;
    if (wh > 60 && height > wh - 30) {
        scale = (wh - 30) / 760.0f;
        width = static_cast<int>(660 * scale + 0.5f);
        height = static_cast<int>(760 * scale + 0.5f);
    }
    const int x = work.left + (ww - width) / 2;
    const int y = work.top + (wh - height) / 2;
    HWND panel = UnlockPanelCreate(GetModuleHandleW(nullptr), nullptr,
                                   x, y, width, height, &backend);
    if (!panel) return 0;
    g_guiHwnd.store(panel, std::memory_order_release);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_guiHwnd.store(nullptr, std::memory_order_release);
    g_stop.store(true, std::memory_order_relaxed);
    return 0;
}

static std::string GetLastErrorAsString(DWORD code) {
    LPSTR buf = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPSTR)&buf, 0, NULL);
    if (!buf) return "Win32 error " + std::to_string(code);
    std::string ret = buf;
    LocalFree(buf);
    return ret;
}

// 通过进程名搜索进程ID
static DWORD GetPID(std::string ProcessName) {
    DWORD pid = 0;
    PROCESSENTRY32 pe32{};
    pe32.dwSize = sizeof(pe32);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    for (BOOL ok = Process32First(snap, &pe32); ok; ok = Process32Next(snap, &pe32)) {
        if (pe32.szExeFile == ProcessName) {
            pid = pe32.th32ProcessID;
            break;
        }
    }
    CloseHandle(snap);
    return pid;
}

static bool WriteConfig(std::string gamePath, int fps) {
    HANDLE hFile = CreateFileA("fps_config.ini", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                               nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        DWORD code = GetLastError();
        printf("CreateFileA failed (%d): %s\n", code, GetLastErrorAsString(code).c_str());
        return false;
    }
    std::string content = "[Setting]\n";
    content += "Path=" + gamePath + "\n";
    content += "FPS=" + std::to_string(fps) + "\n";
    content += "hide=" + std::to_string(HideValue) + "\n";
    content += "FovEnabled=" + std::to_string(FovEnabled) + "\n";
    content += "Fov=" + std::to_string(FovTarget) + "\n";
    content += "FovRecover=" + std::to_string(FovRecover) + "\n";
    content += "BurstCameraDisable=" + std::to_string(BurstCameraDisable) + "\n";
    content += "FpsClampMode=" + std::to_string(FpsClampMode) + "\n";
    content += "BackgroundFpsLimit=" + std::to_string(BackgroundFpsLimit) + "\n";
    content += "Gui=" + std::to_string(GuiEnabled) + "\n";
    content += "ChallengeGuard=" + std::to_string(ChallengeGuard) + "\n";
    content += "RenderScaleEnabled=" + std::to_string(RenderScaleEnabled) + "\n";
    char scaleBuf[32]{};
    snprintf(scaleBuf, sizeof(scaleBuf), "%.2f", RenderScale);
    content += "RenderScale=" + std::string(scaleBuf);
    DWORD written = 0;
    BOOL ok = WriteFile(hFile, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(hFile);
    return ok != FALSE;
}

static void ApplyConsoleVisibility() {
    HWND hConsole = GetConsoleWindow();
    if (!hConsole) return;
    ShowWindow(hConsole, ShowConsole ? SW_SHOW : SW_HIDE);
}

static void LoadConfig() {
    if (GetFileAttributesA("config") != INVALID_FILE_ATTRIBUTES)
        DeleteFileA("config");

    INIReader reader("fps_config.ini");
    if (reader.ParseError() != 0) {
        printf("配置不存在\n请不要关闭此进程 - 然后手动开启游戏\n这只需要进行一次 - 用于获取游戏路径\n");
        printf("\n等待游戏启动...\n");

        DWORD pid = 0;
        while (!(pid = GetPID("YuanShen.exe")) && !(pid = GetPID("GenshinImpact.exe")))
            std::this_thread::sleep_for(std::chrono::milliseconds(200));

        HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        if (!hProcess) {
            DWORD code = GetLastError();
            printf("OpenProcess failed (%d): %s", code, GetLastErrorAsString(code).c_str());
            return;
        }

        char szPath[MAX_PATH]{};
        DWORD length = sizeof(szPath);
        QueryFullProcessImageNameA(hProcess, 0, szPath, &length);
        GamePath = szPath;
        WriteConfig(GamePath, FpsValue);

        HWND hwnd = nullptr;
        while (!(hwnd = FindWindowA("UnityWndClass", nullptr)))
            std::this_thread::sleep_for(std::chrono::milliseconds(200));

        DWORD exitCode = STILL_ACTIVE;
        while (exitCode == STILL_ACTIVE) {
            SendMessageA(hwnd, WM_CLOSE, 0, 0);
            GetExitCodeProcess(hProcess, &exitCode);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        WaitForSingleObject(hProcess, INFINITE);
        CloseHandle(hProcess);
        system("cls");
        return;
    }

    GamePath = reader.Get("Setting", "Path", "");
    FpsValue = reader.GetInteger("Setting", "FPS", FpsValue);
    const std::string hideConfig = reader.Get("Setting", "hide", "");
    if (hideConfig.empty()) {
        HideValue = 0;
        WriteConfig(GamePath, FpsValue);
    } else {
        HideValue = reader.GetInteger("Setting", "hide", HideValue);
    }
    ShowConsole = (HideValue == 0);

    FovEnabled = reader.GetInteger("Setting", "FovEnabled", FovEnabled) ? 1 : 0;
    FovTarget = reader.GetInteger("Setting", "Fov", FovTarget);
    if (FovTarget < 30) FovTarget = 30;
    if (FovTarget > 179) FovTarget = 179;
    FovRecover = reader.GetInteger("Setting", "FovRecover", FovRecover) ? 1 : 0;
    BurstCameraDisable = reader.GetInteger("Setting", "BurstCameraDisable", BurstCameraDisable) ? 1 : 0;
    FpsClampMode = reader.GetInteger("Setting", "FpsClampMode", FpsClampMode);
    if (FpsClampMode < 0) FpsClampMode = 0;
    if (FpsClampMode > 2) FpsClampMode = 2;
    BackgroundFpsLimit = reader.GetInteger("Setting", "BackgroundFpsLimit", BackgroundFpsLimit) ? 1 : 0;
    GuiEnabled = reader.GetInteger("Setting", "Gui", GuiEnabled) ? 1 : 0;
    ChallengeGuard = reader.GetInteger("Setting", "ChallengeGuard", ChallengeGuard) ? 1 : 0;
    RenderScaleEnabled = reader.GetInteger("Setting", "RenderScaleEnabled", RenderScaleEnabled) ? 1 : 0;
    RenderScale = reader.GetFloat("Setting", "RenderScale", RenderScale);
    if (RenderScale < 0.10f) RenderScale = 0.10f;
    if (RenderScale > 2.00f) RenderScale = 2.00f;

    if (GamePath.empty() || GetFileAttributesA(GamePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("配置里的游戏路径改变了 - 开始重新配置\n");
        DeleteFileA("fps_config.ini");
        LoadConfig();
        return;
    }
}

// Pattern scanner: "??" wildcard, one byte per hex token.
static size_t PatternScan(const uint8_t* data, size_t size, const char* signature) {
    std::vector<int> pat;
    const char* p = signature;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        if (p[0] == '?' && p[1] == '?') {
            pat.push_back(-1);
            p += 2;
        } else {
            char* end = nullptr;
            long v = std::strtol(p, &end, 16);
            if (end == p) break;
            pat.push_back(static_cast<int>(v & 0xFF));
            p = end;
        }
    }
    if (pat.empty() || size < pat.size()) return std::string::npos;
    const size_t last = size - pat.size();
    for (size_t i = 0; i <= last; ++i) {
        bool match = true;
        for (size_t j = 0; j < pat.size(); ++j) {
            if (pat[j] != -1 && data[i + j] != static_cast<uint8_t>(pat[j])) {
                match = false;
                break;
            }
        }
        if (match) return i;
    }
    return std::string::npos;
}

// Legacy game builds look like:
//   8B 05 <disp32> C3 [N x CC] 89 0D <disp32> C3
// The upstream signature assumes 9 padding bytes; some builds use 15.
// First try the two exact layouts, then accept any 1..32 CC padding.
static size_t ScanLegacyExact(const uint8_t* data, size_t size, int cc_count) {
    if (size < 16) return std::string::npos;
    for (size_t i = 0; i + 14 <= size; ++i) {
        if (data[i] != 0x8B || data[i + 1] != 0x05 || data[i + 6] != 0xC3)
            continue;
        size_t k = i + 7;
        int padding = 0;
        while (k < size && data[k] == 0xCC && padding < cc_count) {
            ++k;
            ++padding;
        }
        if (padding != cc_count) continue;
        if (k + 7 > size) return std::string::npos;
        if (data[k] == 0x89 && data[k + 1] == 0x0D && data[k + 6] == 0xC3)
            return i;
    }
    return std::string::npos;
}

static size_t ScanLegacyGetter(const uint8_t* data, size_t size) {
    for (int cc : {9, 15}) {
        const size_t off = ScanLegacyExact(data, size, cc);
        if (off != std::string::npos) return off;
    }
    if (size < 16) return std::string::npos;
    for (size_t i = 0; i + 14 <= size; ++i) {
        if (data[i] != 0x8B || data[i + 1] != 0x05 || data[i + 6] != 0xC3)
            continue;
        size_t k = i + 7;
        int padding = 0;
        while (k < size && data[k] == 0xCC && padding < 32) {
            ++k;
            ++padding;
        }
        if (padding == 0) continue;
        if (k + 7 > size) return std::string::npos;
        if (data[k] == 0x89 && data[k + 1] == 0x0D && data[k + 6] == 0xC3)
            return i;
    }
    return std::string::npos;
}

enum class InjectMode {
    Agent,   // early APC LoadLibraryW of unlockfps_agent.dll (FPS+FOV+burst camera)
    Early,   // CREATE_SUSPENDED + NtQueueApcThread + early APC shellcode bootstrap
    Hijack,  // after resume: hijack a game thread, bootstrap creates the worker
    Thread,  // after resume: injector directly calls NtCreateThreadEx
};

struct LaunchOptions {
    bool client_set = false;
    bool client_get = false;
    bool help = false;
    int set_value = 0;
    bool has_fps = false;
    int fps = 0;
    InjectMode mode = InjectMode::Agent;
    bool allow_private = true;
    bool force_private = false;
    std::wstring force_module;
    int fov_override = -1;       // -1 = not specified, 0 = disable, 30..179 = enable
    int burst_camera = -1;       // -1 = not specified, 0/1
    int fps_clamp = -1;          // -1 = not specified, 0..2
    int background_limit = -1;   // -1 = not specified, 0/1
    int gui = -1;                // -1 = not specified, 0/1
    int challenge_guard = -1;    // -1 = not specified, 0/1
    std::string passthrough;
};

static bool ParseIntArg(const char* s, int& out) {
    if (!s || !*s) return false;
    char* end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (end == s || *end != 0 || v < -1000000 || v > 1000000) return false;
    out = static_cast<int>(v);
    return true;
}

static std::wstring WidenAscii(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (unsigned char c : s) w.push_back(static_cast<wchar_t>(c));
    return w;
}

static void PrintUsage() {
    printf("GIorger 1.3.1 · 署名 Mistcascade\n");
    printf("用法:\n");
    printf("  GIorger.exe [--fps N] [--inject=agent|early|hijack|thread] [--module=NAME] [--private] [游戏参数...]\n");
    printf("  --fov 30-179 | --no-fov   --burst-camera on|off   --fps-clamp 0|1|2   --background-limit on|off\n");
    printf("  --nogui / --gui            关闭/开启可视化控制面板（默认开启，F8 可随时显示/隐藏）\n");
    printf("  --challenge-guard on|off   幽境危战安全模式：实际FPS≤120 + getter 60/45/30 分档（F7 热切换）\n");
    printf("  GIorger.exe --set N     向正在运行的实例精确设置帧率 (%d-%d)\n", kMinFps, kMaxFps);
    printf("  GIorger.exe --get       查询当前目标/已应用帧率和 worker 心跳\n");
    printf("注入模式: agent=早期APC加载功能DLL(默认, 解帧/广角/大招镜头), early/hijack/thread=仅FPS分支\n");
    printf("热键: 右Ctrl+上/下 = +1/-1, 右Ctrl+右/左 = +10/-10, F9 = 60/恢复\n");
}

static bool ParseArgs(int argc, char** argv, LaunchOptions& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") {
            o.help = true;
        } else if (a == "--get") {
            o.client_get = true;
        } else if (a == "--set") {
            if (i + 1 >= argc || !ParseIntArg(argv[++i], o.set_value)) return false;
            o.client_set = true;
        } else if (a == "--fps") {
            if (i + 1 >= argc || !ParseIntArg(argv[++i], o.fps)) return false;
            o.has_fps = true;
        } else if (a == "--private") {
            o.force_private = true;
        } else if (a == "--no-private") {
            o.allow_private = false;
        } else if (a.rfind("--inject=", 0) == 0) {
            const std::string v = a.substr(9);
            if (v == "agent" || v == "dll") o.mode = InjectMode::Agent;
            else if (v == "early") o.mode = InjectMode::Early;
            else if (v == "hijack") o.mode = InjectMode::Hijack;
            else if (v == "thread") o.mode = InjectMode::Thread;
            else return false;
        } else if (a == "--inject") {
            if (i + 1 >= argc) return false;
            const std::string v = argv[++i];
            if (v == "agent" || v == "dll") o.mode = InjectMode::Agent;
            else if (v == "early") o.mode = InjectMode::Early;
            else if (v == "hijack") o.mode = InjectMode::Hijack;
            else if (v == "thread") o.mode = InjectMode::Thread;
            else return false;
        } else if (a == "--fov") {
            if (i + 1 >= argc || !ParseIntArg(argv[++i], o.fov_override)) return false;
            if (o.fov_override != 0 && (o.fov_override < 30 || o.fov_override > 179)) return false;
        } else if (a == "--no-fov") {
            o.fov_override = 0;
        } else if (a == "--burst-camera" || a.rfind("--burst-camera=", 0) == 0) {
            std::string v;
            if (a.find('=') != std::string::npos) v = a.substr(a.find('=') + 1);
            else if (i + 1 < argc) v = argv[++i];
            else return false;
            if (v == "on" || v == "1") o.burst_camera = 1;
            else if (v == "off" || v == "0") o.burst_camera = 0;
            else return false;
        } else if (a == "--fps-clamp") {
            if (i + 1 >= argc || !ParseIntArg(argv[++i], o.fps_clamp)) return false;
            if (o.fps_clamp < 0 || o.fps_clamp > 2) return false;
        } else if (a == "--background-limit" || a.rfind("--background-limit=", 0) == 0) {
            std::string v;
            if (a.find('=') != std::string::npos) v = a.substr(a.find('=') + 1);
            else if (i + 1 < argc) v = argv[++i];
            else return false;
            if (v == "on" || v == "1") o.background_limit = 1;
            else if (v == "off" || v == "0") o.background_limit = 0;
            else return false;
        } else if (a == "--nogui") {
            o.gui = 0;
        } else if (a == "--gui") {
            o.gui = 1;
        } else if (a == "--challenge-guard" || a == "--safe-mode" ||
                   a.rfind("--challenge-guard=", 0) == 0) {
            std::string v;
            if (a.find('=') != std::string::npos) v = a.substr(a.find('=') + 1);
            else if (i + 1 < argc) v = argv[++i];
            else return false;
            if (v == "on" || v == "1" || v == "true") o.challenge_guard = 1;
            else if (v == "off" || v == "0" || v == "false") o.challenge_guard = 0;
            else return false;
        } else if (a.rfind("--module=", 0) == 0) {
            o.force_module = WidenAscii(a.substr(9));
        } else if (a == "--module") {
            if (i + 1 >= argc) return false;
            o.force_module = WidenAscii(argv[++i]);
        } else {
            o.passthrough += a + " ";
        }
    }
    return true;
}

// -------------------------- control pipe --------------------------

static bool PipeIo(HANDLE pipe, void* buffer, DWORD size, bool write,
                   DWORD& transferred, DWORD timeout_ms) {
    transferred = 0;
    HANDLE event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!event) return false;
    OVERLAPPED ov{};
    ov.hEvent = event;
    BOOL ok = write ? WriteFile(pipe, buffer, size, &transferred, &ov)
                    : ReadFile(pipe, buffer, size, &transferred, &ov);
    if (!ok) {
        const DWORD e = GetLastError();
        if (e == ERROR_IO_PENDING) {
            if (WaitForSingleObject(event, timeout_ms) == WAIT_OBJECT_0) {
                ok = GetOverlappedResult(pipe, &ov, &transferred, FALSE);
            } else {
                CancelIo(pipe);
            }
        }
    }
    CloseHandle(event);
    return ok != FALSE;
}

static bool PipeRequest(const std::string& request, std::string& response) {
    response.clear();
    for (int attempt = 0; attempt < 15; ++attempt) {
        HANDLE pipe = CreateFileA(g_pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            DWORD written = 0, read = 0;
            char buf[512]{};
            bool ok = PipeIo(pipe, const_cast<char*>(request.data()),
                             static_cast<DWORD>(request.size()), true, written, 1200) &&
                      written == request.size() &&
                      PipeIo(pipe, buf, sizeof(buf) - 1, false, read, 1200) && read > 0;
            CloseHandle(pipe);
            if (ok) {
                buf[read] = 0;
                response = buf;
                return true;
            }
            Sleep(50);
            continue;
        }
        if (GetLastError() == ERROR_PIPE_BUSY)
            WaitNamedPipeA(g_pipeName.c_str(), 100);
        else
            Sleep(50);
    }
    return false;
}

static DWORD WINAPI PipeServerThread(LPVOID) {
    while (!g_stop.load(std::memory_order_relaxed)) {
        HANDLE pipe = CreateNamedPipeA(
            g_pipeName.c_str(), PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(200);
            continue;
        }
        while (!g_stop.load(std::memory_order_relaxed)) {
            BOOL connected = ConnectNamedPipe(pipe, nullptr);
            if (!connected) {
                const DWORD e = GetLastError();
                if (e == ERROR_PIPE_CONNECTED) {
                    // Client connected between CreateNamedPipe and ConnectNamedPipe.
                } else if (e == ERROR_NO_DATA) {
                    DisconnectNamedPipe(pipe);
                    continue;
                } else {
                    break; // recreate the listener
                }
            }
            char buf[256]{};
            DWORD read = 0;
            if (ReadFile(pipe, buf, sizeof(buf) - 1, &read, nullptr) && read > 0) {
                buf[read] = 0;
                char cmd[32]{};
                int val = 0;
                std::string resp;
                if (std::sscanf(buf, "%31s", cmd) == 1) {
                    if (_stricmp(cmd, "SET") == 0) {
                        if (std::sscanf(buf, "%*31s %d", &val) == 1) {
                            if (val < kMinFps || val > kMaxFps) {
                                char e[96];
                                std::snprintf(e, sizeof(e), "ERR range %d-%d", kMinFps, kMaxFps);
                                resp = e;
                            } else {
                                const int applied = SetTargetFps(val, true, false);
                                char ok[64];
                                std::snprintf(ok, sizeof(ok), "OK %d", applied);
                                resp = ok;
                            }
                        } else {
                            resp = "ERR syntax: SET <fps>";
                        }
                    } else if (_stricmp(cmd, "GET") == 0) {
                        int applied = -1;
                        long long heartbeat = -1;
                        int state = -1;
                        if (agent::Control* ac = g_agent.load(std::memory_order_acquire)) {
                            applied = ac->applied_fps;
                            heartbeat = ac->heartbeat;
                            state = ac->agent_ready;
                        } else if (stealth::SharedBlock* sh = g_shared.load(std::memory_order_acquire)) {
                            applied = sh->applied_fps;
                            heartbeat = sh->heartbeat;
                            state = sh->state;
                        }
                        char g[160];
                        std::snprintf(g, sizeof(g), "FPS target=%d applied=%d heartbeat=%lld state=%d",
                                      g_targetFps.load(), applied, heartbeat, state);
                        resp = g;
                    } else if (_stricmp(cmd, "STATUS") == 0) {
                        UnlockPanelState s{};
                        PanelQueryLocal(nullptr, &s);
                        char out[512]{};
                        std::snprintf(out, sizeof(out),
                            "STATUS target=%d applied=%d heartbeat=%lld state=%d "
                            "fov_enabled=%d fov_target=%d fov_recover=%d burst=%d clamp=%d bg=%d "
                            "render_enabled=%d render_scale=%.2f guard=%d fps_var=%d getter=%d "
                            "fov_hook=%d render_hook=%d burst_hook=%d mode=%d",
                            s.target_fps, s.applied_fps, s.heartbeat, s.state,
                            s.fov_enabled, s.fov_target, s.fov_recover, s.burst_camera_disable,
                            s.fps_clamp_mode, s.background_limit, s.render_scale_enabled,
                            s.render_scale, s.challenge_guard, s.fps_var_found, s.getter_hooked,
                            s.fov_hooked, s.render_hooked, s.burst_hooked, s.mode);
                        resp = out;
                    } else if (_stricmp(cmd, "SETALL") == 0) {
                        UnlockPanelState s{};
                        int fps = 120, fov_e = 1, fov_t = 70, fov_r = 1, burst = 0;
                        int clamp = 1, bg = 0, ren_e = 1, guard = 0;
                        float ren = 0.8f;
                        if (std::sscanf(buf, "%*31s %d %d %d %d %d %d %d %d %f %d",
                                        &fps, &fov_e, &fov_t, &fov_r, &burst, &clamp, &bg,
                                        &ren_e, &ren, &guard) == 10) {
                            s.target_fps = fps;
                            s.fov_enabled = fov_e ? 1 : 0;
                            s.fov_target = fov_t;
                            s.fov_recover = fov_r ? 1 : 0;
                            s.burst_camera_disable = burst ? 1 : 0;
                            s.fps_clamp_mode = clamp;
                            s.background_limit = bg ? 1 : 0;
                            s.render_scale_enabled = ren_e ? 1 : 0;
                            s.render_scale = ren;
                            s.challenge_guard = guard ? 1 : 0;
                            PanelApplyLocal(nullptr, &s);
                            resp = "OK";
                        } else {
                            resp = "ERR syntax: SETALL <fps> <fov_on> <fov> <fov_rec> <burst> <clamp> <bg> <render_on> <render> <guard>";
                        }
                    } else {
                        resp = "ERR unknown command";
                    }
                } else {
                    resp = "ERR empty command";
                }
                DWORD written = 0;
                WriteFile(pipe, resp.c_str(), static_cast<DWORD>(resp.size()), &written, nullptr);
                FlushFileBuffers(pipe);
            }
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }
    return 0;
}

// -------------------------- visual control panel --------------------------

struct GuiControls {
    HWND hwnd = nullptr;
    HWND fps_edit = nullptr;
    HWND fps_slider = nullptr;
    HWND fov_enable = nullptr;
    HWND fov_edit = nullptr;
    HWND fov_slider = nullptr;
    HWND fov_recover = nullptr;
    HWND burst_disable = nullptr;
    HWND clamp_combo = nullptr;
    HWND bg_limit = nullptr;
    HWND challenge_guard = nullptr;
    HWND status = nullptr;
    HFONT font = nullptr;
    bool updating = false;
    int shown_fps = -1;
};

static GuiControls g_gui;
static const wchar_t kGuiClass[] = L"UnlockfpsStealthControlPanel";

static bool GuiReadEditInt(HWND edit, int& out) {
    wchar_t buf[32]{};
    GetWindowTextW(edit, buf, 31);
    wchar_t* end = nullptr;
    long v = wcstol(buf, &end, 10);
    if (end == buf) return false;
    while (*end == L' ' || *end == L'\t') ++end;
    if (*end != 0) return false;
    out = static_cast<int>(v);
    return true;
}

static void GuiSetIntText(HWND edit, int value) {
    wchar_t buf[32]{};
    swprintf(buf, 32, L"%d", value);
    SetWindowTextW(edit, buf);
}

static void GuiRefreshAll() {
    if (!g_gui.hwnd) return;
    g_gui.updating = true;
    const int fps = g_targetFps.load();
    if (GetFocus() != g_gui.fps_edit) {
        GuiSetIntText(g_gui.fps_edit, fps);
        SendMessageW(g_gui.fps_slider, TBM_SETPOS, TRUE, fps);
    }
    g_gui.shown_fps = fps;
    if (GetFocus() != g_gui.fov_edit) {
        GuiSetIntText(g_gui.fov_edit, FovTarget);
    }
    SendMessageW(g_gui.fov_slider, TBM_SETPOS, TRUE, FovTarget);
    CheckDlgButton(g_gui.hwnd, IDC_FOV_ENABLE, FovEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_gui.hwnd, IDC_FOV_RECOVER, FovRecover ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_gui.hwnd, IDC_BURST_DISABLE, BurstCameraDisable ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_gui.hwnd, IDC_BG_LIMIT, BackgroundFpsLimit ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_gui.hwnd, IDC_CHALLENGE_GUARD, ChallengeGuard ? BST_CHECKED : BST_UNCHECKED);
    SendMessageW(g_gui.clamp_combo, CB_SETCURSEL, FpsClampMode, 0);
    EnableWindow(g_gui.fov_edit, FovEnabled != 0);
    EnableWindow(g_gui.fov_slider, FovEnabled != 0);
    g_gui.updating = false;
}

static void GuiUpdateStatus() {
    if (!g_gui.status) return;
    wchar_t buf[512]{};
    if (agent::Control* ac = g_agent.load(std::memory_order_acquire)) {
        swprintf(buf, 512,
            L"模式: Agent DLL  |  ready=%ld  fps_var=%ld  getter=%ld  FOV=%ld  burst=%ld  guard=%s\n"
            L"target=%d  applied=%ld  heartbeat=%lld",
            ac->agent_ready, ac->fps_var_found, ac->getter_hooked, ac->fov_hooked,
            ac->burst_hooked, ChallengeGuard ? L"ON(≤120,tier60)" : L"OFF",
            g_targetFps.load(), ac->applied_fps,
            static_cast<long long>(ac->heartbeat));
    } else if (stealth::SharedBlock* sh = g_shared.load(std::memory_order_acquire)) {
        swprintf(buf, 512, L"模式: shellcode 注入  |  applied=%ld  state=%ld  heartbeat=%lld",
                 sh->applied_fps, sh->state, static_cast<long long>(sh->heartbeat));
    } else {
        swprintf(buf, 512, L"等待注入...");
    }
    SetWindowTextW(g_gui.status, buf);
}

static LRESULT CALLBACK GuiWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_CREATE: {
        g_gui.hwnd = hwnd;
        g_gui.font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, DWORD ex_style,
                        int x, int y, int w, int h, int id) -> HWND {
            HWND c = CreateWindowExW(ex_style, cls, text, WS_CHILD | WS_VISIBLE | style,
                                     x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     reinterpret_cast<HINSTANCE>(GetModuleHandleW(nullptr)), nullptr);
            if (c && g_gui.font) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_gui.font), TRUE);
            return c;
        };

        // FPS group
        make(L"BUTTON", L"帧率解锁 (FPS)", BS_GROUPBOX, 0, 16, 8, 552, 104, 0);
        make(L"STATIC", L"目标帧率 (60–1000):", 0, 0, 32, 38, 140, 20, 0);
        g_gui.fps_edit = make(L"EDIT", L"", WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE,
                              175, 34, 70, 24, IDC_FPS_EDIT);
        g_gui.fps_slider = make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | TBS_BOTH, 0,
                                260, 30, 290, 40, IDC_FPS_SLIDER);
        SendMessageW(g_gui.fps_slider, TBM_SETRANGE, TRUE, MAKELPARAM(60, 1000));
        SendMessageW(g_gui.fps_slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(g_gui.fps_slider, TBM_SETTICFREQ, 50, 0);
        make(L"STATIC", L"热键: 右Ctrl+↑/↓ ±1，右Ctrl+→/← ±10，F9 60/恢复；按住方向键可连续调整", 0, 0,
             32, 78, 520, 20, 0);

        // FOV group
        make(L"BUTTON", L"广角 (FOV)", BS_GROUPBOX, 0, 16, 120, 552, 120, 0);
        g_gui.fov_enable = make(L"BUTTON", L"启用广角", BS_AUTOCHECKBOX, 0, 32, 144, 110, 22, IDC_FOV_ENABLE);
        make(L"STATIC", L"目标 FOV (30–179):", 0, 0, 150, 146, 140, 20, 0);
        g_gui.fov_edit = make(L"EDIT", L"", WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE,
                              300, 142, 60, 24, IDC_FOV_EDIT);
        g_gui.fov_slider = make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | TBS_BOTH, 0,
                                370, 138, 180, 40, IDC_FOV_SLIDER);
        SendMessageW(g_gui.fov_slider, TBM_SETRANGE, TRUE, MAKELPARAM(30, 179));
        SendMessageW(g_gui.fov_slider, TBM_SETPAGESIZE, 0, 5);
        SendMessageW(g_gui.fov_slider, TBM_SETTICFREQ, 10, 0);
        g_gui.fov_recover = make(L"BUTTON", L"呼出 UI / 切出时恢复原生视角 (FovRecover)",
                                 BS_AUTOCHECKBOX, 0, 32, 184, 360, 22, IDC_FOV_RECOVER);

        // Burst camera group
        make(L"BUTTON", L"大招强制锁视角", BS_GROUPBOX, 0, 16, 248, 552, 72, 0);
        g_gui.burst_disable = make(L"BUTTON", L"禁用大招强制锁视角/镜头移动（EventCamera，非整段动画跳过） (BurstCameraDisable)",
                                   BS_AUTOCHECKBOX, 0, 32, 274, 430, 22, IDC_BURST_DISABLE);
        make(L"STATIC", L"对应 Fufu 的 DisableCameraMove：只屏蔽镜头接管，不跳过整段动画", 0, 0,
             32, 300, 520, 18, 0);

        // Auxiliary group
        make(L"BUTTON", L"辅助防检测", BS_GROUPBOX, 0, 16, 328, 552, 104, 0);
        make(L"STATIC", L"FPS getter 钳制:", 0, 0, 32, 356, 130, 20, 0);
        g_gui.clamp_combo = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0,
                                 170, 352, 210, 120, IDC_CLAMP_COMBO);
        SendMessageW(g_gui.clamp_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"0 - 关闭"));
        SendMessageW(g_gui.clamp_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1 - 钳到 120"));
        SendMessageW(g_gui.clamp_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"2 - 60/45/30 分档"));
        g_gui.bg_limit = make(L"BUTTON", L"后台限帧 10 FPS", BS_AUTOCHECKBOX, 0,
                              400, 356, 140, 22, IDC_BG_LIMIT);
        g_gui.challenge_guard = make(
            L"BUTTON", L"幽境危战安全模式 (F7)：强制实际 FPS ≤ 120 + getter 60/45/30（要 384 请保持关闭）",
            BS_AUTOCHECKBOX, 0, 32, 384, 510, 22, IDC_CHALLENGE_GUARD);

        g_gui.status = make(L"STATIC", L"等待注入...", SS_LEFT, 0, 22, 442, 540, 42, IDC_STATUS_TEXT);
        make(L"STATIC", L"关闭窗口仅隐藏；F8 可显示/隐藏面板；F7 切换幽境危战安全模式", 0, 0, 24, 500, 380, 20, 0);
        make(L"BUTTON", L"隐藏窗口 (F8)", BS_PUSHBUTTON, 0, 430, 494, 130, 28, IDC_HIDE_BUTTON);

        GuiRefreshAll();
        SetTimer(hwnd, 1, 100, nullptr);
        return 0;
    }

    case WM_TIMER:
        if (wparam == 1) {
            const int target = g_targetFps.load();
            if (target != g_gui.shown_fps) {
                if (GetFocus() != g_gui.fps_edit) {
                    GuiSetIntText(g_gui.fps_edit, target);
                }
                SendMessageW(g_gui.fps_slider, TBM_SETPOS, TRUE, target);
                g_gui.shown_fps = target;
            }
            if (GetFocus() != g_gui.fov_edit) {
                GuiSetIntText(g_gui.fov_edit, FovTarget);
            }
            if (!g_gui.updating) {
                SendMessageW(g_gui.fov_slider, TBM_SETPOS, TRUE, FovTarget);
                CheckDlgButton(hwnd, IDC_CHALLENGE_GUARD, ChallengeGuard ? BST_CHECKED : BST_UNCHECKED);
            }
            GuiUpdateStatus();
        }
        return 0;

    case WM_HSCROLL: {
        HWND ctl = reinterpret_cast<HWND>(lparam);
        if (g_gui.updating) return 0;
        if (ctl == g_gui.fps_slider) {
            int pos = static_cast<int>(SendMessageW(g_gui.fps_slider, TBM_GETPOS, 0, 0));
            pos = ClampFps(pos);
            if (pos != g_targetFps.load()) SetTargetFps(pos, true, false);
            if (GetFocus() != g_gui.fps_edit) GuiSetIntText(g_gui.fps_edit, pos);
            g_gui.shown_fps = pos;
        } else if (ctl == g_gui.fov_slider) {
            int pos = static_cast<int>(SendMessageW(g_gui.fov_slider, TBM_GETPOS, 0, 0));
            if (pos < 30) pos = 30;
            if (pos > 179) pos = 179;
            if (pos != FovTarget) {
                FovTarget = pos;
                g_configDirty.store(true, std::memory_order_relaxed);
                PushSettingsToAgent();
                if (GetFocus() != g_gui.fov_edit) GuiSetIntText(g_gui.fov_edit, pos);
            }
        }
        return 0;
    }

    case WM_COMMAND: {
        const int id = LOWORD(wparam);
        const int code = HIWORD(wparam);
        if (g_gui.updating) return 0;
        if (id == IDC_FPS_EDIT && code == EN_CHANGE) {
            int v = 0;
            if (GuiReadEditInt(g_gui.fps_edit, v) && v >= 60 && v <= 1000) {
                if (v != g_targetFps.load()) {
                    SetTargetFps(v, true, false);
                    SendMessageW(g_gui.fps_slider, TBM_SETPOS, TRUE, v);
                    g_gui.shown_fps = v;
                }
            }
            return 0;
        }
        if (id == IDC_FPS_EDIT && code == EN_KILLFOCUS) {
            GuiSetIntText(g_gui.fps_edit, g_targetFps.load());
            return 0;
        }
        if (id == IDC_FOV_EDIT && code == EN_CHANGE) {
            int v = 0;
            if (GuiReadEditInt(g_gui.fov_edit, v) && v >= 30 && v <= 179 && v != FovTarget) {
                FovTarget = v;
                g_configDirty.store(true, std::memory_order_relaxed);
                PushSettingsToAgent();
                SendMessageW(g_gui.fov_slider, TBM_SETPOS, TRUE, v);
            }
            return 0;
        }
        if (id == IDC_FOV_EDIT && code == EN_KILLFOCUS) {
            GuiSetIntText(g_gui.fov_edit, FovTarget);
            return 0;
        }
        if ((id == IDC_FOV_ENABLE || id == IDC_FOV_RECOVER ||
             id == IDC_BURST_DISABLE || id == IDC_BG_LIMIT ||
             id == IDC_CHALLENGE_GUARD) && code == BN_CLICKED) {
            FovEnabled = IsDlgButtonChecked(hwnd, IDC_FOV_ENABLE) == BST_CHECKED ? 1 : 0;
            FovRecover = IsDlgButtonChecked(hwnd, IDC_FOV_RECOVER) == BST_CHECKED ? 1 : 0;
            BurstCameraDisable = IsDlgButtonChecked(hwnd, IDC_BURST_DISABLE) == BST_CHECKED ? 1 : 0;
            BackgroundFpsLimit = IsDlgButtonChecked(hwnd, IDC_BG_LIMIT) == BST_CHECKED ? 1 : 0;
            ChallengeGuard = IsDlgButtonChecked(hwnd, IDC_CHALLENGE_GUARD) == BST_CHECKED ? 1 : 0;
            EnableWindow(g_gui.fov_edit, FovEnabled != 0);
            EnableWindow(g_gui.fov_slider, FovEnabled != 0);
            g_configDirty.store(true, std::memory_order_relaxed);
            PushSettingsToAgent();
            SetTargetFps(g_targetFps.load(), false, false);
            return 0;
        }
        if (id == IDC_CLAMP_COMBO && code == CBN_SELCHANGE) {
            const int sel = static_cast<int>(SendMessageW(g_gui.clamp_combo, CB_GETCURSEL, 0, 0));
            if (sel >= 0 && sel <= 2) {
                FpsClampMode = sel;
                g_configDirty.store(true, std::memory_order_relaxed);
                PushSettingsToAgent();
            }
            return 0;
        }
        if (id == IDC_HIDE_BUTTON && code == BN_CLICKED) {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        return 0;
    }

    case WM_APP_TOGGLE_PANEL:
        if (IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
        } else {
            ShowWindow(hwnd, SW_SHOW);
            SetForegroundWindow(hwnd);
            GuiRefreshAll();
        }
        return 0;

    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        g_guiHwnd.store(nullptr, std::memory_order_release);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static DWORD WINAPI GuiThread(LPVOID) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = GuiWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kGuiClass;
    RegisterClassExW(&wc);

    RECT rc{0, 0, 580, 540};
    AdjustWindowRectEx(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0);
    HWND hwnd = CreateWindowExW(
        0, kGuiClass, L"unlockfps stealth 控制面板",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 0;
    g_guiHwnd.store(hwnd, std::memory_order_release);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

// -------------------------- hotkeys / stdin --------------------------

struct KeyRepeat {
    int vk;
    int delta;
    bool down;
    DWORD next_repeat;
};

static DWORD WINAPI HotkeyThread(LPVOID) {
    KeyRepeat keys[4] = {
        {KEY_INCREASE, +1, false, 0},
        {KEY_DECREASE, -1, false, 0},
        {KEY_INCREASE_COARSE, +10, false, 0},
        {KEY_DECREASE_COARSE, -10, false, 0},
    };
    bool f9_down = false;
    bool f8_down = false;
    bool f7_down = false;
    while (!g_stop.load(std::memory_order_relaxed)) {
        Sleep(8);
        const bool ctrl = (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;
        const DWORD now = GetTickCount();
        for (auto& k : keys) {
            const bool down = ctrl && ((GetAsyncKeyState(k.vk) & 0x8000) != 0);
            if (down) {
                if (!k.down) {
                    const int next = ClampFps(g_targetFps.load() + k.delta);
                    if (next > 60) g_lastActive.store(next);
                    SetTargetFps(next, true);
                    k.next_repeat = now + 400;
                } else if (static_cast<int>(now - k.next_repeat) >= 0) {
                    const int next = ClampFps(g_targetFps.load() + k.delta);
                    if (next > 60) g_lastActive.store(next);
                    SetTargetFps(next, true);
                    k.next_repeat = now + 45;
                }
            }
            k.down = down;
        }
        const bool f9 = (GetAsyncKeyState(KEY_TOGGLE) & 0x8000) != 0;
        if (f9 && !f9_down) {
            const int cur = g_targetFps.load();
            if (cur != 60) {
                g_lastActive.store(cur);
                SetTargetFps(60, true);
            } else {
                const int last = g_lastActive.load();
                SetTargetFps(last > 60 ? last : 120, true);
            }
        }
        f9_down = f9;
        const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8 && !f8_down) {
            if (HWND panel = g_guiHwnd.load(std::memory_order_acquire))
                PostMessageW(panel, WM_APP_TOGGLE_PANEL, 0, 0);
        }
        f8_down = f8;
        const bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (f7 && !f7_down) {
            ChallengeGuard = ChallengeGuard ? 0 : 1;
            g_configDirty.store(true, std::memory_order_relaxed);
            PushSettingsToAgent();
            SetTargetFps(g_targetFps.load(), false, false);
            printf("\n[guard] 幽境危战安全模式: %s\n",
                   ChallengeGuard ? "ON (实际FPS<=120, getter 60/45/30)" : "OFF");
            fflush(stdout);
        }
        f7_down = f7;
    }
    return 0;
}

static DWORD WINAPI StdinThread(LPVOID) {
    char line[128];
    while (!g_stop.load(std::memory_order_relaxed) && std::fgets(line, sizeof(line), stdin)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        char* end = nullptr;
        long v = std::strtol(p, &end, 10);
        if (end == p) continue;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
        if (*end != 0) continue;
        if (v >= kMinFps && v <= kMaxFps) {
            if (v > 60) g_lastActive.store(static_cast<int>(v));
            SetTargetFps(static_cast<int>(v), true);
            printf("\n");
        } else {
            printf("\nFPS 范围 %d-%d\n", kMinFps, kMaxFps);
        }
    }
    return 0;
}

static bool WaitForModules(HANDLE process, std::vector<stealth::ModuleInfo>& modules,
                           DWORD timeout_ms) {
    modules.clear();
    const DWORD start = GetTickCount();
    while (GetTickCount() - start < timeout_ms) {
        if (stealth::GetModules(process, modules) && !modules.empty())
            return true;
        DWORD exitCode = STILL_ACTIVE;
        if (GetExitCodeProcess(process, &exitCode) && exitCode != STILL_ACTIVE)
            return false;
        Sleep(25);
    }
    return false;
}

// Resolve the FPS global from the main image. Works both while the process is
// CREATE_SUSPENDED (main image is already mapped) and after it is running.
static bool ScanFpsVariable(HANDLE process,
                            const std::vector<stealth::ModuleInfo>& modules,
                            const std::string& procname,
                            uint64_t& out_fps_var, int& out_initial_value,
                            stealth::ModuleInfo& out_base, bool verbose) {
    out_fps_var = 0;
    out_initial_value = 0;
    if (modules.empty()) return false;

    out_base = modules.front();
    const std::wstring want = stealth::LowerWide(WidenAscii(procname));
    for (const auto& m : modules) {
        if (stealth::LowerWide(m.base_name) == want) {
            out_base = m;
            break;
        }
    }
    if (verbose) {
        printf("BaseModule(%s): 0x%llX (size 0x%X)\n",
               stealth::NarrowAscii(out_base.base_name).c_str(),
               static_cast<unsigned long long>(out_base.base), out_base.size);
        printf("Modules loaded: %zu\n", modules.size());
    }

    uint64_t text_addr = 0;
    uint32_t text_size = 0;
    if (!stealth::GetTextSection(process, out_base.base, out_base.size, text_addr, text_size)) {
        if (verbose) printf("GetTextSection Failed!\n");
        return false;
    }
    if (verbose) {
        printf(".text: 0x%llX size 0x%X\n",
               static_cast<unsigned long long>(text_addr), text_size);
    }
    std::vector<uint8_t> text(text_size);
    SIZE_T got = 0;
    NTSTATUS rst = sc::sys.NtReadVirtualMemory(
        process, reinterpret_cast<PVOID>(text_addr), text.data(), text.size(), &got);
    if (rst < 0 || got != text.size()) {
        if (verbose) printf("Readmem Fail ! (text)\n");
        return false;
    }
    if (verbose) printf("Searching for pattern...\n");
    const size_t offSSE = PatternScan(
        text.data(), text.size(),
        "66 0F 6E 0D ?? ?? ?? ?? 0F 57 C0 0F 5B C9");
    const size_t offLegacy = ScanLegacyGetter(text.data(), text.size());

    uintptr_t pfps = 0;
    if (offSSE != std::string::npos) {
        int32_t disp = 0;
        std::memcpy(&disp, text.data() + offSSE + 4, sizeof(disp));
        const uint64_t rip = text_addr + offSSE + 8;
        pfps = static_cast<uintptr_t>(rip + disp);
        if (verbose) {
            printf("Pattern(SSE) found at offset: 0x%llX\n",
                   static_cast<unsigned long long>(offSSE));
        }
    } else if (offLegacy != std::string::npos) {
        int32_t disp = 0;
        std::memcpy(&disp, text.data() + offLegacy + 2, sizeof(disp));
        const uint64_t rip = text_addr + offLegacy + 6;
        pfps = static_cast<uintptr_t>(rip + disp);
        if (verbose) {
            printf("Pattern(legacy) found at offset: 0x%llX\n",
                   static_cast<unsigned long long>(offLegacy));
        }
    }
    if (!pfps) {
        if (verbose) printf("过期了，去github催更\n");
        return false;
    }
    if (pfps < out_base.base || pfps >= out_base.base + out_base.size) {
        if (verbose) {
            printf("FPS variable address out of module range: 0x%llX\n",
                   static_cast<unsigned long long>(pfps));
        }
        return false;
    }
    int initial = 0;
    if (!stealth::ReadRemote(process, pfps, &initial, sizeof(initial))) {
        if (verbose) {
            printf("Cannot read FPS variable: 0x%llX\n",
                   static_cast<unsigned long long>(pfps));
        }
        return false;
    }
    if (verbose) {
        printf("FPS variable address: 0x%llX (current value: %d)\n",
               static_cast<unsigned long long>(pfps), initial);
    }
    out_fps_var = pfps;
    out_initial_value = initial;
    return true;
}

static void FillAgentControl(agent::Control* c) {
    c->magic = static_cast<LONG>(agent::kMagic);
    c->target_fps = g_targetFps.load();
    c->effective_fps = (ChallengeGuard && g_targetFps.load() > 120) ? 120 : g_targetFps.load();
    c->applied_fps = 0;
    c->heartbeat = 0;
    c->fov_enabled = FovEnabled;
    c->fov_target = static_cast<float>(FovTarget);
    c->fov_recover = FovRecover;
    c->burst_camera_disable = BurstCameraDisable;
    c->fps_clamp_mode = ChallengeGuard ? 2 : FpsClampMode;
    c->background_limit = BackgroundFpsLimit;
    c->agent_ready = 0;
    c->fps_var_found = 0;
    c->fov_hooked = 0;
    c->burst_hooked = 0;
    c->getter_hooked = 0;
    c->agent_pid = 0;
    c->game_fps_var = 0;
    c->render_scale_enabled = RenderScaleEnabled;
    c->render_scale = RenderScale;
    c->render_hooked = 0;
    c->reserved1 = 0;
}

static bool CreateAgentControl(DWORD pid, HANDLE& map, agent::Control*& ctl) {
    wchar_t name[128]{};
    swprintf(name, 128, L"%ls%lu", agent::kMapPrefix, static_cast<unsigned long>(pid));
    map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                             sizeof(agent::Control), name);
    if (!map) {
        printf("CreateFileMapping(agent control) failed: %lu\n", GetLastError());
        return false;
    }
    ctl = reinterpret_cast<agent::Control*>(
        MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(agent::Control)));
    if (!ctl) {
        printf("MapViewOfFile(agent control) failed: %lu\n", GetLastError());
        CloseHandle(map);
        map = nullptr;
        return false;
    }
    std::memset(ctl, 0, sizeof(agent::Control));
    FillAgentControl(ctl);
    return true;
}

static std::wstring GetAgentDllPath() {
    wchar_t exe[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return L"";
    std::wstring path(exe);
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"";
    path = path.substr(0, slash + 1) + L"GIorgerCore.dll";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return L"";
    // LoadLibraryW accepts spaces in a wide path, but use the short path when
    // available to keep the remote APC argument short and ASCII-only.
    DWORD n = GetShortPathNameW(path.c_str(), nullptr, 0);
    if (n > 0) {
        std::wstring short_path(n, L'\0');
        if (GetShortPathNameW(path.c_str(), short_path.data(), n) > 0) {
            while (!short_path.empty() && short_path.back() == L'\0') short_path.pop_back();
            if (!short_path.empty()) return short_path;
        }
    }
    return path;
}

static bool InjectAgentDllEarly(HANDLE process, HANDLE main_thread,
                                const std::wstring& dll_path,
                                uint64_t& remote_path, std::string& error) {
    remote_path = 0;
    const SIZE_T wide_bytes = (dll_path.size() + 1) * sizeof(wchar_t);
    const SIZE_T alloc_size = (wide_bytes + 0xFFF) & ~static_cast<SIZE_T>(0xFFF);
    PVOID base = nullptr;
    SIZE_T size = alloc_size;
    NTSTATUS st = sc::sys.NtAllocateVirtualMemory(
        process, &base, 0, &size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (st < 0 || !base) {
        error = "NtAllocateVirtualMemory(agent path) failed " + std::to_string(static_cast<long>(st));
        return false;
    }
    SIZE_T written = 0;
    st = sc::sys.NtWriteVirtualMemory(process, base, dll_path.c_str(), wide_bytes, &written);
    if (st < 0 || written != wide_bytes) {
        PVOID b = base;
        SIZE_T s = 0;
        sc::sys.NtFreeVirtualMemory(process, &b, &s, MEM_RELEASE);
        error = "NtWriteVirtualMemory(agent path) failed " + std::to_string(static_cast<long>(st));
        return false;
    }
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    FARPROC load_library = k32 ? GetProcAddress(k32, "LoadLibraryW") : nullptr;
    if (!load_library) {
        PVOID b = base;
        SIZE_T s = 0;
        sc::sys.NtFreeVirtualMemory(process, &b, &s, MEM_RELEASE);
        error = "LoadLibraryW address unavailable";
        return false;
    }
    st = sc::sys.NtQueueApcThread(main_thread, reinterpret_cast<PVOID>(load_library),
                                   base, nullptr, nullptr);
    if (st < 0) {
        PVOID b = base;
        SIZE_T s = 0;
        sc::sys.NtFreeVirtualMemory(process, &b, &s, MEM_RELEASE);
        error = "NtQueueApcThread(LoadLibraryW) failed " + std::to_string(static_cast<long>(st));
        return false;
    }
    remote_path = reinterpret_cast<uint64_t>(base);
    return true;
}

static void FreeRemoteAllocation(HANDLE process, uint64_t address) {
    if (!address) return;
    PVOID base = reinterpret_cast<PVOID>(address);
    SIZE_T size = 0;
    sc::sys.NtFreeVirtualMemory(process, &base, &size, MEM_RELEASE);
}

static bool WaitForAgent(agent::Control* ctl, HANDLE process, DWORD timeout_ms) {
    const DWORD start = GetTickCount();
    while (GetTickCount() - start < timeout_ms) {
        DWORD exitCode = STILL_ACTIVE;
        if (GetExitCodeProcess(process, &exitCode) && exitCode != STILL_ACTIVE)
            return false;
        if (ctl->agent_ready == -1) return false;
        if (ctl->agent_ready == 1 && ctl->fps_var_found &&
            ctl->applied_fps == ctl->effective_fps)
            return true;
        Sleep(25);
    }
    return false;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    InitPipeName();
    EnableDpiAwareness();
    LaunchOptions opts;
    if (!ParseArgs(argc, argv, opts)) {
        PrintUsage();
        return 2;
    }
    if (opts.help) {
        PrintUsage();
        return 0;
    }
    if (opts.client_set || opts.client_get) {
        if (opts.client_set && (opts.set_value < kMinFps || opts.set_value > kMaxFps)) {
            printf("FPS 范围 %d-%d\n", kMinFps, kMaxFps);
            return 2;
        }
        std::string request, response;
        if (opts.client_set) {
            request = "SET " + std::to_string(opts.set_value);
        } else {
            request = "GET";
        }
        if (!PipeRequest(request, response)) {
        printf("未连接到正在运行的 GIorger 实例\n");
            return 1;
        }
        printf("%s\n", response.c_str());
        return response.rfind("OK", 0) == 0 || response.rfind("FPS", 0) == 0 ? 0 : 1;
    }

    std::atexit([] {
        if (ShowConsole) system("pause");
    });

    if (!sc::sys.Init()) {
        printf("初始化直接系统调用层失败\n");
        return 1;
    }

    SetConsoleTitleA("GIorger");
    LoadConfig();
    if (opts.fov_override >= 0) {
        FovEnabled = opts.fov_override > 0 ? 1 : 0;
        if (opts.fov_override > 0) FovTarget = opts.fov_override;
    }
    if (opts.burst_camera >= 0) BurstCameraDisable = opts.burst_camera;
    if (opts.fps_clamp >= 0) FpsClampMode = opts.fps_clamp;
    if (opts.background_limit >= 0) BackgroundFpsLimit = opts.background_limit;
    if (opts.gui >= 0) GuiEnabled = opts.gui;
    if (opts.challenge_guard >= 0) ChallengeGuard = opts.challenge_guard;
    if (opts.has_fps) FpsValue = ClampFps(opts.fps);
    FpsValue = ClampFps(FpsValue);
    g_targetFps.store(FpsValue);
    g_lastActive.store(FpsValue > 60 ? FpsValue : 120);
    ApplyConsoleVisibility();

    HANDLE pipeThread = CreateThread(nullptr, 0, PipeServerThread, nullptr, 0, nullptr);
    if (pipeThread) CloseHandle(pipeThread);

    std::string ProcessPath = GamePath;
    if (ProcessPath.length() < 8) return 0;
    const std::string ProcessDir = ProcessPath.substr(0, ProcessPath.find_last_of("\\"));
    const std::string procname = ProcessPath.substr(ProcessPath.find_last_of("\\") + 1);

    printf("============================================================\n");
    printf("  GIorger v1.3.1\n");
    printf("  署名：Mistcascade\n");
    printf("============================================================\n\n");

    const DWORD pid = GetPID(procname);
    if (pid) {
        printf("检测到游戏已经在运行。\n");
        printf("请先关闭游戏，再重新运行本程序；本程序会自动启动游戏。\n");
        return 0;
    }

    STARTUPINFOA si{};
    PROCESS_INFORMATION pi{};
    std::string cmdline = opts.passthrough;
    if (!CreateProcessA(ProcessPath.c_str(), cmdline.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED,
                        nullptr, ProcessDir.c_str(), &si, &pi)) {
        DWORD code = GetLastError();
        printf("启动游戏失败（错误码 %d）：%s\n", code, GetLastErrorAsString(code).c_str());
        return 0;
    }
    SetPriorityClass(pi.hProcess, HIGH_PRIORITY_CLASS);

    stealth::InjectOptions iopt;
    iopt.prefer_hijack = (opts.mode != InjectMode::Thread);
    iopt.allow_private = opts.allow_private;
    iopt.force_private = opts.force_private;
    iopt.force_module = opts.force_module;
    iopt.initial_fps = g_targetFps.load();

    stealth::InjectResult inj;
    std::string err;
    uint64_t pfps = 0;
    int initialValue = 0;
    stealth::ModuleInfo baseMod{};
    bool early_done = false;
    bool agent_done = false;
    bool resumed = false;
    std::wstring agent_path;

    // ------------------------------------------------------------------
    // Agent path (default): early-bird APC loads unlockfps_agent.dll into
    // the suspended game, before the game's user-mode checks start. The DLL
    // provides FPS unlock, FPS getter clamp, FOV override and burst-camera
    // disable through MinHook detours. If this path fails we fall back to
    // the FPS-only shellcode path below.
    // ------------------------------------------------------------------
    if (opts.mode == InjectMode::Agent) {
        HANDLE map = nullptr;
        agent::Control* ctl = nullptr;
        if (!CreateAgentControl(pi.dwProcessId, map, ctl)) {
            printf("功能组件初始化失败，已切换为基础模式。\n");
        } else {
            g_agentMap = map;
            g_agent.store(ctl, std::memory_order_release);
            agent_path = GetAgentDllPath();
            if (agent_path.empty()) {
                printf("未找到 GIorgerCore.dll，已切换为基础模式。\n");
                g_agent.store(nullptr, std::memory_order_release);
            } else {
                uint64_t remote_path = 0;
                std::string aerr;
                if (InjectAgentDllEarly(pi.hProcess, pi.hThread, agent_path, remote_path, aerr)) {
                    printf("正在启动游戏并加载功能组件…\n");
                    ResumeThread(pi.hThread);
                    CloseHandle(pi.hThread);
                    pi.hThread = nullptr;
                    resumed = true;
                    if (WaitForAgent(ctl, pi.hProcess, 6000)) {
                        agent_done = true;
                        FreeRemoteAllocation(pi.hProcess, remote_path);
                    } else {
                        printf("功能组件尚未就绪，正在切换兼容模式…\n");
                        ctl->magic = 0;
                        ctl->agent_ready = -1;
                        g_agent.store(nullptr, std::memory_order_release);
                    }
                } else {
                    printf("功能组件加载失败，已切换为基础模式。\n");
                    g_agent.store(nullptr, std::memory_order_release);
                }
            }
        }
    }

    // ------------------------------------------------------------------
    // Early-bird path: the game is still CREATE_SUSPENDED. Scan the already
    // mapped main image, put the payload into a currently mapped module
    // (kernelbase/kernel32 fallback for this phase), queue a user APC on the
    // main thread and only then resume. This mirrors FufuLauncher's timing:
    // the worker exists before the game's user-mode anti-cheat can finish
    // initializing.
    // ------------------------------------------------------------------
    if (!agent_done && opts.mode == InjectMode::Early) {
        std::vector<stealth::ModuleInfo> pre_mods;
        // PEB->Ldr is usually still NULL while CREATE_SUSPENDED, so use the
        // PEB image base + PE headers for the main image in this phase.
        if (!(stealth::GetModules(pi.hProcess, pre_mods) && !pre_mods.empty())) {
            uint64_t image_base = 0;
            uint32_t image_size = 0;
            if (stealth::GetMainImage(pi.hProcess, image_base, image_size)) {
                stealth::ModuleInfo m;
                m.base = image_base;
                m.size = image_size;
                m.base_name = WidenAscii(procname);
                pre_mods.push_back(std::move(m));
            }
        }
        if (!pre_mods.empty() &&
            ScanFpsVariable(pi.hProcess, pre_mods, procname, pfps, initialValue, baseMod, true)) {
            std::string early_err;
            if (stealth::InjectEarly(pi.hProcess, pi.dwProcessId, pi.hThread, pfps,
                                     iopt, inj, early_err)) {
                printf("正在初始化游戏连接…\n");
            } else {
                printf("早期连接未成功，正在使用兼容方式…\n");
            }
        } else {
            printf("预检查未通过，正在使用兼容方式…\n");
        }
    }

    if (!resumed) {
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        pi.hThread = nullptr;
        resumed = true;
    }

    if (!agent_done && inj.ok && inj.method == "early-apc") {
        std::string werr;
        printf("正在等待游戏内功能就绪…\n");
        if (stealth::WaitForWorker(inj.local, 3000, werr)) {
            early_done = true;
        } else {
            printf("功能尚未就绪，正在切换兼容方式…\n");
            inj = stealth::InjectResult{};
        }
    }

    if (!agent_done && !early_done) {
        // Late path (hijack/thread or fallback). Give the loader a moment to
        // populate preferred non-critical modules (bcrypt, winhttp, ...).
        Sleep(200);
        std::vector<stealth::ModuleInfo> modules;
        if (!WaitForModules(pi.hProcess, modules, 20000) ||
            !ScanFpsVariable(pi.hProcess, modules, procname, pfps, initialValue, baseMod, true)) {
            printf("未能定位游戏功能模块，请确认游戏版本后重试。\n");
            CloseHandle(pi.hProcess);
            return 1;
        }
        iopt.prefer_hijack = (opts.mode != InjectMode::Thread);
        if (!stealth::Inject(pi.hProcess, pi.dwProcessId, pfps, iopt, inj, err)) {
            printf_s("初始化失败，请关闭游戏后重试。\n\n");
            CloseHandle(pi.hProcess);
            return 1;
        }
    }

    if (agent_done) {
        printf("已连接游戏 · 完整功能模式\n");
        printf("\n");
    } else {
        if (!inj.ok) {
            printf("初始化失败，请关闭游戏后重试。\n");
            CloseHandle(pi.hProcess);
            return 1;
        }
        printf("已连接游戏 · 兼容模式\n\n");
        g_shared.store(inj.local, std::memory_order_release);
    }
    SetTargetFps(g_targetFps.load(), false, false);

    HANDLE hotkeyThread = CreateThread(nullptr, 0, HotkeyThread, nullptr, 0, nullptr);
    if (hotkeyThread) CloseHandle(hotkeyThread);
    if (ShowConsole && GetConsoleWindow()) {
        HANDLE stdinThread = CreateThread(nullptr, 0, StdinThread, nullptr, 0, nullptr);
        if (stdinThread) CloseHandle(stdinThread);
    }
    if (GuiEnabled) {
        HANDLE guiThread = CreateThread(nullptr, 0, PanelHostThread, nullptr, 0, nullptr);
        if (guiThread) CloseHandle(guiThread);
    }

    printf("使用说明：\n");
    printf("  · 实时调帧：右 Ctrl + ↑/↓ 每次 ±1 FPS，右 Ctrl + →/← 每次 ±10 FPS\n");
    printf("  · F9：在 60 FPS 与上次帧率之间切换\n");
    printf("  · F7：开关幽境危战安全模式（开启后实际帧率不超过 120 FPS）\n");
    if (GuiEnabled) printf("  · F8：显示或隐藏控制面板（修改即时生效并自动保存）\n");
    printf("  · 精确设置：GIorger.exe --set <帧率>（范围 %d–%d）\n", kMinFps, kMaxFps);
    printf("\n");
    PrintFpsLine(g_targetFps.load());
    printf("\n");

    DWORD exitCode = STILL_ACTIVE;
    agent::Control* agentCtl = g_agent.load(std::memory_order_acquire);
    LONG64 lastBeat = agentCtl ? agentCtl->heartbeat : inj.local->heartbeat;
    DWORD lastBeatTick = GetTickCount();
    DWORD lastWarnTick = 0;
    while (!g_stop.load(std::memory_order_relaxed)) {
        if (!GetExitCodeProcess(pi.hProcess, &exitCode)) break;
        if (exitCode != STILL_ACTIVE) break;
        if (g_configDirty.exchange(false, std::memory_order_relaxed))
            WriteConfig(GamePath, g_targetFps.load());

        agent::Control* ac = g_agent.load(std::memory_order_acquire);
        if (ac) {
            const int target = g_targetFps.load();
            int effective = target;
            if (ChallengeGuard && effective > 120) effective = 120;
            if (BackgroundFpsLimit) {
                HWND fg = GetForegroundWindow();
                DWORD fgPid = 0;
                if (fg) GetWindowThreadProcessId(fg, &fgPid);
                if (fgPid != pi.dwProcessId) effective = std::min(target, 10);
            }
            InterlockedExchange(const_cast<volatile LONG*>(&ac->effective_fps), effective);
            ac->fov_enabled = FovEnabled;
            ac->fov_target = static_cast<float>(FovTarget);
            ac->fov_recover = FovRecover;
            ac->burst_camera_disable = BurstCameraDisable;
            ac->fps_clamp_mode = ChallengeGuard ? 2 : FpsClampMode;
            ac->background_limit = BackgroundFpsLimit;
            ac->render_scale_enabled = RenderScaleEnabled;
            ac->render_scale = RenderScale;
        }

        const LONG64 hb = ac ? ac->heartbeat : inj.local->heartbeat;
        if (hb != lastBeat) {
            lastBeat = hb;
            lastBeatTick = GetTickCount();
        } else if (GetTickCount() - lastBeatTick > 5000 &&
                   GetTickCount() - lastWarnTick > 10000) {
            printf("\n[warn] FPS worker heartbeat stalled\n");
            lastWarnTick = GetTickCount();
        }
        Sleep(100);
    }

    g_stop.store(true);
    if (g_configDirty.exchange(false, std::memory_order_relaxed))
        WriteConfig(GamePath, g_targetFps.load());
    if (agent::Control* ac = g_agent.load(std::memory_order_acquire)) {
        ac->magic = 0;
    }
    if (g_agentMap) {
        CloseHandle(g_agentMap);
        g_agentMap = nullptr;
    }
    CloseHandle(pi.hProcess);
    return 0;
}

// Release builds use the Windows GUI subsystem (-mwindows) so the small app
// does not flash a console window. MinGW's GUI startup calls WinMain; forward
// it to the shared main implementation above.
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    return main(__argc, __argv);
}
