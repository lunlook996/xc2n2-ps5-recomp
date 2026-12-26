// SPDX-License-Identifier: GPL-3.0-or-later
// xc2_boot: the first real runtime harness for Xenoblade Chronicles 2 (Switch 2 Edition).
//
// It does what the console's loader does, in the order the FEFW base documents:
//   1. map the four NSOs (rtld, main, subsdk0, sdk) at the bases the lifter baked into the generated code,
//   2. register the lifted module tables with the runtime (each library carries the ABI version it was built with),
//   3. link: the runtime's linker ([boot] link = host) or the game's own rtld (link = rtld),
//   4. adopt the host main thread as the guest main thread,
//   5. enter rtld at offset 0 with x0 = 0, x1 = the main thread handle.
//
// Graphics is off in this build ([boot] nvn = 0): the goal is the first SVC / host_import, not a frame.
//
//   xc2_boot --exefs DIR [--link host|rtld] [--max-seconds N] [--log FILE]
#include <windows.h>
#ifdef __PROSPERO__
#include <sys/stat.h>
#include <unistd.h>
extern "C" int32_t sceUserServiceInitialize(const void *params);
extern "C" int32_t sceUserServiceGetInitialUser(int32_t *user_id);
#endif

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/frame_limiter.h"
#include "nxrt/game.h"
#include "nxrt/gfx.h"
#include "nxrt/gfx_tuning.h"
#include "nxrt/hooks.h"
#include "nxrt/input.h"
#include "nxrt/input_source.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/nvn.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/nxmodule.h"
#include "nxrt/platform.h"
#include "nxrt/play.h"
#include "nxrt/runtime.h"

