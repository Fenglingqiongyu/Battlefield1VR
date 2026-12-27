# Battlefield 1 VR Mod (`Battlefield1VR`)

> **面向《战地 1》（`bf1.exe` DX11 离线 / Marne 架构）的原生 OpenXR 6DoF VR 模组**  
> 单文件静态链接 `dxgi.dll` 代理，无需外部运行库，支持巨幕模式与 3D 沉浸 6DoF 控枪无缝切换。

---

## 免责声明与适用范围

- **仅限离线单人战役与 Marne 离线/本地服务器使用**。请勿在 EA 官方在线多人匹配服务器中使用本 Mod，否则可能触发反作弊封禁风险。
- 本项目为开源技术研究与 VR 适配实验，与 EA / DICE 无官方关联。
- 目标游戏版本校验：`bf1.exe`（`PE TimeDateStamp = 0x5B92A7FA`，`SizeOfImage = 0x0CD77000`），所有内存 Hook 均带严格 16 字节序言校验，版本不匹配时自动安全降级，不破坏游戏稳定性。

---

## 界面与功能预览（虚拟 VR 渲染实拍）

> 以下两张预览图均直接由本项目的真实 C++ VR UI 渲染引擎（`VrSettingsPanel` 与 `TheaterOverlayUI`）在无头显虚拟 VR 环境下实时渲染输出，展示头显内的实际界面效果：

### 头显内实时控制面板（支持 3D 沉浸下叠加调节）
![BF1VR 头显控制面板预览](docs/images/vr_settings_panel.png)

### 巨幕模式交互 UI（左侧悬浮圆形快捷键列 + 3D 可拖拽英文虚拟键盘）
![BF1VR 巨幕交互 UI 预览](docs/images/vr_theater_ui.png)

---

## 核心特性

### 1. 立体渲染与视角自动切换（Stage A）
- **单文件 DXGI 代理 + OpenXR 渲染线程提交**：完整转发 20 个 `System32\dxgi.dll` 导出，静态 `/MT` CRT，自动拦截独占全屏为无边框窗口以保证高帧率与稳定串流。
- **基于 `ClientPlayer` 真实状态指针自动切视角**：
  - 主菜单、部署总览、阵亡/倒地状态下自动切回**巨幕模式（Theater Mode）**；
  - 部署为存活步兵或载具（坦克/飞机/战马等）后自动平滑过渡到 **3D 立体沉浸模式（Projection Mode）**，全地图稳定生效。
- **巨幕模式交互 UI**：
  - 右手射线激光指针 + 完整扳机按下/拖拽/松开（支持服务器列表与设置页滑块拖拽）；
  - 射线指巨幕时右摇杆上下推映射鼠标滚轮；
  - 巨幕左侧悬浮独立圆形快捷键列（支持 `button` 点按与 `switch` 保持切换，默认 `菜单 / 计分板 / 聊天`，可在 `vr_bf1.ini` 自由扩展）；
  - 可收起式 3D 悬浮英文虚拟键盘（支持大小写、符号与拖拽定位）。
- **头显内实时设置面板**：无需切回桌面即可实时调节 IPD、3D FOV、UI 视野缩放、HUD 安全区、TAA 开关、AFR 立体/单眼同步与瞄准模式。

### 2. 6DoF 双手控枪、1P 骨架 IK 与真实枪口弹道（Stage B）
- **双模式严格分离（头显设置面板一键切换）**：
  - **头瞄模式（`HeadAim = ON`）**：经典稳健的头显瞄准模式，完整保留原版武器与准星体验；
  - **6DoF 自由控枪模式（`HeadAim = OFF`）**：真正头手分离的 VR 控枪体验。
- **1P 士兵骨架 2-Bone Arm IK**：
  - 直接 Hook 寒霜 ANT 骨骼转换（`antFbBuildRenderTransforms`），动态解析 1P 士兵 159 根骨骼；
  - **单手模式**：左手臂完全独立跟随左手柄自由活动，右手臂与武器（`Wep_Root`）1:1 跟随右手柄并支持 360° 检视；
  - **双手模式**：左手靠近护木按住左手握把键（`LeftGrip`）自动贴合护木，由双手两点连线稳定枪管并叠加虚拟抵肩防手抖（同时抑制手雷误扔）。
- **真实枪口弹道闭环**：Hook `ClientWeapon::update`、`ClientWeapon::getShootSpace` 与离线/Marne 服务端 `ServerWeapon::getShootSpace`，子弹落点与发射方向严格对齐实际 3D 枪管轴线；双手铁瞄时自动收紧底层 `GunSwayData` 腰射散布。
- **VR 铁瞄视觉适配**：压低近裁剪面（默认 `0.03m`）防贴脸裁切，非对称 OpenXR 视锥切变对齐近距离双目融合，6DoF 模式下自动隐藏挡视野的 2D 屏幕中心准星（切回头瞄/载具/巨幕自动恢复）。

---

