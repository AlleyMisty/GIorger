#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include "shared.h"

namespace stealth {

struct ModuleInfo {
    std::wstring path;
    std::wstring base_name;
    uint64_t base = 0;
    uint32_t size = 0;
};

struct InjectOptions {
    bool prefer_hijack = true;
    bool allow_private = true;
    bool force_private = false;
    std::wstring force_module;
    int initial_fps = 120;
};

struct InjectResult {
    bool ok = false;
    bool private_code = false;
    std::string method;
    std::string module;
    HANDLE section = nullptr;
    SharedBlock* local = nullptr;
    uint64_t remote_base = 0;
    uint64_t code_addr = 0;
    uint32_t worker_offset = 0;
    uint32_t bootstrap_offset = 0;
    uint32_t payload_size = 0;
};

bool GetModules(HANDLE process, std::vector<ModuleInfo>& mods);
bool GetMainImage(HANDLE process, uint64_t& base, uint32_t& size);
bool GetTextSection(HANDLE process, uint64_t base, uint32_t image_size,
                    uint64_t& text_addr, uint32_t& text_size);

// Perform the complete stealth injection: shared section, module code cave
// (or private RX fallback), payload transfer, thread hijack / direct worker
// creation and heartbeat verification.
bool Inject(HANDLE process, DWORD pid, uint64_t fps_var,
            const InjectOptions& opt, InjectResult& result, std::string& error);

// Early-bird mode: the process is still CREATE_SUSPENDED. The payload is
// placed in a currently mapped module (kernelbase/kernel32 as a fallback on
// top of the normal preferred list), and a user APC is queued to the main
// thread. The caller must ResumeThread() and then call WaitForWorker().
bool InjectEarly(HANDLE process, DWORD pid, HANDLE main_thread, uint64_t fps_var,
                 const InjectOptions& opt, InjectResult& result, std::string& error);

bool WaitForWorker(SharedBlock* local, uint32_t timeout_ms, std::string& error);

bool ReadRemote(HANDLE process, uint64_t address, void* out, size_t size);
std::wstring LowerWide(std::wstring s);
std::string NarrowAscii(const std::wstring& s);

} // namespace stealth
