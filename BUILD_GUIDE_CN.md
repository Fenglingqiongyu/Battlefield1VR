# Battlefield 1 VR (`Battfield1VR`) 中文编译与开发指南

本指南面向当前本机 Windows x64 开发环境，提供 **一键 Release x64 编译、单元测试校验、安全部署到游戏目录** 以及 **各核心源码文件职责与常见参数入口**，方便你随时自行调整代码并重新编译。

---

## 1. 本机编译环境要求

| 组件 | 当前已验证环境 / 路径 | 说明 |
| --- | --- | --- |
| 操作系统 | Windows 10/11 x64 | 仅支持 x64 构建（`bf1.exe` 为 64 位进程） |
| Visual Studio / MSVC | Visual Studio 2019/2022 (`MSVC 14.29+`, `x64` 工具集 + `MASM`) | 项目使用 `dxgi_thunks.asm`，必须包含 `MASM (ml64)` |
| CMake | `D:\ProgramFiles\VisStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe` | 版本需 `>= 3.20` |
| Dumpbin（导出/依赖检查） | `D:\ProgramFiles\VisStudio\VC\Tools\MSVC\14.29.30133\bin\Hostx64\x64\dumpbin.exe` | 用于确认 20 个 `dxgi.dll` 导出与 `/MT` 静态 CRT |
| 第三方依赖 | `MinHook v1.3.3`、`OpenXR-SDK v1.1.63` | 由 `CMakeLists.txt` 通过 `FetchContent` 自动缓存到 `build\_deps\`，无需手动下载 |

> **编码规范（防止 MSVC C4819 警告）**：`CMakeLists.txt` 已全局开启 `/utf-8`、`/W4` 与 `/MT`（静态链接 CRT，单文件 `dxgi.dll` 无外部运行库依赖）。自行编辑 `.cpp` / `.h` / `vr_bf1.ini` 时，请保存为 **UTF-8** 编码。

---

## 2. 一键编译 Release x64 与自检命令（PowerShell）

在项目根目录 `e:\Library\吉米猫的桌面\Battfield1VR` 打开 PowerShell 执行：

### 2.1 首次配置（若 `build\` 目录不存在或修改了 `CMakeLists.txt`）

```powershell
$CMAKE = "D:\ProgramFiles\VisStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
& $CMAKE -S . -B build -A x64
```

### 2.2 日常一键编译 Release x64

> **中文路径兼容说明**：`CMakeLists.txt` 已通过纯 ASCII 相对路径调用 `ml64.exe` 汇编 `src/proxy/dxgi_thunks.asm`，在中文目录路径下可直接一键编译，无需切换代码页或映射盘符。

```powershell
$CMAKE = "D:\ProgramFiles\VisStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
& $CMAKE --build build --config Release --parallel
```

编译成功后，产物位于：
- `build\Release\dxgi.dll`（主代理与 OpenXR VR 引擎，单文件静态链接）
- `build\Release\vr_bf1.ini`（随构建自动从 `config\vr_bf1.ini` 复制的默认配置模板）

### 2.3 运行全套单元测试与 DLL 导出检查

```powershell
# 1. 运行 4 个本地自动化测试（期望全部返回 PASS 且 ExitCode = 0）
.\build\Release\bf1_vr_math_test.exe
.\build\Release\bf1_vr_input_test.exe
.\build\Release\bf1_vr_panel_test.exe
.\build\Release\bf1_vr_smoke_test.exe

# 2. 检查 dxgi.dll 导出表（必须正好 20 个导出）与静态 CRT 依赖（不应出现 VCRUNTIME140 / MSVCP140）
$DUMPBIN = "D:\ProgramFiles\VisStudio\VC\Tools\MSVC\14.29.30133\bin\Hostx64\x64\dumpbin.exe"
& $DUMPBIN /EXPORTS .\build\Release\dxgi.dll
& $DUMPBIN /DEPENDENTS .\build\Release\dxgi.dll
```

---

## 3. 安全部署到游戏目录（保留你已调优的 `vr_bf1.ini`）

为防止误覆盖游戏原版文件或清空你在游戏目录里调好的参数，**编译过程本身不会触碰游戏目录**。编译通过后，手动执行以下 PowerShell 命令即可安全更新：

```powershell
$GameDir = "E:\ProgramFiles\Games\Battlefield 1"

# 1. 仅更新 dxgi.dll（保留游戏目录中你现有的 vr_bf1.ini）
Copy-Item -Force ".\build\Release\dxgi.dll" (Join-Path $GameDir "dxgi.dll")

