# GIorger 1.3.1

基于 [xiaonian233/genshin-fps-unlock](https://github.com/xiaonian233/genshin-fps-unlock)（MIT）的独立分支，参考 FufuLauncher 系列插件（`FufuLauncher.UnlockerIsland`、`YuanShen-UnlockerLite`）的早期注入与功能 Hook 思路，提供**实时精确帧率调整、FOV 广角、渲染精度调整（默认 0.80）、大招强制锁视角/镜头屏蔽（EventCamera，默认不跳过）**，以及可选的幽境危战安全模式。

> 最新默认架构：启动器以 `CREATE_SUSPENDED` 创建游戏 → 通过 `NtQueueApcThread` 把 `LoadLibraryW` 排入游戏主线程 APC 队列 → 恢复线程，让 `GIorgerCore.dll` 在反作弊用户态初始化之前加载（与 Fufu 插件相同的 early-bird 时机）。Agent 内用 MinHook 安装 FPS getter 钳制、FOV、EventCamera Hook。

## 交付文件

| 文件 | 说明 |
| --- | --- |
| `dist/GIorger.exe` | 发布版启动器，x64 Windows GUI 子系统（无控制台），`requireAdministrator` 清单，内置图标与 1.3.1.0 版本信息 |
| `dist/GIorgerCore.dll` | 功能 Agent（默认模式必需）：FPS 写入、getter 钳制、FOV、渲染精度（UpdateInnerTarget）、EventCamera（大招镜头）Hook |
| `dist/GIorgerPanel.dll` + `include/unlockfps_panel.h` | 可嵌入其他工具箱/启动器的自定义控制面板 DLL 与 C/C++ 头文件（也支持 C# P/Invoke） |
| `build/GIorgerTest.exe` + `build/GIorgerCore.dll` | 无清单测试版，供非管理员 shell 跑 mock 测试 |
| `src/` | 全部源码（启动器、Agent、syscall 层、shellcode 载荷、MinHook） |
| `tests/run_tests.ps1` | 端到端自动测试 |
| `build.ps1` | 一键构建全部产物 |

**发布时 `GIorger.exe` 与 `GIorgerCore.dll` 必须放在同一目录**（Agent 缺失时默认模式会回退到仅 FPS 的 shellcode 注入并给出提示）。

## 内置控制面板（独立程序）

直接运行 `GIorger.exe` 即可，产品名 **GIorger**，署名 **Mistcascade**。控制面板已经编译在启动器内部，直接读写进程内状态，不需要额外的面板进程或外置程序。发布版使用 Windows GUI 子系统，不显示控制台黑框；面板为系统 DPI 感知的暗色简洁卡片页，提供帧率、视野、渲染精度、遥测钳制、镜头与后台开关；修改即时生效并自动保存到同目录 `fps_config.ini`。右上角 `×` 退出程序，F8 仅隐藏/显示面板。同步维护的命名管道接口（`STATUS` / `SETALL`）与测试版 CLI 仍可用于嵌入或自动化。

本次构建指纹：

- `dist/GIorger.exe`：496,640 字节，SHA-256 `2a6adb75486aabc0a4b69d1738830e4ffcefb0fc873b33ccae2abf2bfdb7ca79`
- `dist/GIorgerCore.dll`：592,539 字节，SHA-256 `a86ac9ee1e64fb72cae60f600ac712c9621984a54bec4ec20051c590fcbc6ec3`
- `dist/GIorgerPanel.dll`：640,405 字节，SHA-256 `1d13a6699a7fc55338835d1edbdd1e23fff3013432894e88981b159ccbc7fb10`
- `build/GIorgerTest.exe`：495,616 字节，SHA-256 `97a7263942cc19dcb55c1bbcdd136fbbfab92a113d6786803dc25661308e4652`

（MinHook/Agent 构建产物中的随机 payload 密钥/时间戳会影响重新构建后的哈希。）

## 功能

### 1. 帧率解锁

- 目标帧率范围 60–1000，支持任意整数（如 137、211、999）
- 热键：右 Ctrl + ↑/↓ = ±1 FPS；右 Ctrl + →/← = ±10 FPS；按住约 0.4 秒后连续调整；F9 在 60 与上次帧率间切换
- `--set N` 实时精确设置，`--get` 查询状态（命名管道 `\\.\pipe\GIorgerCtl`，测试版 CLI 可用）
- `--fps N` 覆盖本次启动的初始帧率
- Agent 模式：FPS 变量由特征码解析，约 10 ms 轮询、**只在游戏值不等于目标值时写入**（write-on-change），降低无意义写入次数
- `FpsClampMode`：对游戏帧率 getter 的返回值做钳制，削弱帧率相关遥测/异常 FPS 暴露
  - `0`：不钳制
  - `1`（默认）：大于 120 的返回值钳到 120（对应 FufuLite `FpsGetterClamp` 思路）
  - `2`：60/45/30 分档钳制（对应 FufuLauncher.UnlockerIsland `PreventDetectionPopup` 默认行为）
- `BackgroundFpsLimit=1`：游戏不在前台时把实际帧率压到 10（目标本就低于 10 时不抬高）

### 2. FOV 广角

- `FovEnabled=1` 启用；`Fov=30..179` 设置目标视场角
- 映射规则与 Fufu 插件一致：只有当游戏传入的 FOV 在 `(30, 目标值]` 区间内才顶到目标值；≤30（瞄准等）或高于目标值的参数原样透传
- `FovRecover=1`：检测到鼠标指针可见或游戏不在前台时不修改 FOV（缓存 16 ms），切出/呼出 UI 时自动回到游戏原生视角
- Hook 位置：`Camera.set_fieldOfView`（FufuLite 的 `CameraSetFieldOfView` 特征）

### 3. 大招强制锁视角/镜头移动屏蔽（EventCamera）

- `BurstCameraDisable=1`：Hook `EventCamera` 使其直接返回 `true`，跳过事件/大招动画对视角的强制接管（即“大招动画强制锁视角”）；配置关闭时调用原始函数
- CN 7.3.0 新特征：采用最新 FufuLauncher.UnlockerIsland 仓库 `Game73::EventCamera` 的 CN 表项（RVA `0x0CD8EA80`，入口 `41 57 41 56 56 57 55 53 48 83 EC 38 48 89 D7 48 89 CE 80 3D ? ? ? ?`），并保留旧 7.x 的 `DisableCameraMove` 特征回退。旧版 Fufu 压缩包里的 CN `EventCameraOffset` 为空、旧特征在 CN 7.3 不匹配，这是之前无效的原因
- 说明：该功能跳过的是大招动画的**强制镜头接管/锁视角**，不是删除整段角色大招动画；界面与本文都如实标注

### 4. 其他

- CLI 临时覆盖：`--fov N` / `--no-fov`、`--burst-camera on|off`、`--fps-clamp 0|1|2`、`--background-limit on|off`
- 配置保存：热键/管道修改 FPS 时写回 `fps_config.ini`，并保留 FOV/镜头/钳制等新字段
- `hide=1` 隐藏控制台；`hide=0` 显示控制台，也可直接输入数字回车设置 FPS

### 5. 渲染精度（默认 0.80）

- `RenderScaleEnabled=1`（默认）、`RenderScale=0.80`（默认）；范围 0.10–2.00，步进 0.05
- Hook 最新 Fufu `Game73::UpdateInnerTarget`（CN RVA `0x06F193A0` / OS `0x06F17430`，入口特征已与安装的 CN 7.3.0 `YuanShen.exe` 静态核对）
- 回调内按 Fufu 字段布局写入：`*(float*)(pThis+0x88)=scale`、`*(int64*)(pThis+0x94)=0`、`*(int64*)(pThis+0x9C)=0`；关闭开关时完全不写入，只调用原函数
- 通过命名控制页实时更新，滑块/数值输入后即时生效；`fps_config.ini` 自动保存 `RenderScaleEnabled` 与 `RenderScale`，下次启动自动恢复

## 新版可视化控制面板

默认 `Gui=1`，注入成功后会显示自定义 GDI 深色无边框面板（660×760，标题 `unlockfps stealth 控制面板`）：

- **帧率解锁卡片**：大号数值 + 滑块（60–1000）+ `−10 / −1 / +1 / +10` 步进按钮；点击数值可直接键盘输入数字后回车
- **视野 FOV 卡片**：大号角度值 + 滑块（30–179）+ “启用广角”开关 + “切出/UI 恢复”开关；数值可直接点击输入
- **渲染精度卡片**：大号倍率值（如 `0.80×`）+ 滑块（0.10–2.00，步进 0.05）+ “启用”开关；数值可直接点击输入
- **镜头与防检测卡片**：跳过锁视角大招镜头开关（默认关闭）、后台限帧开关、幽境危战安全模式开关、FPS getter 钳制三段按钮（关闭 / ≤120 / 60/45/30）
- **状态区**：`target / applied / heartbeat` 实时数值，以及 `FPS / GETTER / FOV / RENDER / BURST` Hook 徽章（绿色=已安装，灰色=未命中）
- **高 DPI 清晰度**：启动器与测试版清单均启用 PerMonitorV2；面板按系统 DPI 放大窗口与全部字体（并受工作区尺寸约束），不再被 Windows 位图拉伸，清晰度与系统一致
- **标题栏**：无边框设计，支持拖动、最小化、关闭隐藏；按 **F8** 重新显示，按 **F7** 切换安全模式
- **即时生效与记忆**：所有控件改动立即推送到运行中的 Agent，并在 ≤100 ms 内写入 `fps_config.ini`；鼠标滚轮可微调目标 FPS
- **无界面模式**：`--nogui` 或 INI `Gui=0` 可关闭面板（仅控制台/热键/管道）；自动化测试使用 `--nogui`

## 可移植/可嵌入版本

`dist/unlockfps_panel.dll` 与 `include/unlockfps_panel.h` 提供给其他工具箱/启动器集成：

```cpp
HMODULE mod = LoadLibraryW(L"unlockfps_panel.dll");
auto create = (decltype(&UfPanelCreate))GetProcAddress(mod, "UfPanelCreate");
HWND panel = create(hParent, 0, 0, 660, 760); // 创建为子窗口
```

- `UfPanelCreate(parent, x, y, width, height)`：父窗口非空时创建 `WS_CHILD` 面板；`parent == nullptr` 时创建独立无边框窗口
- `UfPanelDestroy(hwnd)` / `UfPanelRefresh(hwnd)`：销毁（嵌入时由宿主调用）/ 刷新
- 面板通过命名管道 `\\.\pipe\unlockfps_stealth_ctl` 与正在运行的 `unlockfps_stealth.exe` 通信，因此工具箱不需要链接 Agent 或复制核心逻辑
- 面板 DLL 已导出 `UfPanelCreate / UfPanelDestroy / UfPanelRefresh`，并实测可在宿主子窗口中创建与显示（`.NET`/C# 可按头文件里的 P/Invoke 示例直接调用）
- 新管道协议（纯 ASCII，方便任何语言集成）：
  - `GET` → `FPS target=.. applied=.. heartbeat=.. state=..`
  - `SET <fps>` → `OK <fps>`
  - `STATUS` → `STATUS target=.. applied=.. heartbeat=.. state=.. fov_enabled=.. fov_target=.. fov_recover=.. burst=.. clamp=.. bg=.. render_enabled=.. render_scale=.. guard=.. fps_var=.. getter=.. fov_hook=.. render_hook=.. burst_hook=.. mode=..`
  - `SETALL <fps> <fov_on> <fov> <fov_rec> <burst> <clamp> <bg> <render_on> <render> <guard>` → `OK`

> 可移植版不包含启动/注入本身：核心仍是 `unlockfps_stealth.exe`（如需在工具箱中自行启动游戏，可直接调用 EXE 或通过管道控制已运行实例）。面板 DLL 需要与正在运行的启动器处于同一桌面用户会话。

## 配置文件

首次运行行为与上游一致（无配置时等待手动启动游戏并记录路径）。`fps_config.ini` 与上游兼容，新增字段都有默认值：

```ini
[Setting]
Path=E:\...\YuanShen.exe
FPS=120
hide=1

FovEnabled=1
Fov=70
FovRecover=1
BurstCameraDisable=0
FpsClampMode=1
BackgroundFpsLimit=0
Gui=1
ChallengeGuard=0
RenderScaleEnabled=1
RenderScale=0.80
```

默认值：**FPS=120、FOV=70 且启用、FovRecover=1、BurstCameraDisable=0（不跳过锁视角大招）、RenderScale=0.80 且启用、FpsClampMode=1、BackgroundFpsLimit=0、ChallengeGuard=0、Gui=1**。

直接编辑 INI 中的 FOV / 大招镜头 / 钳制 / 后台限帧字段需要重启程序才会读取（CLI 可在启动时覆盖）；通过可视化控制面板或 F7 修改则实时生效，并由主循环写回 INI。FPS 目标值可通过热键、`--set` 或面板实时调整。

## 命令行

| 参数 | 说明 |
| --- | --- |
| `--fps N` | 本次运行的初始目标帧率 |
| `--set N` | 连接运行中的实例，实时设置帧率并退出 |
| `--get` | 查询 `target/applied/heartbeat/state` |
| `--inject=agent` | 默认：早期 APC 加载 `unlockfps_agent.dll`（FPS + getter 钳制 + FOV + 渲染精度 + EventCamera）；失败回退到仅 FPS 的 late hijack |
| `--inject=early` | 仅 FPS：早期 APC + shellcode（私有 RX；见下方说明） |
| `--inject=hijack` | 仅 FPS：恢复后线程劫持 + 已加载 DLL 代码洞（如 `bcrypt.dll`） |
| `--inject=thread` | 仅 FPS：注入器直接 `NtCreateThreadEx` |
| `--module=NAME` | 仅 FPS 的 hijack/thread 模式：强制指定代码洞模块 |
| `--private` / `--no-private` | 仅 FPS 的 shellcode 模式：强制/禁止私有 RX 回退 |
| `--fov N` / `--no-fov` | 覆盖 FOV 开关与目标值 |
| `--burst-camera on|off` | 覆盖大招镜头屏蔽 |
| `--fps-clamp 0|1|2` | 覆盖 getter 钳制模式 |
| `--background-limit on|off` | 覆盖后台限帧 |
| `--nogui` / `--gui` | 关闭/开启可视化控制面板（默认开启；也可用 INI 的 `Gui=0/1`） |
| `--challenge-guard on|off` | 幽境危战安全模式：实际 FPS ≤ 120 + getter 60/45/30 分档（F7 热切换，INI 字段 `ChallengeGuard`） |
| 其他参数 | 透传给游戏 |

## 对 FufuLauncher 源码的分析结论

分析材料：桌面压缩包 `FufuLauncher-1.7.3.0-and-plugin-sources.zip` 解出的三套源码（位于 `fufu-src-1.7.3/`）：

- `FufuLauncher-1.7.3.0-source`（C# WPF 启动器）
- `FufuLauncher.UnlockerIsland-Mapleawaa-source`（完整插件，AGPL-3.0）
- `YuanShen-UnlockerLite-Mapleawaa-source`（轻量 FPS+FOV 插件，MIT）

### 1. “成熟的防检测”主要是 early-bird 注入 + 游戏内 Hook + 遥测伪装

- **早期注入**：`FufuLauncher.UnlockerIsland/Launcher_2/Launcher_2.cpp` 用 `CreateProcessW(..., CREATE_SUSPENDED, ...)` 创建游戏，`VirtualAllocEx + WriteProcessMemory` 写入插件 DLL 路径，`QueueUserAPC((PAPCFUNC)LoadLibraryW, hThread, remoteMem)` 把加载 DLL 排到主线程 APC 队列，最后 `ResumeThread`。这样插件 DLL 在游戏入口点/用户态反作弊初始化之前进入进程；旧 `Launcher.cpp` 则是 `CreateRemoteThread` 版本。
- **进程内 MinHook**：插件本身是完整 DLL，加载后用 MinHook 对游戏函数做 inline hook（`Hooks::Init` 中 `HOOK_REL/HOOK_DIR`），不是外部改内存，也不是内核驱动；它仍需要写目标进程路径、APC/远程线程、修改游戏 `.text` 跳板，因此内核与完整性扫描依然可见。
- **帧率 getter 钳制（核心防检测点）**：
  - `UnlockerIsland/Config/Config.cpp`：`PreventDetectionPopup` 默认 `1`（对应 `enable_fps_clamp`）；`Core/Hooks.cpp` 的 `hk_GetFrameCount` 把返回的帧率/帧计数按 60/45/30 分档压回上限，避免超高帧暴露给游戏逻辑/弹窗检测。
  - `YuanShen-UnlockerLite/src/FpsUnlock/FpsUnlock.cpp`：`DetourGetTargetFrameRate` 在 `FpsGetterClamp` 开启时把 getter 返回值钳到 120；README 明确写着“用于削弱帧率相关遥测”。两者 Hook 的调用点签名一致（`E8 ? ? ? ? 85 C0 7E 0E E8 ? ? ? ? 0F 57 C0 F3 0F 2A C0 EB 08`），本程序用同一个模式解析 getter 目标。
- **后台限帧**：FufuLite `FpsBackgroundLimit` 默认 `1`，游戏不在前台把 FPS 压到 10，降低后台资源占用与异常行为。
- **FOV**：FufuLite `FovUnlock.cpp` Hook `Camera.set_fieldOfView`，只在 `(30, target]` 时顶到目标值，保留瞄准/过场的高值；用 16 ms 轮询光标与前台状态，用指数滤波在 UI 打开/切出时恢复原生 FOV。
- **大招强制锁视角/镜头**：FufuLauncher.UnlockerIsland `Config.cpp` 的 `DisableCameraMove` 映射到 `disable_event_camera_move`；`Visual.cpp` 的 `hk_EventCamera` 在开启时直接 `return true` 屏蔽事件相机接管。CN 7.3.0 的可用入口和特征来自最新 FufuLauncher.UnlockerIsland 仓库的 `Game73::EventCamera`（旧压缩包 CN 表为空、旧特征不匹配，已作为历史问题修正）
- **其他**：FufuLite `SpawnWatch.cpp` 只做内嵌浏览器 `ZFGameBrowser.exe` 的兼容层环境变量注入（`__COMPAT_LAYER=VISTASP2`），不是反作弊核心；Fufu 启动器 C# 大量代码是插件签名/信任校验、下载与 UI，与游戏内检测无直接关系。

### 2. 我们没有照搬的部分及原因

- **没有照搬 Fufu 的可见插件 DLL 作为唯一方案**：Agent DLL 默认路径确实可见（与 Fufu 相同），所以保留了 `--inject=hijack/thread/early` 的仅 FPS 代码洞/私有 RX 分支作为备选与失败回退。
- **没有照搬 FufuLite 的 `SpawnWatch` 环境变量注入**：与本程序目标（FPS/FOV/镜头）无关。
- **没有把“删除整段角色大招动画”伪装成已实现**：本程序实现的是 `EventCamera` 返回 `true` 的强制锁视角/镜头接管跳过；整段角色大招动画删除仍未实现，界面与文档明确区分。
- **幽境危战检测**：FufuLite README 提到“代价是不能在幽境危战开启实际上超过120的fps”，但源码里没有模式识别逻辑。本程序将其落实为可手动热切换的安全模式（实际 ≤120 + getter 60/45/30），不声称自动识别场景。
- **没有把 FufuLite 的 500 ms 写入照搬**：Agent 采用 10 ms 轮询 + 写前比较（仅值变化才写）；FOV 的恢复采用 16 ms 缓存判断，未引入额外指数滤波线程。

## 本分支实现要点

### 启动器（`unlockfps_stealth.exe`）

- 保留上游配置、游戏启动、管理员清单、F9 语义、`fps_config.ini` 格式
- 新增命名控制页 `Local\UnlockfpsStealthCtl_<pid>`（`src/agent_protocol.h`），启动器写目标/有效 FPS、FOV、镜头、钳制、后台限帧配置；Agent 写回心跳、已应用 FPS、Hook 就绪状态
- **Agent 默认路径**：
  1. `CreateProcessA(..., CREATE_SUSPENDED, ...)`
  2. 创建命名控制页并初始化配置
  3. 在目标进程分配 RW 路径页，写入 `unlockfps_agent.dll` 宽字符路径
  4. 运行时间接系统调用 `NtQueueApcThread(main_thread, kernel32!LoadLibraryW, remotePath, ...)`
  5. `ResumeThread` → 等待控制页 `agent_ready=1`、FPS 变量已解析且 `applied_fps=effective_fps`
  6. 释放远程路径页；若失败则回退到仅 FPS 的 late hijack
- **后台限帧/控制页同步**：主循环每 100 ms 计算前台进程；启用 `BackgroundFpsLimit` 且游戏不在前台时把 `effective_fps=min(target,10)`，并同步 FOV 等字段
- **间接系统调用层**（`src/syscalls.*`）：NTDLL 导出解析 SSN、相邻 stub 推断、`mov r10,rcx; mov eax,ssn; jmp ntdll!syscall;ret` 桩；新增 `NtQueueApcThread`
- **仅 FPS 的 shellcode 分支**（`src/payload.S` + `src/stealth.cpp`）：
  - `payload_bootstrap`：线程劫持后用间接 `NtCreateThreadEx` 创建工作线程，`NtContinue` 恢复被劫持线程
  - `payload_apc_bootstrap`：早期 APC 版本的 bootstrap，创建 worker 后正常返回
  - `payload_worker`：约 1 ms 轮询共享节；仅在游戏值与目标不同时写入（write-on-change）
  - 共享节 `SharedBlock` 与 `agent_protocol.h` 分离：shellcode 分支用匿名页文件节；Agent 分支用命名控制页
- **代码洞**：仅 FPS 的 late 分支优先把载荷写入已加载、非关键微软 DLL 的 `.text` 尾部未使用填充（如 `bcrypt.dll`），RW→RX 并回读校验；私有 RX 仅回退
- **载荷加密**：`tools/gen_payload.py` 每次构建随机 16 字节 XOR；可执行文件中无明文 shellcode

### Agent（`unlockfps_agent.dll`）

- `DllMain` 仅创建线程后返回，避免加载器锁重入
- 线程按自身 PID 打开命名控制页，`MH_Initialize` 后设置 `agent_ready=1`
- 解析 FPS 全局：
  - 优先 7.3 SSE 模式 `66 0F 6E 0D ? ? ? ? 0F 57 C0 0F 5B C9`
  - 回退旧版 `8B 05 <disp32> C3 [CC 填充] 89 0D <disp32> C3`
  - 目标必须在主模块内且 `VirtualQuery` 为可写页
- 解析并 Hook：
  - **Getter**：优先扫描旧调用点 `E8 ? ? ? ? 85 C0 7E 0E E8 ? ? ? ? 0F 57 C0 F3 0F 2A C0 EB 08` 并解析第一个 call 的 rel32 目标；CN/OS 7.3.0 回退匹配 `GetFrameCount` thunk（CN `E9 6B 8F D4 00 CC CC CC` / OS `E9 4B 43 D4 00 CC CC CC`）并 Hook 该 thunk；detour 调用 original，`FpsClampMode=1` 钳到 120，`=2` 做 60/45/30 分档
  - **FOV**：扫描 `40 53 48 83 EC 60 0F 29 74 24 ? 48 8B D9 0F 28 F1 E8 ? ? ? ? 48 85 C0 0F 84 ? ? ? ? E8 ? ? ? ? 48 8B C8`，在函数入口 Hook；detour 按 `(30, target]` 映射并可选 UI 恢复
  - **EventCamera**：优先扫描 CN/OS 7.3.0 的 `41 57 41 56 56 57 55 53 48 83 EC 38 48 89 D7 48 89 CE 80 3D ? ? ? ?`（Fufu Game73，CN RVA `0x0CD8EA80`），旧版回退 `41 57 41 56 56 57 55 53 48 83 EC 48 48 89 D7 49 89 CE 80 3D ? ? ? ? 00 0F 85 ? ? ? ? 80`；detour 在 `BurstCameraDisable` 时返回 true
- **RenderScale**：扫描 `41 57 41 56 56 57 55 53 48 81 EC C8 00 00 00 44 0F 29 84 24 B0 00 00 00`（Fufu Game73 `UpdateInnerTarget`，CN RVA `0x06F193A0`）；detour 在 `RenderScaleEnabled` 时写 `pThis+0x88/0x94/0x9C`，随后调用原函数
- 扫描范围已从单一 `.text` 扩展为主模块所有可执行节（`.text`、`il2cpp` 等）；CN 7.3 的 GetFrameCount thunk 和 EventCamera 都位于 `il2cpp`/受保护代码节
- 解析失败不阻塞 Agent 启动：`fps_var_found/fov_hooked/render_hooked/burst_hooked/getter_hooked` 会写入控制页并在启动器输出中显示；Hook 解析在启动后最多重试约 5 秒
- FPS 写入线程 10 ms 轮询，写前比较；心跳每轮递增
- **所有 Hook 目标必须先通过主模块范围校验**；MinHook 初始化/创建/启用失败只记录并跳过对应功能，不崩溃宿主

## 构建

依赖：Windows x64、MinGW-w64（实测 g++/gcc 16.1 UCRT）、`windres`、`objcopy`、`nm`、Python 3。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

产物：

- `dist/unlockfps_stealth.exe` + `dist/unlockfps_agent.dll`
- `build/unlockfps_stealth_test.exe` + `build/unlockfps_agent.dll`（无清单测试版）
- `build/payload_blob.h`、`build/payload.bin` 等中间文件

MinHook C 源码来自 MIT 许可的 UnlockerLite 仓库 `src/MinHook`（HDE64 反汇编表 + MinHook 1.3.x）；FOV/FPS getter 特征与映射规则来自 MIT 许可的 UnlockerLite；EventCamera 特征/行为参考 AGPL-3.0 的 FufuLauncher.UnlockerIsland（仅参考特征与语义，Agent 为独立实现）。

## 测试

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run_tests.ps1
```

`tests/mock_game.cpp` 现在包含：

- 旧版 FPS getter/setter 形状（15 个 CC 填充）+ `g_mock_fps`
- 与 FufuLite 相同的 getter 调用点字节模式（目标 `mock_get_frame_count` 返回 999）
- 与 FufuLite `CameraSetFieldOfView` 相同的入口字节模式（`mock_set_fov` 把传入 float 写入 `g_mock_fov_value`）
- 与 FufuLauncher.UnlockerIsland `EventCamera` 相同的入口字节模式（`mock_event_camera`）
- `bcrypt.dll` 与两个空闲线程（验证早期 Agent 加载、代码洞选择等）

最近一次全量结果：**73 passed, 0 failed**（Windows 11 26100 x64，MinGW-w64 16.1）。覆盖：

- `--inject=agent` 默认功能 Agent：FPS 124→137→61→1000；getter 钳制 120/60/999 三档；FOV 目标 95/100/关闭；大招镜头开/关
- 幽境危战安全模式（`--challenge-guard on`，目标 300）：实际生效被压到 120、getter 钳制返回 60
- `--inject=agent` 的 FPS 实时管道设置与越界拒绝
- `--inject=early` 早期 APC shellcode、`--inject=hijack` 线程劫持、`--inject=thread` 直接创建线程、`--private` 私有 RX 回退
- Agent 加载失败回退逻辑未在自动测试中强制触发（可篡改 DLL 名称手工验证）

另外做过新版自定义面板手工验证：启动 mock 游戏后打开 660×760 深色面板，点击 FPS 滑块、FOV 滑块、渲染精度滑块和大招镜头开关；`--get` 返回 `FPS target=241 applied=241`，配置文件自动保存 `FovEnabled=1 / Fov=100 / RenderScaleEnabled=1 / RenderScale=1.00 / BurstCameraDisable=1`；幽境危战安全模式开关与 `SETALL`/`STATUS` 管道协议、`unlockfps_panel.dll` 嵌入宿主子窗口均已实测通过。

### 尚未验证 / 已知限制

- **没有在真实原神客户端实测新特征**。FPS/FOV 来自旧版特征，GetFrameCount thunk、EventCamera、UpdateInnerTarget 来自最新 Fufu Game73 表；已在安装的 CN 7.3.0 `YuanShen.exe` 上静态核对：EventCamera 入口字节匹配 RVA `0x0CD8EA80`，GetFrameCount thunk 匹配 RVA `0x004D24D0`，UpdateInnerTarget（渲染精度）入口字节匹配 RVA `0x06F193A0`。若游戏更新后偏移/特征变化，Agent 会在启动输出里显示对应 hook=0，并在 `unlockfps_agent.log` 记录，不会崩溃但功能不生效
- 真实反作弊可能检测到：早期 APC、可见的 `unlockfps_agent.dll` 模块、MinHook 修改的游戏代码页、FPS 全局写入、后台线程、命名控制页等；本程序降低的是 Fufu 同类方案的实现细节风险，**不能保证不被踢出或处罚**
- `BurstCameraDisable` 跳过的是 EventCamera 的强制锁视角/镜头接管（对应 Fufu `DisableCameraMove`），不会删除整段角色大招动画；CN 7.3.0 使用最新 `Game73::EventCamera` 特征，旧 7.x 特征仅作回退
- 幽境危战安全模式默认关闭：它本质是把实际 FPS 压到 120，并加强 getter 钳制；要实际跑到 384 必须关闭它。FufuLite README 明确提到幽境危战里实际超过 120 FPS 有风险，因此关闭后无法保证该模式下的检测规避；它也没有自动识别“幽境危战”场景（Fufu 源码未提供识别锚点）
- `FpsClampMode=2` 是按 FufuLauncher.UnlockerIsland `PreventDetectionPopup` 的 60/45/30 分档实现；如果某些游戏逻辑依赖真实帧计数，请改用模式 1 或 0
- 早期 shellcode 模式（`--inject=early`）在进程 `CREATE_SUSPENDED` 阶段只能映射 `ntdll` 与主 exe，无法写入 `kernelbase/kernel32` 等尚未加载的模块，因此此时会落到私有 RX 页；它的隐蔽性不等同于 Fufu 的可见插件 DLL，默认应使用 Agent 模式
- `--inject=agent` 失败会回退到 `hijack`，此时只有 FPS 解锁，FOV/大招镜头不可用（会在控制台/`--get` 的 Agent 状态字段中体现）

## 许可与署名

- 上游：[xiaonian233/genshin-fps-unlock](https://github.com/xiaonian233/genshin-fps-unlock)（MIT），原作者 xiaonian233，特征搜索来自 winTEuser；感谢原 README 中列出的贡献者
- 7.3 SSE 特征与 RVA 参考：[dicclong/unlockfps](https://github.com/dicclong/unlockfps)（MIT）
- FPS/FOV 特征、getter 钳制与映射规则参考：[YuanShen-UnlockerLite](https://github.com/Mapleawaa/YuanShen-UnlockerLite)（MIT）
- EventCamera/GetFrameCount 行为参考：[FufuLauncher.UnlockerIsland](https://github.com/Mapleawaa/FufuLauncher.UnlockerIsland)（AGPL-3.0，仅参考特征与语义）
- MinHook：Copyright (c) Tsuda Kageyu，BSD 2-Clause，见 `src/minhook/LICENSE.txt`
- 本分支：MIT，见 `LICENSE`
