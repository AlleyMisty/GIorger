#include "stealth.h"
#include "syscalls.h"
#include "payload_blob.h"

#include <winternl.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <vector>

namespace stealth {

namespace {

std::string status_hex(NTSTATUS s) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(s));
    return buf;
}

bool read_mem(HANDLE process, uint64_t address, void* out, size_t size) {
    if (!size) return true;
    SIZE_T got = 0;
    NTSTATUS st = sc::sys.NtReadVirtualMemory(
        process, reinterpret_cast<PVOID>(address), out, size, &got);
    return st >= 0 && got == size;
}

bool wait_worker(SharedBlock* local, uint32_t timeout_ms) {
    const LONG64 start = local->heartbeat;
    for (uint32_t waited = 0; waited < timeout_ms; waited += 10) {
        if (local->state == 1 && local->heartbeat > start)
            return true;
        Sleep(10);
    }
    return local->state == 1 && local->heartbeat > start;
}

bool create_shared_section(HANDLE process, HANDLE& out_section,
                           SharedBlock*& out_local, uint64_t& out_remote,
                           std::string& error) {
    HANDLE section = nullptr;
    LARGE_INTEGER max_size{};
    max_size.QuadPart = kShareSize;
    NTSTATUS st = sc::sys.NtCreateSection(
        &section,
        SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY,
        nullptr, &max_size, PAGE_READWRITE, SEC_COMMIT, nullptr);
    if (st < 0) {
        error = "NtCreateSection failed " + status_hex(st);
        return false;
    }

    PVOID local = nullptr;
    SIZE_T view_size = kShareSize;
    st = sc::sys.NtMapViewOfSection(
        section, reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)),
        &local, 0, 0, nullptr, &view_size, 1 /* ViewShare */, 0, PAGE_READWRITE);
    if (st < 0 || !local) {
        error = "NtMapViewOfSection(local) failed " + status_hex(st);
        sc::sys.NtClose(section);
        return false;
    }

    PVOID remote = nullptr;
    view_size = kShareSize;
    st = sc::sys.NtMapViewOfSection(
        section, process, &remote, 0, 0, nullptr, &view_size,
        1 /* ViewShare */, 0, PAGE_READWRITE);
    if (st < 0 || !remote) {
        error = "NtMapViewOfSection(target) failed " + status_hex(st);
        sc::sys.NtUnmapViewOfSection(
            reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)), local);
        sc::sys.NtClose(section);
        return false;
    }

    std::memset(local, 0, kShareSize);
    out_section = section;
    out_local = reinterpret_cast<SharedBlock*>(local);
    out_remote = reinterpret_cast<uint64_t>(remote);
    return true;
}

bool find_cave_in_module(HANDLE process, const ModuleInfo& mod,
                         const std::vector<uint8_t>& payload,
                         uint64_t& out_addr) {
    uint64_t text_addr = 0;
    uint32_t vsize = 0;
    if (!GetTextSection(process, mod.base, mod.size, text_addr, vsize))
        return false;

    const uint64_t aligned_start = (static_cast<uint64_t>(vsize) + 0xF) & ~0xFULL;
    const uint64_t section_end = (static_cast<uint64_t>(vsize) + 0xFFF) & ~0xFFFULL;
    if (section_end <= aligned_start) return false;
    const uint32_t cave_len = static_cast<uint32_t>(section_end - aligned_start);
    if (cave_len < payload.size()) return false;

    std::vector<uint8_t> buf(cave_len);
    if (!read_mem(process, text_addr + aligned_start, buf.data(), buf.size())) {
        // Some images have the last page not readable as a whole; try the
        // part that is guaranteed to contain our payload.
        uint32_t smaller = static_cast<uint32_t>((payload.size() + 0xFFF) & ~0xFFFULL);
        if (smaller > cave_len) smaller = cave_len;
        buf.resize(smaller);
        if (!read_mem(process, text_addr + aligned_start, buf.data(), buf.size()))
            return false;
    }

    // Find an aligned run of unused padding (0x00 / 0xCC) long enough for
    // the payload. The tail of .text after VirtualSize is mapped zero-filled
    // and never executed by normal module code.
    size_t run_start = 0;
    size_t run_len = 0;
    for (size_t i = 0; i < buf.size(); ++i) {
        const bool free_byte = (buf[i] == 0x00 || buf[i] == 0xCC || buf[i] == 0x90);
        if (free_byte) {
            if (run_len == 0) run_start = i;
            ++run_len;
            if (run_len >= payload.size()) {
                size_t aligned = (run_start + 0xF) & ~static_cast<size_t>(0xF);
                if (aligned + payload.size() <= i + 1) {
                    out_addr = text_addr + aligned_start + aligned;
                    return true;
                }
            }
        } else {
            run_len = 0;
        }
    }
    return false;
}

