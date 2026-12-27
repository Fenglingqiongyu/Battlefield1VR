# Battlefield 1 VR Mod — 协作交接文档 (HANDOFF)

## 1. 当前状态 (Current Status)
- **当前阶段**：**Stage B v3.3** 已完成实现、Release x64 编译自检与全部单元测试，已完成 `origin/main` 推送、补充 `README.md`（含虚拟 VR 真实渲染 UI 预览图）与 `v0.1.0-alpha` GitHub Release 发布。
- **已验证并签收的核心能力**：
  - **Stage A（已实机签收）**：DXGI 20 导出静态 `/MT` 代理、OpenXR 渲染线程提交、无边框窗口与 72 FPS 流畅渲染、基于 `ClientPlayer` 真实状态指针的巨幕/3D 第一人称自动切换（全地图与载具稳定）、巨幕交互 UI（左侧悬浮圆形快捷键列、3D 可拖拽英文虚拟键盘、右摇杆滚轮、扳机拖拽）、中文编译指南 `BUILD_GUIDE_CN.md`。
  - **Stage B v1–v3.3（已实现并编译通过，v3.3 待实机复测）**：
    - 双模式严格分离：`HeadAim=ON` 为纯 Stage A 头瞄模式；`HeadAim=OFF` 为 6DoF 自由控枪模式。
    - 1P 骨架 2-Bone Arm IK（`src/game/bf1_skeleton_ik.cpp` + `src/stereo/arm_ik.cpp`）：Hook `antFbBuildRenderTransforms`（`RVA 0x0091FC00`），实机已匹配 159 根 1P 士兵骨骼（`Cam=5, Wep=115, L=[34,36,37,39], R=[80,82,83,85], IkL=138`），实现单手双臂独立分离、双手护木贴合、下半身与手臂解耦。
    - 真实枪口弹道闭环（`src/game/bf1_weapon_vr.cpp`）：Hook `ClientWeapon::update`（`0x01AED3D0`）、`ClientWeapon::getShootSpace`（`0x01AE1310`）与 `ServerWeapon::getShootSpace`（`0x01AC90C0`），结合 `SolvedWeaponCamPose` 与未改写中心相机矩阵对齐弹道与枪口火光；双手持枪自动收紧 `GunSwayData` 腰射散布。
    - 6DoF 2D 准星隐藏（`src/game/bf1_camera_hook.cpp`）：Hook `UIWidgetEntity::render`（`RVA 0x00C421E0`）跳过 `UICrosshairWidget` 与 `BFUICrosshairProjectionWidget`。
    - v3.3 最新校准：将 `SkeletonIkHandState` 统一旋转至 `-m_recenterYaw` 坐标系（修复右摇杆转向后手/枪/火花漂移）；修正 BF1 前景系数为 `0.56f` 并配合非对称视锥切变（`cx/cy`）恢复真实枪身大小与近距离双目融合；`aimPoseValid` 时去除重复 `-15°` 俯仰偏置恢复下压俯角。
    - 预留零开销 PICO 面部（52 blendshapes + 眼动）与全身追踪（24 关节）接口：`src/vr/body_tracking_iface.h`。
- **最新构建验证（`2026-12-27 21:38:25`）**：
  - `build/Release/dxgi.dll`（`1,014,784` 字节）：0 errors / 0 warnings，20 个精确导出函数，纯静态 `/MT` CRT 依赖。
  - 单元测试 `bf1_vr_math_test`、`bf1_vr_input_test`、`bf1_vr_panel_test`、`bf1_vr_smoke_test` 全部 `PASS`（`ExitCode=0`）。

## 2. 下一步计划 (Next Steps)
1. **Stage B v3.3 实机验证**：用户部署最新 `build/Release/dxgi.dll`，在头显中复测：
   - 右摇杆转向/回正后双手、枪械与枪口火花是否完全跟手无漂移；
   - 枪械大小（`0.56f`）与 `+4.0 cm` 前伸出瞳距离是否自然舒适；
   - 举枪铁瞄下压俯角是否恢复完整、近距离双目无斗鸡眼/重影。
2. **按实测微调或进入下一阶段**：根据实机手感微调手腕/枪口参数；后续按用户需求接入 PICO 面部/全身追踪实现。

## 3. 已知问题与约束 (Known Issues / Constraints)
- **待实机验证项 (`NOT_VERIFIED`)**：Stage B v3.3 的 `-m_recenterYaw` 对齐、BF1 `0.56f` 枪身比例与 `aimPose` 零偏置俯角尚未完成头显实机复测。
- **硬性约束**：
  - 严禁修改 `E:\ProgramFiles\Games\Battlefield 1` 或 `C:\Users\fengl\Documents\Battlefield 1` 内任何文件；
  - 严禁全文读取 `.log` 日志（仅末尾 50 行或关键字过滤）；
  - 严禁编造未经 `bf1_mem.exe`（`TimeDateStamp=0x5B92A7FA`）实证的偏移；
  - `.agent/skills/bf1vr-dev/SKILL.md` 中的冻结基线（巨幕模式、DXGI 20 导出、禁绑 `left_menu`、禁 `DWMWA_CLOAK`）不可破坏。

## 4. 待决问题 (Open Questions)
- 6DoF 模式下近距离枪身大小（`0.56f`）与前伸距离（`+4.0 cm`）是否还需结合实机手感进一步微调。
