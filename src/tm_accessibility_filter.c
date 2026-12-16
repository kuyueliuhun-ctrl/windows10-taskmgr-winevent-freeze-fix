/* SPDX-License-Identifier: MIT */
/*
 * tm_accessibility_filter.dll
 *
 * Injected into taskmgr.exe. Patches the entry of win32u!NtUserNotifyWinEvent
 * with a 12-byte absolute jump to filter_notify(), and keeps the original
 * 24-byte syscall stub in executable memory as a trampoline for forwarding.
 *
 * filter_notify() drops Task Manager's accessibility notifications:
 *   EVENT_OBJECT_SHOW       (0x8002)
 *   EVENT_OBJECT_HIDE       (0x8003)
 *   EVENT_OBJECT_STATECHANGE (0x800A)
 * These are the per-element notifications emitted by DirectUI when the
 * Processes page is hidden or shown. Other events (focus, selection, name,
 * etc.) are forwarded to the original stub.
 *
 * Nothing is written to kernel memory, and no system file is modified. The
 * hook lives only in the injected taskmgr.exe process and disappears when
 * Task Manager exits.
 */
#include <windows.h>
#include <winnt.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>

static wchar_t g_log[MAX_PATH];

/* Signature of the Windows 10 x64 win32u syscall stub. */
typedef int (WINAPI *NtNotifyFn)(DWORD event, HWND hwnd, LONG idObject, LONG idChild);
static NtNotifyFn g_orig = NULL;

static void write_log(const char* fmt, ...) {
    char line[768];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 3) n = (int)sizeof(line) - 3;
    line[n++] = '\r'; line[n++] = '\n'; line[n] = 0;
    HANDLE h = CreateFileW(g_log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(h, line, (DWORD)n, &w, NULL);
        CloseHandle(h);
    }
}

/* Called with the exact calling convention and arguments of the syscall stub. */
static int WINAPI filter_notify(DWORD event, HWND hwnd, LONG idObject, LONG idChild) {
    if (event == 0x8002 || event == 0x8003 || event == 0x800A) {
        /* Pretend the notification was delivered to avoid surprising callers. */
        return 1;
    }
    return g_orig ? g_orig(event, hwnd, idObject, idChild) : 0;
}

static void install_hook(void) {
    HMODULE m = NULL;
    for (int i = 0; i < 200 && !(m = GetModuleHandleW(L"win32u.dll")); i++) Sleep(25);
    if (!m) { write_log("win32u.dll not loaded"); return; }

    unsigned char* tgt = (unsigned char*)GetProcAddress(m, "NtUserNotifyWinEvent");
    if (!tgt) { write_log("NtUserNotifyWinEvent export not found"); return; }

    /* Windows 10 x64 stub:
     *   4C 8B D1                mov r10, rcx
     *   B8 xx xx 00 00          mov eax, <syscall number>
     *   F6 04 25 08 03 FE 7F 01 test byte ptr [7FFE0308h], 1
     *   75 03                   jne short
     *   0F 05                   syscall
     *   C3                      ret
     *   CD 2E                   int 2Eh
     *   C3                      ret
     */
    if (!(tgt[0] == 0x4c && tgt[1] == 0x8b && tgt[2] == 0xd1 && tgt[3] == 0xb8 &&
          tgt[18] == 0x0f && tgt[19] == 0x05)) {
        write_log("unexpected syscall stub bytes: %02x %02x %02x %02x", tgt[0], tgt[1], tgt[2], tgt[3]);
        return;
    }

    void* tramp = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) { write_log("VirtualAlloc trampoline failed %lu", GetLastError()); return; }
    memcpy(tramp, tgt, 0x18);
    g_orig = (NtNotifyFn)tramp;

    DWORD old = 0;
    if (!VirtualProtect(tgt, 12, PAGE_EXECUTE_READWRITE, &old)) {
        write_log("VirtualProtect failed %lu", GetLastError());
        return;
    }

    /* 48 B8 <imm64> FF E0   mov rax, filter_notify; jmp rax */
    unsigned char patch[12] = {0x48, 0xB8};
    void* filt = (void*)&filter_notify;
    memcpy(patch + 2, &filt, sizeof(void*));
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    memcpy(tgt, patch, 12);
    FlushInstructionCache(GetCurrentProcess(), tgt, 12);

    DWORD dummy = 0;
    VirtualProtect(tgt, 12, old, &dummy);
    write_log("installed target=%p trampoline=%p syscallnum=0x%x",
              tgt, tramp, *(unsigned int*)((unsigned char*)tramp + 4));
}

static DWORD WINAPI init_thread(LPVOID unused) {
    (void)unused;
    install_hook();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        if (GetModuleFileNameW(hinst, g_log, MAX_PATH)) {
            wchar_t* slash = wcsrchr(g_log, L'\\');
            if (slash) wcscpy(slash + 1, L"tm_a11y_hook.log");
        }
        HANDLE t = CreateThread(NULL, 0, init_thread, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
