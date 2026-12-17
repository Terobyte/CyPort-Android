#pragma once

// Developer switches from marker files, read once when the game starts (docs/marker_files.md; docs/runtime-audit.md
// V10). The launcher's settings arrive in RunnerConfig; these are the files a developer creates by hand: empty files
// (or files with a few words) next to the game folder, and command files in the log folder. Every file the runner
// reads at start is read here, in one place; command files watched while the game runs (cyport_probe, the live part
// of cyport_cvars.txt) stay with their modules.

#include <cstdint>
#include <string>
#include <vector>

namespace cyport::game {

struct MarkerSettings {
    std::string marker_dir;  // the folder that holds the game folder: where the cyport_* markers are looked for

    // Forensic GPU breadcrumbs for one run after a lost device (<log dir>/cyport_breadcrumbs_next_run, left by the
    // runtime and deleted here). Always on: the launcher's Debug switch (RunnerConfig::gpu_breadcrumbs); the old
    // marker file cyport_gpu_breadcrumbs is only logged as ignored.
    bool breadcrumbs_next_run = false;

    // --- Markers next to the game folder ---
    bool no_autorelease = false;   // cyport_no_autorelease: -autorelease is a no-op again (before 0.1.96)
    bool no_qos = false;           // cyport_no_qos: Darwin QoS classes are not mapped to thread priorities
    bool gbuffer_null_fs = false;  // cyport_gbuffer_null_fs: G-buffer fragment shaders replaced (measurement)
    bool gbuffer_null_vs = false;  // cyport_gbuffer_null_vs: G-buffer vertex shaders replaced too (measurement)
    bool heap_placement = false;   // cyport_heap_placement: MTLHeap resources placed in the heap's blocks
    bool heap_placement_off = false;  // the word "off" in it: not even the low-memory default (0.1.287)
    bool heap_aliasing = false;    //   ... with the word "alias": makeAliasable gives memory back to the heap
    bool texture_pool = true;      // cyport_no_texture_pool = false: one allocation per texture (P10)
    bool shader_modules_on_disk = true;  // cyport_keep_shader_modules = false: every function keeps its VkShaderModule
    bool async_render_pso = false;  // cyport_async_pso_compile = true: render PSOs compiled by the pool (experiment)
    bool pipeline_library = true;   // cyport_no_pipeline_library = false: no pipeline-library fast link (0.1.270)
    bool compute_precompile = true; // cyport_no_compute_precompile = false: compute pipelines only at first dispatch
    // cyport_relaxed_precision: RelaxedPrecision experiment. Without the file the default list below; with it, the
    // file's words (empty = every fragment and compute shader); "off" / "none" turns it off.
    // fs:7249 left the default on 2026-12-03: the real Turnip compiler gives it 30 registers / 6 waves with and
    // without fp16 and 5-7 % more instructions with it (docs/optimization-audit-9.md, section 6).
    bool relaxed_precision = true;
    std::string relaxed_shaders = "fs:8b3c fs:9f78";
    uint32_t sync_test_sites = 0;   // cyport_sync_test words (MetalDebugOptions::sync_test_sites)
    bool sync_test_serial = false;  //   ... the word "serial"
    bool depth_clamp = true;        // cyport_no_depth_clamp = false: setDepthClipMode:Clamp ignored
    std::string stub_shaders;       // cyport_stub_shaders: shader tags that run as stubs (bisecting a DEVICE_LOST)
    bool robust_buffers = false;    // cyport_robust_buffers = true: robustBufferAccess on (diagnostic)
    bool ubo_cbuffers = true;       // cyport_no_ubo_cbuffers = false: constant buffers stay on the BDA path (Qualcomm)
    uint32_t shader_quirks = 0;     // cyport_shader_quirks: Qualcomm shader variants (MetalDebugOptions bits)
    bool prerotate = true;          // cyport_no_prerotate = false: the compositor rotates every frame
    bool raw_galaxy = false;        // cyport_raw_galaxy: guest libGalaxy.dylib instead of the offline GOG shim
    bool turnip_ubo = false;        // cyport_turnip_ubo: constant buffers as push-descriptor UBOs on Turnip too
    bool turnip_gmem = false;       // cyport_turnip_gmem: Turnip chooses GMEM / sysmem itself (no TU_DEBUG sysmem)
    bool turnip_sysmem = false;     // cyport_turnip_sysmem: TU_DEBUG +sysmem even with cyport_turnip_gmem (sysmem is the default again since 0.1.307)
    uint32_t args_ring_delay = 0;   // cyport_args_ring_delay [N]: args ring chunks idle N presents before reuse (16)
    // cyport_split_indexed_draws (Mesa issue 17166, Adreno 830 + Turnip hang): 0 = no file (the runtime decides by
    // GPU and driver), 1 = "off", 2 = forced on, 3 = forced on without a barrier ("nowait"); threshold 0 = 24576.
    uint32_t split_indexed_draws = 0;
    uint32_t split_indexed_threshold = 0;
    // cyport_draw_fence (Turnip DEVICE_LOST hunt, 12-08): a buffer marker write (what forensic breadcrumbs put after
    // every draw) without the rest of forensic mode. 0 = no file, 1 = after every draw, 2 = after indexed draws only,
    // 3 = "budget" (0.1.321): one marker per draw_fence_min indexed indices x instances (default 60000) and around
    // indexed indirect draws (graphics/metal/draw_fence_policy.hpp).
    // draw_fence_min: only after draws with more than this many indices/vertices (a number in the file).
    uint32_t draw_fence = 0;
    uint32_t draw_fence_min = 0;
    // Odin3 fork, scripted A/B runs: cyport_ab_flags (a number, hex 0x...) ORed into the launcher's A/B bits;
    // cyport_no_perf_diag turns the launcher's performance diagnostics off; cyport_perf_diag turns them on without
    // the launcher's Debug mode (cyport_no_perf_diag wins when both exist).
    uint32_t extra_ab_flags = 0;
    bool no_perf_diag = false;
    bool perf_diag = false;
    // cyport_rp_narrow_deps (experiment): a game render pass that directly follows another one in the same command
    // buffer, with nothing recorded in between that writes memory and no shader writes in the earlier pass, begins
    // without the indirect / vertex input / index part of its external dependency (MetalDebugOptions::rp_narrow_deps).
    bool rp_narrow_deps = false;
    bool mali_rt = false;           // cyport_mali_rt: ray query on ARM Mali too (off there by default, unverified)
    bool mali_draw_records = true;  // false = cyport_no_mali_draw_records (Mali forensic runs: no CPU draw records)
    // cyport_vk_validation: Khronos validation layer (debug APK only) with synchronization validation; the word
    // "core" adds the core checks. Passed to the Vulkan context as CYPORT_VK_VALIDATION=sync|core.
    std::string vk_validation;
    // cyport_ir3_debug: IR3_SHADER_DEBUG value from the file (e.g. nopreamble), for A/B without the launcher UI.
    std::string ir3_debug;
    bool extra_round = false;
    // 0.1.328 experiments (Fable plan 3), passed to the runtime/translator as env variables:
    std::string bufcopy_batch;    // cyport_bufcopy_batch [ab]: CYP_BUFCOPY_BATCH (buffer copies of a blit encoder in one call)
    int max_aniso = 0;            // cyport_max_aniso N: CYP_MAX_ANISO (sampler anisotropy clamp, 1 = off)
    bool wf_preheader = false;    // cyport_wf_preheader: CYP_WF_PREHEADER (waterfall guard through a preheader, 0.1.340)
    bool sg_fence_drop = false;   // cyport_sg_fence_drop: CYP_SG_FENCE_DROP (subgroup shared fences, 0.1.342)
    bool fence_merge = false;     // cyport_fence_merge: CYP_FENCE_MERGE (drop repeated image fences in a block, 0.1.340)
    bool lane_reduce = false;     // cyport_lane_reduce: CYP_LANE_REDUCE (compute simd_or/and/min/max over one lane)
    std::string barrier_diet;     // cyport_barrier_diet [cbstart] [finish] [host]: CYP_BARRIER_DIET (empty file = all)
    std::string tu_extra;         // cyport_tu_extra: words appended to TU_DEBUG (Turnip A/B without a build)
    bool liveness = false;
    bool frame_ts = false;
    bool pool_spare = false;  // cyport_pool_spare: GPU allocator keeps a free max_alloc range (CYP_POOL_SPARE)
    // cyport_probe_skip [off|half|half512]: skip the small 256/512 RGBA8 G-buffer views (CYP_PROBE_SKIP, experiment)
    std::string probe_skip;
    std::string dead_work;        // cyport_dead_work [count|on]: CYP_DEAD_WORK, zero-size / empty-scissor draws
    std::string bd_pred;          // cyport_bd_pred [count|on]: CYP_BD_PRED, vs:d862 dead-draw tally / skip (empty file = count)
    bool lsfg_fp16 = false;
    bool lsfg_pace = false;       // cyport_lsfg_pace: CYP_LSFG_PACE=1, LSFG presents after the GPU without semaphores (P41)
    std::string adpf_mode;        // cyport_adpf_mode auto|eco|off: CYP_ADPF_MODE, thermal-aware ADPF efficiency (P41)
    std::string lsfg_acq_ms;  // P40: LSFG swapchain acquire budget, ms (empty = one refresh + 1 ms)       // cyport_lsfg_fp16: CYP_LSFG_FP16=1, LSFG from the DLL's native fp16 SPIR-V (P39)
    bool ao_tile = false;         // cyport_ao_tile: CYP_AO_TILE=1, retile cs:600416aa9a98 16x16 -> 8x8 (bandwidth #3)
    bool vol_lds = false;         // cyport_vol_lds: CYP_VOL_LDS=1, cs:9e8b1960c266 LDS/atomic trim (bandwidth #2)
    bool material_gate = false;   // cyport_material_gate: CYP_MATERIAL_GATE=1, fs:7249a27ec829 early material test (bandwidth #4)
    std::string depth_unroll;     // cyport_depth_unroll [all]: CYP_DEPTH_UNROLL, P32 4x unroll of the depth-filter sum loops (empty = off)
    std::string skin_reuse;       // cyport_skin_reuse [all]: CYP_SKIN_REUSE, P36 bone matrix reuse for repeated bone indices (empty = off)
    std::string bounds_cull;      // cyport_bounds_cull [count|on]: CYP_BOUNDS_CULL, P19 CPU frustum test of static meshes (empty = count)
    bool force_split = false;     // cyport_force_split: CYP_FORCE_SPLIT=1, heavy-dispatch command-buffer splitting always on (submit-cost measurement)
    bool quad_reduce = false;  // cyport_quad_reduce: CYP_QUAD_REDUCE (fragment simd_or/and/min/max over the quad)
    bool resolve_ptrs = false;  // cyport_resolve_ptrs: CYP_RESOLVE_PTRS (argument-buffer pointers resolved on the CPU)  // cyport_extra_round: CYP_EXTRA_PREAMBLE_ROUND perf test (one more preamble memory round)
    // cyport_no_shader_pretranslate: no background translation of the game's whole shader caches (0.1.292).
    bool no_shader_pretranslate = false;

    // --- Files in the log folder ---
    std::vector<std::string> game_args;  // cyport_game_args.txt: extra command-line arguments, one per line
    std::string cvar_commands;           // path of cyport_cvars.txt (cp2077_cvars reads it); empty without a log
};

// Reads every marker and start-up command file once and logs each one that is present. `game_root`: the game folder
// (the markers sit next to it); `log_dir`: the folder of the log file, empty when there is none.
MarkerSettings read_marker_settings(const std::string& game_root, const std::string& log_dir);

}  // namespace cyport::game
