# xc2n2-ps5-recomp — Xenoblade Chronicles 2: Switch 2 Edition (Native PS5 Static Recompilation)

English | [简体中文](README.zh-CN.md)

> **Status: work in progress — boots into the game on real PS5 hardware
> (2026-12-27), not yet playable.** 30 FPS, 4K swapchain, audio and controller
> input working; UI / title / settings / battle HUD render correctly, but the
> 3D scene is still black while missing shaders collected at runtime
> (`dump_missing`, ~1,800 programs) are being merged into the shader pack.
> AV1 cutscenes are not connected yet. This repository was derived
> from Cloudiny's `xc3n2-ps5-recomp` (PS5 base: `nxrt` runtime, `ps5/` platform layer,
> Builder/ffpkg template) with the core game layer of weile10000's `xc2-ns2-recomp`
> (Xenoblade Chronicles 2 – Nintendo Switch 2 Edition, retail 3.0.1) grafted in.
> PC enhancement features (nav overlay, party switch, wardrobe, voice subtitles, PBR,
> freecam, …) are intentionally cut for v1.
>
> **Current state (2026-12-27, firmware 5.50 test unit):**
> - ✅ Boots into the game; all 7 modules initialize; 30 FPS, 4K swapchain
> - ✅ Audio and DualSense input working
> - ✅ UI, title screen, settings and battle HUD render normally
> - 🔧 3D scene (characters + background) black: main-scene shaders missing
>   from the preload pack; runtime `dump_missing` collection + merge in progress
> - 🔧 AV1/Vorbis cutscenes not connected yet (dav1d planned)
> - ⚠️ Experimental: expect crashes and missing effects; not a release build


Native **PlayStation 5 (`x86_64-sie-ps5`)** static recompilation port of
**Xenoblade Chronicles 2 – Nintendo Switch 2 Edition (`v3.0.1`)**, powered by the
`nxrecomp` + `nxrt` runtime, Mesa RADV NAVI21 Vulkan, DualSense prompts, and
ShadowMountPlus All-in-One `.ffpkg` (UFS2) packaging.

- **Title ID:** `PPSA89207` (provisional; adjacent to XC3's `PPSA89208`, catalog
  collision recheck pending before any public release)
- **Slug:** `xc2n2` · **Data slug:** `xc2n2-ps5` · **INI:** `xc2n2.ini`
- **Scenario:** `nxrt_switch2` · **Engine profile:** `monolith_bf`
- **License:** GPL-3.0-or-later (see `LICENSE`, `NOTICE`, `CREDITS.md`)

**Building:** see [docs/BUILDING.md](docs/BUILDING.md) (builder package + from source).

## Legal Notice

This repository contains only open-source adaptation code, build tooling, and
documentation. **Zero copyrighted game files, dumps, decryption keys, lifted game
code, translated shader caches, `eboot.bin` binaries, or artwork** are included.
Users must supply their own legally obtained, decrypted game dump locally
(`exefs/` + `romfs/`, retail 3.0.1) and build on their own machine.

Independent, non-commercial fan project. Not affiliated with, authorized by, or
endorsed by Nintendo, Monolith Soft, or Sony Interactive Entertainment.

## Layout

| Path | What |
|---|---|
| `games/xc2ns2/` | Game identity/title facts (`nxrt::games::xc2ns2`) |
| `xc2/` | XC2 core game layer: boot, sites, config, audio/opus, native res, frame rate, prompts |
| `third_party/nxrt/` | Switch OS & NVN → Vulkan runtime (PS5-adapted, from xc3n2-ps5-recomp) |
| `third_party/nxrecomp/` | AArch64 → C++20 static recompiler |
| `ps5/` | PS5 platform backends (display, input, audio, memory, overlay, stubs) |
| `builder/` | Desktop Builder (GUI/CLI), ffpkg packaging, FTP deploy, save manager |
| `scripts/` | Lift/runtime build scripts, shader pre-translation, SDK setup |

## Milestones

- **M0** Interface audit — done (route: XC3 base + XC2 core game layer)
- **M1** Scaffold repo, template tests green, Builder check — done
- **M2** Lift 3.0.1 ExeFS (7 modules) to C++ and compile for `x86_64-sie-ps5` — done
- **M3** Link signed `eboot.bin`, first boot on real PS5 — done (boots into game, 30 FPS)
- **M4** Playable: title → new game → opening battle → Goldmouth; audio, saves,
  DualSense, AV1 cutscenes (dav1d) + Vorbis movie audio — in progress
  (3D scene shader completion under way)
- **M5** Shader preload pack, 1440p→4K tuning, `.ffpkg`, Builder release

## Versioning

During local testing the version stays `0.1.0-scaffold` and the AppImage
filename stays `PS5Xc2n2Builder-v0.1.0-scaffold-linux-x64.AppImage`, so Hub's
`local_ports.json` (`local_appimage`) never needs editing between test
builds — just overwrite the file. Individual test builds are distinguished
by their SHA-256 and delivery date/commit, recorded with each handover.
Numbered versions start when the port is published.

## Contributors

- **Lock lina** — PS5 port development, on-hardware debugging, and Builder.
- **jack (lunlook996)** — project publishing and coordination.
- **Caicai (Muse)** — Jack's AI secretary; crash analysis, shader-pack research, and documentation.

## Credits

- **Cloudiny** — PS5 port base (`xc3n2-ps5-recomp` and the ps5-switch-recomp template),
  `ps5-kit` toolchain packaging, Builder/ffpkg infrastructure. The GPLv3 §7(b)
  attribution notices in `NOTICE` (boot toast, Control Deck header, Builder credits)
  must be preserved in redistributed or modified builds.
- **weile10000** — `xc2-ns2-recomp` upstream (XC2 Switch 2 Edition PC recompilation,
  core game layer, sites, config).
- Special thanks to Cloudiny and weile10000: this port would not exist without their prior work.
- Upstream `nxrecomp` / `nxrt` / `fefw-recomp`, Mesa RADV, Ryujinx shader translator,
  and the other components listed in `CREDITS.md` and `THIRD_PARTY_NOTICES.md`.
