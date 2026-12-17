#include "cp2077_runner.hpp"
#include "bink_trace.hpp"
#include "cp2077_cvars.hpp"
#include "cp2077_markers.hpp"
#include "cp2077_memory_budget.hpp"
#include "turnip_render_mode.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <iterator>
#include <link.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <time.h>
#include <unordered_map>
#include <sys/mman.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <unordered_set>
#include <vector>

#include "../audio/audio_shim.hpp"
#include "../core/device_info.hpp"
#include "../core/logger.hpp"
#include "../core/trampoline_pool.hpp"
#include "../darwin/darwin_abi.hpp"
#include "../darwin/darwin_crt.hpp"
#include "../darwin/darwin_sync.hpp"
#include "../darwin/libcxx_bridge.hpp"
#include "../darwin/thread_policy.hpp"
#include "../frameworks/frameworks_core.hpp"
#include "../frameworks/frameworks_ext.hpp"
#include "../graphics/metal/metal_api.hpp"
#include "../graphics/metal/metal_shaders.hpp"
#include "../graphics/framegen/lsfg_host.hpp"
#include "../graphics/vulkan/gpu_turbo.hpp"
#include "../graphics/vulkan/perf_hint.hpp"
#include "../graphics/metal/spirv_relaxed.hpp"
#include "../graphics/vulkan/vk_context.hpp"
#include "../loader/dyld_compat.hpp"
#include "../loader/symbol_resolver.hpp"
#include "../objc/objc_runtime.hpp"

extern "C" void darwin_set_reported_memory(uint64_t bytes);  // darwin_sysctl_env.cpp
extern "C" uint64_t darwin_reported_memory_override();       // darwin_sysctl_env.cpp: 0 = the device's RAM

extern "C" void darwin_set_qos_mapping_enabled(bool enabled);  // darwin_threads.cpp
extern "C" void darwin_set_game_services_enabled(bool enabled);  // darwin_sysctl_env.cpp

// Calls fn(arg) with the stack pointer at stack_top (16-byte aligned) and returns on the caller's stack. An ordinary
// out-of-line call for the compiler (every caller-saved register, v0-v31 included, is clobbered as by any call;
// x19 / x29 / x30 are saved here), with CFI through the frame pointer so unwinders (C++ exceptions, debuggerd)
// get from the new stack back to the caller's. It replaced inline asm whose register inputs and clobber list the
// compiler could not fully see (x4 / x5 inputs left as if unchanged, v-registers undeclared).
extern "C" void cyp_call_on_stack(void* arg, void (*fn)(void*), void* stack_top);
#if defined(__aarch64__)
__asm__(
    ".text\n"
    ".p2align 2\n"
    ".global cyp_call_on_stack\n"
    ".hidden cyp_call_on_stack\n"
    ".type cyp_call_on_stack, %function\n"
    "cyp_call_on_stack:\n"
    "  .cfi_startproc\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  .cfi_def_cfa_offset 32\n"
    "  .cfi_offset w30, -24\n"
    "  .cfi_offset w29, -32\n"
    "  str x19, [sp, #16]\n"
    "  .cfi_offset w19, -16\n"
    "  mov x29, sp\n"
    "  .cfi_def_cfa w29, 32\n"
    "  mov x19, sp\n"
    "  mov sp, x2\n"
    "  blr x1\n"
    "  mov sp, x19\n"
    "  ldr x19, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  .cfi_def_cfa wsp, 0\n"
    "  .cfi_restore w19\n"
    "  .cfi_restore w29\n"
    "  .cfi_restore w30\n"
    "  ret\n"
    "  .cfi_endproc\n"
    ".size cyp_call_on_stack, .-cyp_call_on_stack\n");
#else
extern "C" void cyp_call_on_stack(void* arg, void (*fn)(void*), void*) { fn(arg); }
#endif

