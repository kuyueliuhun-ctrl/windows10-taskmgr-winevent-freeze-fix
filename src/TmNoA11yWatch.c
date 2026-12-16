/* SPDX-License-Identifier: MIT */
/*
 * TmNoA11yWatch.exe
 *
 * Per-user watchdog started by the Task Scheduler logon task installed by
 * Install_TmNoA11y.ps1. It finds Task Manager's top-level window, reads its
 * PID, and injects tm_accessibility_filter.dll (from this exe's directory)
 * into each new Task Manager process.
 *
 * The watchdog runs at high integrity because Task Manager itself normally
 * runs elevated. It injects only into the process owning a window of class
 * TaskManagerWindow after checking that the process image is
 * %SystemDirectory%\taskmgr.exe and is in this watcher's session.
 *
 * Polling FindWindowW instead of enumerating every process keeps the idle
 * CPU cost negligible (about zero on the test machine).
 *
 * Exit codes: 0 already running; 1 startup error; 2 missing filter DLL.
 */
#include <windows.h>
#include <tlhelp32.h>
#include <stdarg.h>
#include <wchar.h>
#include <stdio.h>

#define POLL_MS 100

static wchar_t g_dllPath[MAX_PATH];
static wchar_t g_logPath[MAX_PATH];
static wchar_t g_taskmgrPath[MAX_PATH];
static DWORD g_sessionId;
static DWORD g_currentPid;
static unsigned g_attempts;
static ULONGLONG g_nextAttempt;
static BOOL g_injected;

static void log_line(const wchar_t *fmt, ...) {
    wchar_t msg[900];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, 900, fmt, ap);
    msg[899] = 0;
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[1200];
    _snwprintf(line, 1200, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [pid %lu] %ls\r\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds, GetCurrentProcessId(), msg);
    line[1199] = 0;

    char utf8[3600];
    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, (int)sizeof(utf8), NULL, NULL);
    if (n <= 1) return;
    HANDLE h = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, utf8, (DWORD)(n - 1), &written, NULL);
    CloseHandle(h);
}