#ifdef XC2_PGO_GENERATE
// BLD-03: periodic PGO flush every 10s so headless/time-boxed runs stopped via TerminateProcess
// still produce a complete, non-truncated .profraw (reference: Aionios 45e3d26 / fefw_play.cpp).
extern "C" int __llvm_profile_write_file(void);
namespace {
DWORD WINAPI xc2_pgo_flush_thread(LPVOID) {
    for (;;) {
        Sleep(10000);
        __llvm_profile_write_file();
    }
    return 0;
}
struct Xc2PgoFlushArm {
    Xc2PgoFlushArm() {
        HANDLE h = CreateThread(nullptr, 0, xc2_pgo_flush_thread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
} g_xc2_pgo_flush_arm;
}  // namespace
#endif

// PS5 v1 core subset (M0_AUDIT.md §4): PC enhancement modules are cut and
// guarded by XC2_ENHANCEMENTS (undefined in the PS5 build) until each is
// ported individually. xc2_modules.h only defines ModEntry for the DLL split.
#include "xc2_prompts.h"
#include "boot/xc2_shader_prepare.h"
#include "display/xc2_native_res.h"
#include "fps/xc2_frame_rate.h"
#include "gfx/xc2_manual_exposure.h"
#include "gfx/xc2_qte_ring.h"
#include "play/xc2_play_defaults.h"
#ifdef XC2_ENHANCEMENTS
#include "xc2_modules.h"
#include "xc2_gfx_enhance.h"
#include "xc2_nav_overlay.h"
#include "xc2_party_overlay.h"
#include "xc2_party_switch.h"
#include "xc2_wardrobe.h"
#include "xc2_weapon_transmog.h"
#include "voice/xc2_voice_overlay.h"
#include "aegis/xc2_dual_aegis.h"
#include "camera/xc2_freecam.h"
#include "diag/xc2_probes.h"
#include "env/xc2_world_env_debug.h"
#include "grass/xc2_seam_grass.h"
#include "input/xc2_live_input.h"
#include "pbr/xc2_pbr_lighting.h"
#include "physics/xc2_bone_probe.h"
#else
#include <nxrecomp/ctx.h>
struct ModEntry { const char *file; const NxModule *nx; const uint32_t *abi; };
#endif

// The build the log reports. Both build paths fill this in: tools\build\build-boot.ps1 and xc2\release\CMakeLists.txt
// run `git describe --tags --always --dirty`, so a player's log says which build ran (tag, commit, and whether the
// tree was dirty) instead of a literal that goes stale the moment a release ships.
#ifndef XC2_BUILD_STAMP
#define XC2_BUILD_STAMP "dev"
#endif

extern "C" {
void xc2_opus301_install();    // x2_opus301.cpp: hardware Opus -> the sdk's software OpusDecoder (HANDOVER 90)
void xc2_audio301_install();   // x2_audio301.cpp: nn::audio OutputStream -> the runtime's audio sink (HANDOVER 90)
#ifndef XC2_RT_DLL
// The lifted modules live in the player's exe, not in this DLL: see xc2_modules.h.
extern const NxModule nxmod_main, nxmod_sdk, nxmod_subsdk0, nxmod_rtld;
extern const uint32_t nxmod_main_abi, nxmod_sdk_abi, nxmod_subsdk0_abi, nxmod_rtld_abi;
#ifdef XC2_MODULES_7
// The retail 3.0.1 ExeFS carries three more modules (HANDOVER 89): subsdk1 (42 MB, mostly a 34 MB data segment), subsdk2
// (18 MB rodata) and subsdk3. They are linked only when the build passes -Defines XC2_MODULES_7, so the dev/playable exe
// (4 modules) keeps building from the same source.
extern const NxModule nxmod_subsdk1, nxmod_subsdk2, nxmod_subsdk3;
extern const uint32_t nxmod_subsdk1_abi, nxmod_subsdk2_abi, nxmod_subsdk3_abi;
#endif
#endif  // XC2_RT_DLL
}

namespace {

static uint32_t g_main_handle = 0;   // set after main_thread_adopt; the SDK boot-parameter hook needs it

constexpr uint64_t kMainBase = 0x7100000000ull;

// Module bases, filled from the table the exe hands over. File scope because the hook callbacks below are plain
// function pointers and cannot capture anything.
static uint64_t g_sdk_base = 0, g_rtld_base = 0;

// The module table: the exe owns it (it links the lifted libraries) and the DLL is handed it, so a small range
// wrapper lets the loop below read the same in both builds.
struct ModuleTable {
    const ModEntry *first;
    int count;
    const ModEntry *begin() const { return first; }
    const ModEntry *end() const { return first + count; }
};

#ifdef XC2_RT_DLL
static const ModEntry *g_modules = nullptr;
static int g_module_count = 0;
extern "C" __declspec(dllexport) void xc2_rt_set_modules(const ModEntry *mods, int count) {
    g_modules = mods;
    g_module_count = count;
}
static ModuleTable module_table() { return ModuleTable{g_modules, g_module_count}; }
#else
// The console loader's order: rtld first (it is the entry), then main, the subsdks, sdk.
#ifdef XC2_MODULES_7
const ModEntry kModules[] = {
    {"rtld", &nxmod_rtld, &nxmod_rtld_abi},
    {"main", &nxmod_main, &nxmod_main_abi},
    {"subsdk0", &nxmod_subsdk0, &nxmod_subsdk0_abi},
    {"subsdk1", &nxmod_subsdk1, &nxmod_subsdk1_abi},
    {"subsdk2", &nxmod_subsdk2, &nxmod_subsdk2_abi},
    {"subsdk3", &nxmod_subsdk3, &nxmod_subsdk3_abi},
    {"sdk", &nxmod_sdk, &nxmod_sdk_abi},
};
#else
const ModEntry kModules[] = {
    {"rtld", &nxmod_rtld, &nxmod_rtld_abi},
    {"main", &nxmod_main, &nxmod_main_abi},
    {"subsdk0", &nxmod_subsdk0, &nxmod_subsdk0_abi},
    {"sdk", &nxmod_sdk, &nxmod_sdk_abi},
};
#endif
static ModuleTable module_table() { return ModuleTable{kModules, int(sizeof(kModules) / sizeof(kModules[0]))}; }
#endif  // XC2_RT_DLL

[[noreturn]] void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
    nxrt::log_flush();
    // A start-up failure must not run teardown. By the time die() is reachable the NVN back end is up and the shader
    // preload has six threads running, and their static destructors abort() inside std::exit - so the process died with
    // 0xC0000409 instead of 2 and the line above was the only clue (issue #122: setup reported "prefill crashed
    // (0xC0000409)" and the real reason, "module file not found: <exefs>\\rtld", sat on a stderr the setup discarded).
    std::_Exit(2);
}

bool file_exists(const std::string &p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

// The release split (upstream's fefw_rt.dll / fefw_stub.cpp): the runtime and this boot code live in a DLL and
// the player's exe only hands it the process. Built with XC2_RT_DLL the entry is exported under a C name so the
// stub can find it; without the define this is still the exe entry it always was.
#ifdef XC2_RT_DLL
// The exe half (xc2_stub.cpp) carries the lifted game code and this DLL carries the runtime, so a pair from two builds
// crashes inside the guest with a break and no explanation (issue #71: a v0.2.7-10-g8105737-dirty exe beside a newer
// xc2_rt.dll). Both are compiled with the same XC2_BUILD_STAMP, so the stub can compare them exactly and refuse.
extern "C" __declspec(dllexport) const char* xc2_rt_build_stamp() { return XC2_BUILD_STAMP; }

extern "C" __declspec(dllexport) int xc2_rt_main(int argc, char **argv) {
#else
int main(int argc, char **argv) {
#endif
    std::string exefs;
    std::string link = "host";
#ifdef __PROSPERO__
    // Boot 6 (2026-12-26): rtld entry dies on the time:u shared-memory map
    // failure (0x7d95099000, same pick XC3 survives); XC3 hardware log shows
    // start entry tolerates it. Default to start on PS5; [ps5] entry_mode
    // in the launcher ini can still select rtld/main.
    std::string entry_mode = "start";
#else
    std::string entry_mode = "rtld";
#endif
    std::string programs_file;
    bool prepare_only = false;
    bool force_prepare = false;
    uint64_t addr_override = 0;
    std::string logp = "xc2_boot.log";
    for (int i = 1; i < argc; i++) {
        auto arg = [&](const char *n) { return !std::strcmp(argv[i], n) && i + 1 < argc; };
        if (arg("--exefs")) exefs = argv[++i];
        else if (arg("--link")) link = argv[++i];
        else if (arg("--log")) logp = argv[++i];
        else if (arg("--gfx")) ++i;   // parsed again below (window | headless)
        else if (arg("--entry")) entry_mode = argv[++i];
        else if (arg("--addr")) addr_override = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--prepare-shaders")) prepare_only = true;
        else if (!std::strcmp(argv[i], "--force-prepare")) force_prepare = true;
        else if (arg("--programs")) programs_file = argv[++i];
        else die("usage: xc2_boot --exefs DIR [--link host|rtld] [--gfx window|headless] [--prepare-shaders] [--log FILE]");
    }
    if (!prepare_only && exefs.empty()) {
#ifdef __PROSPERO__
        // PS5 launch has no argv: find the deployed data payload ourselves
        // (grafted from the XC3 base boot). The ini does not name the data
        // folder; the layout is fixed: <root>/game/program/1/{exefs,romfs}
        // plus <root>/game/dlc, with writable state under the data root.
        // Custom data folder, highest priority first:
        //   1. /app0/xc2n2_data_root.txt marker (written at deploy)
        //   2. [ps5] data_root in /app0/xc2n2.ini (user-editable)
        //   3. probe the standard storage roots below
        std::string custom_root;
        {
            auto read_first_line = [](const char *path) {
                std::string out;
                if (FILE *fp = std::fopen(path, "r")) {
                    char buf[512];
                    if (std::fgets(buf, sizeof(buf), fp)) out = buf;
                    std::fclose(fp);
                }
                while (!out.empty() && (out.back() == '\n' || out.back() == '\r' ||
                                        out.back() == ' ' || out.back() == '\t'))
                    out.pop_back();
                return out;
            };
            custom_root = read_first_line("/app0/xc2n2_data_root.txt");
            const bool marker_root = !custom_root.empty() && custom_root[0] == '/';
            if (!marker_root) custom_root.clear();
            // Always read the launcher ini: [ps5] entry_mode must apply even
            // when the deploy marker pins data_root. The marker still wins
            // for data_root itself.
            if (FILE *fp = std::fopen("/app0/xc2n2.ini", "r")) {
                char buf[512];
                bool in_ps5 = false;
                while (std::fgets(buf, sizeof(buf), fp)) {
                    std::string line = buf;
                    if (!line.empty() && line[0] == '[') in_ps5 = (line.rfind("[ps5]", 0) == 0);
                    if (!in_ps5) continue;
                    const size_t eq = line.find('=');
                    if (eq == std::string::npos) continue;
                    std::string key = line.substr(0, eq);
                    while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
                    if (key != "data_root" && key != "entry_mode") continue;
                    std::string val = line.substr(eq + 1);
                    const size_t b = val.find_first_not_of(" \t");
                    const size_t e = val.find_last_not_of(" \t\r\n");
                    if (b == std::string::npos) continue;
                    val = val.substr(b, e - b + 1);
                    if (key == "data_root") {
                        if (!marker_root) custom_root = val;
                    } else if (val == "rtld" || val == "start" || val == "main") {
                        entry_mode = val;
                    }
                }
                std::fclose(fp);
            }
            while (custom_root.size() > 1 && custom_root.back() == '/') custom_root.pop_back();
            if (!custom_root.empty() && custom_root[0] != '/') custom_root.clear();
        }
        static const char *const kProbeRoots[] = {
            "/app0",
            "/mnt/ext1/xc2n2-ps5",
            "/mnt/ext0/xc2n2-ps5",
            "/mnt/usb0/xc2n2-ps5",
            "/data/xc2n2-ps5",
        };
        std::string kRootsStorage[6];
        const char *kRoots[6];
        int n_roots = 0;
        if (!custom_root.empty()) {
            kRootsStorage[n_roots] = custom_root;
            kRoots[n_roots] = kRootsStorage[n_roots].c_str();
            n_roots++;
        }
        for (const char *r : kProbeRoots) kRoots[n_roots++] = r;
        std::string asset_root = "/data/xc2n2-ps5";
        std::string romfs_dir;
        std::string dlc_dir;
        for (int ri = 0; ri < n_roots; ri++) {
            const char *r = kRoots[ri];
            std::string cand1 = std::string(r) + "/game/program/1/exefs";
            std::string cand2 = std::string(r) + "/game/exefs";
            if (file_exists(cand1 + "/main")) {
                asset_root = r;
                exefs = cand1;
                romfs_dir = std::string(r) + "/game/program/1/romfs";
                dlc_dir = std::string(r) + "/game/dlc";
                break;
            }
            if (file_exists(cand2 + "/main")) {
                asset_root = r;
                exefs = cand2;
                romfs_dir = std::string(r) + "/game/romfs";
                dlc_dir = std::string(r) + "/game/dlc";
                break;
            }
        }
        if (exefs.empty()) {
            exefs = asset_root + "/game/program/1/exefs";
            romfs_dir = asset_root + "/game/program/1/romfs";
            dlc_dir = asset_root + "/game/dlc";
        }
        const bool is_app0 = (asset_root == "/app0");
        std::string data_root = is_app0 ? std::string("/data/xc2n2-ps5") : asset_root;
        ::mkdir(data_root.c_str(), 0777);
        ::mkdir((data_root + "/saves").c_str(), 0777);
        std::string user_save_dir = data_root + "/saves/default";
        {
            (void)sceUserServiceInitialize(nullptr);
            int32_t uid = 0;
            if (sceUserServiceGetInitialUser(&uid) == 0 && uid > 0) {
                char ubuf[512];
                std::snprintf(ubuf, sizeof(ubuf), "%s/saves/user_%08x", data_root.c_str(),
                              static_cast<unsigned>(uid));
                user_save_dir = ubuf;
            }
            ::mkdir(user_save_dir.c_str(), 0777);
        }
        ::mkdir(data_root.c_str(), 0777);
        ::mkdir((data_root + "/logs").c_str(), 0777);
        ::mkdir((data_root + "/shader_cache").c_str(), 0777);
        if (!is_app0 && !romfs_dir.empty()) ::mkdir(romfs_dir.c_str(), 0777);
        ::unlink((data_root + "/exit.flag").c_str());
        ::chdir(data_root.c_str());
        std::string shader_cache_dir = (is_app0 && file_exists("/app0/shader_cache.preload.pack"))
            ? std::string("/app0/shader_cache")
            : (data_root + "/shader_cache");
        std::string skip_fs_path = file_exists(data_root + "/skip_fs.txt")
            ? (data_root + "/skip_fs.txt")
            : ((is_app0 && file_exists("/app0/skip_fs.txt"))
                ? std::string("/app0/skip_fs.txt")
                : (data_root + "/skip_fs.txt"));
        setenv("NXRT_FS_ROMFS", romfs_dir.c_str(), 0);
        setenv("NXRT_AOC_DIR", dlc_dir.c_str(), 0);
        setenv("NXRT_FS_SAVE_DIR", user_save_dir.c_str(), 0);
        setenv("NXRT_NVN_SHADER_CACHE", shader_cache_dir.c_str(), 0);
        setenv("NXRT_NVN_DUMP_MISSING", (data_root + "/dump_missing").c_str(), 0);
        setenv("NXRT_NVN_PIPELINE_CACHE", (data_root + "/pipeline_cache.bin").c_str(), 0);
        setenv("NXRT_NVN_SKIP_FS_FILE", skip_fs_path.c_str(), 0);
        setenv("NXRT_NVN_GPL", "false", 0);
        setenv("NXRT_NVN_ASYNC_PIPELINE_THREADS", "1", 0);
        setenv("NXRT_HID_ALL_LIFOS", "1", 0);
        if (logp == "xc2_boot.log") logp = data_root + "/logs/xc2n2_boot.log";
#else
        die("--exefs is required: point it at the ExeFS you dumped from your own copy");
#endif
    }
    if (!exefs.empty() && exefs.back() == '\\') exefs.pop_back();

    // The game boundary: the core facts plus the factory bindings above, so play mode's binding engine has something to
    // apply. Before nxrt::init reads the title facts.
    nxrt::game::set_current(&xc2::play::game_info());

    nxrt::InitOptions opt;
    opt.log_path = logp.c_str();
    if (!nxrt::init(opt)) die("runtime start-up failed (address-space layout)");
#ifdef __PROSPERO__
    {
        NXLOG_I("xc2n2", "PS5 boot paths: exefs=%s romfs=%s aoc=%s",
                exefs.c_str(),
                std::getenv("NXRT_FS_ROMFS") ? std::getenv("NXRT_FS_ROMFS") : "",
                std::getenv("NXRT_AOC_DIR") ? std::getenv("NXRT_AOC_DIR") : "");
        // Wire [xc2n2] render/output (default 2560x1440) into [am] resolution
        // before play::load() so Builder/menu resolution presets take effect.
        std::string ps5_res = nxrt::config_get_str("am", "resolution", "");
        if (ps5_res.find_first_of("xX") == std::string::npos) {
            ps5_res = nxrt::config_get_str("xc2n2", "render", "");
            if (ps5_res.empty()) ps5_res = nxrt::config_get_str("xc2n2", "output", "");
            if (ps5_res.find_first_of("xX") == std::string::npos) ps5_res = "2560x1440";
            nxrt::config_set("am", "resolution", ps5_res.c_str());
            NXLOG_I("xc2n2", "PS5 resolution: [am] resolution = %s (from [xc2n2] render)", ps5_res.c_str());
        }
        // PS5 4K DMEM trim: 4K output needs extra RADV VRAM; cap guest
        // app_memory_mb / tex_prep_mb in 4K, defaults otherwise (XC3 base).
        const bool ps5_is_4k = (ps5_res.find("2160") != std::string::npos || ps5_res.find("3840") != std::string::npos);
        const int64_t cur_app_mb = nxrt::config_get_int("memory", "app_memory_mb", 0);
        const int64_t cur_tex_prep_mb = nxrt::config_get_int("nvn", "tex_prep_mb", 0);
        if (ps5_is_4k) {
            const int64_t cap_4k = (cur_app_mb > 0 && cur_app_mb < 7680) ? cur_app_mb : 7680;
            const int64_t cap_tp = (cur_tex_prep_mb > 0 && cur_tex_prep_mb < 16) ? cur_tex_prep_mb : 16;
            char mb_buf[32], tp_buf[32];
            std::snprintf(mb_buf, sizeof(mb_buf), "%lld", static_cast<long long>(cap_4k));
            std::snprintf(tp_buf, sizeof(tp_buf), "%lld", static_cast<long long>(cap_tp));
            nxrt::config_set("memory", "app_memory_mb", mb_buf);
            nxrt::config_set("nvn", "tex_prep_mb", tp_buf);
            NXLOG_I("xc2n2", "PS5 4K DMEM trim: [memory] app_memory_mb = %lld MiB, tex_prep_mb = %lld",
                    static_cast<long long>(cap_4k), static_cast<long long>(cap_tp));
        } else {
            if (cur_app_mb <= 0) nxrt::config_set("memory", "app_memory_mb", "8192");
            if (cur_tex_prep_mb <= 0) nxrt::config_set("nvn", "tex_prep_mb", "32");
        }
    }
#endif
    // Load play settings BEFORE creating the window, Vulkan device/renderer and NVN back end (nxrt/play.h start-up order),
    // so controls.ini's HDR, low latency, keep_aspect, ASTC quality and windowed size all take effect at boot.
    nxrt::play::load();
    const nxrt::play::DisplayConfig play_disp = nxrt::play::display();
    // ---- graphics: window (default) or headless; the NVN back end replays the game's command lists on Vulkan ----
    const char* gfxmode = "window";
    for (int i = 1; i < argc; i++)
        if (!std::strcmp(argv[i], "--gfx") && i + 1 < argc) gfxmode = argv[++i];
    const bool headless = prepare_only || !std::strcmp(gfxmode, "headless");
    std::unique_ptr<nxrt::gfx::Device> gfx_device;
    std::unique_ptr<nxrt::gfx::Renderer> gfx_renderer;
    nxrt::FrameLimiter* frame_limiter = nullptr;
    nxrt::nvn::install();
    bool start_borderless = false;
    bool start_exclusive = false;
    if (!headless) {
        nxrt::platform::init();
        nxrt::platform::WindowDesc wd;
        wd.title = nxrt::game::info().title;
        start_borderless = (play_disp.window_mode == "borderless");
        start_exclusive = (play_disp.window_mode == "exclusive");
        const bool start_fullscreen = start_borderless || start_exclusive;
        int win_w = static_cast<int>(nxrt::config_get_int("gfx", "window_width", 0));
        int win_h = static_cast<int>(nxrt::config_get_int("gfx", "window_height", 0));
        const char* size_src = "[gfx] window_width/height";
        if (!start_fullscreen && (win_w <= 0 || win_h <= 0) && play_disp.width >= 320 && play_disp.height >= 240) {
            win_w = play_disp.width;
            win_h = play_disp.height;
            size_src = "controls.ini";
        }
        if (start_fullscreen || win_w <= 0 || win_h <= 0) {
#ifdef __PROSPERO__
            win_w = 3840; win_h = 2160;  // PS5 fixed 4K output; render preset scales inside
#else
            win_w = ::GetSystemMetrics(SM_CXSCREEN);
            win_h = ::GetSystemMetrics(SM_CYSCREEN);
#endif
            if (win_w < 320 || win_h < 240) { win_w = 1280; win_h = 720; }   // no desktop mode to ask (session 0)
            // Cap default windowed size at 1440p preserving aspect ratio so 4K desktops stay sharp without blowing VRAM at first boot.
            if (!start_fullscreen && win_h > 1440) {
                win_w = (std::max)(320, static_cast<int>(static_cast<long long>(win_w) * 1440 / win_h));
                win_h = 1440;
            }
            size_src = "auto display";
        }
        wd.width = win_w;
        wd.height = win_h;
        xc2::display::set_boot_window_size(win_w, win_h);
        NXLOG_I("boot", "window %dx%d (%s, %s)", win_w, win_h, play_disp.window_mode.c_str(), size_src);
        if (!nxrt::platform::create_window(wd)) die("cannot create the window");
#ifndef __PROSPERO__
        // Paint the window background black immediately and apply a custom local .ico (if present) for the
        // taskbar, Alt+Tab switcher and title bar before entering fullscreen and creating the swapchain.
        if (HWND hwnd = static_cast<HWND>(nxrt::platform::native_hwnd())) {
            ::SetClassLongPtrW(hwnd, GCLP_HBRBACKGROUND, reinterpret_cast<LONG_PTR>(::GetStockObject(BLACK_BRUSH)));
            const int big_cx = ::GetSystemMetrics(SM_CXICON);
            const int big_cy = ::GetSystemMetrics(SM_CYICON);
            const int sm_cx = ::GetSystemMetrics(SM_CXSMICON);
            const int sm_cy = ::GetSystemMetrics(SM_CYSMICON);
            HINSTANCE hInst = ::GetModuleHandleW(nullptr);
            HICON hBig = static_cast<HICON>(::LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, big_cx, big_cy, LR_DEFAULTCOLOR));
            HICON hSm = static_cast<HICON>(::LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, sm_cx, sm_cy, LR_DEFAULTCOLOR));
            std::string icon_src = (hBig || hSm) ? "embedded PE resource #1" : "";
            if (!hBig && !hSm) {
                static const char* kIconNames[] = {"xc2_icon.ico", "mythra_ns2_301.ico", "mythra_icon.ico"};
                char exe_path[MAX_PATH] = {};
                std::string exe_dir;
                if (::GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
                    exe_dir = exe_path;
                    const size_t sl = exe_dir.find_last_of("\\/");
                    if (sl != std::string::npos) exe_dir.resize(sl + 1);
                    else exe_dir.clear();
                }
                for (const char* nm : kIconNames) {
                    if (file_exists(nm)) { icon_src = nm; break; }
                    if (!exe_dir.empty() && file_exists(exe_dir + nm)) { icon_src = exe_dir + nm; break; }
                }
                if (!icon_src.empty()) {
                    hBig = static_cast<HICON>(::LoadImageA(nullptr, icon_src.c_str(), IMAGE_ICON, big_cx, big_cy, LR_LOADFROMFILE));
                    hSm = static_cast<HICON>(::LoadImageA(nullptr, icon_src.c_str(), IMAGE_ICON, sm_cx, sm_cy, LR_LOADFROMFILE));
                }
            }
            if (hBig) {
                ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hBig));
                ::SetClassLongPtrW(hwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(hBig));
            }
            if (hSm) {
                ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hSm));
                ::SetClassLongPtrW(hwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(hSm));
            }
            if (!icon_src.empty()) {
                NXLOG_I("boot", "window icon loaded from %s", icon_src.c_str());
            }
            if (HDC hdc = ::GetDC(hwnd)) {
                RECT rc{};
                ::GetClientRect(hwnd, &rc);
                ::FillRect(hdc, &rc, static_cast<HBRUSH>(::GetStockObject(BLACK_BRUSH)));
                ::ReleaseDC(hwnd, hdc);
            }
        }