namespace cyport::game {
namespace {

constexpr const char* kTag = "CYP_RUN";
loader::DyldRuntime* g_dyld_for_crash = nullptr;
char g_crash_dump_dir[512] = {};  // folder of the log file: crash_*.spv go there (set before handlers)

#include "cp2077_runner_crash_report.inl"

void ensure_dir(const std::string& path) {
    if (path.empty()) return;
    std::string cur;
    cur.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        if ((path[i] == '/' || i + 1 == path.size()) && cur.size() > 1) {
            ::mkdir(cur.c_str(), 0755);
        }
    }
}

#include "cp2077_runner_game_compat.inl"

#include "cp2077_runner_frame_diagnostics.inl"

// The static initializers and main() of the game, run on the game's own stack through cyp_call_on_stack.
struct GameStart {
    loader::DyldRuntime* dyld;
    TrampolinePool* trampolines;
    int (*entry)(int, char**, char**, char**);
    int argc;
    char** argv;
    char** envp;
    char** apple;
    int ret;
};

void run_game_on_stack(void* p) {
    auto* g = static_cast<GameStart*>(p);
    CYP_LOGI(kTag, "Running static initializers...");
    g->dyld->run_all_initializers();
    CYP_LOGI(kTag, "Static initializers completed! Trampoline stubs: %zu", g->trampolines->stub_count());
    gfx::metal::set_startup_stage(gfx::metal::StartupStage::GameStarting);
    CYP_LOGI(kTag, "Calling LC_MAIN entry @ %p (64 MiB stack)...", reinterpret_cast<void*>(g->entry));
    g->ret = g->entry(g->argc, g->argv, g->envp, g->apple);
}

// --- Start-up steps of run_cp2077, in the order it calls them -----------------------------------------------------

// The log file, with stdout / stderr redirected into it. Returns the log folder, which is also kept in
// g_crash_dump_dir for the crash handlers; empty without a log file.
std::string start_logging(const RunnerConfig& cfg) {
    set_min_log_level(cfg.min_log_level);
    if (cfg.log_file_path.empty()) return {};
    const auto slash = cfg.log_file_path.rfind('/');
    if (slash != std::string::npos) {
        ensure_dir(cfg.log_file_path.substr(0, slash));
        const size_t n = std::min(slash, sizeof(g_crash_dump_dir) - 1);
        std::memcpy(g_crash_dump_dir, cfg.log_file_path.data(), n);
        g_crash_dump_dir[n] = '\0';
    }
    if (enable_file_logging(cfg.log_file_path.c_str(), true)) {
        if (cfg.redirect_stdio_to_log && get_log_file_fd() >= 0) {
            dup2(get_log_file_fd(), STDOUT_FILENO);
            dup2(get_log_file_fd(), STDERR_FILENO);
        }
    }
    return std::string(g_crash_dump_dir);
}

#define CYP_STR_IMPL(x) #x
#define CYP_STR(x) CYP_STR_IMPL(x)
#ifdef CYP_BUILD_VERSION_RAW
#define CYP_BUILD_VERSION CYP_STR(CYP_BUILD_VERSION_RAW)
#else
#define CYP_BUILD_VERSION "dev"
#endif

struct GamePaths {
    std::string bundle_dir;
    std::string exe_path;
};

// Logs the start banner. Sets up what the game expects of its process: HOME, TMPDIR, the working directory, the
// macOS paths mapped to Android ones, and the screen it sees.
GamePaths prepare_process(const RunnerConfig& cfg) {
    GamePaths paths;
    paths.bundle_dir = cfg.app_bundle_dir.empty() ? (cfg.game_root + "/Cyberpunk2077.app") : cfg.app_bundle_dir;
    paths.exe_path = cfg.exe_path.empty() ? (paths.bundle_dir + "/Contents/MacOS/Cyberpunk2077") : cfg.exe_path;
    const std::string home_dir = cfg.data_dir + "/home";
    const std::string tmp_dir = cfg.data_dir + "/tmp";
    ensure_dir(cfg.data_dir);
    ensure_dir(home_dir);
    ensure_dir(tmp_dir);

    CYP_LOGI(kTag, "=== CyPort-Android " CYP_BUILD_VERSION " Launching Cyberpunk 2077 ===");
    // Which phone this log comes from (testers run other phones): model, SoC, RAM, Android, cores, CPU features.
    device::log_device_banner();
    CYP_LOGI(kTag, "game_root=%s", cfg.game_root.c_str());
    CYP_LOGI(kTag, "exe_path=%s", paths.exe_path.c_str());
    CYP_LOGI(kTag, "data_dir=%s", cfg.data_dir.c_str());
    CYP_LOGI(kTag, "window=%p (%ux%u), alarm=%us, run_loop_max=%ums", static_cast<void*>(cfg.window), cfg.width,
             cfg.height, cfg.alarm_seconds, cfg.run_loop_max_ms);
    // What archive/ holds as this process lists it (case, counts, names): runs where the game opened only some
    // archives although the launcher's check found them all (log cyport_20261203_162116).
    darwin::log_game_archive_tree(cfg.game_root);

    setenv("HOME", home_dir.c_str(), 1);
    setenv("TMPDIR", tmp_dir.c_str(), 1);
    if (::chdir(cfg.game_root.c_str()) != 0) {
        CYP_LOGW(kTag, "chdir('%s') failed (errno=%d)", cfg.game_root.c_str(), errno);
    }

    darwin::set_path_mappings(cfg.game_root, cfg.data_dir);
    frameworks::set_app_paths(paths.bundle_dir, cfg.data_dir);
    frameworks::set_run_loop_max_ms(cfg.run_loop_max_ms);
    // The game has no UserSettings.json resolution of its own here and renders at the size of the screen it sees
    // (NSScreen / NSWindow / CGDisplay modes); CAMetalLayer drawables start at that size. The launcher's resolution
    // choice arrives as cfg.width x cfg.height (the Android surface is fixed to the same size).
    frameworks::DisplayConfig dc = frameworks::get_display_config();
    dc.width = cfg.width;
    dc.height = cfg.height;
    frameworks::set_display_config(dc);
    CYP_LOGI(kTag, "Render resolution (game screen): %ux%u", dc.width, dc.height);
    return paths;
}

// Markers that switch something outside the Metal layer: autorelease pools, QoS mapping, the GOG shim. Before the
// ObjC runtime and the Darwin layer are registered.
void apply_marker_switches(const MarkerSettings& m) {
    if (m.no_autorelease) objc::set_autorelease_enabled(false);
    if (m.no_qos) darwin_set_qos_mapping_enabled(false);
    if (m.raw_galaxy) darwin_set_game_services_enabled(true);
}

// A/B switches of the runtime audit (launcher debug mode, "Runtime A/B"; docs/runtime-audit.md): set before any game
// thread exists, the device or the ObjC runtime. The Metal layer's go into `mdo`. Logs the "Runtime A/B" line.
void apply_ab_switches(const RunnerConfig& cfg, gfx::metal::MetalDebugOptions& mdo) {
    const uint32_t f = cfg.ab_flags;
    auto bit = [f](uint32_t b) { return (f & b) != 0; };
    mdo.legacy_recording_lock = bit(RunnerConfig::kAbLegacyRecordingLock);
    mdo.legacy_record_paths = bit(RunnerConfig::kAbLegacyRecordPaths);
    mdo.legacy_rwlock = bit(RunnerConfig::kAbLegacyRwlock);
    mdo.legacy_private_mapped = bit(RunnerConfig::kAbLegacyPrivateMapped);  // M2
    darwin::set_legacy_sync(bit(RunnerConfig::kAbLegacyDarwinSync));
    // Thread policy matrix (docs/runtime-audit.md D4, D2, V2): logged by the darwin layer ("Thread policy" line) and by
    // ADPF ("ADPF (P1): ... measure").
    darwin::set_runtime_thread_policy(!bit(RunnerConfig::kAbLegacyRuntimeThreads));
    darwin::set_big_core_affinity(bit(RunnerConfig::kExpBigCoreAffinity));
    darwin::set_staged_yield(bit(RunnerConfig::kExpStagedYield));
    darwin::set_reported_cpu_count(static_cast<int>(RunnerConfig::exp_cpu_count(f)));
    gfx::vk::perf_hint::set_legacy_measure(bit(RunnerConfig::kAbLegacyAdpfMeasure));
    audio::set_legacy_spatial_output(bit(RunnerConfig::kAbLegacySpatialAudio));  // O2
    // R11: device-level entry points from vkGetDeviceProcAddr (old = loader trampolines); read when the device is made.
    gfx::vk::set_device_dispatch(!bit(RunnerConfig::kAbLegacyVkDispatch));
    // O4/O10: the old ObjC paths; read when the ObjC runtime is registered.
    objc::set_legacy_paths(bit(RunnerConfig::kAbLegacyObjc));
    // M1/M3 (old = own allocations + P10) is set on the VkContext in init_vulkan.

    auto old_new = [&bit](uint32_t b) { return bit(b) ? "OLD" : "new"; };
    auto on_off = [&bit](uint32_t b) { return bit(b) ? "ON" : "off"; };
    const uint32_t cpus = RunnerConfig::exp_cpu_count(f);
    char cpu_text[24];
    if (cpus != 0) {
        std::snprintf(cpu_text, sizeof(cpu_text), "%u", cpus);
    } else {
        std::snprintf(cpu_text, sizeof(cpu_text), "system");
    }
    CYP_LOGI("CYP_RUN", "Runtime A/B (launcher debug mode, flags 0x%x): recording lock %s, its shared mode %s "
             "(rwlock = OLD), Darwin semaphores and os_unfair_lock %s, recording paths %s, ObjC paths %s, "
             "ADPF measure %s, runtime thread priority %s, audio output %s, Vulkan dispatch %s, Private "
             "buffers %s, memory allocation %s, shader module identifiers %s | experiments: "
             "big-core affinity %s, staged sched_yield %s, robustImageAccess off %s, 8 GB phone simulation %s, "
             "CPU count told to the game %s",
             f, old_new(RunnerConfig::kAbLegacyRecordingLock), old_new(RunnerConfig::kAbLegacyRwlock),
             old_new(RunnerConfig::kAbLegacyDarwinSync), old_new(RunnerConfig::kAbLegacyRecordPaths),
             old_new(RunnerConfig::kAbLegacyObjc), old_new(RunnerConfig::kAbLegacyAdpfMeasure),
             old_new(RunnerConfig::kAbLegacyRuntimeThreads), old_new(RunnerConfig::kAbLegacySpatialAudio),
             old_new(RunnerConfig::kAbLegacyVkDispatch), old_new(RunnerConfig::kAbLegacyPrivateMapped),
             old_new(RunnerConfig::kAbLegacyAllocation), old_new(RunnerConfig::kAbLegacyModuleIds),
             on_off(RunnerConfig::kExpBigCoreAffinity),
             on_off(RunnerConfig::kExpStagedYield),
             on_off(RunnerConfig::kExpNoRobustImage), on_off(RunnerConfig::kExpRam8Gb), cpu_text);
}

// Options of the Metal layer: shader dump folder, launcher switches, A/B switches, markers, the RelaxedPrecision
// experiment and the shader / pipeline cache folders.
void configure_metal(const RunnerConfig& cfg, const MarkerSettings& m) {
    gfx::metal::MetalDebugOptions mdo;
    mdo.dump_dir = cfg.shader_dump_dir;
    if (mdo.dump_dir.empty() && !cfg.log_file_path.empty()) {
        std::string stem = cfg.log_file_path;
        if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".log") == 0) stem.resize(stem.size() - 4);
        mdo.dump_dir = stem + "_shaders";
    }
    mdo.dump_all_fallback_air = cfg.shader_debug;
    mdo.swap_fullscreen_debug_vs = cfg.shader_debug;
    mdo.perf_diagnostics = cfg.perf_diagnostics;
    mdo.perf_diag_source = m.no_perf_diag ? 2 : m.perf_diag ? 1 : 0;
    mdo.rp_narrow_deps = m.rp_narrow_deps;
    apply_ab_switches(cfg, mdo);

    mdo.gpu_breadcrumbs = cfg.gpu_breadcrumbs || m.breadcrumbs_next_run;
    CYP_LOGI(kTag, "GPU breadcrumbs: %s", cfg.gpu_breadcrumbs ? "forensic, every run (launcher Debug switch; slower)"
                                          : m.breadcrumbs_next_run
                                              ? "forensic, this run only (the previous run lost the GPU device; slower)"
                                              : "off (timestamps in 1 of 8 frames; launcher Debug -> \"GPU breadcrumbs\" "
                                                "for DEVICE_LOST hunting)");
    mdo.gbuffer_null_fs = m.gbuffer_null_fs;
    mdo.gbuffer_null_vs = m.gbuffer_null_vs;
    mdo.heap_placement = m.heap_placement;
    mdo.heap_aliasing = m.heap_aliasing;
    // docs/memory-8gb.md: below 10 GiB of game memory (an 8 GB phone on Auto, the 8/6/4 GB settings, the 8 GB phone
    // simulation) MTLHeap placement + aliasing is on by default: -85..-170 MiB in the world, -343 MiB in the menu
    // (log 140155). Known risk: one short black flash on a wall in that run, not explained (docs/workarounds.md).
    if (!m.heap_placement && !m.heap_placement_off && membudget::compute().low_memory_mode) {
        mdo.heap_placement = true;
        mdo.heap_aliasing = true;
        mdo.heap_small_blocks = true;
        CYP_LOGI(kTag, "Low-memory mode: MTLHeap placement + aliasing on, 16 MiB heap blocks (marker "
                 "cyport_heap_placement with \"off\" turns it off)");
    }
    mdo.texture_pool = m.texture_pool;
    mdo.shader_modules_on_disk = m.shader_modules_on_disk;
    mdo.async_render_pso = m.async_render_pso;
    mdo.pipeline_library = m.pipeline_library;
    mdo.compute_precompile = m.compute_precompile;
    mdo.sync_test_sites = m.sync_test_sites;
    mdo.sync_test_serial = m.sync_test_serial;
    mdo.args_ring_delay = m.args_ring_delay;
    mdo.split_indexed_draws = m.split_indexed_draws;  // logged by the Metal layer once the GPU is known
    mdo.split_indexed_threshold = m.split_indexed_threshold;
    mdo.draw_fence = m.draw_fence;
    mdo.draw_fence_min = m.draw_fence_min;
    mdo.mali_draw_records = m.mali_draw_records;  // ARM Mali only (ensure_bindless_infra)
    // The launcher's Debug A/B switch does the same as the marker file (default 16 presents); the file's N wins.
    if (mdo.args_ring_delay == 0 && (cfg.ab_flags & RunnerConfig::kExpArgsRingDelay) != 0) {
        mdo.args_ring_delay = 16;
        CYP_LOGW(kTag, "Args ring delay: chunks stay idle %u presents before reuse (launcher A/B switch)",
                 mdo.args_ring_delay);
    }
    mdo.depth_clamp = m.depth_clamp;
    mdo.force_shader_quirks = m.shader_quirks;
    gfx::metal::set_relaxed_precision(m.relaxed_precision, m.relaxed_shaders.c_str());
    CYP_LOGI("CYP_RUN", "MetalFX Frame Interpolation is reported as supported; the generator is a launcher / in-game "
             "setting (\"Game frame generation\" lines), every generator interpolates");

    // SPIR-V modules and the VkPipelineCache share one versioned folder
    // (<data_dir>/shader_cache/v<kShaderCacheVersion>/); see metal_shaders.hpp.
    const std::string cache_dir = gfx::metal::init_shader_disk_cache(
        cfg.data_dir + "/shader_cache", cfg.vk_driver_lib.empty() ? std::string("system") : cfg.vk_driver_lib);
    if (!cache_dir.empty() && !m.stub_shaders.empty()) {
        CYP_LOGW("CYP_RUN", "cyport_stub_shaders: %u shaders run as stubs",
                 gfx::metal::add_forced_stub_shaders(m.stub_shaders));
    }
    if (!cache_dir.empty()) {
        // IR3_SHADER_DEBUG changes the code ir3 generates, but nothing guarantees it is part of Turnip's pipeline
        // cache key: a cache filled without the flag would hand back the old binaries and hide its effect.
        // The same holds for cyport_tu_extra (TU_DEBUG flags such as push_consts_per_stage change how constants
        // are loaded): its own cache file, so an A/B never runs binaries built for the other setting.
        auto clean = [](const std::string& in) {
            std::string out;
            for (char c : in) {
                const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
                out.push_back(alnum ? c : '-');
            }
            return out;
        };
        const std::string suffix = clean(cfg.ir3_shader_debug);
        const std::string tu_suffix = clean(m.tu_extra);
        std::string name = "/vk_pipeline_cache";
        if (!suffix.empty()) name += "_ir3-" + suffix;
        if (!tu_suffix.empty()) name += "_tu-" + tu_suffix;
        mdo.pipeline_cache_path = cache_dir + name + ".bin";
    }
    // Version independent (init_shader_disk_cache only prunes v<N> folders): survives translator bumps.
    mdo.pso_library_dir = cfg.data_dir + "/shader_cache/pso_library";
    ::unlink((cfg.data_dir + "/vk_pipeline_cache.bin").c_str());  // pre-versioning location
    gfx::metal::set_debug_options(mdo);
}

