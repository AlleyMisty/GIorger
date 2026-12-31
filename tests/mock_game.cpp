// Minimal stand-in used to verify the unlocker/agent end to end.
//
// It exposes:
//   * the legacy FPS getter/setter shape (8B 05 .. C3 + 15 CC + 89 0D .. C3)
//   * a get_frame_count target referenced by FufuLite's TargetFrameRateGetter
//     call-site pattern
//   * a Camera.set_fieldOfView-shaped function
//   * an EventCamera-shaped function
// The synthetic feature functions let us verify MinHook/FOV/burst-camera logic
// without the real game.
#include <windows.h>
#include <cstdio>
#include <cstdlib>

extern "C" {
int g_mock_fps = 60;
int g_mock_frame_count = 999;
float g_mock_fov_value = 0.0f;
unsigned char g_mock_event_enabled = 0;
unsigned char g_mock_event_result = 0;

int mock_get_frame_count();
void mock_set_fov(void* self, float value);
bool mock_event_camera(void* a, void* b);
}

asm(
    ".intel_syntax noprefix\n"
    ".text\n"
    ".p2align 4\n"
    ".global mock_get_fps\n"
    "mock_get_fps:\n"
    "  mov eax, dword ptr [rip + g_mock_fps]\n"
    "  ret\n"
    "  .fill 15, 1, 0xCC\n"
    "  mov dword ptr [rip + g_mock_fps], ecx\n"
    "  ret\n"

    ".p2align 4\n"
    ".global mock_get_frame_count\n"
    "mock_get_frame_count:\n"
    "  mov eax, dword ptr [rip + g_mock_frame_count]\n"
    "  ret\n"

    ".p2align 4\n"
    ".global mock_frame_count_call_site\n"
    "mock_frame_count_call_site:\n"
    "  call mock_get_frame_count\n"
    "  test eax, eax\n"
    "  jle .Lfc1\n"
    "  call mock_get_frame_count\n"
    "  xorps xmm0, xmm0\n"
    "  cvtsi2ss xmm0, eax\n"
    "  jmp .Lfc2\n"
    ".Lfc1:\n"
    "  .rept 8\n"
    "  nop\n"
    "  .endr\n"
    ".Lfc2:\n"
    "  ret\n"

    ".p2align 4\n"
    ".global mock_set_fov\n"
    "mock_set_fov:\n"
    // Force the exact MSVC encoding expected by the FOV signature.
    "  .byte 0x40, 0x53\n"                         // push rbx (REX form)
    "  .byte 0x48, 0x83, 0xEC, 0x60\n"             // sub rsp, 0x60
    "  .byte 0x0F, 0x29, 0x74, 0x24, 0x20\n"       // movaps [rsp+0x20], xmm6
    "  .byte 0x48, 0x8B, 0xD9\n"                   // mov rbx, rcx
    "  .byte 0x0F, 0x28, 0xF1\n"                   // movaps xmm6, xmm1
    "  call mock_fov_helper\n"
    "  .byte 0x48, 0x85, 0xC0\n"                   // test rax, rax
    "  .byte 0x0F, 0x84\n"
    "  .long .Lfov_fail - . - 4\n"
    "  call mock_fov_helper\n"
    "  .byte 0x48, 0x8B, 0xC8\n"                   // mov rcx, rax
    "  movss dword ptr [rip + g_mock_fov_value], xmm6\n"
    ".Lfov_fail:\n"
    "  movaps xmm6, xmmword ptr [rsp + 0x20]\n"
    "  add rsp, 0x60\n"
    "  pop rbx\n"
    "  ret\n"
    "mock_fov_helper:\n"
    "  mov eax, 1\n"
    "  ret\n"

    ".p2align 4\n"
    ".global mock_event_camera\n"
    "mock_event_camera:\n"
    "  push r15\n"
    "  push r14\n"
    "  push rsi\n"
    "  push rdi\n"
    "  push rbp\n"
    "  push rbx\n"
    "  sub rsp, 0x48\n"
    "  mov rdi, rdx\n"
    "  mov r14, rcx\n"
    "  cmp byte ptr [rip + g_mock_event_enabled], 0\n"
    "  .byte 0x0F, 0x85\n"
    "  .long .Levent_skip - . - 4\n"
    "  cmp byte ptr [rip + g_mock_event_result], 0\n"
    "  movzx eax, byte ptr [rip + g_mock_event_result]\n"
    "  add rsp, 0x48\n"
    "  pop rbx\n"
    "  pop rbp\n"
    "  pop rdi\n"
    "  pop rsi\n"
    "  pop r14\n"
    "  pop r15\n"
    "  ret\n"
    ".Levent_skip:\n"
    "  xor eax, eax\n"
    "  add rsp, 0x48\n"
    "  pop rbx\n"
    "  pop rbp\n"
    "  pop rdi\n"
    "  pop rsi\n"
    "  pop r14\n"
    "  pop r15\n"
    "  ret\n"

    ".att_syntax prefix\n"
);

static DWORD WINAPI idle_thread(LPVOID) {
    for (;;) Sleep(1000);
    return 0;
}

int main() {
    LoadLibraryA("bcrypt.dll");
    for (int i = 0; i < 2; ++i) {
        HANDLE h = CreateThread(nullptr, 0, idle_thread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }

    const char* path = std::getenv("MOCK_FPS_LOG");
    if (!path || !*path) path = "mock_fps.log";
    FILE* log = std::fopen(path, "w");

    const char* fpath = std::getenv("MOCK_FEATURE_LOG");
    FILE* flog = (fpath && *fpath) ? std::fopen(fpath, "w") : nullptr;

    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const int feature_getter = mock_get_frame_count();
        mock_set_fov(nullptr, 45.0f);
        const float feature_fov = g_mock_fov_value;
        const int feature_event = mock_event_camera(nullptr, nullptr) ? 1 : 0;

        const ULONGLONG elapsed = GetTickCount64() - start;
        if (log) {
            std::fprintf(log, "%llu %d\n", static_cast<unsigned long long>(elapsed), g_mock_fps);
            std::fflush(log);
        }
        if (flog) {
            std::fprintf(flog, "%llu %d %.2f %d\n",
                         static_cast<unsigned long long>(elapsed),
                         feature_getter, feature_fov, feature_event);
            std::fflush(flog);
        }
        Sleep(40);
    }
}