std::wstring basename_lower(const std::wstring& s) {
    return LowerWide(s);
}

bool is_blacklisted_module(const std::wstring& lower_name, size_t index) {
    if (index == 0) return true; // main executable
    static const wchar_t* const blocked[] = {
        L"ntdll.dll", L"kernel32.dll", L"kernelbase.dll", L"kernel.appcore.dll",
        L"win32u.dll", L"user32.dll", L"gdi32.dll", L"gdi32full.dll",
        L"ucrtbase.dll", L"msvcrt.dll", L"vcruntime", L"api-ms-",
        L"unityplayer.dll", L"mono-", L"gameassembly.dll", L"coreclr.dll",
        L"clrjit.dll", L"wow64", L"wowarmhw", L"d3dcompiler",
        L"nvoglv", L"nvwgf2um", L"amdxx", L"atio", L"igx", L"nvapi",
        L"combase.dll", L"rpcrt4.dll", L"ole32.dll", L"sechost.dll",
        L"advapi32.dll", L"d3d12.dll", L"d3d12core.dll", L"dxcore.dll",
    };
    if (lower_name.size() >= 4 && lower_name.substr(lower_name.size() - 4) == L".exe")
        return true;
    for (const wchar_t* b : blocked) {
        if (lower_name.rfind(b, 0) == 0) return true;
    }
    return false;
}

bool find_stomp_cave(HANDLE process, const std::vector<uint8_t>& payload,
                     const std::wstring& force_module, bool allow_early_core,
                     std::string& out_module, uint64_t& out_addr) {
    std::vector<ModuleInfo> mods;
    if (!GetModules(process, mods) || mods.empty()) {
        mods.clear();
        if (!allow_early_core) return false;
        // A CREATE_SUSPENDED process has not populated PEB->Ldr yet, but the
        // loader/core system images are mapped at the same addresses as in
        // this process (KnownDLLs / session ASLR). Build a minimal module
        // list from our own core modules for the early-bird phase.
        std::vector<std::wstring> names;
        if (!force_module.empty()) names.push_back(LowerWide(force_module));
        for (const wchar_t* n : {L"kernelbase.dll", L"kernel32.dll"}) {
            if (std::find(names.begin(), names.end(), n) == names.end())
                names.push_back(n);
        }
        for (const auto& n : names) {
            HMODULE h = GetModuleHandleW(n.c_str());
            if (!h) continue;
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(h);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) continue;
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(
                reinterpret_cast<uint8_t*>(h) + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) continue;
            ModuleInfo m;
            m.base = reinterpret_cast<uint64_t>(h);
            m.size = nt->OptionalHeader.SizeOfImage;
            m.base_name = n;
            mods.push_back(std::move(m));
        }
        if (mods.empty()) return false;
    }

    static const wchar_t* const preferred[] = {
        L"wininet.dll", L"urlmon.dll", L"propsys.dll", L"winhttp.dll",
        L"windowscodecs.dll", L"bcrypt.dll", L"crypt32.dll", L"winmm.dll",
        L"winmmbase.dll", L"msacm32.dll", L"dwrite.dll", L"d3d11.dll",
        L"dxgi.dll", L"mfplat.dll", L"mfreadwrite.dll", L"wintypes.dll",
        L"avrt.dll", L"winspool.drv", L"wlanapi.dll", L"wtsapi32.dll",
        L"usp10.dll", L"mswsock.dll", L"dnsapi.dll", L"schannel.dll",
        L"ncrypt.dll", L"ncryptsslp.dll", L"msvfw32.dll", L"msdmo.dll",
        L"d3d9.dll", L"dxva2.dll", L"opengl32.dll", L"glu32.dll",
    };

    std::vector<const ModuleInfo*> order;
    auto push = [&](const ModuleInfo* m) {
        if (std::find(order.begin(), order.end(), m) == order.end())
            order.push_back(m);
    };

    if (!force_module.empty()) {
        const std::wstring want = LowerWide(force_module);
        for (const auto& m : mods) {
            if (LowerWide(m.base_name) == want)
                push(&m);
        }
        if (order.empty()) return false;
    } else {
        for (const wchar_t* w : preferred) {
            for (const auto& m : mods) {
                if (LowerWide(m.base_name) == w)
                    push(&m);
            }
        }
        if (allow_early_core) {
            // At CREATE_SUSPENDED only the loader's core images are mapped.
            // Their tail padding is unused; prefer kernelbase (larger cave)
            // over kernel32. This mirrors FufuLauncher's early-bird timing
            // while keeping our payload in a signed image instead of a
            // private RX allocation.
            for (const wchar_t* w : {L"kernelbase.dll", L"kernel32.dll"}) {
                for (const auto& m : mods) {
                    if (LowerWide(m.base_name) == w)
                        push(&m);
                }
            }
        }
        for (size_t i = 1; i < mods.size(); ++i) {
            if (!is_blacklisted_module(basename_lower(mods[i].base_name), i))
                push(&mods[i]);
        }
    }

    for (const ModuleInfo* m : order) {
        uint64_t addr = 0;
        if (find_cave_in_module(process, *m, payload, addr)) {
            out_module = NarrowAscii(m->base_name);
            out_addr = addr;
            return true;
        }
    }
    return false;
}