// The Vulkan driver and what it reads when it loads: GPU turbo, Mesa's log capture, TU_DEBUG (sysmem on Turnip),
// GPU traces, TU_AUTOTUNE_ALGO, IR3_SHADER_DEBUG. Before the driver library is loaded.
gfx::vk::VkDriverConfig configure_driver(const RunnerConfig& cfg, const MarkerSettings& m) {
    // KEEP AWAKE of a killed earlier run is still in force unless this run wants it again.
    if (cfg.gpu_turbo != gfx::vk::kGpuTurboKeepAwake) gfx::vk::reset_stale_gpu_power();
    if (cfg.gpu_turbo != gfx::vk::kGpuTurboOff) gfx::vk::set_gpu_turbo(cfg.gpu_turbo);
    gfx::vk::VkDriverConfig vk_driver;
    vk_driver.driver_dir = cfg.vk_driver_dir;
    vk_driver.driver_lib = cfg.vk_driver_lib;
    // Before the driver library is loaded (Mesa reads these on its first message / first traced command buffer).
    ::setenv("MESA_LOG", "file", 1);  // file only: not into logcat as well
    start_mesa_capture("Driver messages", "MESA_LOG_FILE");
    bool tu_perf = false;  // the flag "perf" itself ("perfc" / "perfcraw" are counters)
    bool tu_mode = false;  // "gmem" / "sysmem": the user picked how Turnip renders passes
    for (size_t b = 0; b <= cfg.tu_debug.size();) {
        size_t e = cfg.tu_debug.find_first_of(",: ", b);
        if (e == std::string::npos) e = cfg.tu_debug.size();
        tu_perf = tu_perf || cfg.tu_debug.compare(b, e - b, "perf") == 0;
        tu_mode = tu_mode || cfg.tu_debug.compare(b, e - b, "gmem") == 0 ||
                  cfg.tu_debug.compare(b, e - b, "sysmem") == 0;
        b = e + 1;
    }
    // Turnip draws a render pass either straight into memory (sysmem) or tile by tile in on-chip memory (GMEM), chosen
    // per pass. On Mesa_Turnip_v27.0.0-20261123-A8xx some GMEM passes (depth-only clear + store, e.g. 1024x1024 D16)
    // leave wrong content for single frames: distant buildings, the banner and palms at the Dogtown border go dark /
    // dotted as if in shadow, more often at higher frame rates; Qualcomm's driver is clean. TU_DEBUG=sysmem alone
    // removes it (user, 2026-11-27); none of our passes does anything GMEM-only (no vertex-shader side effects, no
    // layered rendering, full render area; docs/workarounds.md). sysmem costs no frame time here: render passes were
    // ~3 ms faster with it (docs/optimization-audit-2.md, 0.1.142). So a Turnip run gets "sysmem" unless TU_DEBUG already
    // names gmem / sysmem or the marker file cyport_turnip_gmem (next to the game folder) gives the choice back to
    // Turnip, e.g. to retest a newer driver. The driver is recognised by its folder / library name like the launcher
    // does (DriverStore.isMesa); TU_DEBUG is ignored by other drivers anyway.
    std::string tu_debug = cfg.tu_debug;
    {
        std::string drv = cfg.vk_driver_dir + "/" + cfg.vk_driver_lib;
        for (char& c : drv) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool turnip = !cfg.vk_driver_lib.empty() &&
                            (drv.find("freedreno") != std::string::npos || drv.find("turnip") != std::string::npos);
        // Gen8 V39 (2026-12-08): 0.1.306 let Turnip choose GMEM there. It survived 20 min in a light corridor, but
        // a dense bar scene hit DEVICE_LOST twice within minutes, and the A8xx Turnip builds themselves still say
        // "GMEM rendering produces glitchy picture on A830 (write page faults)" up to Mainline v31. A GPU write page
        // fault is a DEVICE_LOST, so sysmem is forced on every Turnip again; the marker cyport_turnip_gmem or the
        // launcher A/B switch still gives the choice back to Turnip (the GMEM fps gain was never measured against a
        // clean sysmem base: that 59.4 fps run had forensic breadcrumbs on).
        const auto mode = turnip_mode::decide(turnip, tu_mode, m.turnip_gmem,
                                              (cfg.ab_flags & RunnerConfig::kExpTurnipAuto) != 0, m.turnip_sysmem);
        if (mode != turnip_mode::Mode::Untouched) {
            if (mode == turnip_mode::Mode::DriverChooses) {
                CYP_LOGW(kTag, "Turnip picks GMEM or sysmem per render pass itself (%s); A830 GMEM is known to "
                         "page-fault in dense scenes",
                         m.turnip_gmem ? "marker cyport_turnip_gmem" : "launcher A/B switch");
            } else {
                tu_debug += tu_debug.empty() ? "sysmem" : ",sysmem";
                CYP_LOGI(kTag, "Turnip: render passes in sysmem (TU_DEBUG +sysmem, %s): its A8xx GMEM path "
                         "page-faults (DEVICE_LOST) in dense scenes and left dark objects on v27",
                         m.turnip_sysmem ? "marker cyport_turnip_sysmem" : "default");
            }
        }
    }
    if (tu_perf) {
        ::setenv("MESA_GPU_TRACES", "print", 1);
        // Only the render pass tracepoints (u_trace toggle of tu_tracepoints.py, env TU_GPU_TRACEPOINT): with all of
        // them on, log 154338 got 24 000 records a second (every draw IB, copy, clear, dispatch), which loaded the CPU
        // enough to halve the frame rate. Mesa parses the value with parse_enable_string (util/u_debug.c) on top of
        // the defaults: a plain name only ADDS a tracepoint, so 0.1.173's "render_pass" still traced everything (log
        // 184010: 48 000 lines a second). "-all" clears the defaults first.
        ::setenv("TU_GPU_TRACEPOINT", "-all,render_pass", 1);
        start_mesa_capture("GPU trace", "MESA_GPU_TRACEFILE");
    }
    if (!m.vk_validation.empty()) {
        ::setenv("CYPORT_VK_VALIDATION", m.vk_validation.c_str(), 1);  // read by VkContext::create_instance
    }
    if (!m.tu_extra.empty()) {
        tu_debug += tu_debug.empty() ? m.tu_extra : "," + m.tu_extra;
        CYP_LOGW(kTag, "cyport_tu_extra: TU_DEBUG += %s", m.tu_extra.c_str());
    }
    if (!tu_debug.empty()) {
        ::setenv("TU_DEBUG", tu_debug.c_str(), 1);
        CYP_LOGI(kTag, "TU_DEBUG=%s (read only by Mesa Turnip drivers)", tu_debug.c_str());
    }
    if (!cfg.tu_autotune_algo.empty()) {
        // Read once by tu_autotune::get_env_config() when the first device is created; unknown values make
        // Turnip warn and keep its default.
        ::setenv("TU_AUTOTUNE_ALGO", cfg.tu_autotune_algo.c_str(), 1);
        CYP_LOGI(kTag, "TU_AUTOTUNE_ALGO=%s (read only by Mesa Turnip drivers)", cfg.tu_autotune_algo.c_str());
    }
    if (!cfg.ir3_shader_debug.empty()) {
        // Read once when the ir3 compiler is created (first device); unknown flag names are ignored by Mesa.
        // "nopreamble" keeps uniform loads / guards in the shader body instead of the once-per-draw preamble
        // (test of the per-draw cost of the G-buffer, docs/performance.md 0.1.90). Check "pic=" in the driver stats.
        ::setenv("IR3_SHADER_DEBUG", cfg.ir3_shader_debug.c_str(), 1);
        CYP_LOGI(kTag, "IR3_SHADER_DEBUG=%s (read only by Mesa Turnip drivers; own vk_pipeline_cache_ir3-*.bin)",
                 cfg.ir3_shader_debug.c_str());
    }
    CYP_LOGI(kTag, "Vulkan driver: %s", vk_driver.driver_lib.empty()
                                            ? "system"
                                            : (vk_driver.driver_dir + "/" + vk_driver.driver_lib).c_str());
    return vk_driver;
}

