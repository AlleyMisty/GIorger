#pragma once
#include <windows.h>
#include <cstdint>

// Runtime-resolved NTDLL syscall layer.
//
// Every sensitive operation in the stealth injector goes through a small
// per-process stub:
//
//     4C 8B D1                 mov r10, rcx
//     B8 <ssn>                 mov eax, <service number>
//     FF 25 00 00 00 00        jmp qword ptr [rip+0]
//     <ntdll!syscall;ret>      ; indirect jump into NTDLL
//
// The SSNs are recovered from the live NTDLL export table (with a
// neighbour-inference fallback for hooked stubs). No syscall numbers are
// hard-coded to a Windows build.
namespace sc {

using NtClose_t = NTSTATUS(NTAPI*)(HANDLE);
using NtQueryInformationProcess_t = NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
using NtReadVirtualMemory_t = NTSTATUS(NTAPI*)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
using NtWriteVirtualMemory_t = NTSTATUS(NTAPI*)(HANDLE, PVOID, const VOID*, SIZE_T, PSIZE_T);
using NtProtectVirtualMemory_t = NTSTATUS(NTAPI*)(HANDLE, PVOID*, PSIZE_T, ULONG, PULONG);
using NtAllocateVirtualMemory_t = NTSTATUS(NTAPI*)(HANDLE, PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG);
using NtFreeVirtualMemory_t = NTSTATUS(NTAPI*)(HANDLE, PVOID*, PSIZE_T, ULONG);
using NtCreateSection_t = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, PVOID, PLARGE_INTEGER, ULONG, ULONG, HANDLE);
using NtMapViewOfSection_t = NTSTATUS(NTAPI*)(HANDLE, HANDLE, PVOID*, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, ULONG);
using NtUnmapViewOfSection_t = NTSTATUS(NTAPI*)(HANDLE, PVOID);
using NtSuspendThread_t = NTSTATUS(NTAPI*)(HANDLE, PULONG);
using NtResumeThread_t = NTSTATUS(NTAPI*)(HANDLE, PULONG);
using NtGetContextThread_t = NTSTATUS(NTAPI*)(HANDLE, PCONTEXT);
using NtSetContextThread_t = NTSTATUS(NTAPI*)(HANDLE, PCONTEXT);
using NtCreateThreadEx_t = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, PVOID, HANDLE, PVOID, PVOID, ULONG, SIZE_T, SIZE_T, SIZE_T, PVOID);
using NtQueueApcThread_t = NTSTATUS(NTAPI*)(HANDLE, PVOID, PVOID, PVOID, PVOID);
using NtFlushInstructionCache_t = NTSTATUS(NTAPI*)(HANDLE, PVOID, SIZE_T);

struct Sys {
    bool ready = false;
    uint8_t* ntdll = nullptr;
    uint8_t* gadget = nullptr;
    uint8_t* stubMem = nullptr;
    size_t stubNext = 0;

    NtClose_t NtClose = nullptr;
    NtQueryInformationProcess_t NtQueryInformationProcess = nullptr;
    NtReadVirtualMemory_t NtReadVirtualMemory = nullptr;
    NtWriteVirtualMemory_t NtWriteVirtualMemory = nullptr;
    NtProtectVirtualMemory_t NtProtectVirtualMemory = nullptr;
    NtAllocateVirtualMemory_t NtAllocateVirtualMemory = nullptr;
    NtFreeVirtualMemory_t NtFreeVirtualMemory = nullptr;
    NtCreateSection_t NtCreateSection = nullptr;
    NtMapViewOfSection_t NtMapViewOfSection = nullptr;
    NtUnmapViewOfSection_t NtUnmapViewOfSection = nullptr;
    NtSuspendThread_t NtSuspendThread = nullptr;
    NtResumeThread_t NtResumeThread = nullptr;
    NtGetContextThread_t NtGetContextThread = nullptr;
    NtSetContextThread_t NtSetContextThread = nullptr;
    NtCreateThreadEx_t NtCreateThreadEx = nullptr;
    NtQueueApcThread_t NtQueueApcThread = nullptr;
    NtFlushInstructionCache_t NtFlushInstructionCache = nullptr;

    uint32_t SsnNtClose = 0;
    uint32_t SsnNtContinue = 0;
    uint32_t SsnNtDelayExecution = 0;
    uint32_t SsnNtCreateThreadEx = 0;

    // Resolve SSNs from the live ntdll image, allocate the stub page and
    // populate the typed pointers. Safe to call once per process.
    bool Init();

    // Resolve an SSN (optionally returning the clean syscall;ret gadget).
    uint32_t Ssn(const char* name, uint8_t** outGadget = nullptr);

    void* Stub(const char* name, uint32_t* outSsn = nullptr);

private:
    uint32_t ssn_from_rva(uint32_t targetRva, uint8_t** outGadget);
};

extern Sys sys;

} // namespace sc