bool write_code(HANDLE process, uint64_t address, bool image_backed,
                const std::vector<uint8_t>& data, std::string& error) {
    SIZE_T written = 0;
    NTSTATUS st = 0;

    if (image_backed) {
        PVOID base = reinterpret_cast<PVOID>(address);
        SIZE_T size = data.size();
        ULONG old_protect = 0;
        // Avoid RWX: first try RW on the module's tail page, write and then
        // restore RX. On images that refuse RW, use RWX only for the copy.
        st = sc::sys.NtProtectVirtualMemory(process, &base, &size, PAGE_READWRITE, &old_protect);
        if (st < 0) {
            base = reinterpret_cast<PVOID>(address);
            size = data.size();
            st = sc::sys.NtProtectVirtualMemory(process, &base, &size, PAGE_EXECUTE_READWRITE, &old_protect);
        }
        if (st < 0) {
            error = "NtProtectVirtualMemory(RW) failed " + status_hex(st);
            return false;
        }
        st = sc::sys.NtWriteVirtualMemory(
            process, reinterpret_cast<PVOID>(address), data.data(), data.size(), &written);
        ULONG ignored = 0;
        PVOID restore_base = reinterpret_cast<PVOID>(address);
        SIZE_T restore_size = data.size();
        NTSTATUS rst = sc::sys.NtProtectVirtualMemory(
            process, &restore_base, &restore_size, PAGE_EXECUTE_READ, &ignored);
        if (st < 0 || written != data.size() || rst < 0) {
            error = "write code cave failed " + status_hex(st) + " written=" + std::to_string(written);
            return false;
        }
    } else {
        st = sc::sys.NtWriteVirtualMemory(
            process, reinterpret_cast<PVOID>(address), data.data(), data.size(), &written);
        if (st < 0 || written != data.size()) {
            error = "NtWriteVirtualMemory failed " + status_hex(st);
            return false;
        }
        PVOID base = reinterpret_cast<PVOID>(address);
        SIZE_T size = data.size();
        ULONG old_protect = 0;
        st = sc::sys.NtProtectVirtualMemory(process, &base, &size, PAGE_EXECUTE_READ, &old_protect);
        if (st < 0) {
            error = "NtProtectVirtualMemory(RX) failed " + status_hex(st);
            return false;
        }
    }

    sc::sys.NtFlushInstructionCache(process, reinterpret_cast<PVOID>(address), data.size());

    std::vector<uint8_t> check(data.size());
    if (!read_mem(process, address, check.data(), check.size()) ||
        std::memcmp(check.data(), data.data(), data.size()) != 0) {
        error = "payload readback mismatch";
        return false;
    }
    return true;
}

std::vector<DWORD> enumerate_threads(DWORD pid) {
    std::vector<DWORD> tids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return tids;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID)
                tids.push_back(te.th32ThreadID);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return tids;
}