// Frame generation: values first (the present path reads them), then the library (LSFG's shader translation starts
// there). The PSO compile run presents nothing. Without the player's Lossless.dll frame generation is unavailable in
// the run (the launcher and the in-game panel say so).
void configure_frame_generation(const RunnerConfig& cfg) {
    gfx::framegen::set_live(cfg.frame_gen, cfg.fg_flow_percent, cfg.fg_performance);
    gfx::framegen::Config fgc;
    if (!cfg.pso_warmup_only) fgc.dll_path = cfg.lsfg_dll;
    fgc.display_hz = cfg.display_hz;
    gfx::framegen::configure(fgc);
}

// Creates the Vulkan device and the swapchain on the window.
bool init_vulkan(const RunnerConfig& cfg, const MarkerSettings& m, const gfx::vk::VkDriverConfig& vk_driver,
                 gfx::vk::VkContext& vk_ctx) {
    // Ray tracing: requested from every driver (0.1.199, user's decision): no self-test, no driver exclusions. The
    // device gets ray query wherever the driver exposes the extensions and features (VkContext::init logs "Ray query:
    // ... enabled="), and whether the game traces is its own graphics setting, left to the player. Known risk: Turnip
    // v27.0.0-20261123-A8xx hangs in its sort when the game builds large structures (measured 2026-11-25,
    // docs/workarounds.md item 23).
    const bool ray_query_requested = !cfg.pso_warmup_only;
    if (ray_query_requested) {
        CYP_LOGI(kTag, "Ray tracing: requested from the driver unconditionally (no self-test); the game's setting decides");
    }
    // Two or three presents per game frame, each image held until the display took it.
    if (gfx::framegen::armed()) vk_ctx.set_extra_swapchain_images(2);
    vk_ctx.set_ray_query_requested(ray_query_requested);
    vk_ctx.set_mali_ray_query(m.mali_rt);  // ARM Mali: ray query stays off without cyport_mali_rt (VkContext::init)
    vk_ctx.set_prerotate(m.prerotate);
    vk_ctx.set_present_unlocked(gfx::metal::present_unlocked_requested());  // in-game setting, sent before the start
    // docs/runtime-audit.md M1/M3: buffers and images in the GPU allocator's blocks (A/B bit: own allocations + P10).
    vk_ctx.set_suballocation((cfg.ab_flags & RunnerConfig::kAbLegacyAllocation) == 0);
    // DXVK / vkd3d-proton review item 1: pipelines named by module identifier (A/B bit: always from SPIR-V).
    vk_ctx.set_module_identifiers_requested((cfg.ab_flags & RunnerConfig::kAbLegacyModuleIds) == 0);
    vk_ctx.set_robust_image_off((cfg.ab_flags & RunnerConfig::kExpNoRobustImage) != 0);
    vk_ctx.set_ubo_cbuffers_requested(m.ubo_cbuffers);
    vk_ctx.set_ubo_cbuffers_any_driver(m.turnip_ubo);
    vk_ctx.set_robust_buffer_on(m.robust_buffers);
    if (!vk_ctx.init(cfg.window, cfg.width, cfg.height, &vk_driver)) {
        CYP_LOGE(kTag, "VkContext init failed (window=%p)", static_cast<void*>(cfg.window));
        return false;
    }
    return true;
}

