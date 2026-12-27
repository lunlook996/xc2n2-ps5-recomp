# xc2n2-ps5-recomp — 《异度之刃2》Switch 2 版（PS5 原生静态重编译移植）

[English](README.md) | 简体中文

> **状态：修复中 — 已能在 PS5 实机进入游戏（2026-12-27），尚不可玩。**
> 30 FPS、4K swapchain，音频与手柄输入正常；UI / 标题 / 设置 / 战斗 HUD
> 显示正常，但 3D 场景仍为黑屏，正在把运行时收集的缺失 shader
> （`dump_missing`，约 1,800 个程序）合并进 shader 包。
> AV1 过场动画尚未接入。本仓库源自 Cloudiny 的 `xc3n2-ps5-recomp`
> （PS5 基础层：`nxrt` 运行时、`ps5/` 平台层、Builder/ffpkg 模板），
> 并嫁接了 weile10000 的 `xc2-ns2-recomp` 核心游戏层
> （《异度之刃2 – Nintendo Switch 2 Edition》，零售版 3.0.1）。
> PC 增强功能（导航浮层、队伍切换、衣柜、语音字幕、PBR、自由视角等）
> 在 v1 中有意裁剪。
>
> **当前状况（2026-12-27，固件 5.50 测试机）：**
> - ✅ 已进入游戏；7 个模块全部初始化；30 FPS、4K swapchain
> - ✅ 音频与 DualSense 输入正常
> - ✅ UI、标题画面、设置、战斗 HUD 显示正常
> - 🔧 3D 场景（人物+背景）黑屏：主场景 shader 未进预载包，
>   运行时 `dump_missing` 收集+合并进行中
> - 🔧 AV1/Vorbis 过场动画尚未接入（计划 dav1d）
> - ⚠️ 实验阶段：可能崩溃、缺特效，不是正式发布版


**PlayStation 5（`x86_64-sie-ps5`）** 原生静态重编译移植的
**《异度之刃2 – Nintendo Switch 2 Edition（`v3.0.1`）》**，
基于 `nxrecomp` + `nxrt` 运行时、Mesa RADV NAVI21 Vulkan、
DualSense 按键提示，以及 ShadowMountPlus All-in-One `.ffpkg`（UFS2）打包。

- **Title ID：** `PPSA89207`（暂定；与 XC3 的 `PPSA89208` 相邻，
  公开发布前需重新核查目录冲突）
- **Slug：** `xc2n2` · **Data slug：** `xc2n2-ps5` · **INI：** `xc2n2.ini`
- **Scenario：** `nxrt_switch2` · **Engine profile：** `monolith_bf`
- **许可证：** GPL-3.0-or-later（见 `LICENSE`、`NOTICE`、`CREDITS.md`）

**构建说明：** 见 [docs/BUILDING.md](docs/BUILDING.md)（成品包 + 源码构建）。

## 法律声明

本仓库仅包含开源适配代码、构建工具和文档。**不包含任何受版权保护的游戏文件、
dump、解密密钥、提升后的游戏代码、翻译后的 shader 缓存、`eboot.bin` 二进制
或美术素材。** 用户必须在本地自备合法获得的已解密游戏 dump
（`exefs/` + `romfs/`，零售版 3.0.1），并在自己的机器上构建。

独立、非商业的粉丝项目。与任天堂、Monolith Soft 或索尼互动娱乐
无任何隶属、授权或背书关系。

## 目录结构

| 路径 | 内容 |
|---|---|
| `games/xc2ns2/` | 游戏标识/标题信息（`nxrt::games::xc2ns2`） |
| `xc2/` | XC2 核心游戏层：启动、sites、配置、音频/opus、原生分辨率、帧率、按键提示 |
| `third_party/nxrt/` | Switch OS 与 NVN → Vulkan 运行时（PS5 适配版，源自 xc3n2-ps5-recomp） |
| `third_party/nxrecomp/` | AArch64 → C++20 静态重编译器 |
| `ps5/` | PS5 平台后端（显示、输入、音频、内存、浮层、桩） |
| `builder/` | 桌面 Builder（GUI/CLI）、ffpkg 打包、FTP 部署、存档管理 |
| `scripts/` | 提升/运行时构建脚本、shader 预翻译、SDK 配置 |

## 里程碑

- **M0** 接口审计 — 已完成（路线：XC3 基础层 + XC2 核心游戏层）
- **M1** 仓库脚手架、模板测试通过、Builder 检查 — 已完成
- **M2** 将 3.0.1 ExeFS（7 个模块）提升为 C++ 并为 `x86_64-sie-ps5` 编译 — 已完成
- **M3** 链接签名 `eboot.bin`，PS5 实机首次启动 — 已完成（进入游戏，30 FPS）
- **M4** 可玩：标题 → 新游戏 → 开场战斗 → 黄金之国；音频、存档、
  DualSense、AV1 过场（dav1d）+ Vorbis 影片音频 — 进行中（3D 场景 shader 补全中）
- **M5** Shader 预载包、1440p→4K 调优、`.ffpkg`、Builder 发布

## 版本规则

本地测试期间版本号保持 `0.1.0-scaffold`，AppImage 文件名保持
`PS5Xc2n2Builder-v0.1.0-scaffold-linux-x64.AppImage`，这样 Hub 的
`local_ports.json`（`local_appimage`）在各测试构建之间无需修改——
直接覆盖文件即可。各测试构建以其 SHA-256 和交付日期/commit 区分，
随每次交付记录。编号版本自移植正式发布时开始。

## 创作者

- **Lock lina** — PS5 移植开发、真机调试与构建器。
- **jack（lunlook996）** — 项目发布与协调。
- **菜菜（Muse）** — Jack哥的 AI 秘书，参与崩溃分析、shader 方案研究与文档维护。

## 致谢

- **Cloudiny** — PS5 移植基础（`xc3n2-ps5-recomp` 与 ps5-switch-recomp 模板）、
  `ps5-kit` 工具链打包、Builder/ffpkg 基础设施。`NOTICE` 中的 GPLv3 §7(b)
  署名声明（启动提示、Control Deck 页眉、Builder 致谢）在再分发或修改构建中
  必须保留。
- **weile10000** — `xc2-ns2-recomp` 上游（XC2 Switch 2 版 PC 重编译、
  核心游戏层、sites、配置）。
- 特别感谢 Cloudiny 与 weile10000 两位先行项目作者：没有这两个先行项目，就没有这次移植。
- 上游 `nxrecomp` / `nxrt` / `fefw-recomp`、Mesa RADV、Ryujinx shader 翻译器，
  以及 `CREDITS.md` 和 `THIRD_PARTY_NOTICES.md` 中列出的其他组件。
