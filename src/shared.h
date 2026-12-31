#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>

// Layout shared between the injector (C++) and the position-independent
// payload (payload.S). The block is mapped through one anonymous pagefile
// section into both processes.
namespace stealth {

constexpr uint32_t kShareSize = 0x1000;

struct SharedBlock {
    volatile LONG target_fps;              // 0x000  desired FPS (injector writes)
    volatile LONG applied_fps;             // 0x004  last value written into the game
    volatile LONG64 heartbeat;             // 0x008  incremented every worker iteration
    volatile LONG state;                   // 0x010  0=not running, 1=running
    volatile LONG last_ntstatus;           // 0x014  NtCreateThreadEx status from bootstrap
    volatile ULONG64 game_fps_var;         // 0x018  remote address of the game's FPS global
    volatile LONG64 delay_interval;        // 0x020  negative 100ns units for NtDelayExecution
    volatile ULONG ssn_create_thread_ex;   // 0x028
    volatile ULONG ssn_continue;           // 0x02c
    volatile ULONG ssn_delay_execution;    // 0x030
    volatile ULONG ssn_close;              // 0x034
    volatile ULONG64 syscall_gadget;       // 0x038  ntdll!syscall;ret
    volatile ULONG64 worker_addr;          // 0x040  remote address of payload_worker
    volatile ULONG64 bootstrap_addr;       // 0x048  remote address of payload_bootstrap
    volatile ULONG64 thread_handle;        // 0x050  bootstrap's temporary thread handle
    volatile ULONG target_pid;             // 0x058
    volatile ULONG mode;                   // 0x05c
    BYTE pad0[0x100 - 0x60];
    alignas(16) CONTEXT saved_context;     // 0x100  original context of the hijacked thread
    BYTE tail[kShareSize - 0x100 - sizeof(CONTEXT)];
};

static_assert(offsetof(SharedBlock, target_fps) == 0x000, "shared layout");
static_assert(offsetof(SharedBlock, heartbeat) == 0x008, "shared layout");
static_assert(offsetof(SharedBlock, game_fps_var) == 0x018, "shared layout");
static_assert(offsetof(SharedBlock, delay_interval) == 0x020, "shared layout");
static_assert(offsetof(SharedBlock, ssn_create_thread_ex) == 0x028, "shared layout");
static_assert(offsetof(SharedBlock, ssn_continue) == 0x02c, "shared layout");
static_assert(offsetof(SharedBlock, ssn_delay_execution) == 0x030, "shared layout");
static_assert(offsetof(SharedBlock, ssn_close) == 0x034, "shared layout");
static_assert(offsetof(SharedBlock, syscall_gadget) == 0x038, "shared layout");
static_assert(offsetof(SharedBlock, worker_addr) == 0x040, "shared layout");
static_assert(offsetof(SharedBlock, bootstrap_addr) == 0x048, "shared layout");
static_assert(offsetof(SharedBlock, thread_handle) == 0x050, "shared layout");
static_assert(offsetof(SharedBlock, saved_context) == 0x100, "shared layout");
static_assert(sizeof(SharedBlock) == kShareSize, "shared block must be one page");

} // namespace stealth