// Host implementations of what the game imports: Darwin libc, libc++, the ObjC runtime, frameworks, audio, Metal.
void register_host_symbols(loader::SymbolResolver& resolver, loader::DyldRuntime& dyld, const std::string& exe_path,
                           gfx::vk::VkContext& vk_ctx) {
    darwin::register_darwin_symbols(resolver, &dyld, exe_path.c_str());
    darwin::register_libcxx_symbols(resolver);
    objc::register_objc_runtime(resolver);
    frameworks::register_framework_shims(resolver);
    frameworks::register_extended_framework_shims(resolver);
    audio::register_audio_shims(resolver);
    gfx::metal::register_metal_framework(resolver, &vk_ctx);
}

// Pipelines recorded by earlier runs go into the VkPipelineCache before the game starts: the game's own
// vkCreate*Pipelines calls then hit the cache instead of stalling its render thread. Returns true when the run ends
// here (the launcher's "compile PSO" run).
bool warm_up_pso_library(const RunnerConfig& cfg) {
    if (!cfg.pso_warmup && !cfg.pso_warmup_only) {
        CYP_LOGI(kTag, "PSO warm-up off (launcher): missing pipelines compile when the game first uses them");
    }
    // The fault handlers go in before the warm-up: a driver whose shader compiler faults on a recorded pipeline
    // (Qualcomm's libllvm-qgl.so did, 0.1.106) otherwise dies without the "pipelines in flight" report and the
    // SPIR-V dump that name the pipeline. The launcher's test timer is armed later, where the game starts.
    install_crash_handlers(0);
    const gfx::metal::PipelineWarmupResult warm =
        (cfg.pso_warmup || cfg.pso_warmup_only) ? gfx::metal::warm_up_pipelines() : gfx::metal::PipelineWarmupResult{};
    if (!cfg.pso_warmup_only) return false;
    CYP_LOGI(kTag, "PSO warm-up only: %u recorded, %u built now, %u failed, %u skipped (%.1f s). Game not started.",
             warm.recorded, warm.built, warm.failed, warm.skipped, warm.seconds);
    if (warm.recorded == 0) {
        CYP_LOGW(kTag, "The PSO library is empty: it is filled while the game runs. Play once, then compile.");
    }
    return true;
}