# 2. 仅当游戏目录还没有 vr_bf1.ini 时才复制默认模板（不会覆盖已有调优配置）
$DstIni = Join-Path $GameDir "vr_bf1.ini"
if (-not (Test-Path $DstIni)) {
    Copy-Item ".\build\Release\vr_bf1.ini" $DstIni
}
```

> **提示**：如果你新增了本次 Stage A 的配置项（如 `[VR]` 下的平滑过渡开关或 `[TheaterShortcuts]` 节），即使不覆盖旧 `vr_bf1.ini`，程序也会自动使用内置默认值；你也可以随时参照 `config\vr_bf1.ini` 将新节手动追加到游戏目录的 `vr_bf1.ini` 中。
> **SteamVR 权限注意**：请确保 `SteamVR / PICO Connect` 与 `EA App / bf1.exe` 运行在**同一权限级别**（同为普通权限或同为管理员），否则 SteamVR 命名管道会返回 `Access Denied (5)` 导致无法串流。

---

## 4. 核心源码文件职责一览

| 路径 | 职责说明 |
| --- | --- |
| `src/dllmain.cpp` | DLL 入口点、目标进程过滤（`TargetProcess=bf1.exe`）与安全卸载清理 |
| `src/proxy/dxgi_proxy.cpp` / `dxgi_thunks.asm` / `dxgi.def` | 系统 `System32\dxgi.dll` 20 个导出函数的无损转发跳板 |
| `src/hook/dx11_hook.cpp` | Hook `IDXGISwapChain::Present` / `ResizeBuffers` / `SetFullscreenState`，驱动 VR 提交、AFR 帧奇偶步进及最小化保活 |
| `src/hook/window_focus.cpp` / `swap_chain_size.cpp` | 维持后台窗口焦点与 `IsIconic` 伪装、在 UI 线程禁用中文 IME、屏蔽独占全屏 |
| `src/game/bf1_offsets.h` | 经 `bf1_mem.exe`（`TimeDateStamp=0x5B92A7FA`）静态实证的全部 RVA、序言字节与结构体偏移 |
| `src/game/bf1_camera.h` / `bf1_camera.cpp` | `CameraMonitor` 只读监视器与 `DeployModeStateMachine`（基于 `ClientPlayer` 真实受控实体与存活状态的自动切视角状态机） |
| `src/game/bf1_camera_hook.cpp` | Hook `RenderView::update` / `operator=` / `HudSafeAreaApply` / `GetFloatProfileOption`：立体双眼投影改写、TAA 抑制、模式感知安全区、游戏线程 `ClientPlayer` 真实状态采样 |
| `src/vr/openxr_bridge.h` / `openxr_bridge.cpp` | OpenXR 会话异步初始化、3D 立体 `3500x3500` 双眼提交、巨幕 `LOD<=0` 独立 Swapchain、图层合成（巨幕 + 左侧圆形快捷键 + 可拖拽虚拟键盘 + 设置面板 + 激光光标）与平滑推拉动画 |
| `src/vr/xr_input.h` / `xr_input.cpp` | OpenXR 双手柄输入采样、巨幕射线命中、`LEFTDOWN -> MOVE -> LEFTUP` 完整拖拽、右手摇杆鼠标滚轮（`MOUSEEVENTF_WHEEL`） |
| `src/ui/vr_panel.h` / `vr_panel.cpp` | 长按左手 `Y` 呼出的头显内 640×480 VR 设置面板（FOV/IPD/安全区/巨幕距离/AFR 等实时调节） |
| `src/ui/theater_overlay.h` / `theater_overlay.cpp` | 巨幕左侧独立悬浮圆形快捷键列（128×640 预乘透明，自适应文字缩放、`button`/`switch` 防卡键与摇杆滚动）+ 可收起可自由拖拽英文虚拟键盘（512×208，纯硬件扫描码输入） |
| `src/input/infantry_controls.cpp` | 沉浸模式步兵移动/平滑或瞬移转向、头瞄闭环、自定义短按/长按按键映射与面板关闭防误射门禁 |
| `src/core/config.h` / `config.cpp` | `vr_bf1.ini` 参数加载与保存（支持 UTF-8 / UTF-16LE / ANSI 自动识别中文快捷键名称） |
| `src/stereo/stereo_math.cpp` | 双眼矩阵、不对称 Reverse-Z 投影、头显欧拉角/四元数与 FOV 缩放数学库 |

---

## 5. 常见可调参数入口（`vr_bf1.ini`）

### 5.1 `[VR]` 巨幕与自动切视角过渡
- `AutoSwitchDeployMode=1`：开启基于玩家真实状态指针的自动切视角（菜单/部署/倒地/阵亡 -> 巨幕；步兵/坦克/飞机/战马存活 -> 3D 沉浸）。
- `SmoothDeployTransition=1` / `SmoothDeathTransition=1` / `SmoothReviveTransition=1`：分别控制部署俯冲、死亡/倒地、医疗兵救起时是否播放平滑推拉动画（`0` 为瞬间直切）。
- `TransitionDurationMs=380`：平滑过渡动画时长（毫秒，范围 `80..2000`）。
- `TheaterDistance=2.50` / `TheaterWidth=3.00`：默认巨幕距离与物理宽度（米）。

### 5.2 `[TheaterShortcuts]` 巨幕左侧独立圆形快捷键列
每条格式为 `按键,类型,显示名称`，兼容 **逐行书写** 或 **分号分隔**（例如 `Shortcuts=ESC,button,菜单; TAB,switch,计分板; J,button,聊天`）：
- `button`：普通点按，点击一次发送完整按下与抬起；
- `switch`：切换保持，点击高亮并持续按住该键，再次点击、切回 3D、打开设置面板或窗口失焦时自动松开防卡键。
- 左侧底部固定锚定「键盘」圆形按钮，点击展开/收起悬浮英文虚拟键盘；按住键盘顶部拖拽条（或在键盘上按住右握把 Grip）可在 3D 空间自由拖动键盘位置，拖动时推动右手摇杆可调远近。

### 5.3 `[Stereo]` 与 `[Controls]`
- `StereoFovDeg=104.0`（3D 游戏视场角）与 `ProjectionFovScale=0.88`（仅缩放 OpenXR 投影视窗，将 HUD/小地图整体收进舒适视野中央，互不耦合）。
- `HudSafeArea=0.85`：仅在 3D 沉浸模式生效；巨幕/部署界面自动恢复 `1.00` 防止部署地图被压扁。
- `PanelToggleButton=LeftY` / `LongPressMs=400`：长按左手 `Y` 键 400ms 呼出/关闭 VR 设置面板（短按照常切武器，绝不占用 SteamVR 左菜单键）。
- `SnapTurn=0`：默认平滑转向（`SmoothTurnDegPerSec=120.0`），可在面板或 INI 中实时切换。