#endif  // !__PROSPERO__ (window icon / GDI paint is Windows-only)
    } else {
        const int hw = static_cast<int>(nxrt::config_get_int("gfx", "window_width", 0));
        const int hh = static_cast<int>(nxrt::config_get_int("gfx", "window_height", 0));
        if (hw >= 1280 && hh >= 720) {
            xc2::display::set_boot_window_size(hw, hh);
        }
    }
    {
        std::string err;
        nxrt::gfx::DeviceDesc dd;
        dd.headless = headless ? 1 : 0;
        gfx_device = nxrt::gfx::Device::create(dd, &err);
        if (!gfx_device) die("graphics device: %s", err.c_str());
        nxrt::gfx::RendererDesc rd;
        rd.headless_width = 1280; rd.headless_height = 720;
        gfx_renderer = nxrt::gfx::Renderer::create(*gfx_device, rd, &err);
        if (!gfx_renderer) die("renderer: %s", err.c_str());
        // Enter borderless/exclusive fullscreen only after the Vulkan device and initial swapchain exist so Windows
        // display/driver hooks cannot deadlock on an un-pumped borderless HWND before Vulkan enumeration (issue #18).
        if (!headless) {
            if (start_borderless) nxrt::platform::set_fullscreen(nxrt::platform::FullscreenMode::Borderless);
            else if (start_exclusive) nxrt::platform::set_fullscreen(nxrt::platform::FullscreenMode::Exclusive);
        }
        // Use play mode's shared FrameLimiter so the F1 overlay, corner FPS counter, present-mode switches and
        // arm_frame_rate all observe the same presented frames.
        frame_limiter = nxrt::play::limiter();
        const xc2::display::RenderIntent ri = xc2::display::resolve_render_intent();
        if (ri.mode > 0 && !nxrt::config_has("gfx", "render_scale") && !nxrt::config_has("gfx", "output_scale")) {
            nxrt::gfx::tuning().game_handles_render_quality.store(true, std::memory_order_relaxed);
        }
        nxrt::nvn::BackendDesc bd;
        bd.device = gfx_device.get();
        bd.renderer = gfx_renderer.get();
        bd.limiter = frame_limiter;
        bd.keep_aspect = play_disp.keep_aspect;
        if (!nxrt::nvn::install_backend(bd)) die("NVN back end failed to start (see the log)");
        if (prepare_only) {
            const bool ok = xc2::boot::run_shader_prepare(false, force_prepare, programs_file);
            nxrt::nvn::shutdown_backend();
            gfx_renderer.reset();
            gfx_device.reset();
            nxrt::shutdown();
            return ok ? 0 : 1;
        }
        if (!headless && nxrt::config_get_bool("nvn", "auto_prepare", true)) {
            bool prep_cancelled = false;
            xc2::boot::run_shader_prepare(true, force_prepare, programs_file, &prep_cancelled);
            if (prep_cancelled || nxrt::platform::quit_requested()) {
                nxrt::nvn::shutdown_backend();
                gfx_renderer.reset();
                gfx_device.reset();
                if (!headless) nxrt::platform::shutdown();
                nxrt::shutdown();
                return 0;
            }
        }
        nxrt::play::StartOptions po;
        po.device = gfx_device.get();
        po.renderer = gfx_renderer.get();
        po.window = !headless;
        po.overlay = !headless;
        po.external_frame_boundary = nxrt::config_get_bool("xc2", "frame_boundary", true);
        nxrt::play::start(po);
        if (!headless) {
            xc2::prompts::set_main_base(kMainBase);
#ifdef XC2_ENHANCEMENTS
            xc2::nav::init(kMainBase);
            xc2::voice::init(kMainBase);
            nxrt::play::set_hud_callback([](const nxrt::gfx::HudCanvas& c) {
                xc2::nav::draw(c);
                xc2::voice::draw(c);
                xc2::party::draw_overlay(c);
                xc2::prompts::tick();
            });
            nxrt::play::set_picker(xc2::nav::make_picker_callbacks());
#else
            nxrt::play::set_hud_callback([](const nxrt::gfx::HudCanvas&) {
                xc2::prompts::tick();
            });
#endif
            nxrt::play::set_live_resolution_query(xc2::display::live_res_query);
            nxrt::play::set_live_resolution_callback(xc2::display::live_res_apply);
        }
    }
    // Input: the hid service reads this source every 5 ms. It is live (keyboard + first gamepad, see LiveInput)
    // and carries the scripted XC2_PRESS presses on top, so a run can be driven by a script, by a human, or both.
    // Must be set after play::start, which installs its own source.