// Every import without a host implementation is logged when it is bound (once per symbol), not only when it is
// called: data symbols (class refs, constants such as AVFoundation keys) are read, never called, so a call-only log
// missed them. They get a trampoline address, which is wrong data for them.
void log_unresolved_imports(loader::SymbolResolver& resolver, TrampolinePool& trampolines) {
    resolver.set_unresolved_handler([&trampolines](const std::string& lib, const std::string& sym) -> void* {
        static std::mutex s_mtx;
        static std::unordered_set<std::string> s_seen;
        bool first = false;
        {
            std::lock_guard lock(s_mtx);
            first = s_seen.insert(lib + "|" + sym).second;
        }
        if (first) {
            // C++ typeinfo/vtables/VTT (__ZTI/__ZTV/__ZTT/__ZTS), facet ids (...2idE), ObjC classes and Apple
            // constants (kFoo, FooKey, FooNotification, GCProductCategory...) are data, not functions.
            auto starts = [&](const char* p) { return sym.rfind(p, 0) == 0; };
            const bool data_like = starts("_OBJC_CLASS_$_") || starts("_OBJC_METACLASS_$_") || starts("__ZTI") ||
                                   starts("__ZTV") || starts("__ZTT") || starts("__ZTS") ||
                                   sym.find("2idE") != std::string::npos ||
                                   (sym.size() > 2 && sym[1] == 'k' && std::isupper(static_cast<unsigned char>(sym[2]))) ||
                                   sym.find("Key") != std::string::npos || sym.find("Notification") != std::string::npos ||
                                   starts("_GCProductCategory");
            if (data_like) {
                CYP_LOGW(kTag, "UNRESOLVED import (data/class, bound to a stub address) [%s] %s", lib.c_str(),
                         sym.c_str());
            } else {
                CYP_LOGI(kTag, "UNRESOLVED import [%s] %s", lib.c_str(), sym.c_str());
            }
        }
        return trampolines.allocate_stub(lib, sym);
    });
}

// Launcher A/B experiment "Simulate an 8 GB phone" (kExpRam8Gb), for memory tests on a phone with more RAM:
//  - the RAM above an 8 GB phone's (MemTotal ~7.4 GiB) is taken as Vulkan device memory, every page written, and kept
//    for the life of the process. GPU memory on this SoC is ordinary RAM that cannot be swapped, so the system then
//    has about the memory an 8 GB phone has, and the low-memory killer weighs this process with it;
//  - when "Memory for the game" is Auto, the game is told 7.4 GiB: the budgets an 8 GB phone gets on Auto.
constexpr uint64_t kSim8GbPhoneBytes = 7580ULL << 20;  // MemTotal of an 8 GB phone, roughly
int64_t mono_now_ns_runner() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
void simulate_8gb_phone(gfx::vk::VkContext& vk_ctx) {
    struct sysinfo si{};
    const uint64_t total = sysinfo(&si) == 0 ? static_cast<uint64_t>(si.totalram) * si.mem_unit : 0;
    if (total <= kSim8GbPhoneBytes + (256ULL << 20)) {
        CYP_LOGI(kTag, "8 GB phone simulation: this device has %llu MiB, no balloon needed",
                 static_cast<unsigned long long>(total >> 20));
        return;
    }
    // Not simply total - 7.4 GiB: a 12 GB phone keeps far more in memory besides the game (log 182222: ~4.2 GiB of
    // system, other apps and kernel against ~2.5-3 GiB on an 8 GB phone), so that balloon left the game ~1 GiB less than
    // an 8 GB phone gives it. The balloon now leaves what an 8 GB phone typically has available when a game starts
    // (MemAvailable ~3.3 GiB), and never more than the RAM difference.
    constexpr uint64_t kSim8GbAvailableBytes = 3300ULL << 20;
    uint64_t avail = 0;
    if (FILE* mf = std::fopen("/proc/meminfo", "re")) {
        char line[128];
        while (std::fgets(line, sizeof(line), mf)) {
            unsigned long long kb = 0;
            if (std::sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
                avail = kb << 10;
                break;
            }
        }
        std::fclose(mf);
    }
    uint64_t want = total - kSim8GbPhoneBytes;
    if (avail > kSim8GbAvailableBytes) want = std::min(want, avail - kSim8GbAvailableBytes);
    else want = 0;
    CYP_LOGI(kTag, "8 GB phone simulation: MemAvailable now %llu MiB, balloon %llu MiB (leaves ~%llu MiB, an 8 GB "
             "phone's usual), at most the RAM difference %llu MiB",
             static_cast<unsigned long long>(avail >> 20), static_cast<unsigned long long>(want >> 20),
             static_cast<unsigned long long>(kSim8GbAvailableBytes >> 20),
             static_cast<unsigned long long>((total - kSim8GbPhoneBytes) >> 20));
    constexpr VkDeviceSize kChunk = 256ULL << 20;
    VkDevice dev = vk_ctx.device();
    const uint32_t type = vk_ctx.find_memory_type(
        ~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    const int64_t t0 = mono_now_ns_runner();
    uint64_t got = 0;
    const long page = sysconf(_SC_PAGESIZE) > 0 ? sysconf(_SC_PAGESIZE) : 4096;
    while (type != UINT32_MAX && got < want) {
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = std::min<VkDeviceSize>(kChunk, want - got);
        ai.memoryTypeIndex = type;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        if (vkAllocateMemory(dev, &ai, nullptr, &mem) != VK_SUCCESS) break;
        void* p = nullptr;
        if (vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS && p) {
            // Written, not left to the driver: memory it might commit on first touch is committed now. Kept mapped.
            auto* bytes = static_cast<volatile uint8_t*>(p);
            for (VkDeviceSize o = 0; o < ai.allocationSize; o += static_cast<VkDeviceSize>(page)) bytes[o] = 0xA5;
        }
        got += ai.allocationSize;  // never freed: the process keeps it to its end
    }
    CYP_LOGI(kTag, "8 GB phone simulation: device %llu MiB, %llu of %llu MiB taken as GPU memory in %.0f ms%s; the "
             "game is told %llu MiB",
             static_cast<unsigned long long>(total >> 20), static_cast<unsigned long long>(got >> 20),
             static_cast<unsigned long long>(want >> 20), static_cast<double>(mono_now_ns_runner() - t0) / 1e6,
             type == UINT32_MAX ? " (no host-visible device-local memory type)" : "",
             static_cast<unsigned long long>(darwin_reported_memory_override() >> 20));
}

// Loads the game executable and applies everything that works on its image (verified patches, the audio mode, ObjC
// metadata, config variables, the frame generation state log). Null when it cannot be loaded.
loader::LoadedImage* load_game_image(const std::string& exe_path, loader::DyldRuntime& dyld,
                                     const gfx::vk::VkContext& vk_ctx, const MarkerSettings& m) {
    CYP_LOGI(kTag, "Loading Mach-O images...");
    gfx::metal::set_startup_stage(gfx::metal::StartupStage::LoadingGame);
    std::string err;
    auto* main_img = dyld.load_image(exe_path.c_str(), err, false);
    if (!main_img) {
        CYP_LOGE(kTag, "FAIL load_image: %s", err.c_str());
        return nullptr;
    }
    apply_cp2077_patches(main_img, vk_ctx.supports_ray_query());
    // The launcher's "Memory for the game" as budgets (cp2077_memory_budget.hpp): the texture floor is a code patch,
    // before the entry point; the rest is a config variable, applied once the game registers it.
    const membudget::Budget mem_budget = membudget::compute();
    const bool mip_floor_ok = apply_texture_mip_floor(main_img, mem_budget.texture_mip_floor);
    // docs/runtime-audit.md O2: Wwise renders stereo instead of 36-channel ambisonics (verified one-word patch of its
    // spatial gate; A/B bit "old spatial audio" leaves the binary as it is). Before the entry point.
    audio::apply_output_mode(*main_img);
    objc::register_macho_objc_metadata(*main_img);
    // In-game graphics presets: the game's config variables are found in this image (build checked there).
    cvars::attach(static_cast<uintptr_t>(main_img->base), main_img->span_size, m.cvar_commands.c_str());
    membudget::apply(mem_budget, mip_floor_ok);
    start_frame_generation_state_log(main_img);
    return main_img;
}

// Runs the game's static initializers (17 632) and main() on a 64 MiB stack of their own: the Java thread that calls
// in has about 1 MiB, the main thread on macOS 8 MiB. False when the stack cannot be mapped; else `ret` = main()'s.
// argv: the executable, then the lines of <log dir>/cyport_game_args.txt (MarkerSettings::game_args). The game's
// red::CommandLine (built in main from argv[1..]) takes "-key", "-key=value", "-key:value" or "-key" followed by a
// value argument; e.g. -meshQualityLevel=Console_XboxSeriesS (Config::MeshQualityLevel: Default / Console /
// Console_XboxSeriesS), -texQualityLevel=..., -renderPreset=...
bool run_game(loader::LoadedImage* main_img, const std::string& exe_path, const MarkerSettings& m,
              loader::DyldRuntime& dyld, TrampolinePool& trampolines, int& ret) {
    auto* entry = reinterpret_cast<int (*)(int, char**, char**, char**)>(main_img->entry_point());
    const size_t stack_sz = 64ULL * 1024 * 1024;
    void* stack_mem = mmap(nullptr, stack_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack_mem == MAP_FAILED) {
        CYP_LOGE(kTag, "Failed to mmap 64 MiB stack");
        return false;
    }
    const size_t stack_pg = static_cast<size_t>(getpagesize());
    mprotect(stack_mem, stack_pg, PROT_NONE);
    const uintptr_t stack_top = (reinterpret_cast<uintptr_t>(stack_mem) + stack_sz) & ~0xFULL;

    std::string exe_copy = exe_path;
    std::vector<std::string> args = m.game_args;
    std::vector<char*> game_argv;
    game_argv.push_back(exe_copy.data());
    for (std::string& a : args) game_argv.push_back(a.data());
    game_argv.push_back(nullptr);
    const int game_argc = static_cast<int>(game_argv.size()) - 1;
    char* envp[] = {nullptr};
    char* apple[] = {exe_copy.data(), nullptr};

    GameStart start{&dyld, &trampolines, entry, game_argc, game_argv.data(), envp, apple, -1};
    cyp_call_on_stack(&start, &run_game_on_stack, reinterpret_cast<void*>(stack_top));
    ret = start.ret;
    return true;
}

}  // namespace

