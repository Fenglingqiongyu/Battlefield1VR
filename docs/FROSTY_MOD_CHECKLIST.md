# Battlefield 1 VR — 快速上手 & 画质优化清单

> 目标：针对 **RTX 4060 8GB + Pico 4** 消除 VR 重影、提升帧率并居中 HUD。

## 快速开始（PROFSAVE_profile + SteamVR + 虚拟方形分辨率）

1. **游戏配置文件**（`Documents\Battlefield 1\settings\PROFSAVE_profile`，关闭游戏后修改）：
   - `GstRender.AntiAliasingPost 0`（关闭 TAA，消除 AFR 重影）
   - `GstRender.MotionBlurEnabled 0` 与 `GstRender.MotionBlur 0.000000`（关闭动态模糊）
   - `GstRender.ScreenSafeAreaWidth 0.620000` 与 `GstRender.ScreenSafeAreaHeight 0.620000`（将 HUD 缩入头显中心视野）
   - `GstRender.ResolutionScale 1.000000`（不要高于 1.0）
2. **虚拟方形分辨率（`vr_bf1.ini` 默认 `VirtualRenderSize=1440`）**：
   - 保持 `[Performance] VirtualRenderSize=1440` 与 `InterceptExclusiveFullscreen=1`。
   - 进入 BF1 视频设置，选择分辨率 **1440 × 1440**（无边框窗口）。与 2560×1440 相比减少约 44% 像素填充，显著提升 RTX 4060 帧率且完美匹配头显 1:1 视场。
3. **SteamVR（Pico 4）单眼分辨率**：
   - 设为 **1920 × 1920**（帧率优先）或 **2160 × 2160**（画质优先），不要使用 3120×3120 / 3500×3500。

---

## 一、Frosty Editor Mod 必关画质项（消除 VR 重影与不适）

在 Frosty Editor 中创建一个轻量级 Mod（或合并到现有单人 Mod 中），建议关闭/归零以下后期处理与相机抖动参数：

1. **TAA（时间性抗锯齿）**：
   - 在 AFR 交替眼（左/右眼视角每帧跳变）下，TAA 历史帧混合会产生明显鬼影与边缘抖动。
   - **操作**：禁用 TAA（或游戏内抗锯齿设为 **关闭 / FXAA**）。
2. **Motion Blur（动态模糊）**：
   - 头部快速转动时全屏模糊会直接诱发 VR 晕动症。
   - **操作**：游戏设置 + Frosty `MotionBlurEnable = False` / `MotionBlurAmount = 0`。
3. **DOF（景深 / Depth of Field）**：
   - VR 中人眼会自行对焦，屏幕空间景深会破坏立体感。
   - **操作**：禁用 `DofEnable = False`（尤其是武器瞄准景深 `WeaponDOF`）。
4. **Vignette（暗角）**：
   - 暗角在 HMD 广视角下会变成明显的黑色边框。
   - **操作**：`VignetteEnable = False` 或 `Scale = 0`。
5. **Chromatic Aberration（色差 / 色散）**：
   - 头显透镜本身已有光学色散校正，游戏额外色差会加重边缘模糊。
   - **操作**：禁用 `ChromaticAberration`。
6. **Film Grain（胶片颗粒）& Lens Dirt（镜头污渍）**：
   - 固定在屏幕空间的噪点和污渍会像“贴在眼球上的脏东西”。
   - **操作**：`FilmGrainEnable = False`、`LensFlare / LensDirt` 禁用。
7. **Camera Shake / Headbob（相机抖动 / 奔跑晃动）**：
   - 非头部驱动的强制相机位移/旋转极易引起眩晕。
   - **操作**：将爆炸震动（CameraImpulse / Shake）和奔跑头部晃动幅度调至 `0` 或最小。

---

## 二、SteamVR + Pico 4 分辨率与性能建议（RTX 4060 8GB）

1. **SteamVR 每眼渲染分辨率**：
   - 推荐：**2160 × 2160**（画质优先）或 **1920 × 1920**（帧率优先，推荐 72Hz/90Hz 稳定）。
   - Pico 4 原生单眼面板为 2160×2160，SteamVR 默认 100% 往往高达 3120×3120~3500×3500，在 RTX 4060 8GB 上会超出显存带宽。
2. **游戏内设置**：
   - 窗口模式：**无边框窗口（Borderless）** 或 **窗口化**，分辨率可设为 `1920x1080` 或 `1600x900`（AFR 下桌面窗口分辨率直接对应单眼交换链尺寸）。
   - 垂直同步：**关闭**（插件默认 `ForceDesktopSyncInterval0=1`）。
   - 帧率限制：**不限制** 或匹配头显刷新率（72/90 FPS）。
3. **热键速查（支持无小键盘笔记本）**：
   - `F9`：开关 VR 渲染
   - `F8`：切换 **影院模式 (Theater)** / **立体投影模式 (Projection)**
   - `F7`：重定位头显中心（Recenter）
   - `F6`：切换 **3DoF（默认）** / **6DoF 头部平移**
   - `Ctrl + 上/下方向键`（或 `小键盘 - / +`）：实时微调瞳距 IPD（`±0.002m`，范围 `0.050m ~ 0.080m`）
   - `Ctrl + F7`：保存当前 IPD / 3DoF-6DoF / 影院距离到 `vr_bf1.ini`
   - `Ctrl + F9`：安全卸载所有 Hook
