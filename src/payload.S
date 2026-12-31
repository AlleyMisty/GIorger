/*
 * Position-independent payload for the Genshin FPS unlocker stealth loader.
 *
 *   payload_bootstrap : executed on a temporarily hijacked game thread.
 *                       It creates one worker thread by issuing
 *                       NtCreateThreadEx through NTDLL's syscall;ret gadget,
 *                       closes the temporary handle and restores the
 *                       hijacked thread with NtContinue.
 *
 *   payload_apc_bootstrap : executed as a user-mode APC queued to the
 *                       suspended main thread (early-bird injection). It
 *                       creates the same worker and returns normally to the
 *                       loader's APC dispatcher.
 *
 *   payload_worker    : persistent worker. It reads the desired FPS from the
 *                       shared section and polls the game variable about
 *                       every millisecond; it only writes when the current
 *                       value differs (write-on-change), then sleeps with
 *                       NtDelayExecution.
 *
 * All state lives in the shared section; the payload has no imports, no
 * absolute relocations and never calls OpenProcess/ReadProcessMemory on the
 * injector.
 */
.intel_syntax noprefix
.equ SH_TARGET_FPS,           0x00
.equ SH_APPLIED_FPS,          0x04
.equ SH_HEARTBEAT,            0x08
.equ SH_STATE,                0x10
.equ SH_LAST_STATUS,          0x14
.equ SH_GAME_FPS_VAR,         0x18
.equ SH_DELAY_INTERVAL,       0x20
.equ SH_SSN_CREATE_THREAD_EX, 0x28
.equ SH_SSN_CONTINUE,         0x2c
.equ SH_SSN_DELAY_EXECUTION,  0x30
.equ SH_SSN_CLOSE,            0x34
.equ SH_SYSCALL_GADGET,       0x38
.equ SH_WORKER_ADDR,          0x40
.equ SH_BOOTSTRAP_ADDR,       0x48
.equ SH_THREAD_HANDLE,        0x50
.equ SH_SAVED_CONTEXT,        0x100

.text
.p2align 4
.global payload_bootstrap
.global payload_apc_bootstrap
.global payload_worker

payload_bootstrap:
    /*
     * The injector patches this movabs immediate with the remote address of
     * the shared block. Do not rely on RCX here: a thread resumed out of a
     * syscall may get RCX/R11 clobbered by the kernel's syscall return path.
     */
    mov     rbx, 0x1122334455667788
    sub     rsp, 0x60

    /* temp handle slot = 0 */
    mov     qword ptr [rbx + SH_THREAD_HANDLE], 0

    /* NtCreateThreadEx(&h, THREAD_ALL_ACCESS, NULL, -1, worker, shared, 0, 0,0,0,0) */
    lea     rcx, [rbx + SH_THREAD_HANDLE]
    mov     edx, 0x1FFFFF
    xor     r8d, r8d
    mov     r9, -1
    /* We jump straight to the syscall;ret gadget, so load R10 (arg1) ourselves. */
    mov     r10, rcx                 /* arg1 for direct syscall */
    mov     rax, qword ptr [rbx + SH_WORKER_ADDR]
    /* stack arguments relative to pre-call rsp: arg5 at +0x20 */
    mov     qword ptr [rsp + 0x20], rax
    mov     qword ptr [rsp + 0x28], rbx
    xor     eax, eax
    mov     qword ptr [rsp + 0x30], rax
    mov     qword ptr [rsp + 0x38], rax
    mov     qword ptr [rsp + 0x40], rax
    mov     qword ptr [rsp + 0x48], rax
    mov     qword ptr [rsp + 0x50], rax
    mov     eax, dword ptr [rbx + SH_SSN_CREATE_THREAD_EX]
    mov     r11, qword ptr [rbx + SH_SYSCALL_GADGET]
    call    r11
    mov     dword ptr [rbx + SH_LAST_STATUS], eax

    /* NtClose(h) if a handle was returned */
    mov     rcx, qword ptr [rbx + SH_THREAD_HANDLE]
    test    rcx, rcx
    jz      1f
    mov     r10, rcx                 /* arg1 for direct syscall */
    mov     eax, dword ptr [rbx + SH_SSN_CLOSE]
    mov     r11, qword ptr [rbx + SH_SYSCALL_GADGET]
    call    r11
