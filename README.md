# Windows 10 Task Manager (WinEvent Freeze) Bug Fix

**English** | [中文](README.zh-CN.md)

A user-mode workaround for a reproducible desktop freeze when switching tabs while Task Manager is on its Processes page on Windows 10 22H2. The optional persistent installer keeps the fix active: install it once and the filter is reapplied automatically whenever Task Manager is reopened.

> **Unofficial, unsupported software.** This project is not affiliated with Microsoft. It changes code inside the Task Manager process at runtime. It is tested only on Windows 10 22H2 x64 build 19045.5854. It removes some accessibility notifications from Task Manager. Use at your own risk and read the Limitations section first.

## Download

[Latest release](https://github.com/kuyueliuhun-ctrl/windows10-taskmgr-winevent-freeze-fix/releases/latest)

Each release provides:

- **Install_TmNoA11y.cmd** (with `.ps1`) — one-time installer for persistent mode; requests administrator elevation
- **Uninstall_TmNoA11y.cmd** (with `.ps1`) — removes the persistent watcher, its scheduled task and its install directory
- **TmNoA11yWatch.exe** — resident per-user watcher used by persistent mode
- **tm_accessibility_filter.dll** — the filter injected into Task Manager
- **TmNoA11y.exe** — one-shot launcher and injector
- **Run_TmNoA11y.cmd** — double-click one-shot launcher
- **release ZIP** — the files above, both READMEs, the license and evidence notes
- **SHA256SUMS.txt**

Extract the ZIP into one folder. For persistent mode, double-click **Install_TmNoA11y.cmd** and accept the administrator prompt. For one-off use, run **Run_TmNoA11y.cmd** or **TmNoA11y.exe**.

## The bug

### Symptoms

On Windows 10 22H2 x64 (tested: build 19045.5854):

- Task Manager is open on the **Processes** tab.
- Clicking another tab (for example **Performance**) makes the Task Manager window unresponsive for several seconds. A fresh boot measured about 5 seconds; repeated switches took 11–14.5 seconds; a prior boot measured about 60 seconds.
- The mouse can stutter and other GUI threads, for example the taskbar, can temporarily miss window messages. Non-GUI processes keep running normally.
- Switching between **Details** and **Performance** is fast (~0.45 s). The huge slowdown is tied to showing or hiding the Processes page.
- Clicking **Processes** from another tab also triggers it, not only leaving Processes.

What was checked and is **not** the cause:

- "Group by type" was already unchecked on the test machine. Sorting by Name or CPU, and reversing the sort direction, made no difference.
- General CPU/GPU saturation, Task Manager refresh rate, or a display driver: the Task Manager UI thread is busy in kernel mode while overall CPU usage is low.
- The behavior is not a single slow 70,000-node list walk. See the next section.

### Reproduction

1. Open Task Manager on Windows 10 22H2 build 19045.5854.
2. Stay on the **Processes** tab until it is responsive.
3. Click **Performance**.
4. The window stops answering <code>WM_NULL</code> probes for roughly five seconds (longer after repeated switches). The measurement method is described in [docs/EVIDENCE.md](docs/EVIDENCE.md).

## Root cause

The hang is not caused by Task Manager's user-mode calculations. The Task Manager UI thread spins in the Windows kernel:

~~~
win32kfull!xxxWindowEvent
win32kfull!NtUserNotifyWinEvent
win32k!NtUserNotifyWinEvent
nt!KiSystemServiceCopyEnd
win32u!NtUserNotifyWinEvent
dui70!NotifyAccessibilityEvent
dui70!DirectUI::Element::OnPropertyChanged
...
dui70!DirectUI::Element::SetVisible / Browser::FireNavigate
Taskmgr!WdcMonitor::OnTabSwitch
...
Taskmgr!wWinMain
~~~

In more detail:

1. When the Processes page is hidden or shown, DirectUI sends one accessibility WinEvent per element/property change. A single Processes → Performance transition generated **8,735 to 9,142 calls** to <code>win32u!NtUserNotifyWinEvent</code> in two measured runs.
2. The calls are not retries or polling of one event: 4,378 different <code>idObject</code> values were observed, and 8,717 of 8,735 argument tuples were unique. About half of the calls were <code>EVENT_OBJECT_HIDE (0x8003)</code> and about half <code>EVENT_OBJECT_STATECHANGE (0x800A)</code>.
3. Every call enters <code>win32kfull!xxxWindowEvent</code>. That function starts by walking the entire global <code>win32kbase!gPendingNotifiesList</code>. The list contained **4 nodes when idle** and **70,713 nodes about 3.5 seconds after the click**.
4. The traversal loop (offsets on build 19045.5854) looks like this:

~~~
+0x6c2  mov  eax, dword ptr [rcx+38h]   ; flags
+0x6c5  test al, 2                      ; deferred notification?
+0x6c7  jne  cold_path                  ; never taken for the sampled nodes
+0x6cd  mov  rcx, qword ptr [rcx]        ; next node
+0x6d0  cmp  rcx, rdx                    ; reached the list head?
+0x6d3  je   done
+0x6d9  jmp  loop
~~~

<code>rdx</code> is loaded from the import slot for <code>gPendingNotifiesList</code>. The loop's flag bit was clear on all 70,713 nodes in the captured dump, so the loop never entered its per-node processing branch. It simply walked the whole list once per WinEvent call. There was no cycle, no corrupted sentinel, and no separate background polling thread was observed.

A single pass over 70,713 nodes is fast (milliseconds). The cost comes from repeating that pass on every notification while the list grows: roughly 8,700 calls times an average of tens of thousands of nodes is about **3×10^8 node visits**, which matches the 4–6 second kernel spin. This is a quadratic (O(N²)) interaction between DirectUI's event storm and the win32k pending-notify list scan.

On average, the dump contained about 8 pending nodes per notification call (for HIDE: 28,670 nodes / 4,159 calls ≈ 6.9). That multiplier probably represents one pending record per matching WinEvent hook/receiver, but it was not verified further. The UI thread enters <code>NtUserNotifyWinEvent</code> while holding <code>EnterSharedCrit</code>; that is consistent with other GUI threads being affected, although we did not capture lock-wait stacks.

The full measurements, stack samples, list counts and method notes are in [docs/EVIDENCE.md](docs/EVIDENCE.md).

## The fix

**tm_accessibility_filter.dll** is injected into the Task Manager process. It replaces the first 12 bytes of <code>win32u!NtUserNotifyWinEvent</code> with an absolute jump to a filter function, and keeps the original 24-byte syscall stub in executable memory so that other events can still be forwarded.

The filter drops only:

| Event | Value | Meaning |
|---|---:|---|
| <code>EVENT_OBJECT_SHOW</code> | 0x8002 | accessibility show |
| <code>EVENT_OBJECT_HIDE</code> | 0x8003 | accessibility hide |
| <code>EVENT_OBJECT_STATECHANGE</code> | 0x800A | accessibility state change |

All other events — focus, selection, name changes, and so on — are forwarded to the original syscall stub.

This removes the ~9,450 kernel entries that were generating the pending-notify storm, so the pending list stays small and each remaining notification is cheap. It is a Task Manager-side workaround, not a fix for the underlying win32k/DirectUI interaction.

### Measured results

| Scenario | Time until Task Manager responds |
|---|---:|
| Without the patch: Processes → Performance | 4.98–6.34 s (one earlier boot: ~60 s) |
| Without the patch: Performance → Processes | 6.34 s first time, 11.6–14.5 s after repeats |
| Without the patch: Processes → Details | 7.40 s |
| Without the patch: Details ↔ Performance | 0.446–0.455 s |
| Frida prototype: drop all WinEvent calls | 0.464 s |
| Frida prototype: drop the three events only | 0.458 s |
| Native DLL in an existing Task Manager: Perf → Proc / Proc → Perf | 0.451 s / 0.476 s |
| Launcher starts a fresh Task Manager: Proc → Perf / Perf → Proc | 0.459 s / 0.456 s |

Page changes were confirmed with OCR screenshots, not just by click timestamps.

### Installation and use

#### Persistent mode — install once, reopen Task Manager freely

1. Extract the full release ZIP into one folder.
2. Double-click **Install_TmNoA11y.cmd** and accept the administrator prompt. It copies the needed files to `C:\Program Files\TmNoA11y`, registers a per-user Task Scheduler logon task named **TmNoA11yWatcher** with the highest run level, and starts it immediately. The task runs only for the user who ran the installer.
3. Open, close and reopen Task Manager normally (Ctrl+Shift+Esc, the taskbar, `taskmgr.exe`, and so on). No launcher is needed after reopening: the watcher notices each new Task Manager window, checks that the process image is `%SystemRoot%\System32\taskmgr.exe` in its own session, then injects the filter from `C:\Program Files\TmNoA11y`. Running the installer again is safe and replaces the files and task.
4. Logs are in the install directory: `tm_a11y_watch.log` (watcher detections and injections) and `tm_a11y_hook.log` (DLL hook result). The watcher exits when the user logs off; the logon task starts it again after signing in.
5. Keep the extracted release folder: to remove persistent mode, run **Uninstall_TmNoA11y.cmd** from it (see [Uninstall](#uninstall)); if you deleted the ZIP folder, download the release again.

The installer requires administrator rights because Task Manager runs elevated. In an idle test the watcher used no measurable CPU time (0 ms over a 10 s sample) and about 4.2 MB working set; see [docs/EVIDENCE.md](docs/EVIDENCE.md#8-persistent-watcher) for the close/reopen test.

#### One-off mode — no background process

1. With the ZIP extracted, run **Run_TmNoA11y.cmd** or **TmNoA11y.exe**.
   - If Task Manager is already open, the launcher injects the filter into that instance.
   - If Task Manager is not open, it starts Task Manager and injects the filter.
2. Use Task Manager normally. Switching between Processes and other tabs should now be fast.
3. Closing Task Manager unloads the DLL and removes the hook. Run the launcher again after reopening Task Manager; use persistent mode if you do not want to repeat that.
4. If injection fails with an access error, run the launcher as administrator. A log file named <code>tm_a11y_hook.log</code> is written next to the DLL and reports whether the hook was installed.

### Limitations

- **Accessibility:** Task Manager no longer emits SHOW, HIDE or STATECHANGE events. FOCUS, SELECTION and NAMECHANGE are still emitted. If you rely on a screen reader or an accessibility client that needs those events from Task Manager, do not use this fix.
- This is not a kernel or system-wide fix. It only affects Task Manager. Another application could still trigger the same win32k behavior.
- The hook checks the win32u syscall stub before patching. It works on the tested build 19045.5854. Windows updates may change the stub; in that case the DLL refuses to patch and logs the reason. Rebuild or open an issue with the log.
- **Persistence is a watcher, not a permanent in-process hook.** The hook exists only inside a Task Manager process. **TmNoA11yWatcher** injects it again when Task Manager is reopened. If the watcher is stopped, newly opened Task Manager instances are not hooked until it is started again (for example by signing in again or re-running the installer).
- **Persistent mode adds a scheduled task.** **Install_TmNoA11y.cmd** writes files to `C:\Program Files\TmNoA11y` and creates one per-user Task Scheduler logon task, **TmNoA11yWatcher**, which runs with highest privileges. It installs no Windows service, creates no Startup-folder shortcut or Run-key entry and makes no network request. The only persistent additions are that directory and the scheduled task. The one-off launcher creates neither. See [Uninstall](#uninstall) to reverse it.
- The binaries are unsigned. Antivirus and SmartScreen may warn about any DLL that is injected into a system process. Build from source if you prefer. Neither mode makes network requests.
- Inject while Task Manager is idle. Installing the hook patches a live function; injecting during an active tab switch was not tested. Persistent mode injects as soon as it sees a new Task Manager window.
- Only Windows 10 x64 is supported. It was not tested on Windows 11, ARM64, or 32-bit Windows.

### Uninstall

- **Persistent mode:** from the extracted release folder, run **Uninstall_TmNoA11y.cmd** and accept the administrator prompt. If Task Manager is open, the uninstaller closes it first (releasing the loaded DLL and removing the in-memory hook), then stops and unregisters **TmNoA11yWatcher**, stops the watcher process and removes `C:\Program Files\TmNoA11y` (including its logs). Reopening Task Manager afterwards no longer auto-injects.
- **One-off mode:** close Task Manager to unload the hook, then delete the extracted folder. No system files, registry keys, services or startup entries were changed.

### Build from source

Requirements: Windows 10 x64 and MinGW-w64 GCC available in <code>PATH</code> (tested with GCC 16.2.0).

~~~
git clone https://github.com/kuyueliuhun-ctrl/windows10-taskmgr-winevent-freeze-fix.git
cd windows10-taskmgr-winevent-freeze-fix
powershell -ExecutionPolicy Bypass -File .\build.ps1
~~~

Alternatively run <code>build.bat</code>. Outputs are written to <code>dist\</code>. The source is in <code>src/</code>. The build also copies the installer/uninstaller scripts and LICENSE into <code>dist\</code>, so you can run <code>dist\Install_TmNoA11y.cmd</code> to test the installed layout. The executables load the DLL from their own directory, so keep the built files together.

## Alternatives if you do not want to run this patch

1. **Use the Details tab instead of Processes (verified workaround).** Details and Performance switch in about 0.45 seconds on the test system. Set Task Manager's default tab to Details via Options → Set default tab → Details, restart Task Manager, and do not click the Processes tab. Clicking Processes still triggers the freeze. Some Tasks Manager features are only available on the Processes page.
2. **Use another process manager.** Process Explorer (Sysinternals) or System Informer do not use Task Manager's DirectUI Processes page and are expected to avoid the issue. This project did not test them for this report.
3. **Use an official Microsoft fix if one becomes available.** We are not aware of a verified official fix or Windows update that specifically resolves this interaction for build 19045.5854. Keep Windows updated, but do not assume an update fixes it.
4. **Not useful for this bug (tested):** changing "Group by type" on the test system (it was already off), sorting by Name or CPU, or reversing the sort direction. Do not spend time there.

## Evidence notes

A short, chronological write-up of how the investigation unfolded — including the wrong turns and the questions that changed our mind — is in [docs/INVESTIGATION_LOG.md](docs/INVESTIGATION_LOG.md).

A shareable Chinese article based on this investigation is in [docs/ARTICLE.zh-CN.md](docs/ARTICLE.zh-CN.md).

Method summary: ETW CPU sampling with stack walking, a native live kernel dump inspected while the UI thread was spinning, and user-mode Frida call counting against <code>win32u!NtUserNotifyWinEvent</code>. The exact per-call node multiplier is still unconfirmed; see [docs/EVIDENCE.md](docs/EVIDENCE.md) for numbers, open questions and the original offsets.

## License

MIT. See [LICENSE](LICENSE).

This is an independent, unofficial project. Microsoft, Windows, and Task Manager are trademarks of Microsoft Corporation. No affiliation or endorsement is implied.

## Contributors

- **kuyueliuhun-ctrl** — project author and maintainer.
- **[DeepSeek Harness (dsh)](https://github.com/deepseek-ai/deepseek-harness)** — AI coding agent used for investigation, experiments, implementation and documentation.

[![](https://img.shields.io/badge/powered_by-dsh-4D6BFE?style=flat-square&logo=deepseek&logoColor=white)](https://github.com/deepseek-ai/deepseek-harness)
