# How we found it — a short investigation log

This is a simple, chronological account of the investigation: what made us suspicious, what we tried, and what surprised us. Times are local to the test machine (UTC+8). Detailed numbers and methods are in [EVIDENCE.md](EVIDENCE.md).

## 2026-12-15

### 1. First trace — is Task Manager just slow?

- **Symptom:** Task Manager was open on the Processes tab. Clicking another tab froze the Task Manager window for many seconds, and the whole desktop felt sluggish. Non-GUI work was unaffected.
- **First guess:** DirectUI in Task Manager was doing too much user-mode work (for example, because the process list is large, or because of sorting/rendering).
- **Action:** Captured an ETW CPU-sampling trace with stack walking, clicked the Performance tab during the capture, and exported the stacks.
- **Surprise:** About 95.6% of the samples for the Task Manager UI thread during a five-second window were inside one small loop in **win32kfull!xxxWindowEvent**, not in user mode. The stack looked like Taskmgr's tab switch → DirectUI accessibility notification → NtUserNotifyWinEvent.
- **New question:** why was a kernel list-walk loop running for seconds?

### 2. Reboot and narrow the trigger

- The machine was rebooted at about 22:13. The same click now caused a ~4 second freeze instead of tens of seconds. The trigger clearly survived the reboot; only its duration changed.
- An about-22:30 attempt with keyboard shortcuts did not reproduce a freeze, but it was not proven that the page had actually switched. We treated it as a weak clue only; all later timing tests used mouse clicks on the tabs.
- At about 22:45 a mouse click from Processes to Performance reproduced the stall (window unresponsive for 4.1 seconds).
- We tested easy suspects: sorting by Name, sorting by CPU, reversing the sort direction, and “Group by type” (it was already unchecked on this machine). None changed the result.
- Switching between **Details** and **Performance** took about 0.45 seconds. Only showing or hiding the **Processes** page caused the problem.
- **Suspicion:** hiding the Processes page makes DirectUI fire a very large number of per-element accessibility WinEvents.

### 3. Looking at the kernel list

- We installed debugger tools and took native live dumps. An idle dump had **4** nodes in <code>win32kbase!gPendingNotifiesList</code>.
- A dump taken about 3.5 seconds into a stall had **70,713** nodes.
- The list was a valid doubly-linked list and walked back to its head; it was not a cycle. Almost all nodes belonged to the Task Manager UI thread, and the flag checked by the loop's cleanup branch was clear on all of them.
- **Puzzle:** a single pass over 70,000 nodes should take milliseconds, not seconds. We started to suspect a polling loop, or a loop that was cleaning the list one node at a time.

## 2026-12-16

### 4. Counting the notifications

- We attached Frida to Task Manager and hooked <code>win32u!NtUserNotifyWinEvent</code>.
- One Processes → Performance switch made **8,735** calls (another run: 9,142).
- There were **4,378 distinct idObject values**, and 8,717 of 8,735 argument tuples were unique. Most calls were HIDE or STATECHANGE. The same DirectUI HWND was passed each time, with idChild 0.
- **Conclusion:** this was an event storm from hiding the page, not retries and not polling of a single event.
- Each call walked the whole pending list. The list grew while the calls were happening; roughly 8,700 calls times an average of tens of thousands of nodes is about 3×10^8 node visits, which accounts for the 4–6 seconds. That is the O(N²) part.
- The cleanup branch never ran (its flag was clear on every node), and no separate polling thread was seen. The 70,000-node figure was a red herring if considered alone; it was the repeated scans that hurt.

### 5. Testing the fix as a user-mode hook

- Replaced NtUserNotifyWinEvent with a no-op inside Task Manager using Frida: the same tab switch took **464 ms**.
- Dropped only SHOW, HIDE, and STATECHANGE, while forwarding focus/selection/name and other events: **458 ms**.
- Built a small native DLL and launcher: an inline hook on the win32u syscall stub, injected into Task Manager. Measured **451 ms / 476 ms** for the two directions; a fresh launch took **459 ms / 456 ms**.
- OCR of the Task Manager window before and after each click confirmed that the page had actually changed.

### 6. Side note

- During the investigation the test machine froze or bugchecked twice while the kernel-dump debugger (kd) was running: one was a 0x9F DRIVER_POWER_STATE_FAILURE. The behavior was not reproduced by the later user-mode tests. We stopped using kernel-dump analysis and did the rest of the work, including the final fix, entirely in user mode. This is not evidence for or against the Task Manager bug.

## What stayed open

- The observed average of ~8 pending nodes per notification call (for HIDE: 28,670 nodes / 4,159 calls ≈ 6.9) is probably one node per matching WinEvent hook or receiver, but that was not confirmed.
- We found no verified official fix from Microsoft for build 19045.5854.
- The Frida no-op run once counted only 1,277 calls, while the selective run saw 9,500. The difference (page state, queued accessibility work, or the small set of forwarded events) was not narrowed down.