## 环境与硬件要求

- **操作系统**：Windows 10 / 11 x64
- **游戏**：《战地 1》（DX11 模式，建议游戏内视频模式设为**无边框**；关闭 DX12）
- **VR 运行时**：SteamVR（或其他支持 D3D11 的 OpenXR 运行时）
- **已测试设备**：PICO 4S / PICO 4 Pro（通过 PICO Connect / Virtual Desktop + SteamVR）

> **重要提示**：请确保 `SteamVR` 与 `bf1.exe` / 启动器运行在**相同的管理员权限级别**（建议同为普通权限），否则 OpenXR / SteamVR 串流管道可能被系统权限隔离导致无法串流。

---

## 快速安装与使用

1. 前往 [Releases](https://github.com/Fenglingqiongyu/Battlefield1VR/releases) 下载最新压缩包（包含 `dxgi.dll` 与 `vr_bf1.ini`）。
2. 将 `dxgi.dll` 与 `vr_bf1.ini` 复制到《战地 1》游戏根目录（与 `bf1.exe` 同级目录）。
3. 先启动 VR 头显串流与 SteamVR，再以 DX11 模式启动离线版 / Marne 版《战地 1》。
4. 卸载方式：直接删除游戏目录中的 `dxgi.dll`、`vr_bf1.ini` 及日志文件 `vr_bf1_poc.log` 即可，不会改动任何游戏原版文件。

---

## 默认手柄键位与快捷键

### 组合键与系统控制
| 操作 | 功能 | 说明 |
| --- | --- | --- |
| **长按左手 `Y`（400ms）** | 打开 / 关闭 VR 设置面板 | 可在 `vr_bf1.ini` 修改 `PanelToggleButton` 与 `LongPressMs`；短按 `Y` 正常切换武器 |
| **左手握把 + 左手 `Y`** | 手动切换巨幕 / 3D 沉浸模式 | 兜底手动切换 |
| **双摇杆同时按下** | 视角回正（Recenter） | 将当前头显朝向设为正前方 |
| **右摇杆左右推** | 平滑转向 / 瞬移转向 | 默认平滑转向，可在设置面板或 INI 切换 |

### 步兵默认键位（可在 `vr_bf1.ini` `[Bindings]` 自定义）
| 手柄按键 | 默认映射 | 功能 |
| --- | --- | --- |
| 右扳机 (`RightTrigger`) | `LMB` | 开火 / 巨幕左键点击与拖拽 |
| 左扳机 (`LeftTrigger`) | `RMB` | 机瞄（6DoF 模式下默认屏蔽原版拉近缩放） |
| 左握把 (`LeftGrip`) | `G` / 护木握持 | 投掷手雷；6DoF 模式下靠近护木按住进入双手持枪稳定 |
| 右握把 (`RightGrip`) | `E` | 互动 / 上下载具 |
| 右 `A` (`RightA`) | `SPACE` | 跳跃 / 巨幕跳过阵亡倒计时 |
| 右 `B` / 左 `X` | `R` | 换弹 |
| 左 `Y`（短按） | `WEAPON_CYCLE` | 切换武器 |
| 左摇杆按下 | `LSHIFT` | 冲刺 |
| 右摇杆按下 | `F` | 近战 |

### 键盘调试热键（可在 `[Hotkeys]` 自定义）
- `F9`：开关 VR 桥接 | `F8`：切换巨幕/沉浸模式 | `F7`：视角回正 | `F6`：开关 6DoF 平移 | `小键盘 +/-`：微调 IPD

---

## 从源码编译

本项目使用 CMake + MSVC x64（含 MASM `ml64`）构建，完整编译命令、单元测试校验与核心源码模块说明请参阅：

- [中文编译与开发指南 (BUILD_GUIDE_CN.md)](BUILD_GUIDE_CN.md)
- [多代理与人机协作规范 (AGENTS.md)](AGENTS.md)
- [当前开发进度与交接文档 (HANDOFF.md)](HANDOFF.md)

---

## 路线图 (Roadmap)

- [x] **Stage A**：DXGI 代理、OpenXR 立体渲染、`ClientPlayer` 自动切换视角、巨幕悬浮快捷键与 3D 虚拟键盘
- [x] **Stage B（测试中）**：双模式分离、1P 骨架 2-Bone Arm IK 双臂分离、双手持枪稳定、真实枪口弹道闭环、6DoF 2D 准星隐藏
- [ ] **Stage C（规划中）**：手腕/枪械手感精调、载具 6DoF 驾驶舱适配、基于 `body_tracking_iface.h` 接入 PICO 面部与全身追踪

---

## 致谢

- 架构设计与寒霜引擎逆向思路参考了 [DanInDev/bf4-vr](https://github.com/DanInDev/bf4-vr)
- 第三方开源库：[MinHook](https://github.com/TsudaKageyu/minhook)、[OpenXR-SDK](https://github.com/KhronosGroup/OpenXR-SDK)