bool try_hijack(HANDLE process, DWORD pid, SharedBlock* local,
                uint64_t remote_base, uint64_t code_addr,
                uint32_t bootstrap_offset, std::string& error) {
    const auto tids = enumerate_threads(pid);
    if (tids.empty()) {
        error = "no target threads found";
        return false;
    }
    const DWORD access = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                         THREAD_SET_CONTEXT | THREAD_QUERY_INFORMATION;

    // Prefer recently created threads (often worker threads) over the main
    // thread; any thread works because the original context is restored.
    for (auto it = tids.rbegin(); it != tids.rend(); ++it) {
        HANDLE thread = OpenThread(access, FALSE, *it);
        if (!thread) continue;
        NTSTATUS st = sc::sys.NtSuspendThread(thread, nullptr);
        if (st < 0) {
            CloseHandle(thread);
            continue;
        }

        CONTEXT original{};
        original.ContextFlags = CONTEXT_FULL;
        st = sc::sys.NtGetContextThread(thread, &original);
        if (st < 0 || !original.Rip) {
            sc::sys.NtResumeThread(thread, nullptr);
            CloseHandle(thread);
            continue;
        }

        local->saved_context = original;
        local->heartbeat = 0;
        local->state = 0;
        local->last_ntstatus = 0;
        local->thread_handle = 0;

        CONTEXT boot = original;
        boot.Rip = code_addr + bootstrap_offset;
        // Keep the bootstrap on the thread's real stack (aligned, with a
        // small scratch area). Putting RSP in the shared section can make
        // NtCreateThreadEx fail with STATUS_ACCESS_VIOLATION because that
        // range is outside the thread's stack limits.
        boot.Rsp = (original.Rsp - 0x100) & ~static_cast<DWORD64>(0xF);
        boot.Rcx = remote_base;

        st = sc::sys.NtSetContextThread(thread, &boot);
        if (st < 0) {
            sc::sys.NtResumeThread(thread, nullptr);
            CloseHandle(thread);
            continue;
        }
        st = sc::sys.NtResumeThread(thread, nullptr);
        CloseHandle(thread);
        if (st < 0) {
            error = "NtResumeThread failed " + status_hex(st);
            return false;
        }
        if (wait_worker(local, 2500))
            return true;
        error = "bootstrap did not produce worker heartbeat, NtCreateThreadEx=" +
                status_hex(static_cast<NTSTATUS>(local->last_ntstatus));
        return false;
    }
    error = "all target threads rejected hijack";
    return false;
}

bool create_worker_direct(HANDLE process, SharedBlock* local,
                          uint64_t remote_base,
                          uint64_t code_addr, uint32_t worker_offset,
                          std::string& error) {
    HANDLE thread = nullptr;
    NTSTATUS st = sc::sys.NtCreateThreadEx(
        &thread, THREAD_ALL_ACCESS, nullptr, process,
        reinterpret_cast<PVOID>(code_addr + worker_offset),
        reinterpret_cast<PVOID>(remote_base), 0, 0, 0, 0, nullptr);
    if (st < 0 || !thread) {
        error = "NtCreateThreadEx failed " + status_hex(st);
        return false;
    }
    sc::sys.NtClose(thread);
    if (!wait_worker(local, 2500)) {
        error = "worker did not report heartbeat";
        return false;
    }
    return true;
}

bool prepare_payload(uint64_t remote_base, std::vector<uint8_t>& payload, std::string& error) {
    payload.resize(payload_blob::kPlainSize);
    for (uint32_t i = 0; i < payload_blob::kPlainSize; ++i)
        payload[i] = payload_blob::kCipher[i] ^ payload_blob::kKey[i % payload_blob::kKeySize];

    if (payload_blob::kBootstrapOffset >= payload.size() ||
        payload_blob::kApcBootstrapOffset >= payload.size() ||
        payload_blob::kWorkerOffset >= payload.size()) {
        error = "invalid payload layout";
        return false;
    }
    // Patch every movabs rbx,<imm64> placeholder (opcode 48 BB + imm64) with
    // the address of the shared block in the target process.
    const uint32_t offs[3] = {
        payload_blob::kBootstrapOffset,
        payload_blob::kApcBootstrapOffset + 1, // push rbx; movabs rbx,<imm64>
        payload_blob::kWorkerOffset,
    };
    for (uint32_t off : offs) {
        if (off + 10 > payload.size() || payload[off] != 0x48 || payload[off + 1] != 0xBB) {
            error = "payload fixup placeholder missing";
            return false;
        }
        std::memcpy(payload.data() + off + 2, &remote_base, sizeof(remote_base));
    }
    return true;
}