int run_cp2077(const RunnerConfig& cfg_in) {
    RunnerConfig cfg = cfg_in;  // markers below may add A/B bits
    const std::string log_dir = start_logging(cfg);
    const GamePaths paths = prepare_process(cfg);
    prepare_fsr3_upscaler_option(cfg);
    sync_user_settings_bridge(cfg);
    const MarkerSettings markers = read_marker_settings(cfg.game_root, log_dir);
    cfg.ab_flags |= markers.extra_ab_flags;
    if (markers.perf_diag) cfg.perf_diagnostics = true;
    if (markers.no_perf_diag) cfg.perf_diagnostics = false;  // wins over cyport_perf_diag
    apply_marker_switches(markers);
    if (!markers.ir3_debug.empty()) cfg.ir3_shader_debug = markers.ir3_debug;  // marker wins over the launcher
    // Perf test: one extra memory round in every shader preamble (translator switch, own shader cache variant).
    if (markers.extra_round) {
        ::setenv("CYP_EXTRA_PREAMBLE_ROUND", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_extra_round: CYP_EXTRA_PREAMBLE_ROUND=1 (perf test)");
    }
    if (markers.quad_reduce) {
        ::setenv("CYP_QUAD_REDUCE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_quad_reduce: CYP_QUAD_REDUCE=1 (fragment SIMD-group reductions over the quad)");
    }
    if (!markers.bufcopy_batch.empty()) {
        ::setenv("CYP_BUFCOPY_BATCH", markers.bufcopy_batch.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_bufcopy_batch: CYP_BUFCOPY_BATCH=%s", markers.bufcopy_batch.c_str());
    }
    if (markers.max_aniso > 0) {
        ::setenv("CYP_MAX_ANISO", std::to_string(markers.max_aniso).c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_max_aniso: CYP_MAX_ANISO=%d", markers.max_aniso);
    }
    if (markers.lane_reduce) {
        ::setenv("CYP_LANE_REDUCE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_lane_reduce: CYP_LANE_REDUCE=1 (compute SIMD-group reductions over one lane)");
    }
    if (markers.liveness) {
        ::setenv("CYP_LIVENESS", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_liveness: CYP_LIVENESS=1");
    }
    if (markers.pool_spare) {
        ::setenv("CYP_POOL_SPARE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_pool_spare: CYP_POOL_SPARE=1");
    }
    if (markers.wf_preheader) {
        ::setenv("CYP_WF_PREHEADER", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_wf_preheader: CYP_WF_PREHEADER=1 (waterfall guard through a preheader)");
    }
    if (markers.sg_fence_drop) {
        ::setenv("CYP_SG_FENCE_DROP", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_sg_fence_drop: CYP_SG_FENCE_DROP=1 (subgroup shared-memory fences dropped)");
    }
    if (markers.fence_merge) {
        ::setenv("CYP_FENCE_MERGE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_fence_merge: CYP_FENCE_MERGE=1 (repeated image fences dropped)");
    }
    if (!markers.probe_skip.empty()) {
        ::setenv("CYP_PROBE_SKIP", markers.probe_skip.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_probe_skip: CYP_PROBE_SKIP=%s", markers.probe_skip.c_str());
    }
    if (markers.frame_ts) {
        ::setenv("CYP_FRAME_TS", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_frame_ts: CYP_FRAME_TS=1");
    }
    if (!markers.dead_work.empty()) {
        ::setenv("CYP_DEAD_WORK", markers.dead_work.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_dead_work: CYP_DEAD_WORK=%s", markers.dead_work.c_str());
    }
    if (!markers.bd_pred.empty()) {
        ::setenv("CYP_BD_PRED", markers.bd_pred.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_bd_pred: CYP_BD_PRED=%s", markers.bd_pred.c_str());
    }
    if (markers.force_split) {
        ::setenv("CYP_FORCE_SPLIT", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_force_split: CYP_FORCE_SPLIT=1");
    }
    if (!markers.depth_unroll.empty()) {
        ::setenv("CYP_DEPTH_UNROLL", markers.depth_unroll.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_depth_unroll: CYP_DEPTH_UNROLL=%s", markers.depth_unroll.c_str());
    }
    if (!markers.skin_reuse.empty()) {
        ::setenv("CYP_SKIN_REUSE", markers.skin_reuse.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_skin_reuse: CYP_SKIN_REUSE=%s", markers.skin_reuse.c_str());
    }
    if (markers.lsfg_fp16) {
        ::setenv("CYP_LSFG_FP16", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_lsfg_fp16: CYP_LSFG_FP16=1");
    }
    if (markers.lsfg_pace) {
        ::setenv("CYP_LSFG_PACE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_lsfg_pace: CYP_LSFG_PACE=1");
    }
    if (!markers.adpf_mode.empty()) {
        ::setenv("CYP_ADPF_MODE", markers.adpf_mode.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_adpf_mode: CYP_ADPF_MODE=%s", markers.adpf_mode.c_str());
    }
    if (!markers.lsfg_acq_ms.empty()) {
        ::setenv("CYP_LSFG_ACQ_MS", markers.lsfg_acq_ms.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_lsfg_acq_ms: CYP_LSFG_ACQ_MS=%s", markers.lsfg_acq_ms.c_str());
    }
    if (markers.ao_tile) {
        ::setenv("CYP_AO_TILE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_ao_tile: CYP_AO_TILE=1");
    }
    if (markers.vol_lds) {
        ::setenv("CYP_VOL_LDS", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_vol_lds: CYP_VOL_LDS=1");
    }
    if (markers.material_gate) {
        ::setenv("CYP_MATERIAL_GATE", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_material_gate: CYP_MATERIAL_GATE=1");
    }
    if (!markers.bounds_cull.empty()) {
        ::setenv("CYP_BOUNDS_CULL", markers.bounds_cull.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_bounds_cull: CYP_BOUNDS_CULL=%s", markers.bounds_cull.c_str());
    }
    if (!markers.barrier_diet.empty()) {
        ::setenv("CYP_BARRIER_DIET", markers.barrier_diet.c_str(), 1);
        CYP_LOGW("CYP_RUN", "cyport_barrier_diet: CYP_BARRIER_DIET='%s'", markers.barrier_diet.c_str());
    }
    if (markers.resolve_ptrs) {
        ::setenv("CYP_RESOLVE_PTRS", "1", 1);
        CYP_LOGW("CYP_RUN", "cyport_resolve_ptrs: CYP_RESOLVE_PTRS=1 (argument-buffer pointers resolved per draw)");
    }
    // 8 GB phone simulation: the game is told an 8 GB phone's RAM (when the setting is Auto) before anything sizes
    // itself from it (configure_metal's low-memory defaults, the memory budget); the balloon comes after Vulkan.
    if ((cfg.ab_flags & RunnerConfig::kExpRam8Gb) && darwin_reported_memory_override() == 0) {
        darwin_set_reported_memory(kSim8GbPhoneBytes);
    }
    configure_metal(cfg, markers);
    const gfx::vk::VkDriverConfig vk_driver = configure_driver(cfg, markers);
    configure_frame_generation(cfg);

    // The game's world: the Vulkan context the Metal runtime draws with, the loaded images, their stubs and the
    // symbol tables. Until the game's main() runs it is torn down with this function (start-up failures, the PSO
    // warm-up). Once main() ran it is kept for the rest of the process, like a Darwin process keeps its executable and
    // frameworks until it ends: code of the game still runs after main() returns (thread-local destructors of the
    // game when this thread exits, threads of the game parked in its code) and must find it mapped (friend's log
    // 2026-12-02: SIGSEGV at a game-code PC from the TLV destructors once the image had been unmapped).
    struct GameWorld {
        gfx::vk::VkContext vk_ctx;
        TrampolinePool trampolines;
        loader::SymbolResolver resolver;
        loader::DyldRuntime dyld{resolver};
    };
    auto world = std::make_unique<GameWorld>();
    gfx::vk::VkContext& vk_ctx = world->vk_ctx;
    if (!init_vulkan(cfg, markers, vk_driver, vk_ctx)) return 1;

    TrampolinePool& trampolines = world->trampolines;
    loader::SymbolResolver& resolver = world->resolver;
    loader::DyldRuntime& dyld = world->dyld;
    g_dyld_for_crash = &dyld;
    // When the world ends with this function, a late crash report must not read it.
    struct ClearDyld {
        const std::unique_ptr<GameWorld>& world;
        ~ClearDyld() {
            if (world) g_dyld_for_crash = nullptr;
        }
    } clear_dyld{world};
    // Stubs bound into an image become executable before its initializers run (TrampolinePool::seal).
    dyld.set_before_initializers_hook([&trampolines] { trampolines.seal(); });
    register_host_symbols(resolver, dyld, paths.exe_path, vk_ctx);
    if (warm_up_pso_library(cfg)) return 0;
    if (!markers.no_shader_pretranslate) {
        // After the warm-up (which needs the cores) and in parallel with the game's start: every shader of the game's
        // two shader caches goes into the SPIR-V cache, once per cache variant.
        gfx::metal::start_shader_pretranslation({cfg.game_root + "/engine/staticshadermetal_final.cache",
                                                 cfg.game_root + "/engine/shadermetal_final.cache"});
    }

    if (cfg.ab_flags & RunnerConfig::kExpRam8Gb) simulate_8gb_phone(vk_ctx);
    log_unresolved_imports(resolver, trampolines);
    resolver.set_export_interceptor(&bink_trace_intercept);
    install_crash_handlers(cfg.alarm_seconds);
    start_stall_sampler();

    loader::LoadedImage* main_img = load_game_image(paths.exe_path, dyld, vk_ctx, markers);
    if (!main_img) return 1;
    int ret = -1;
    if (!run_game(main_img, paths.exe_path, markers, dyld, trampolines, ret)) return 1;

    CYP_LOGI(kTag, "Game main() returned %d (trampoline stubs: %zu); the game's images, stubs and the Vulkan context "
             "stay until the process ends", ret, trampolines.stub_count());
    // Deliberately never freed: see GameWorld above. The launcher ends the process right after this returns.
    (void)world.release();
    gfx::metal::shutdown_flush();  // pipeline cache + log
    gfx::vk::restore_gpu_power();
    std::fflush(stdout);
    std::fflush(stderr);
    return ret;
}

}  // namespace cyport::game