#ifdef XC2_ENHANCEMENTS
    auto input_src = xc2::input::create_live_input(gfx_renderer.get());
    {
        nxrt::hid::InputSnapshot snap{};
        snap.npad[0].connected = true;
        snap.npad[0].style = nxrt::hid::NpadStyle::FullKey;
        snap.npad[9].connected = true;                     // handheld slot: keep it a valid pad too
        snap.npad[9].style = nxrt::hid::NpadStyle::Handheld;
        input_src->set(snap);
        xc2::input::route_set_origin();                    // the origin XC2_ROUTE_OUT and XC2_ROUTE share
        nxrt::hid::set_input_source(input_src);
        std::fprintf(stderr,
                     "input: live keyboard/gamepad on (WASD or arrows = move, IJKL = camera, Space/Enter = A, "
                     "Backspace/Esc = B, U = X, O = Y, Q = L, E = R, 1/2 = ZL/ZR, Tab or + = PLUS, - = MINUS, "
                     "Shift/Ctrl = stick clicks, F12 = screenshot into shots_manual\\\\); XC2_NO_INPUT=1 turns it off\n");
    }
    if (const char* press = std::getenv("XC2_PRESS")) {
        xc2::input::start_scripted_presses(input_src, press);
    }
    if (const char *route = std::getenv("XC2_ROUTE")) {   // a recorded run replayed (tools/run/route.ps1)
        xc2::input::route_start(input_src, route);
    }