1:
    /* NtContinue(&saved_context, FALSE) -> resume the hijacked thread */
    lea     rcx, [rbx + SH_SAVED_CONTEXT]
    xor     edx, edx
    mov     r10, rcx                 /* arg1 for direct syscall */
    mov     eax, dword ptr [rbx + SH_SSN_CONTINUE]
    mov     r11, qword ptr [rbx + SH_SYSCALL_GADGET]
    call    r11
    int3

.p2align 4
payload_apc_bootstrap:
    /*
     * User APC callback signature: RCX = parameter. We still use a patched
     * movabs so the callback is independent of register state. RBX is
     * non-volatile and must be preserved for the APC dispatcher.
     */
    push    rbx
    mov     rbx, 0x1122334455667788
    sub     rsp, 0x60

    mov     qword ptr [rbx + SH_THREAD_HANDLE], 0
    lea     rcx, [rbx + SH_THREAD_HANDLE]
    mov     edx, 0x1FFFFF
    xor     r8d, r8d
    mov     r9, -1
    mov     r10, rcx
    mov     rax, qword ptr [rbx + SH_WORKER_ADDR]
    mov     qword ptr [rsp + 0x20], rax
    mov     qword ptr [rsp + 0x28], rbx
    xor     eax, eax
    mov     qword ptr [rsp + 0x30], rax
    mov     qword ptr [rsp + 0x38], rax
    mov     qword ptr [rsp + 0x40], rax
    mov     qword ptr [rsp + 0x48], rax
    mov     qword ptr [rsp + 0x50], rax
    mov     eax, dword ptr [rbx + SH_SSN_CREATE_THREAD_EX]
    mov     r11, qword ptr [rbx + SH_SYSCALL_GADGET]
    call    r11
    mov     dword ptr [rbx + SH_LAST_STATUS], eax

    mov     rcx, qword ptr [rbx + SH_THREAD_HANDLE]
    test    rcx, rcx
    jz      4f
    mov     r10, rcx
    mov     eax, dword ptr [rbx + SH_SSN_CLOSE]
    mov     r11, qword ptr [rbx + SH_SYSCALL_GADGET]
    call    r11
4:
    add     rsp, 0x60
    pop     rbx
    xor     eax, eax
    ret

.p2align 4
payload_worker:
    /* patched movabs: shared block address */
    mov     rbx, 0x1122334455667788
    sub     rsp, 0x28
2:
    inc     qword ptr [rbx + SH_HEARTBEAT]
    mov     dword ptr [rbx + SH_STATE], 1

    mov     rax, qword ptr [rbx + SH_GAME_FPS_VAR]
    test    rax, rax
    jz      3f
    mov     edx, dword ptr [rbx + SH_TARGET_FPS]
    cmp     edx, 60
    jl      3f
    cmp     edx, 1000
    jg      3f

    /*
     * Write-on-change: the common case is that the game already holds the
     * desired limit, so avoid a redundant cross-process-visible store.
     */
    mov     ecx, dword ptr [rax]
    cmp     ecx, edx
    je      5f
    mov     dword ptr [rax], edx
5:
    mov     dword ptr [rbx + SH_APPLIED_FPS], edx

3:
    /* NtDelayExecution(FALSE, &delayInterval) through NTDLL gadget */
    xor     r10d, r10d
    lea     rdx, [rbx + SH_DELAY_INTERVAL]
    mov     eax, dword ptr [rbx + SH_SSN_DELAY_EXECUTION]
    mov     r11, qword ptr [rbx + SH_SYSCALL_GADGET]
    call    r11
    jmp     2b

.att_syntax prefix