void populate_shared_block(SharedBlock* local, DWORD pid, uint64_t fps_var,
                           uint64_t code_addr, const InjectOptions& opt, int mode) {
    local->target_fps = opt.initial_fps;
    local->applied_fps = 0;
    local->heartbeat = 0;
    local->state = 0;
    local->last_ntstatus = 0;
    local->game_fps_var = fps_var;
    local->delay_interval = -10000; // 1 ms in 100 ns units (NtDelayExecution)
    local->ssn_create_thread_ex = sc::sys.SsnNtCreateThreadEx;
    local->ssn_continue = sc::sys.SsnNtContinue;
    local->ssn_delay_execution = sc::sys.SsnNtDelayExecution;
    local->ssn_close = sc::sys.SsnNtClose;
    local->syscall_gadget = reinterpret_cast<uint64_t>(sc::sys.gadget);
    local->worker_addr = code_addr + payload_blob::kWorkerOffset;
    local->bootstrap_addr = code_addr + payload_blob::kBootstrapOffset;
    local->target_pid = pid;
    local->mode = mode;
}

void cleanup_shared(HANDLE process, HANDLE section, SharedBlock* local, uint64_t remote_base) {
    if (remote_base)
        sc::sys.NtUnmapViewOfSection(process, reinterpret_cast<PVOID>(remote_base));
    if (local)
        sc::sys.NtUnmapViewOfSection(
            reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)), local);
    if (section)
        sc::sys.NtClose(section);
}

bool locate_and_write_code(HANDLE process, const std::vector<uint8_t>& payload,
                           const InjectOptions& opt, bool early,
                           uint64_t& code_addr, bool& image_backed,
                           std::string& used_module, std::string& error) {
    code_addr = 0;
    image_backed = true;
    used_module.clear();
    if (!opt.force_private) {
        if (!find_stomp_cave(process, payload, opt.force_module, early,
                             used_module, code_addr)) {
            if (!opt.force_module.empty()) {
                error = "requested stomp module not usable: " + NarrowAscii(opt.force_module);
                return false;
            }
        }
    }
    if (!code_addr) {
        if (!opt.allow_private) {
            error = "no suitable module code cave";
            return false;
        }
        PVOID base = nullptr;
        SIZE_T size = (payload.size() + 0xFFF) & ~static_cast<SIZE_T>(0xFFF);
        NTSTATUS st = sc::sys.NtAllocateVirtualMemory(
            process, &base, 0, &size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (st < 0 || !base) {
            error = "NtAllocateVirtualMemory failed " + status_hex(st);
            return false;
        }
        code_addr = reinterpret_cast<uint64_t>(base);
        image_backed = false;
        used_module = "(private RX)";
    }
    if (!write_code(process, code_addr, image_backed, payload, error)) {
        if (!image_backed) {
            PVOID base = reinterpret_cast<PVOID>(code_addr);
            SIZE_T size = 0;
            sc::sys.NtFreeVirtualMemory(process, &base, &size, MEM_RELEASE);
        }
        return false;
    }
    return true;
}

} // namespace