#endif  // XC2_ENHANCEMENTS (PS5: DualSense via nxrt hid + ps5 platform layer)
    nxrt::config_set("boot", "link", link.c_str());
    // The guest rtld relocates the images itself; when we skip it (host link + direct entry) the host's relocation must stay.
    nxrt::config_set("boot", "guest_relinks", (link == "host" && entry_mode == "rtld" && !addr_override) ? "1" : "0");
    nxrt::config_set("process", "program_id", "0x0100E95004038000");
    // The "Switch 2 Edition" runs the Switch 1 graphics stack (NVN 3.5.0, Maxwell shaders), so its GPU memory
    // keeps Tegra X1 GOB order: with the Switch 2 order every block-linear texture is scrambled (the 16^3 colour
    // LUT came out green and turned the whole scene cyan - HANDOVER section 15).
    nxrt::config_set("nvn", "gob_switch1", "1");
    // Pacing. The game steps its logic 30 times a second but presents as fast as the host runs (48.9 fps here), so an animated layer
    // (the cloud sea) is sampled at 30 Hz and shown at 48.9 Hz: the cadence never divides, and the eye reads that as judder. The
    // console paces such a title by its present interval; XC2 never asks for one, so [nvn] present_interval_hz supplies the rate and
    // the frame limiter (above) holds it. NXRT_NVN_PRESENT_INTERVAL_HZ=0 turns pacing off, =60 asks for 60.
    if (!nxrt::config_has("nvn", "present_interval_hz")) nxrt::config_set("nvn", "present_interval_hz", "30");
    nxrt::config_set("system", "language", "AmericanEnglish");   // Monolith dev_setting refuses the zh-Hans the host reports
    // The game's own languages (an older launch.env listed American English, which crashes the Event Theater); env wins over config_set.
    _putenv_s("NXRT_TITLE_SUPPORTED_LANGUAGES", "Japanese,BritishEnglish,French,German,Italian,Spanish,Chinese,Taiwanese,Korean,SimplifiedChinese,TraditionalChinese");
    nxrt::config_set("system", "region", "USA");
    // F11 (see LiveInput) traces the next frame; with this default the trace also writes every sampled texture's prepared
    // bytes next to the render target dumps (texdump_f11\t<id>.bin/.txt/.raw), so a hands-on bug report carries its own
    // textures. NXRT_NVN_TRACE_DUMP_TEX overrides the folder; "off" / "-" / an empty value turns the texture dump off (a multi-frame
    // trace would otherwise write tens of thousands of images).
    if (const char *dump_env = std::getenv("NXRT_NVN_TRACE_DUMP_TEX")) {
        const bool off = !*dump_env || !std::strcmp(dump_env, "off") || !std::strcmp(dump_env, "-");
        if (off) nxrt::config_set("nvn", "trace_dump_tex", "");
    } else {
        nxrt::config_set("nvn", "trace_dump_tex", "texdump_f11");
    }

    // 1+2. map and register
    for (const ModEntry &g : module_table()) {
        const std::string path = exefs + "\\" + g.file;
        if (!file_exists(path)) die("module file not found: %s", path.c_str());
        nxrt::LoadOptions lo;
        lo.name = g.file;
        lo.base = g.nx->base;
        std::string err;
        nxrt::Module *m = nxrt::module_load_nso_file(path.c_str(), lo, &err);
        if (!m) die("cannot load %s: %s", path.c_str(), err.c_str());
        if (m->base() != g.nx->base) die("module %s mapped at 0x%llx, lifted for 0x%llx", g.file,
                                         static_cast<unsigned long long>(m->base()), static_cast<unsigned long long>(g.nx->base));
        const nxrt::RegResult r = nxrt::nxmodule_register(m, g.nx, *g.abi);
        if (!r.ok()) die("lifted module %s refused: %s", g.file, r.message.c_str());
        NXLOG_I("boot", "module %s at 0x%llx", g.file, static_cast<unsigned long long>(m->base()));
    }

    // In the DLL build the lifted modules come from the exe, so ask the table rather than naming nxmod_*.
    const auto module_base = [&](const char *name) -> uint64_t {
        for (const ModEntry &g : module_table())
            if (!std::strcmp(g.file, name)) return g.nx->base;
        die("the module table handed to the runtime has no %s", name);
    };
    const uint64_t main_base = module_base("main");
    g_sdk_base = module_base("sdk");
    g_rtld_base = module_base("rtld");

    // Check 3.0.1 vs 3.0.0 BEFORE arm_frame_rate() (which overwrites main+0xf65a44 on 3.0.0).
    // Arm fps BEFORE grass so grass is the outer 0x821b40 wrapper and runs before teardown (>60 fps).
    const bool retail_301 = xc2::fps::is_retail_301(main_base);
    xc2::fps::arm_frame_rate(main_base, frame_limiter);
    if (retail_301 && nxrt::config_get_int("xc2", "fps", 0) > 0) {
        xc2::exposure::arm_301(main_base);
    }
    xc2::display::arm_301(main_base);
    xc2::qte_ring::arm_301(main_base);
    xc2::fps::arm_frame_boundary(main_base);
