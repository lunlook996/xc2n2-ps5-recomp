# 构建说明 / Building

> 当前为 beta 阶段：已能在 PS5 实机进入游戏，3D 场景 shader 仍在修复中。
> Work in progress: boots into the game on PS5; 3D scene shaders still being fixed.

## 你需要准备 / What you need

- 自己合法获得的《异度之刃2 – Nintendo Switch 2 Edition》**零售版 3.0.1** 已解密 dump
  （`exefs/` + `romfs/` 文件夹，或 `.xci`/`.nsp` 容器；加密容器需自备 `prod.keys`）。
  本仓库不含任何游戏文件、密钥或 shader 包。
- 一台已越狱、能运行 homebrew 的 PS5（当前在固件 5.50 上测试）。
- Your own legally obtained, decrypted **retail 3.0.1** dump of Xenoblade
  Chronicles 2 – Nintendo Switch 2 Edition, and a jailbroken PS5
  (currently tested on firmware 5.50). No game data is included here.

## 方式一：Builder 成品包（推荐）/ Builder package (recommended)

1. 从 [Releases](https://github.com/lunlook996/xc2n2-ps5-recomp/releases)
   下载对应平台的 Builder 包（Windows x64 ZIP / Linux AppImage），校验 SHA-256。
2. Windows：先启用 WSL2（管理员 PowerShell 运行
   `wsl --install --no-distribution`，按提示重启），把 ZIP **全部解压**到
   短路径可写文件夹（如 `C:\PS5Xc2n2Builder\`），双击 exe。
   首次构建会自动导入其私有 WSL2 发行版，不影响你现有的 WSL。
   详细说明见 [windows-offline-release.md](windows-offline-release.md)。
3. Linux：给 AppImage 加执行权限后运行：`chmod +x *.AppImage && ./*.AppImage`。
4. 在 Builder 里选择你的游戏 dump 文件夹（或容器文件），点构建。
   Builder 会完成：提升/编译、shader 预翻译、生成 artwork、打包 `.ffpkg`。
5. 把生成的 `.ffpkg` 通过 ShadowMountPlus 安装到 PS5，或用 Builder 的
   FTP 部署功能直接传到 PS5（需 PS5 上运行 ftpsrv，默认端口 2121）。


补充（Builder 实测要点）：
- 选择 dump 的**上级文件夹**（不要选到 exefs/romfs 里面）。
- 可完整构建，也可用 `--shaders-only` 只构建 shader 包。
- shader 产物部署到数据目录：`shader_cache.preload.pack`、
  `shader_cache/results.tsv`、`programs.bin` 三件套缺一不可。
- launcher 使用 eboot + ini，`data_root` 可自定义路径。

## 方式二：借用 PS5RecompHub 环境（Windows 可选）/ Via PS5RecompHub (optional, Windows)

本项目暂未上架 Cloudiny 的 PS5RecompHub 目录，在 Hub 里选不到 XC2；
但已经装了 Hub 的用户可以借用它准备好的 WSL2 + ps5-kit 环境：

1. 从 [Cloudiny/ps5-recomp-windows Releases](https://github.com/Cloudiny/ps5-recomp-windows/releases)
   下载并安装 PS5RecompHub，按其说明启用 WSL2 并完成首次初始化
   （Hub 会导入共享的 `PS5RecompHub-v2` Ubuntu 24.04 发行版与 `ps5-kit-v1`，
   不影响你现有的 WSL）。
2. 从本仓库 [Releases](https://github.com/lunlook996/xc2n2-ps5-recomp/releases)
   下载 Builder 包并校验 SHA-256；Windows ZIP 解压后双击 exe 即可，
   它会复用已就绪的 WSL2 环境（或导入自己的私有发行版），后续步骤同方式一。
3. 源码构建用户也可以直接在 Hub 的 WSL2 发行版里 clone 本仓库，
   按方式三的命令构建，省去手动配 SDK 的步骤。

注意：Hub 只是可选的环境来源，不是必需品；没装 Hub 的用户用方式一即可，
不要在 Hub 目录里找 XC2 条目（暂未收录）。

Optional: this port is not listed in Cloudiny's PS5RecompHub catalog yet,
so you cannot select it inside the Hub. If you already have the Hub
installed, you may reuse its WSL2 + ps5-kit environment: install the Hub
from the link above, then run our Builder package (or clone this repo
inside the Hub's WSL2 distro) as described in the other methods.
The Hub is not required.

## 方式三：源码构建 / Build from source

环境：Linux（或 Windows + WSL2 Ubuntu 24.04）、Python 3、.NET 10
（shader harness）、PS5 homebrew SDK（见 [PS5_SDK_SETUP.md](PS5_SDK_SETUP.md)）。

```bash
git clone https://github.com/lunlook996/xc2n2-ps5-recomp.git
cd xc2n2-ps5-recomp

# 检查环境（SDK、头文件、上游、产物）
python3 -m builder.cli --check

# 完整构建（指定你的游戏 dump）
python3 -m builder.cli --build --game-dir /path/to/your/dump

# 加密容器时加 --keys /path/to/prod.keys
# python3 -m builder.cli --build --game-file game.xci --keys prod.keys

# FTP 部署到 PS5（先 --dry-run 预览）
python3 -m builder.cli --deploy-ftp <PS5-IP> --dry-run
python3 -m builder.cli --deploy-ftp <PS5-IP>
```

常用参数：`--include-shaders/--no-include-shaders`、
`--include-game/--no-include-game`、`--prompts-layout western|nintendo`、
`--show-layout`（查看 PS5 上目录结构）。完整列表：`python3 -m builder.cli --help`。

## Shader 包说明 / Shader pack

shader 预载包（`programs.bin` + SPIR-V pack）由 Builder 在本地从你自己的
`romfs/bf2.ard` 生成，属于游戏衍生数据，**不要分发、不要提交到仓库**。
运行时收集的缺失 shader（`dump_missing/`）同样仅限本地使用。

## 常见问题 / Troubleshooting

- **进游戏但 3D 画面黑屏**：已知问题，主场景 shader 补全中；UI/HUD 正常即为当前预期状态。
- **过场动画黑屏/跳过**：AV1 尚未接入，已知问题。
- **构建报 SDK 缺失**：按 [PS5_SDK_SETUP.md](PS5_SDK_SETUP.md) 配置，
  或改用 Builder 成品包（自带离线 SDK）。
- **FTP 连不上**：确认 PS5 与电脑同一局域网、ftpsrv 已启动、端口 2121。
