# AGENTS.md — Battlefield 1 VR Mod 多代理与人机协作规范

本项目（`Battlefield1VR`）为《战地 1》（`bf1.exe`，DX11 离线 / Marne 架构）的 DXGI 代理与 OpenXR VR Mod。所有未来会话中的 AI 代理与协作者必须严格遵守以下永久规范。

---

## 1. 多代理与人机协作流程 (Multi-Agent & Human Collaboration)

1. **开始工作前必须先同步上下文**
   - 每次接手任务前，**必须**先阅读根目录的 `HANDOFF.md`，并执行：
     - `git log -n 5`（必要时辅以 `git diff` / `git status`）
   - 完整了解用户或其他代理近期做出的改动与当前状态后，再开始分析或修改代码。

2. **结束工作前必须更新 `HANDOFF.md`**
   - 每完成一个阶段性任务或里程碑（在汇报完成或开启下一阶段前），必须**覆盖重写**根目录 `HANDOFF.md`（严禁无限追加历史流水账，篇幅控制在 120 行以内）。
   - `HANDOFF.md` 必须包含以下 4 个简洁章节：
     1. **当前状态 (Current Status)**：已完成工作、改动文件路径、编译与测试验证状态。
     2. **下一步计划 (Next Steps)**：明确、可执行的下一项任务，便于新会话零扫描直接续接。
     3. **已知问题与约束 (Known Issues / Constraints)**：待实机验证项、已知局限、硬性红线与踩坑记录。
     4. **待决问题 (Open Questions)**：需要用户拍板或实机反馈确认的事项。

3. **Git 提交身份规范 (Git Author Identity)**
   - **严禁修改用户的全局 Git 配置**（用户全局身份为 `Liumengyuan`）。
   - AI 代理（猫猫 / Gemini）执行 Git 提交时，必须显式使用 `Gemini` 作为作者署名：
     ```powershell
     git commit --author="Gemini <gemini@local>" -m "简体中文提交说明"
     ```
   - 仓库本地代理端口已通过 `git config --local` 配置为 `http://127.0.0.1:7890`（仅对本仓库生效，不影响其他仓库）。

---

## 2. 语言与沟通规范 (Language & Communication Rules)

1. **代码与标识符使用英文**
   - 所有源代码、类/函数/变量名、配置键名、技术标识符与构建脚本均保持英文。
   - 新增或修改的 C++ 代码应附带简洁清晰的中文注释，所有源文件必须保存为 **UTF-8 编码**（防止 MSVC 出现 `C4819` 编码警告）。
2. **交流、文档与提交记录使用简体中文**
   - 与用户的全部沟通、代码改动说明（改了什么、为什么改）、Git Commit Message 以及 `HANDOFF.md` 均使用**简体中文**。
   - 为保证技术精确性，必须保留原始英文文件路径、符号名、函数名、偏移量与报错原文。

---

## 3. 项目硬性安全红线 (BF1VR Hard Invariants)

1. **严禁直接改动游戏目录**：绝对禁止在 `E:\ProgramFiles\Games\Battlefield 1` 或 `C:\Users\fengl\Documents\Battlefield 1` 下创建、修改或删除任何文件；部署必须由用户通过独立部署脚本完成。
2. **严禁全文读取 `.log` 日志**：排查日志（如 `vr_bf1_poc.log`）时只允许读取末尾最多 50 行或按关键字精准过滤（`Select-String`）。
3. **严禁编造内存偏移**：`src/game/bf1_offsets.h` 中的任何 RVA、字段偏移与 16 字节序言必须在 `bf1_mem.exe`（`TimeDateStamp == 0x5B92A7FA`）或实机管道中实证，未经验证的一律标记 `[NOT_VERIFIED]` 且不得启用 Hook。
4. **冻结基线保护**：请遵守 `.agent/skills/bf1vr-dev/SKILL.md` 中的冻结区与架构不变量（如巨幕模式射线与渲染链路、20 个 `dxgi.dll` 导出表、静态 `/MT` CRT、禁止绑定 `/input/menu/click`、禁止使用 `DWMWA_CLOAK`）。