#ifdef XC2_ENHANCEMENTS
    if (retail_301) {
        xc2::grass::arm_301(main_base);
        xc2::pbr::arm_301(main_base);
    }
    xc2::party::arm_301(main_base);
    if (retail_301) {
        xc2::aegis::arm_301(main_base);
        xc2::physics::arm_301(main_base);
    }
    xc2::wardrobe::arm_301(main_base);
    xc2::weapon_transmog::arm_301(main_base);
    xc2::freecam::arm_301(main_base);
    xc2::env_debug::arm_301(main_base);
    xc2::gfx_enhance::arm_301(main_base);
    xc2::diag::arm_all(main_base);
#endif

    // Debug: log the arguments of Monolith's allocator (the site is compiled in by --sites build\sites-main.txt).
    nxrt::hook_add_entry(g_sdk_base + 0x8f514, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "heap impl: SetHeapSize(out=0x%llx size=0x%llx)\n", (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
        return 0;
    });
    nxrt::hook_add_mid(g_sdk_base + 0x8f52c, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "heap impl: svcSetHeapSize result=0x%x\n", static_cast<uint32_t>(c->x[0]));
        return 0;
    });
    nxrt::hook_add_entry(g_sdk_base + 0x8e514, [](Ctx*, uint64_t, void*) -> int {
        *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(g_sdk_base + 0x92ccf0)) = g_main_handle;
        std::fprintf(stderr, "boot: boot-parameter hook wrote g_OsBootParamter[0] = 0x%x\\n", g_main_handle);
        return 0;
    });
    // XC2_301_BOOTPARAM=1 (HANDOVER 89): the retail 3.0.1 sdk keeps the main thread's handle in a boot parameter block. Its
    // thread manager ctor (sdk+0x170030, an entry site in build\sites-sdk.txt) reads *(*(sdk+0xe75408)) as that handle, and the
    // block's first word is 0 on our loader path, so every handle comparison degenerates: GetThreadPriority(0)/GetThreadId(0)
    // fail, and once 0 is answered with the calling thread,
    // nn::os::detail::InternalCriticalSectionImplByHorizon::IsLockedByCurrentThread() says "locked by me" and
    // nn::diag::detail::AbortImpl runs (measured: the abort predicate resolves through import slot 0xe7cba0). Writing the handle
    // main_thread_adopt gave the main thread into the block before the ctor reads it makes both correct.
    if (std::getenv("XC2_301_BOOTPARAM")) {
        nxrt::hook_add_entry(g_sdk_base + 0x170030, [](Ctx*, uint64_t, void*) -> int {
            const uint64_t pptr = g_sdk_base + 0xe75408;
            uint64_t block = 0;
            if (nxrt::mem::is_mapped(pptr, 8))
                std::memcpy(&block, reinterpret_cast<const void*>(static_cast<uintptr_t>(pptr)), 8);
            if (block && nxrt::mem::is_mapped(block, 4)) {
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(block)), &g_main_handle, 4);
                static std::atomic<int> n{0};
                if (n.fetch_add(1) == 0)
                    NXLOG_W("boot", "3.0.1 boot parameter block 0x%llx: main thread handle 0x%x written",
                            static_cast<unsigned long long>(block), g_main_handle);
            }
            return 0;
        }, nullptr);
        NXLOG_W("boot", "3.0.1 boot parameter hook armed at sdk+0x170030 (XC2_301_BOOTPARAM)");
    }
    // XC2_301_VAMM=1 (HANDOVER 90): the retail sdk's virtual address memory manager is enabled (GetInfo(16)
    // SystemResourceSize is non-zero), but nothing in this ExeFS calls nn::os::detail::VammManager::InitializeIfEnabled: it is
    // exported for other modules and no module here imports it, so VammManager::AllocateAddressRegion (sdk+0x16dcc0) reads the
    // address-space allocator at manager+0x40 == null and the game ends up memsetting the null region it got back (host AV).
    // Call the initializer once, right before the first AllocateAddressRegion, with the manager that call was handed - what
    // nn::os::Initialize does on the console. The whole register context is put back afterwards.
    if (std::getenv("XC2_301_VAMM")) {
        nxrt::hook_add_entry(g_sdk_base + 0x16dcc0, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t mgr = c->x[0];
            uint64_t inited = 0;
            if (nxrt::mem::is_mapped(mgr + 0x40, 8))
                std::memcpy(&inited, reinterpret_cast<const void*>(static_cast<uintptr_t>(mgr + 0x40)), 8);
            {
                static std::atomic<int> n{0};
                if (n.fetch_add(1) < 4)
                    NXLOG_I("boot", "VammManager::AllocateAddressRegion(mgr 0x%llx, out 0x%llx, size 0x%llx), +0x40 = 0x%llx",
                            static_cast<unsigned long long>(mgr), static_cast<unsigned long long>(c->x[1]),
                            static_cast<unsigned long long>(c->x[2]), static_cast<unsigned long long>(inited));
            }
            if (!inited) {
                static std::atomic<int> n{0};
                const Ctx saved = *c;
                c->x[0] = mgr;
                nxrt::dispatch_call(c, g_sdk_base + 0x16daa0);
                *c = saved;
                uint64_t after = 0;
                if (nxrt::mem::is_mapped(mgr + 0x40, 8))
                    std::memcpy(&after, reinterpret_cast<const void*>(static_cast<uintptr_t>(mgr + 0x40)), 8);
                if (n.fetch_add(1) == 0)
                    NXLOG_W("boot", "VammManager 0x%llx: InitializeIfEnabled called, +0x40 0x%llx -> 0x%llx",
                            static_cast<unsigned long long>(mgr), static_cast<unsigned long long>(inited),
                            static_cast<unsigned long long>(after));
            }
            return 0;
        }, nullptr);
        NXLOG_W("boot", "VAMM init hook armed at sdk+0x16dcc0 (XC2_301_VAMM)");
    }
    // rtld 0x1470: flag-setting helper (writes 1 at rtld+0x3000, returns to its caller). Handled in the host.
    nxrt::hook_add_entry(g_rtld_base + 0x1470, [](Ctx*, uint64_t, void*) -> int {
        *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(g_rtld_base + 0x3000)) = 1;
        std::fprintf(stderr, "rtld: flag helper -> [rtld+0x3000] = 1\n");
        return 1;
    });
    nxrt::hook_add_entry(main_base + 0x77ef28, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "MM: initialize(this=0x%llx)\n", (unsigned long long)c->x[0]); return 0; });
    nxrt::hook_add_entry(main_base + 0x77f770, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "MM: create(name=0x%llx)\n", (unsigned long long)c->x[0]); return 0; });
    nxrt::hook_add_entry(main_base + 0x77ff84, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "MM: create(h=0x%x size=0x%llx name=0x%llx type=0x%llx)\n",
                     static_cast<uint32_t>(c->x[0]), (unsigned long long)c->x[1], (unsigned long long)c->x[2], (unsigned long long)c->x[5]); return 0; });
    nxrt::hook_add_entry(main_base + 0x77fc6c, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "MM: create x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx x4=0x%llx x5=0x%llx\n",
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
                     (unsigned long long)c->x[3], (unsigned long long)c->x[4], (unsigned long long)c->x[5]); return 0; });
    nxrt::hook_add_entry(main_base + 0x77fb44, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "MM: Region::initialize x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx x4=0x%llx x5=0x%llx\n",
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
                     (unsigned long long)c->x[3], (unsigned long long)c->x[4], (unsigned long long)c->x[5]); return 0; });
    nxrt::hook_add_entry(0x7100781798ull, [](Ctx* c, uint64_t, void*) -> int {
        std::fprintf(stderr, "ml alloc: x0=%llx x1=%llx x2=%llx x3=%llx x4=%llx lr=%llx\n",
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
                     (unsigned long long)c->x[3], (unsigned long long)c->x[4], (unsigned long long)c->x[30]);
        return 0;
    });
    // XC2_301_OPUS=1: the hardware Opus decoder replaced by the SDK's own software one (x2_opus301.cpp, HANDOVER 90).