std::wstring LowerWide(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::string NarrowAscii(const std::wstring& s) {
    std::string out;
    out.reserve(s.size());
    for (wchar_t c : s) out.push_back(c < 128 ? static_cast<char>(c) : '?');
    return out;
}

bool ReadRemote(HANDLE process, uint64_t address, void* out, size_t size) {
    return read_mem(process, address, out, size);
}

bool GetModules(HANDLE process, std::vector<ModuleInfo>& mods) {
    mods.clear();
    PROCESS_BASIC_INFORMATION pbi{};
    ULONG ret_len = 0;
    NTSTATUS st = sc::sys.NtQueryInformationProcess(
        process, 0 /* ProcessBasicInformation */, &pbi, sizeof(pbi), &ret_len);
    if (st < 0 || !pbi.PebBaseAddress) return false;

    const uint64_t peb = reinterpret_cast<uint64_t>(pbi.PebBaseAddress);
    uint64_t ldr = 0;
    if (!read_mem(process, peb + 0x18, &ldr, sizeof(ldr)) || !ldr) return false;
    const uint64_t list_head = ldr + 0x20; // InMemoryOrderModuleList
    uint64_t cur = 0;
    if (!read_mem(process, list_head, &cur, sizeof(cur)) || !cur) return false;

    for (int i = 0; i < 1024 && cur && cur != list_head; ++i) {
        uint8_t entry[0x100]{};
        if (!read_mem(process, cur - 0x10, entry, sizeof(entry))) break;
        const uint64_t base = *reinterpret_cast<uint64_t*>(entry + 0x30);
        const uint32_t image_size = *reinterpret_cast<uint32_t*>(entry + 0x40);
        const uint16_t full_len = *reinterpret_cast<uint16_t*>(entry + 0x48);
        const uint64_t full_buf = *reinterpret_cast<uint64_t*>(entry + 0x50);
        const uint16_t base_len = *reinterpret_cast<uint16_t*>(entry + 0x58);
        const uint64_t base_buf = *reinterpret_cast<uint64_t*>(entry + 0x60);

        std::wstring full_path, base_name;
        if (full_len && full_len < 0x1000 && full_buf) {
            full_path.resize(full_len / sizeof(wchar_t));
            read_mem(process, full_buf, full_path.data(), full_len);
        }
        if (base_len && base_len < 0x200 && base_buf) {
            base_name.resize(base_len / sizeof(wchar_t));
            read_mem(process, base_buf, base_name.data(), base_len);
        }
        if (base_name.empty() && !full_path.empty()) {
            const size_t p = full_path.find_last_of(L"\\/");
            base_name = (p == std::wstring::npos) ? full_path : full_path.substr(p + 1);
        }
        if (base && image_size) {
            ModuleInfo m;
            m.path = std::move(full_path);
            m.base_name = std::move(base_name);
            m.base = base;
            m.size = image_size;
            mods.push_back(std::move(m));
        }
        const uint64_t next = *reinterpret_cast<uint64_t*>(entry + 0x10);
        if (!next || next == cur) break;
        cur = next;
    }
    return !mods.empty();
}

bool GetMainImage(HANDLE process, uint64_t& base, uint32_t& size) {
    base = 0;
    size = 0;
    PROCESS_BASIC_INFORMATION pbi{};
    ULONG ret_len = 0;
    NTSTATUS st = sc::sys.NtQueryInformationProcess(
        process, 0 /* ProcessBasicInformation */, &pbi, sizeof(pbi), &ret_len);
    if (st < 0 || !pbi.PebBaseAddress) return false;
    const uint64_t peb = reinterpret_cast<uint64_t>(pbi.PebBaseAddress);
    uint64_t image_base = 0;
    if (!read_mem(process, peb + 0x10, &image_base, sizeof(image_base)) || !image_base)
        return false;
    uint8_t hdr[0x1000]{};
    if (!read_mem(process, image_base, hdr, sizeof(hdr))) return false;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hdr);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    if (dos->e_lfanew < 0 || static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > sizeof(hdr))
        return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(hdr + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    base = image_base;
    size = nt->OptionalHeader.SizeOfImage;
    return size != 0;
}

bool GetTextSection(HANDLE process, uint64_t base, uint32_t image_size,
                    uint64_t& text_addr, uint32_t& text_size) {
    const size_t header_size = std::min<size_t>(
        std::max<uint32_t>(image_size, 0x1000), 0x4000);
    std::vector<uint8_t> hdr(header_size);
    SIZE_T got = 0;
    NTSTATUS st = sc::sys.NtReadVirtualMemory(
        process, reinterpret_cast<PVOID>(base), hdr.data(), hdr.size(), &got);
    if (st < 0 || got < 0x40) return false;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hdr.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    if (dos->e_lfanew < 0 || static_cast<size_t>(dos->e_lfanew) + 0x108 > got) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(hdr.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (std::memcmp(sec->Name, ".text", 5) != 0) continue;
        text_addr = base + sec->VirtualAddress;
        text_size = sec->Misc.VirtualSize;
        if (!text_size) text_size = sec->SizeOfRawData;
        return text_size != 0;
    }
    return false;
}

bool Inject(HANDLE process, DWORD pid, uint64_t fps_var,
            const InjectOptions& opt, InjectResult& result, std::string& error) {
    if (!sc::sys.ready) {
        error = "syscall layer not initialized";
        return false;
    }
    if (!process || !fps_var) {
        error = "invalid process or FPS variable";
        return false;
    }

    HANDLE section = nullptr;
    SharedBlock* local = nullptr;
    uint64_t remote_base = 0;
    if (!create_shared_section(process, section, local, remote_base, error))
        return false;

    std::vector<uint8_t> payload;
    if (!prepare_payload(remote_base, payload, error)) {
        cleanup_shared(process, section, local, remote_base);
        return false;
    }
    uint64_t code_addr = 0;
    bool image_backed = true;
    std::string used_module;
    if (!locate_and_write_code(process, payload, opt, false, code_addr,
                               image_backed, used_module, error)) {
        cleanup_shared(process, section, local, remote_base);
        return false;
    }
    populate_shared_block(local, pid, fps_var, code_addr, opt,
                          opt.prefer_hijack ? 1 : 2);

    std::string first_error;
    bool worker_ok = false;
    std::string method;
    if (opt.prefer_hijack) {
        if (try_hijack(process, pid, local, remote_base, code_addr,
                       payload_blob::kBootstrapOffset, first_error)) {
            worker_ok = true;
            method = "thread-hijack";
        }
    }
    if (!worker_ok) {
        std::string direct_error;
        if (create_worker_direct(process, local, remote_base, code_addr,
                                 payload_blob::kWorkerOffset, direct_error)) {
            worker_ok = true;
            method = opt.prefer_hijack ? "thread-hijack-failed/NtCreateThreadEx"
                                       : "NtCreateThreadEx";
        } else {
            error = first_error.empty() ? direct_error
                                        : (first_error + "; direct: " + direct_error);
        }
    }
    if (!worker_ok) {
        cleanup_shared(process, section, local, remote_base);
        return false;
    }

    result.ok = true;
    result.private_code = !image_backed;
    result.method = method;
    result.module = used_module;
    result.section = section;
    result.local = local;
    result.remote_base = remote_base;
    result.code_addr = code_addr;
    result.worker_offset = payload_blob::kWorkerOffset;
    result.bootstrap_offset = payload_blob::kBootstrapOffset;
    result.payload_size = payload_blob::kPlainSize;
    return true;
}

bool InjectEarly(HANDLE process, DWORD pid, HANDLE main_thread, uint64_t fps_var,
                 const InjectOptions& opt, InjectResult& result, std::string& error) {
    if (!sc::sys.ready) {
        error = "syscall layer not initialized";
        return false;
    }
    if (!process || !main_thread || !fps_var) {
        error = "invalid process, main thread or FPS variable";
        return false;
    }

    HANDLE section = nullptr;
    SharedBlock* local = nullptr;
    uint64_t remote_base = 0;
    if (!create_shared_section(process, section, local, remote_base, error))
        return false;
    std::vector<uint8_t> payload;
    if (!prepare_payload(remote_base, payload, error)) {
        cleanup_shared(process, section, local, remote_base);
        return false;
    }
    uint64_t code_addr = 0;
    bool image_backed = true;
    std::string used_module;
    if (!locate_and_write_code(process, payload, opt, true, code_addr,
                               image_backed, used_module, error)) {
        cleanup_shared(process, section, local, remote_base);
        return false;
    }
    populate_shared_block(local, pid, fps_var, code_addr, opt, 3);

    NTSTATUS st = sc::sys.NtQueueApcThread(
        main_thread,
        reinterpret_cast<PVOID>(code_addr + payload_blob::kApcBootstrapOffset),
        reinterpret_cast<PVOID>(remote_base), nullptr, nullptr);
    if (st < 0) {
        error = "NtQueueApcThread failed " + status_hex(st);
        cleanup_shared(process, section, local, remote_base);
        if (!image_backed) {
            PVOID base = reinterpret_cast<PVOID>(code_addr);
            SIZE_T size = 0;
            sc::sys.NtFreeVirtualMemory(process, &base, &size, MEM_RELEASE);
        }
        return false;
    }

    result.ok = true;
    result.private_code = !image_backed;
    result.method = "early-apc";
    result.module = used_module;
    result.section = section;
    result.local = local;
    result.remote_base = remote_base;
    result.code_addr = code_addr;
    result.worker_offset = payload_blob::kWorkerOffset;
    result.bootstrap_offset = payload_blob::kBootstrapOffset;
    result.payload_size = payload_blob::kPlainSize;
    return true;
}

bool WaitForWorker(SharedBlock* local, uint32_t timeout_ms, std::string& error) {
    if (!local) {
        error = "no shared block";
        return false;
    }
    if (wait_worker(local, timeout_ms))
        return true;
    error = "worker did not report heartbeat within " + std::to_string(timeout_ms) +
            " ms, NtCreateThreadEx=" + status_hex(static_cast<NTSTATUS>(local->last_ntstatus));
    return false;
}

} // namespace stealth
