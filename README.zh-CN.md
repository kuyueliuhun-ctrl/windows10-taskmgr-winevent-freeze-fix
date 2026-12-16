# Windows 10 任务管理器（WinEvent 冻结）Bug 修复

[English](README.md) | **中文**

在 Windows 10 22H2 上，任务管理器停留在“进程”页时切换标签页会导致桌面卡顿数秒。本项目提供一个**用户态**绕过方案。可选的**常驻模式**安装一次后，每次重新打开任务管理器都会自动注入，不需要再手动运行启动器。

> **非官方、无支持保证。** 本项目与微软无关。它会在运行时修改任务管理器进程内的代码。仅在 Windows 10 22H2 x64 build 19045.5854 上测试过。它会让任务管理器不再发出部分辅助功能通知。使用风险自负，请先阅读“限制”。

## 下载

[最新 Release](https://github.com/kuyueliuhun-ctrl/windows10-taskmgr-winevent-freeze-fix/releases/latest)

每个 Release 包含：

- **Install_TmNoA11y.cmd**（及 `.ps1`）：常驻模式的一次性安装脚本；请求管理员权限
- **Uninstall_TmNoA11y.cmd**（及 `.ps1`）：移除常驻监视器、计划任务和安装目录
- **TmNoA11yWatch.exe**：常驻模式使用的当前用户监视器
- **tm_accessibility_filter.dll**：注入任务管理器的过滤器
- **TmNoA11y.exe**：一次性启动器/注入器
- **Run_TmNoA11y.cmd**：可双击的一次性入口
- **Release ZIP**：以上文件 + 中英文 README + 许可证 + 证据说明
- **SHA256SUMS.txt**

把 ZIP 解压到一个文件夹。常驻模式双击 **Install_TmNoA11y.cmd** 并接受 UAC 提权；一次性使用则运行 **Run_TmNoA11y.cmd** 或 **TmNoA11y.exe**。

## Bug 现象

### 症状

测试环境：Windows 10 22H2 x64（build 19045.5854）：

- 任务管理器打开并停留在 **“进程”** 标签页；
- 用鼠标点击另一个标签页（例如 **“性能”**）后，任务管理器窗口会数秒不响应。刚开机时约 **5 秒**；反复切换后可达 **11–14.5 秒**；更早一次开机期间曾观测到约 **60 秒**；
- 鼠标可能发涩，其他 GUI 线程（例如任务栏）在这段时间也会错过窗口消息；非 GUI 进程运行正常；
- 只在 **“详细信息”** 和 **“性能”** 之间切换时很快（约 **0.45 秒**）。异常只和显示或隐藏“进程”页绑定；
- 从别的标签页点击 **“进程”** 也会触发，不只是离开“进程”页时。

已检查并排除的因素：

- 测试机上“按类型分组”本来就没有勾选；按“名称”或“CPU”排序，以及切换升/降序，都没有改善；
- 不是通用的 CPU/GPU 饱和、任务管理器刷新频率或显卡驱动问题：只有一个任务管理器 UI 线程在内核态忙，系统整体 CPU 占用并不高；
- 不是单次遍历 7 万个节点太慢，原因见下一节。

### 复现步骤

1. 在 Windows 10 22H2 build 19045.5854 上打开任务管理器；
2. 在 **“进程”** 页等到界面恢复响应；
3. 点击 **“性能”**；
4. 任务管理器窗口会在约 5 秒内不响应 <code>WM_NULL</code> 探针（反复切换后更久）。测量方法见 [docs/EVIDENCE.md](docs/EVIDENCE.md)。

## 根因

卡顿不是任务管理器的用户态计算造成的。任务管理器 UI 线程在内核中自旋：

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

具体过程：

1. 显示或隐藏“进程”页时，DirectUI 会为每个元素/属性变化发送辅助功能 WinEvent。一次“进程 → 性能”切换在两轮测量中分别产生了 **8,735 次和 9,142 次**对 <code>win32u!NtUserNotifyWinEvent</code> 的调用；
2. 这些调用不是同一条事件的重试或轮询：共出现 **4,378 个不同的 <code>idObject</code>** 和 **8,717 / 8,735** 个不同的参数元组。大约一半是 <code>EVENT_OBJECT_HIDE (0x8003)</code>，一半是 <code>EVENT_OBJECT_STATECHANGE (0x800A)</code>；
3. 每次调用都会进入 <code>win32kfull!xxxWindowEvent</code>。该函数开头会遍历全局链表 <code>win32kbase!gPendingNotifiesList</code>。该链表空闲时只有 **4 个节点**，点击后约 3.5 秒达到 **70,713 个节点**；
4. 遍历循环（build 19045.5854 上的偏移）如下：

~~~
+0x6c2  mov  eax, dword ptr [rcx+38h]   ; flags
+0x6c5  test al, 2                      ; 是否为延迟通知？
+0x6c7  jne  cold_path                  ; 样本节点全部没有进入
+0x6cd  mov  rcx, qword ptr [rcx]        ; 下一个节点
+0x6d0  cmp  rcx, rdx                    ; 回到表头了吗？
+0x6d3  je   done
+0x6d9  jmp  loop
~~~

其中 <code>rdx</code> 来自 <code>gPendingNotifiesList</code> 的导入槽。转储中 70,713 个节点的这个标志位全部为 0，所以循环没有进入逐节点处理分支，只是每次 WinEvent 调用都完整走一遍链表。链表没有成环，没有损坏的哨兵节点，也没有观察到另一个后台轮询线程。

单次走 70,713 个节点只需要毫秒级时间。代价来自它被重复执行：列表不断增长，每次通知又完整扫一遍；大约 8,700 次调用乘以平均数万个节点，合计约 **3 亿次节点访问**，正好对应 4–6 秒的内核自旋。这是 DirectUI 的通知风暴和 win32k 待处理通知表遍历之间的平方级（O(N²)）开销。

转储里平均每次调用约对应 8 个待处理节点（HIDE 为 28,670 个节点 / 4,159 次调用 ≈ 6.9 个）。这个倍数很可能来自每个匹配的 WinEvent hook/接收者各生成一条记录，但尚未进一步证实。UI 线程在调用 <code>NtUserNotifyWinEvent</code> 期间持有 <code>EnterSharedCrit</code>，这和“其他 GUI 线程也被影响”一致，不过没有直接抓到锁等待栈。

完整测量、栈样本、链表计数和方法见 [docs/EVIDENCE.md](docs/EVIDENCE.md)。

## 修复方法

**tm_accessibility_filter.dll** 被注入任务管理器进程。它把 <code>win32u!NtUserNotifyWinEvent</code> 入口的前 12 字节替换成跳转到过滤函数的绝对跳转，并把原 24 字节的系统调用桩复制到可执行内存中，以便转发其他事件。

过滤器只丢弃：

| 事件 | 值 | 含义 |
|---|---:|---|
| <code>EVENT_OBJECT_SHOW</code> | 0x8002 | 辅助功能“显示” |
| <code>EVENT_OBJECT_HIDE</code> | 0x8003 | 辅助功能“隐藏” |
| <code>EVENT_OBJECT_STATECHANGE</code> | 0x800A | 辅助功能“状态变化” |

其他事件（焦点、选择、名称变化等）都转发给原系统调用桩。

这样就不再产生那约 9,450 次进入内核、会不断往待处理表里追加记录的调用；待处理表保持很小，剩下的事件开销也很低。这是任务管理器侧绕过，不是对 win32k/DirectUI 交互本身的修复。

### 实测结果

| 场景 | 任务管理器恢复响应所需时间 |
|---|---:|
| 未安装补丁：进程 → 性能 | 4.98–6.34 秒（更早一次开机约 60 秒） |
| 未安装补丁：性能 → 进程 | 首次 6.34 秒，重复后 11.6–14.5 秒 |
| 未安装补丁：进程 → 详细信息 | 7.40 秒 |
| 未安装补丁：详细信息 ↔ 性能 | 0.446–0.455 秒 |
| Frida 原型：丢弃所有 WinEvent 调用 | 0.464 秒 |
| Frida 原型：只丢弃上述三种事件 | 0.458 秒 |
| 原生 DLL，注入已有任务管理器：性能→进程 / 进程→性能 | 0.451 秒 / 0.476 秒 |
| 启动器新开任务管理器：进程→性能 / 性能→进程 | 0.459 秒 / 0.456 秒 |

页面切换均用 OCR 截图确认过，不只是看点击时间。

### 使用

#### 常驻模式：安装一次，之后随便重开任务管理器

1. 把完整 Release ZIP 解压到一个文件夹。
2. 双击 **Install_TmNoA11y.cmd** 并同意管理员权限提示。它会把所需文件复制到 `C:\Program Files\TmNoA11y`，注册当前用户的计划任务 **TmNoA11yWatcher**（登录时启动、最高权限），并立即启动监视器。该任务只对运行安装脚本的用户生效。
3. 用任意方式打开、关闭、再打开任务管理器（Ctrl+Shift+Esc、任务栏、`taskmgr.exe` 等）即可。重开后不用再运行启动器：监视器发现新的任务管理器窗口后，会确认它在当前会话、映像路径是 `%SystemRoot%\System32\taskmgr.exe`，然后从 `C:\Program Files\TmNoA11y` 注入过滤器。可以重复运行安装脚本，它会停止旧监视器并替换文件和计划任务。
4. 日志在安装目录里：`tm_a11y_watch.log`（监视器发现/注入记录）和 `tm_a11y_hook.log`（DLL Hook 安装结果）。注销后监视器随会话退出；下次登录时登录计划任务会自动再启动它。
5. 请保留解压出来的 Release 文件夹：要移除常驻模式，从该文件夹运行 **Uninstall_TmNoA11y.cmd**（见[卸载](#卸载)）；如果已经删掉解压目录，请重新下载 Release。

任务管理器本身是提权进程，所以安装脚本需要管理员权限。测试机上监视器空闲 10 秒期间 CPU 时间增量为 0，工作集约 4.2 MB；关闭→重新打开的实测见 [docs/EVIDENCE.md](docs/EVIDENCE.md#8-persistent-watcher)。

#### 一次性模式：不留下后台进程

1. 把 ZIP 解压到一个文件夹，运行 **Run_TmNoA11y.cmd** 或 **TmNoA11y.exe**：
   - 如果任务管理器已经打开，就注入当前实例；
   - 如果没有打开，就启动任务管理器再注入；
2. 正常使用任务管理器，进程页与其他标签页互切应当很快；
3. 关闭任务管理器会卸载 DLL 并移除 Hook；之后再次使用要重新运行启动器。不想每次重开都操作，请用上面的常驻模式；
4. 如果注入因权限失败，请用管理员身份运行启动器。DLL 同目录会生成 <code>tm_a11y_hook.log</code>，记录 Hook 是否安装成功。

### 限制

- **辅助功能：** 任务管理器不再发出 SHOW、HIDE、STATECHANGE 事件；FOCUS、SELECTION、NAMECHANGE 仍会发出。如果你依赖屏幕阅读器或需要这些任务管理器事件的辅助功能客户端，请不要使用本修复。
- 这不是内核级或系统级修复，只影响任务管理器；其他程序仍可能触发同样的 win32k 行为。
- 钩子安装前会检查 win32u 的系统调用桩。它在测试过的 build 19045.5854 上有效。Windows 更新可能改变桩；届时 DLL 会拒绝修改并把原因写入日志。可以重新编译，或带日志提交 issue。
- **常驻模式不是把 Hook 永久写进任务管理器。** Hook 只在任务管理器进程存活期间存在；**TmNoA11yWatcher** 会在任务管理器重新打开时再次注入。如果监视器被停止，新打开的任务管理器就不会被注入，直到它重新启动（例如下次登录或重新运行安装脚本）。
- **常驻模式会添加一个计划任务。** **Install_TmNoA11y.cmd** 会写入 `C:\Program Files\TmNoA11y`，并为当前用户创建一个最高权限的登录计划任务 **TmNoA11yWatcher**。它不安装 Windows 服务、不创建启动文件夹快捷方式或 Run 注册表项，也不联网。持久状态只有这个目录和计划任务；一次性启动器两者都不会创建。可按[卸载](#卸载)一节移除。
- 二进制未签名。杀毒软件或 SmartScreen 可能对注入系统进程的 DLL 报警。介意的话请从源码编译。两种模式都不联网。
- 请在任务管理器空闲时注入。安装 Hook 会修改一个正在使用的函数；在切换标签页过程中注入的情况没有测试。常驻模式在发现新的任务管理器窗口后立即注入。
- 仅支持 Windows 10 x64；未在 Windows 11、ARM64 或 32 位 Windows 上测试。

### 卸载

- **常驻模式：** 从解压出来的 Release 文件夹运行 **Uninstall_TmNoA11y.cmd** 并同意管理员权限提示。如果任务管理器开着，卸载脚本会先关闭它（释放已加载的 DLL、移除内存里的 Hook），然后停止并注销 **TmNoA11yWatcher**、停止监视器进程，并删除 `C:\Program Files\TmNoA11y`（包括日志）。之后再打开任务管理器就不会自动注入了。
- **一次性模式：** 关闭任务管理器即可移除 Hook，然后删除解压目录。不会修改系统文件、注册表、服务或启动项。

### 从源码构建

需要 Windows 10 x64 和 <code>PATH</code> 中的 MinGW-w64 GCC（测试使用 GCC 16.2.0）。

~~~
git clone https://github.com/kuyueliuhun-ctrl/windows10-taskmgr-winevent-freeze-fix.git
cd windows10-taskmgr-winevent-freeze-fix
powershell -ExecutionPolicy Bypass -File .\build.ps1
~~~

也可以运行 <code>build.bat</code>。输出在 <code>dist\</code>，源码在 <code>src/</code>。构建还会把安装/卸载脚本和 LICENSE 复制到 <code>dist\</code>，所以可以直接运行 <code>dist\Install_TmNoA11y.cmd</code> 测试安装布局。各可执行文件都从自身目录加载 DLL，所以构建产物需要放在一起。

## 不愿运行本补丁时的替代方案

1. **改用“详细信息”页，不要用“进程”页（已验证）。** 测试机上“详细信息”和“性能”之间切换约 0.45 秒。可以通过 选项 → 设置默认选项卡 → 详细信息 把默认页设为详细信息，重启任务管理器，之后不要点击“进程”标签。点击“进程”仍会触发卡顿，而且部分任务管理器功能只在“进程”页提供。
2. **使用其他进程管理工具。** Process Explorer（Sysinternals）或 System Informer 使用不同的界面，预计能避开这个问题；本报告没有对它们进行测试。
3. **等待/使用官方修复（如果有）。** 目前没有验证过能专门修复 build 19045.5854 上该交互问题的微软修复或 Windows 更新。保持系统更新是合理的，但不要默认某个更新已经修复它。
4. **对本问题无效的做法（已测试）：** 修改测试机上的“按类型分组”（本来就是关闭的）、按名称或 CPU 排序、切换升/降序。不要在这些地方浪费时间。

## 证据说明

这次调查的发现过程流水账（包括走过的弯路和怀疑的转折点）见 [docs/INVESTIGATION_LOG.zh-CN.md](docs/INVESTIGATION_LOG.zh-CN.md)。

根据本次调查整理、可用于分享的中文发布稿见 [docs/ARTICLE.zh-CN.md](docs/ARTICLE.zh-CN.md)。

方法概要：带调用栈的 ETW CPU 采样、在 UI 线程自旋时抓取的 native live kernel dump，以及针对 <code>win32u!NtUserNotifyWinEvent</code> 的用户态 Frida 调用计数。每次调用对应约 8 个链表节点这一倍数仍未最终证实；具体数字、未解问题和原始偏移见 [docs/EVIDENCE.md](docs/EVIDENCE.md)。

## 许可证

MIT，见 [LICENSE](LICENSE)。

本项目是独立非官方项目。Microsoft、Windows 和 Task Manager 是 Microsoft Corporation 的商标；本项目与微软没有关联，也未获其认可。

## 贡献者

- **kuyueliuhun-ctrl** — 项目作者与维护者。
- **[DeepSeek Harness（dsh）](https://github.com/deepseek-ai/deepseek-harness)** — 参与问题排查、实验、实现与文档编写的 AI 编程代理。

[![](https://img.shields.io/badge/powered_by-dsh-4D6BFE?style=flat-square&logo=deepseek&logoColor=white)](https://github.com/deepseek-ai/deepseek-harness)
