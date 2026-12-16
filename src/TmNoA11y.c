/* SPDX-License-Identifier: MIT */
/*
 * TmNoA11y.exe
 *
 * Finds an existing Task Manager window or starts taskmgr.exe, then injects
 * tm_accessibility_filter.dll from the same directory with LoadLibraryW.
 *
 * Exit codes:
 *   0  injected
 *   1  could not read own path
 *   2  tm_accessibility_filter.dll missing next to this exe
 *   3  CreateProcess(taskmgr.exe) failed
 *   4  Task Manager window was not found in time
 *   5  injection failed (stages 1..6:
 *       1 OpenProcess, 2 VirtualAllocEx, 3 WriteProcessMemory,
 *       4 CreateRemoteThread, 5 wait timeout, 6 LoadLibrary returned 0)
 */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

static DWORD FindTaskmgrPid(void) {
    HWND h = FindWindowW(L"TaskManagerWindow", NULL);
    if (!h) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    return pid;
}

static BOOL Inject(DWORD pid, const wchar_t* dllPath, DWORD* errStage) {
    HANDLE hp = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                            PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, pid);
    if (!hp) { *errStage = 1; return FALSE; }

    size_t bytes = (wcslen(dllPath) + 1) * sizeof(WCHAR);
    LPVOID mem = VirtualAllocEx(hp, NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { *errStage = 2; CloseHandle(hp); return FALSE; }

    if (!WriteProcessMemory(hp, mem, dllPath, bytes, NULL)) {
        *errStage = 3;
        CloseHandle(hp);
        return FALSE;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    LPTHREAD_START_ROUTINE pLoad = (LPTHREAD_START_ROUTINE)GetProcAddress(k32, "LoadLibraryW");
    HANDLE th = CreateRemoteThread(hp, NULL, 0, pLoad, mem, 0, NULL);
    if (!th) { *errStage = 4; CloseHandle(hp); return FALSE; }

    DWORD wait = WaitForSingleObject(th, 10000);
    DWORD exitCode = 0;
    if (wait == WAIT_TIMEOUT) {
        *errStage = 5;
        CloseHandle(th);
        CloseHandle(hp);
        return FALSE;
    }
    GetExitCodeThread(th, &exitCode);
    CloseHandle(th);
    CloseHandle(hp);
    if (!exitCode) { *errStage = 6; return FALSE; }
    return TRUE;
}

int wmain(void) {
    wchar_t dll[MAX_PATH];
    if (!GetModuleFileNameW(NULL, dll, MAX_PATH)) {
        wprintf(L"GetModuleFileName failed\n");
        return 1;
    }
    wchar_t* slash = wcsrchr(dll, L'\\');
    if (slash) wcscpy(slash + 1, L"tm_accessibility_filter.dll");
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) {
        wprintf(L"missing DLL: %ls\n", dll);
        return 2;
    }

    DWORD pid = FindTaskmgrPid();
    if (!pid) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        wcscat(sys, L"\\taskmgr.exe");
        STARTUPINFOW si;
        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi;
        ZeroMemory(&pi, sizeof(pi));
        if (!CreateProcessW(sys, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            wprintf(L"CreateProcess failed %lu\n", GetLastError());
            return 3;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        for (int i = 0; i < 150 && !(pid = FindTaskmgrPid()); i++) Sleep(100);
    }
    if (!pid) {
        wprintf(L"Task Manager window not found\n");
        return 4;
    }

    DWORD errStage = 0;
    if (!Inject(pid, dll, &errStage)) {
        wprintf(L"Inject failed stage=%lu error=%lu\n", errStage, GetLastError());
        return 5;
    }
    Sleep(800);
    wprintf(L"Injected into TaskManager PID %lu. Close Task Manager to remove the hook.\n", pid);
    return 0;
}
