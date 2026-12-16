# Evidence and measurement notes

This document summarizes the measurements behind the README. All numbers below were collected from one Windows 10 22H2 x64 test machine (build **19045.5854**, 16 logical processors, 32 GB RAM). Offsets are relative to function starts and apply to that build; addresses themselves change between boots due to ASLR.

For a short chronological narrative of the investigation, see [INVESTIGATION_LOG.md](INVESTIGATION_LOG.md) (English) and [INVESTIGATION_LOG.zh-CN.md](INVESTIGATION_LOG.zh-CN.md) (Chinese).

## 1. Methods

- **ETW stack sampling**: xperf capture with process/thread, loader, profile, context-switch and dispatcher events, plus stack walking of sampled IPs. Exported with stack data and analyzed with WPA/xperf tooling and Python scripts.
- **Kernel memory at the moment of the stall**: a native live kernel dump was taken while the Task Manager UI thread was stuck in the kernel, then inspected with WinDbg/kd. The dump was used only for read-only analysis.
- **User-mode call counting**: Frida attached to taskmgr.exe and hooked <code>win32u!NtUserNotifyWinEvent</code>. Each call was counted with its four arguments.
- **Prototype hooks**: Frida replaced or filtered the same API first; the results guided the native DLL.
- **Page verification**: screenshots of the Task Manager window were OCRed before and after each tab click, so a fast return could not be mistaken for a click that failed to switch pages.

## 2. Stack evidence

The Task Manager UI thread was sampled while it was unresponsive. A one-second window in the middle of a stall had 915 samples for that thread:

| Leaf category | Samples |
|---|---:|
| inside <code>xxxWindowEvent</code>, at the list-walk instructions | 790 |
| other instructions inside <code>xxxWindowEvent</code> (mostly node creation) | 16 |
| other kernel code (WinEvent delivery, queue/allocation, <code>NtUserNotifyWinEvent</code> etc.) | 105 |
| user mode (<code>dui70</code>, <code>duser</code>, etc.) | 20 |

The UI thread stack at the dump point:

~~~
win32kfull!xxxWindowEvent+0x6c5
win32kfull!NtUserNotifyWinEvent+0x60
win32k!NtUserNotifyWinEvent+0x16
nt!KiSystemServiceCopyEnd+0x25
win32u!NtUserNotifyWinEvent
dui70!...
Taskmgr!wWinMain
~~~

A second, earlier capture (88.86 s trace on a previous boot) showed 4,558 of 4,766 samples (95.6%) in the same small loop, and that stall lasted about 60 seconds before the system eventually recovered. After a reboot the same loop caused a ~5 s stall, then up to ~14.5 s after repeated switches.

## 3. Pending-notify list at the stall

The global list <code>win32kbase!gPendingNotifiesList</code> was read from a native live dump:

| State | List length |
|---|---:|
| idle, before the switch | 4 |
| about 3.5 s after clicking Performance | **70,713** |

At the 70,713-node snapshot:

- all nodes had the deferred-notification flag (bit 1 of the DWORD at <code>node+0x38</code>) clear;
- 28,670 nodes had event id 0x8003 (EVENT_OBJECT_HIDE);
- 70,513 nodes had owner TID 0x2d30 (the Task Manager UI thread);
- 70,031 nodes had the DirectUI HWND field (observed at <code>node+0x20</code>) equal to 0x10482;
- the list was a valid doubly-linked list; walking it reached the head again. There was no cycle.

The walk in <code>xxxWindowEvent</code> on this build:

~~~
+0x6c2  mov  eax, dword ptr [rcx+38h]
+0x6c5  test al, 2
+0x6c7  jne  +0x11a0ef          ; per-node processing path
+0x6cd  mov  rcx, qword ptr [rcx]
+0x6d0  cmp  rcx, rdx           ; rdx = &gPendingNotifiesList
+0x6d3  je   +0x431             ; leave the walk
+0x6d9  jmp  +0x6c2
~~~