static BOOL init_paths(void) {
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return FALSE;
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (!slash) return FALSE;
    *(slash + 1) = 0;
    if (wcslen(exe) + wcslen(L"tm_accessibility_filter.dll") + 1 > MAX_PATH) return FALSE;
    wcscpy(g_dllPath, exe);
    wcscat(g_dllPath, L"tm_accessibility_filter.dll");
    wcscpy(g_logPath, exe);
    wcscat(g_logPath, L"tm_a11y_watch.log");

    wchar_t sys[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;
    if (wcslen(sys) + wcslen(L"\\taskmgr.exe") + 1 > MAX_PATH) return FALSE;
    wcscpy(g_taskmgrPath, sys);
    wcscat(g_taskmgrPath, L"\\taskmgr.exe");
    return TRUE;
}

static BOOL is_filter_loaded(DWORD pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return FALSE;
    BOOL found = FALSE;
    MODULEENTRY32W me;
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, L"tm_accessibility_filter.dll") == 0) {
                found = TRUE;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

/* Returns TRUE when LoadLibraryW completed in the target with a non-zero module handle. */
static BOOL inject_into(DWORD pid, unsigned *stage, DWORD *error) {
    *stage = 0;
    *error = 0;
    HANDLE hp = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_LIMITED_INFORMATION |
                            PROCESS_VM_OPERATION | PROCESS_VM_WRITE,
                            FALSE, pid);
    if (!hp) { *stage = 1; *error = GetLastError(); return FALSE; }

    wchar_t actual[MAX_PATH];
    DWORD actualLen = MAX_PATH;
    if (!QueryFullProcessImageNameW(hp, 0, actual, &actualLen)) {
        *stage = 2; *error = GetLastError();
        CloseHandle(hp); return FALSE;
    }
    if (_wcsicmp(actual, g_taskmgrPath) != 0) {
        *stage = 2; *error = ERROR_INVALID_DATA;
        CloseHandle(hp); return FALSE;
    }

    size_t bytes = (wcslen(g_dllPath) + 1) * sizeof(wchar_t);
    LPVOID mem = VirtualAllocEx(hp, NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { *stage = 3; *error = GetLastError(); CloseHandle(hp); return FALSE; }

    if (!WriteProcessMemory(hp, mem, g_dllPath, bytes, NULL)) {
        *stage = 4; *error = GetLastError();
        VirtualFreeEx(hp, mem, 0, MEM_RELEASE);
        CloseHandle(hp); return FALSE;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    LPTHREAD_START_ROUTINE pLoad =
        (LPTHREAD_START_ROUTINE)GetProcAddress(k32, "LoadLibraryW");
    if (!pLoad) {
        *stage = 5; *error = GetLastError();
        VirtualFreeEx(hp, mem, 0, MEM_RELEASE);
        CloseHandle(hp); return FALSE;
    }
    HANDLE th = CreateRemoteThread(hp, NULL, 0, pLoad, mem, 0, NULL);
    if (!th) {
        *stage = 5; *error = GetLastError();
        VirtualFreeEx(hp, mem, 0, MEM_RELEASE);
        CloseHandle(hp); return FALSE;
    }

    DWORD wait = WaitForSingleObject(th, 10000);
    if (wait == WAIT_TIMEOUT) {
        *stage = 6; *error = ERROR_TIMEOUT;
        CloseHandle(th); CloseHandle(hp); return FALSE;
    }
    DWORD exitCode = 0;
    GetExitCodeThread(th, &exitCode);
    CloseHandle(th);
    VirtualFreeEx(hp, mem, 0, MEM_RELEASE);
    CloseHandle(hp);
    if (!exitCode) { *stage = 7; *error = 0; return FALSE; }
    return TRUE;
}

static void watch_step(void) {
    HWND hwnd = FindWindowW(L"TaskManagerWindow", NULL);
    if (!hwnd) {
        if (g_currentPid) {
            if (g_injected) log_line(L"Task Manager pid=%lu closed", g_currentPid);
            g_currentPid = 0;
            g_injected = FALSE;
            g_attempts = 0;
            g_nextAttempt = 0;
        }
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return;
    DWORD sid = 0;
    if (ProcessIdToSessionId(pid, &sid) && sid != g_sessionId) return;

    if (pid != g_currentPid) {
        g_currentPid = pid;
        g_injected = FALSE;
        g_attempts = 0;
        g_nextAttempt = 0;
        log_line(L"Task Manager pid=%lu window found", pid);
    }
    if (g_injected) return;
    ULONGLONG now = GetTickCount64();
    if (now < g_nextAttempt) return;

    if (is_filter_loaded(pid)) {
        g_injected = TRUE;
        log_line(L"filter already loaded in Task Manager pid=%lu", pid);
        return;
    }

    unsigned stage = 0;
    DWORD error = 0;
    if (inject_into(pid, &stage, &error)) {
        g_injected = TRUE;
        log_line(L"injected filter into Task Manager pid=%lu", pid);
    } else {
        g_attempts++;
        log_line(L"injection failed pid=%lu attempt=%u stage=%u error=%lu",
                 pid, g_attempts, stage, error);
        if (g_attempts < 5) g_nextAttempt = now + (ULONGLONG)g_attempts * 500;
        else g_nextAttempt = now + 30000;
    }
}

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE hprev, LPWSTR cmd, int show) {
    (void)hinst; (void)hprev; (void)cmd; (void)show;
    if (!init_paths()) return 1;

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\TmNoA11yWatchSingleton");
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }
    if (GetFileAttributesW(g_dllPath) == INVALID_FILE_ATTRIBUTES) {
        log_line(L"missing filter DLL: %ls", g_dllPath);
        CloseHandle(mutex);
        return 2;
    }

    if (!ProcessIdToSessionId(GetCurrentProcessId(), &g_sessionId)) g_sessionId = 0xFFFFFFFF;
    log_line(L"watcher started (session=%lu, dll=%ls)", g_sessionId, g_dllPath);

    for (;;) {
        watch_step();
        Sleep(POLL_MS);
    }
    /* not reached */
}