#ifdef __PROSPERO__
    // PS5 has no hardware Opus / nn::audio sink: always install the software
    // bridges (XC3 base installs unconditionally; env gates are PC-dev only).
    xc2_opus301_install();
    xc2_audio301_install();
#else
    if (std::getenv("XC2_301_OPUS")) xc2_opus301_install();
    if (std::getenv("XC2_301_AUDIO")) xc2_audio301_install();
#endif
    // The game reaches NVN only through `nvnBootstrapLoader` (an sdk export): force it to the host NVN shell.
    nxrt::module_override_symbol("nvnBootstrapLoader");
    if (const uint64_t def = nxrt::nxmodule_find_export("nvnBootstrapLoader"))
        if (nxrt::HleFn fn = nxrt::hle_lookup("nvnBootstrapLoader")) nxrt::fn_register(def, fn);

    // 3. link
    if (link == "host") {
        if (!nxrt::module_link_all()) die("linking the modules failed (see the log)");
    } else {
        nxrt::module_protect_all();
    }

    // 4. the guest main thread (main.npdm: 1 MiB, priority 44, core 0)
    const uint64_t stack = static_cast<uint64_t>(nxrt::config_get_int("boot", "main_stack_kb", 1024)) << 10;
    const uint32_t h = nxrt::kernel::main_thread_adopt(stack, "main");
    if (!h) die("cannot create the main thread");
    Ctx *ctx = nxrt::kernel::current_ctx();

    // 5. The console path enters rtld at 0x7700000000; the experiments below skip rtld.
    uint64_t entry = entry_mode == "main" ? (main_base + 0x69fb7c) : module_base("rtld");
    if (addr_override) entry = addr_override;
    g_main_handle = h;   // the SDK boot-parameter hook (ThreadManagerImplByHorizon) needs it
    uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0;
    if (entry_mode == "rtld") {
        // Horizon's loader passes the main thread handle in x1 to rtld
        // (XC3 base does the same). Leaving it 0 svcBreaks in sdk init on
        // PS5 hardware (boots 1-2, 2026-12-26).
        a1 = h;
    }
    if (entry_mode == "start") {
        // XC3-base entry (hardware-verified there), ported as the fallback
        // if rtld entry keeps svcBreaking in sdk init: nn::init::Start(
        // main thread handle, arg block, rtld startup, init, fini). Start
        // calls nnosInitialize/nninitStartup, then init, then nnMain.
        // Resolve Start by symbol: the old upstream offset (sdk+0x68668)
        // and its 4-arg convention were never verified on this sdk.
        entry = nxrt::nxmodule_find_export("_ZN2nn4init5StartEmmPFvvES2_S2_");
        if (!entry) die("entry_mode=start: nn::init::Start not found in sdk exports");
        NXLOG_I("boot", "entry_mode=start: nn::init::Start at sdk+0x%llx",
                static_cast<unsigned long long>(entry - module_base("sdk")));
        a0 = h;
        a1 = 0;  // no console process arguments
        a2 = module_base("rtld") + 0x1c64;  // rtld startup callback (XC3 base; same rtld build)
        a3 = nxrt::hle_register("xc2_run_initializers", [](Ctx *c) {
            // Every SDK-built DSO's DT_INIT already walks its init_array.
            for (const char *name : {"sdk", "subsdk3", "subsdk2", "subsdk1", "subsdk0", "main"}) {
                nxrt::Module *m = nxrt::module_by_name(name);
                if (!m || !nxrt::fn_lookup(m->init_function())) die("missing initializer for %s", name);
                NXLOG_I("boot", "running %s DT_INIT (%zu constructors)", name, m->init_array().size());
                const Ctx saved = *c;
                nxrt::dispatch_call(c, m->init_function());
                *c = saved;
            }
        });
        a4 = nxrt::hle_register("xc2_run_finalizers", [](Ctx *c) {
            for (const char *name : {"main", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "sdk"}) {
                nxrt::Module *m = nxrt::module_by_name(name);
                if (!m || !nxrt::fn_lookup(m->fini_function())) die("missing finalizer for %s", name);
                const Ctx saved = *c;
                nxrt::dispatch_call(c, m->fini_function());
                *c = saved;
            }
        });
    }
    if (!nxrt::fn_lookup(entry)) die("the lifted module has no function at 0x%llx", (unsigned long long)entry);
    ctx->x[0] = a0;
    ctx->x[1] = a1;
    ctx->x[2] = a2;
    ctx->x[3] = a3;
    ctx->x[4] = a4;
    ctx->x[30] = 0;
    NXLOG_I("boot", "entering guest at 0x%llx (mode %s, main thread handle 0x%x)",
            static_cast<unsigned long long>(entry), entry_mode.c_str(), h);
    nxrt::log_flush();  // boots 7/8: crash tail lost to buffering
    nxrt::dispatch_call(ctx, entry);
    NXLOG_I("boot", "the entry function returned (x0 = 0x%llx)", static_cast<unsigned long long>(ctx->x[0]));
    nxrt::kernel::main_thread_release();
    xc2::prompts::shutdown();
    nxrt::shutdown();
    return static_cast<int>(ctx->x[0] & 0xff);
}