The entry check at +0x40f loads the current thread id and starts the walk only if the list is non-empty. Each NtUserNotifyWinEvent call reaches this walk; the ~8,700 calls during one switch therefore scanned a growing list. A rough estimate is 8,700 calls × tens of thousands of nodes ≈ 3×10^8 node visits, consistent with the 4–6 s spin.

The nodes are created by <code>CreateNotify</code>, called once per event processing path and inserted at the tail of the list. The dump showed ~8 list nodes per user-mode notification call on average (HIDE: 28,670 nodes / 4,159 calls ≈ 6.9). A plausible explanation is one pending record per matching WinEvent receiver/hook, but this was not confirmed. The UI thread holds <code>EnterSharedCrit</code> while calling <code>xxxWindowEvent</code>; other GUI threads were observed to miss probes during the stall, but lock-wait stacks were not captured.

## 4. Frida call counts

Two runs with <code>win32u!NtUserNotifyWinEvent</code> hooked:

| Metric | Run 1 | Run 2 |
|---|---:|---:|
| Total calls | 9,142 | 8,735 |
| SHOW (0x8002) | 345 | 214 |
| HIDE (0x8003) | 4,294 | 4,159 |
| STATECHANGE (0x800A) | 4,452 | 4,322 |
| NAMECHANGE (0x800C) | not counted | 30 |
| FOCUS (0x8005) | not counted | 3 |
| SELECTION (0x8006) | not counted | 1 |
| unique idObject values | not counted | 4,378 |
| unique (hwnd,event,idObject,idChild) tuples | not counted | 8,717 |

- The HWND was 0x10482 (Task Manager's DirectUI child) and idChild was 0 for the sampled calls.
- Repeated tuples were rare: the most frequent tuple in run 2 occurred three times.
- This rules out a retry/polling loop on one event. The calls are per-element accessibility notifications from DirectUI.

## 5. Hook experiments and native results

| Variant | Result |
|---|---:|
| No patch: Processes → Performance | 4.98–6.34 s |
| No patch: Details ↔ Performance | 0.446–0.455 s |
| Frida: replace NtUserNotifyWinEvent with a no-op returning 1 | 0.464 s |
| Frida: drop only SHOW/HIDE/STATECHANGE, forward the rest | 0.458 s (9,453 dropped / 47 forwarded of 9,500) |
| Native DLL injected into a running Task Manager | 0.451 s (Perf → Proc), 0.476 s (Proc → Perf) |
| Launcher starts Task Manager and injects | 0.459 s (Proc → Perf), 0.456 s (Perf → Proc) |

All page changes in the timing tests were verified by OCR, for example "CPU / AMD Ryzen 9 7940HS / memory / disks" on the Performance page versus the process list with "名称" and PID values on the Processes page.

The native DLL logs <code>installed target=... trampoline=... syscallnum=0x102d</code> on the tested build. The NtUserNotifyWinEvent syscall stub read:

~~~
4C 8B D1
B8 2D 10 00 00
F6 04 25 08 03 FE 7F 01
75 03
0F 05
C3
CD 2E
C3
~~~

The filter checks the stub pattern before patching; an unknown stub causes it to skip installation and write a reason to <code>tm_a11y_hook.log</code> next to the DLL.

## 6. Open questions

- The exact reason for ~8 pending nodes per notification call (probably per matching WinEvent hook/receiver). The dump's node records contain pointers whose pool/tag identity was not established before kernel-dump tooling became unreliable on the test machine.
- In the first Frida no-op run the counter saw 1,277 calls, while the selective run saw 9,500. Page state, queued accessibility work, or the small number of forwarded events in the selective run may explain the difference; it was not narrowed down.
- No verified official Microsoft fix for this specific build was identified. A Windows update may or may not change the behavior.

## 7. Raw data and reproducibility

The timing logs, Frida JSON results and screenshots are not part of this repository. The numbers above are transcribed from them. The measurement code used to generate the native fix is in <code>src/</code>; the test method is described above. Kernel addresses and offsets are build-specific. The DLL verifies the expected syscall stub at install time rather than assuming it.
