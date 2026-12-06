// The game's own frame generation (FSR 3) as its GPU layer sees it, logged whenever it changes. Read-only.
// The state is an object inside the layer's device data: a pointer at vm 0x109a281a8, object at +0x10fea68. Its
// layout comes from the disassembly of SetFrameGenerationConfig (0x103a96c4c: +0x16b enabled, +0xe4 switch
// pending, +0x140 the dispatch callback), the present function (0x103a96d44: +0x16a "the game renders into the
// generator's textures", copied from +0x16b at every present; +0x114 presents in flight; +0x120 the minimum time
// per shown frame) and the present thread (0x103a96518: +0xe5 thread started, +0x10c frames queued for it; it
// takes two drawables per queued frame). The accessor IsFrameGenerationRedirectingBackBuffer at 0x103a73618
// (adrp + ldr of the pointer, mov + movk of +0x10febd2, ldrb, ret) is compared word by word first, so another
// build of the game leaves this off instead of reading somewhere else.
//
// Above that layer the renderer decides (0x10458c888..0x10458c8e8, the only caller of the FSR 3 manager's Reset
// 0x104395800): frame generation is on only when "the mode at start" equals the requested type, both 2 (FSR 3; or
// both 3). The requested type comes from the setting through a table (0x1047b96a4: entry 1 "FSR3" -> 2, entry 2
// "MetalFX" -> 5). The mode at start is a byte the renderer stores once at start-up (renderer + 0x7d74, written at
// 0x1045fcf1c from GetFrameGenerationTypeOnStart 0x1047c60a8) and that function returns the setting's position in
// the list of all techniques, which this build fills with "Off", "FSR3", "MetalFX": 1 for FSR 3. Read statically
// that never equals 2; the log line below shows what the running game really holds. The renderer is the pointer
// at vm 0x109d239a8, the FSR 3 manager at renderer + 0x7678 with its flags at +0x190000 (0x2c1 enabled, 0x2c2 off
// for now, 0x2c8 swapchain replaced, 0x2b1 set up); the code that defines these places is compared first.
//
// Setting that byte to 2 was tried (0.1.148..0.1.151, marker file cyport_game_framegen, since removed): FSR 3
// frame generation then switches on completely and hangs the GPU on its first frame, because its render sizes
// (+0x2e0..+0x2ec) are written only by the FSR 3 upscaler pass (Upscale, 0x104395adc), and that run used another
// upscaler. The upscaler list does offer FSR 3 (correction 2026-12-01); since 0.1.238 a verified code patch
// (fsr3_fg_ignore_mode_at_start, always on since 0.1.243) fixes the check instead of writing the byte. This function
// only reads. See "Исправлено (для истории)" in docs/workarounds.md.
// FSR 3 frame generation over the MetalFX upscaler (ours or SGSR 2), 0.1.247. The generator's prepare pass
// (PrepareFrameGeneration 0x1043977a4) takes four sizes from the FSR 3 manager (manager + 0x190000 + 0x2e0..0x2ec:
// ldr w23/w26 [x24, #0x2e8/#0x2ec], ldr d1 [x24, #0x2e0]) and the output size Reset stored at +0x2b8; jitter, camera and
// textures come from the frame. Only FSR 3's own upscaler pass (Upscale 0x104395adc) writes the four sizes: +0x2e0/+0x2e4
// = the frame's render size (its largest one when the dynamic-resolution flag +0x2a8 is set), +0x2e8/+0x2ec = the size
// rendered this frame (ldur d0 [frame, #0x2c]; str d0 [x24, #0x2e8]). With the MetalFX upscaler they stayed 0, the
// generator worked on an empty frame and every generated frame was a copy (logs 232849, 233835). The MetalFX encode is
// told the same two sizes (the scaler's input texture and its content size), so its hook stores them for the generator
// whenever FSR 3 frame generation is on and FSR 3's upscaler is not the one in use. Logs 080326 / 080738 (FSR 3
// upscaler): +0x2e0 = +0x2e8 = the render size without the flag; 235340 with it: 1280x720 / 640x360.
namespace fsr3_fg_sizes {

uintptr_t g_base = 0;
int g_probe[2] = {-1, -1};  // its own pipe: the hook runs on the game's render thread, the state log on its own
std::mutex g_mtx;
uint32_t g_last_written[4] = {};  // under g_mtx
uint64_t g_writes = 0;             // under g_mtx

// Reads game heap memory that may have been freed: through the pipe, a stale pointer fails instead of faulting.
bool peek(uintptr_t addr, void* out, size_t len) {
    const ssize_t w = ::write(g_probe[1], reinterpret_cast<const void*>(addr), len);
    if (w <= 0) return false;
    const ssize_t r = ::read(g_probe[0], out, static_cast<size_t>(w));
    return w == static_cast<ssize_t>(len) && r == w;
}

void on_mtlfx_temporal(uint32_t tex_w, uint32_t tex_h, uint32_t content_w, uint32_t content_h, uint32_t out_w,
                       uint32_t out_h) {
    std::lock_guard lk(g_mtx);
    const auto renderer = *reinterpret_cast<const uintptr_t*>(g_base + 0x09d239a8ULL);
    uintptr_t mgr = 0;
    if (!renderer || !peek(renderer + 0x7678, &mgr, sizeof(mgr)) || !mgr) return;
    uint8_t f[0x50] = {};  // manager + 0x190000 + 0x2a0 .. 0x2ef
    const uintptr_t flags = mgr + 0x190000 + 0x2a0;
    if (!peek(flags, f, sizeof(f))) return;
    const bool fg_enabled = (f[0x2c1 - 0x2a0] & 1u) != 0;
    const uint8_t upscaler_in_use = f[0x2b3 - 0x2a0];  // 3 = FSR 3's own upscaler: its Upscale writes the sizes
    if (!fg_enabled || upscaler_in_use == 3 || content_w == 0 || content_h == 0) return;
    const bool dynamic_res = f[0x2a8 - 0x2a0] != 0;
    const uint32_t want[4] = {dynamic_res ? tex_w : content_w, dynamic_res ? tex_h : content_h, content_w, content_h};
    uint32_t now[4];
    std::memcpy(now, f + (0x2e0 - 0x2a0), sizeof(now));
    if (std::memcmp(now, want, sizeof(want)) == 0) return;
    std::memcpy(reinterpret_cast<void*>(flags + (0x2e0 - 0x2a0)), want, sizeof(want));
    ++g_writes;
    if (std::memcmp(g_last_written, want, sizeof(want)) != 0 || g_writes <= 3 || (g_writes & (g_writes - 1)) == 0) {
        std::memcpy(g_last_written, want, sizeof(want));
        CYP_LOGI(kTag, "FSR 3 frame generation over the MetalFX upscaler: generator sizes +0x2e0/+0x2e4 %ux%u, "
                 "+0x2e8/+0x2ec %ux%u written (were %ux%u / %ux%u; MetalFX %ux%u of %ux%u -> %ux%u, dynamic resolution "
                 "flag %u, upscaler in use %u; write #%llu)", want[0], want[1], want[2], want[3], now[0], now[1], now[2],
                 now[3], content_w, content_h, tex_w, tex_h, out_w, out_h, dynamic_res ? 1u : 0u,
                 static_cast<unsigned>(upscaler_in_use), static_cast<unsigned long long>(g_writes));
    }
}

// The code that defines the four fields, word by word: Upscale's stores and PrepareFrameGeneration's loads.
bool install(uintptr_t base) {
    struct Word {
        uint64_t off;
        uint32_t word;
    };
    static const Word kWords[] = {
        {0x04395b40ULL, 0x91464278u},  // Upscale: add x24, x19, #0x190, lsl #12
        {0x04395b84ULL, 0xb902e308u},  //   str w8, [x24, #0x2e0]
        {0x04395b8cULL, 0xb902e708u},  //   str w8, [x24, #0x2e4]
        {0x04395b90ULL, 0xfc42c120u},  //   ldur d0, [x9, #0x2c]
        {0x04395b94ULL, 0xfd017700u},  //   str d0, [x24, #0x2e8]
        {0x04397800ULL, 0x91464018u},  // PrepareFrameGeneration: add x24, x0, #0x190, lsl #12
        {0x04397830ULL, 0xb942eb17u},  //   ldr w23, [x24, #0x2e8]
        {0x04397834ULL, 0xb942ef1au},  //   ldr w26, [x24, #0x2ec]
        {0x04397858ULL, 0xfd417301u},  //   ldr d1, [x24, #0x2e0]
    };
    for (const Word& w : kWords) {
        uint32_t v = 0;
        std::memcpy(&v, reinterpret_cast<const void*>(base + w.off), 4);
        if (v != w.word) {
            CYP_LOGW(kTag, "FSR 3 frame generation over MetalFX: the code at 0x%llx is 0x%08x, expected 0x%08x; the "
                     "generator sizes are not filled (its frames stay copies with the MetalFX upscaler)",
                     static_cast<unsigned long long>(0x100000000ULL + w.off), v, w.word);
            return false;
        }
    }
    if (pipe2(g_probe, O_NONBLOCK | O_CLOEXEC) != 0) {
        CYP_LOGW(kTag, "FSR 3 frame generation over MetalFX: pipe2 failed (errno %d), sizes not filled", errno);
        return false;
    }
    g_base = base;
    gfx::metal::set_mtlfx_temporal_hook(&on_mtlfx_temporal);
    CYP_LOGI(kTag, "FSR 3 frame generation over the MetalFX upscaler (ours / SGSR 2): the generator's sizes are filled "
             "at every MetalFX encode while FSR 3 frame generation is on and FSR 3's upscaler is not in use");
    return true;
}

}  // namespace fsr3_fg_sizes

// The frame rate limit counts game frames (gfx::metal pace_next_drawable). The game's FSR 3 frame generation shows two
// drawables per game frame (the generated and the real one, each through its own nextDrawable); the Metal layer cannot
// see that by itself, so it asks here: the GPU layer's "enabled" byte (object + 0x16b, the "GPU layer: enabled" of the
// 2 s state log), read on demand through its own pipe. 0.1.249: before, a 30 fps limit held FSR 3
// frame generation at 30 shown frames (15 of the game).
namespace fsr3_fg_presenting {

uintptr_t g_dev_ptr_addr = 0;  // the device pointer's address in the image's __DATA
uint64_t g_object_off = 0;
int g_probe[2] = {-1, -1};
std::mutex g_mtx;

bool query() {
    std::lock_guard lk(g_mtx);
    const auto dev = *reinterpret_cast<const uintptr_t*>(g_dev_ptr_addr);
    if (!dev) return false;
    const uintptr_t addr = dev + g_object_off + 0x16b;
    uint8_t b = 0;
    if (::write(g_probe[1], reinterpret_cast<const void*>(addr), 1) != 1) return false;  // EFAULT: freed meanwhile
    return ::read(g_probe[0], &b, 1) == 1 && (b & 1u) != 0;
}

void install(uintptr_t dev_ptr_addr, uint64_t object_off) {
    if (pipe2(g_probe, O_NONBLOCK | O_CLOEXEC) != 0) {
        CYP_LOGW(kTag, "Frame rate limit: pipe2 failed (errno %d); with the game's FSR 3 frame generation the limit "
                 "counts shown frames, not game frames", errno);
        return;
    }
    g_dev_ptr_addr = dev_ptr_addr;
    g_object_off = object_off;
    gfx::metal::set_external_frame_gen_query(&query);
    CYP_LOGI(kTag, "Frame rate limit: counts game frames with the game's FSR 3 frame generation too (two drawables "
             "per game frame while its GPU layer is on)");
}

}  // namespace fsr3_fg_presenting

void start_frame_generation_state_log(loader::LoadedImage* main_img) {
    static const uint32_t kAccessor[6] = {0xb002fda8u, 0xf940d508u, 0x529d7a49u, 0x72a021e9u, 0x38696900u, 0xd65f03c0u};
    constexpr uint64_t kAccessorOff = 0x03a73618ULL, kDevicePtrOff = 0x09a281a8ULL, kObjectOff = 0x10fea68ULL;
    const auto base = static_cast<uintptr_t>(main_img->base);
    if (main_img->span_size < 0x09d239b0ULL ||
        std::memcmp(reinterpret_cast<const void*>(base + kAccessorOff), kAccessor, sizeof(kAccessor)) != 0) {
        CYP_LOGW(kTag, "Game frame generation state: the accessor at 0x103a73618 is not the expected code, the state "
                 "is not logged");
        return;
    }
    fsr3_fg_presenting::install(base + kDevicePtrOff, kObjectOff);  // the accessor above reads the same pointer
    // mov w8, #0x7d74 ; ldrb w0, [x0, x8] ; ret | adrp x23, 0x109d23000 ; add x23, x23, #0x9a8 |
    // ldr x20, [x0, #0x7678] | add x8, x0, #0x190000 ; ldrb w9, [x8, #0x2c1]
    struct Expect {
        uint64_t off;
        uint32_t words[3];
        uint32_t count;
    };
    static const Expect kUpper[] = {{0x04606c68ULL, {0x528fae88u, 0x38686800u, 0xd65f03c0u}, 3},
                                    {0x0458c6b4ULL, {0xf002bcb7u, 0x9126a2f7u, 0}, 2},
                                    {0x0458c880ULL, {0xf97b3c14u, 0, 0}, 1},
                                    {0x043959f8ULL, {0x91464008u, 0x394b0509u, 0}, 2}};
    bool upper_known = true;
    for (const Expect& e : kUpper) {
        upper_known = upper_known && std::memcmp(reinterpret_cast<const void*>(base + e.off), e.words, e.count * 4) == 0;
    }
    if (!upper_known) {
        CYP_LOGW(kTag, "Game frame generation state: the renderer's code is not the expected one, only the GPU layer's "
                 "state is logged");
    } else {
        fsr3_fg_sizes::install(base);  // the renderer -> FSR 3 manager path above is verified
    }
    // The two root pointers live in the image's __DATA (mapped for the whole run); everything behind them is game heap
    // that the game frees and re-creates (settings changes, shutdown). Those reads go through a pipe (write(2)
    // returns EFAULT for unmapped memory), so a stale pointer costs a skipped sample instead of the process.
    int probe[2] = {-1, -1};
    if (pipe2(probe, O_NONBLOCK | O_CLOEXEC) != 0) {
        CYP_LOGW(kTag, "Game frame generation state: pipe2 failed (errno %d), the state is not logged", errno);
        return;
    }
    std::thread([base, upper_known, probe] {
        auto peek = [&probe](uintptr_t addr, void* out, size_t len) {
            const ssize_t w = ::write(probe[1], reinterpret_cast<const void*>(addr), len);
            if (w <= 0) return false;
            const ssize_t r = ::read(probe[0], out, static_cast<size_t>(w));  // drains a partial write too
            return w == static_cast<ssize_t>(len) && r == w;
        };
        uint32_t last = ~0u;
        uint32_t last_sizes[7] = {};
        int32_t last_hudless = 0;
        uint32_t last_small = ~0u;  // the first sample is logged even when everything is zero
        for (uint32_t tick = 0;; ++tick) {
            // Fast at first: the game applies its settings in the first seconds.
            std::this_thread::sleep_for(std::chrono::milliseconds(tick < 600 ? 50 : 2000));
            uint32_t mode_on_start = 0xFF, mgr_state = 0;
            if (upper_known) {
                const auto renderer = *reinterpret_cast<const uintptr_t*>(base + 0x09d239a8ULL);
                uint8_t mode = 0;
                uintptr_t mgr = 0;
                if (renderer && peek(renderer + 0x7d74, &mode, 1) && peek(renderer + 0x7678, &mgr, sizeof(mgr))) {
                    mode_on_start = mode;
                    // f[x] = manager + 0x190000 + x: only 0x2a0..0x2ef are read (one read), and the frame state at +0x40.
                    uint8_t f[0x2f0] = {};
                    uint8_t frame_state = 0;
                    if (mgr && peek(mgr + 0x190000 + 0x2a0, f + 0x2a0, 0x50) && peek(mgr + 0x40, &frame_state, 1)) {
                        mgr_state = 1u | (f[0x2c1] & 1u) << 1 | (f[0x2c2] & 1u) << 2 | (f[0x2c8] & 1u) << 3 |
                                    (f[0x2b1] & 1u) << 4 | static_cast<uint32_t>(f[0x2b4]) << 8;
                        // The sizes the generator's passes are dispatched with. Reset (0x104395800) stores its two
                        // size arguments at +0x2b8 / +0x2bc (FinalizeFrameGen 0x1043955d8 zeroes them), Upscale
                        // (0x104395adc) stores +0x2e0..+0x2ec. A run with the mode forced lost the GPU on a pass
                        // whose group count was computed from +0x2b8 / +0x2bc being zero.
                        uint32_t now[7] = {};
                        std::memcpy(&now[0], f + 0x2b8, 8);
                        std::memcpy(&now[2], f + 0x2e0, 16);
                        std::memcpy(&now[6], f + 0x2a4, 4);
                        int32_t hudless = 0;
                        std::memcpy(&hudless, f + 0x2c4, 4);
                        const uint32_t small = static_cast<uint32_t>(f[0x2a8]) | static_cast<uint32_t>(f[0x2b0]) << 8 |
                                               static_cast<uint32_t>(f[0x2b3]) << 16 | static_cast<uint32_t>(f[0x2c0]) << 24;
                        if (std::memcmp(now, last_sizes, sizeof(now)) != 0 || hudless != last_hudless || small != last_small) {
                            std::memcpy(last_sizes, now, sizeof(now));
                            last_hudless = hudless;
                            last_small = small;
                            CYP_LOGI(kTag, "Game frame generation sizes: +0x2b8/+0x2bc (from Reset) %ux%u | +0x2e0/+0x2e4 "
                                     "%ux%u, +0x2e8/+0x2ec %ux%u (from Upscale) | quality %u, flag +0x2a8 %u, upscaler "
                                     "set up %u, upscaler type in use %u, HDR mode %u, HUD-less texture id %d | enabled=%u "
                                     "set up=%u frame state %u",
                                     now[0], now[1], now[2], now[3], now[4], now[5], now[6], small & 0xFFu,
                                     (small >> 8) & 0xFFu, (small >> 16) & 0xFFu, small >> 24, hudless, f[0x2c1] & 1u,
                                     f[0x2b1] & 1u, static_cast<unsigned>(frame_state));
                        }
                    }
                }
            }
            const auto dev = *reinterpret_cast<const uintptr_t*>(base + kDevicePtrOff);
            // fg[x] = the GPU layer's object + x: only 0xe0..0x16f are read, in one read.
            uint8_t fg[0x170] = {};
            if (!dev || !peek(dev + kObjectOff + 0xe0, fg + 0xe0, 0x90)) continue;
            int32_t queued = 0, in_flight = 0;
            float min_duration = 0;
            uintptr_t callback = 0;
            std::memcpy(&queued, fg + 0x10c, 4);
            std::memcpy(&in_flight, fg + 0x114, 4);
            std::memcpy(&min_duration, fg + 0x120, 4);
            std::memcpy(&callback, fg + 0x140, sizeof(callback));
            const uint32_t gpu_state = (fg[0x16b] & 1u) | (fg[0x16a] & 1u) << 1 | (fg[0xe4] & 1u) << 2 |
                                       (fg[0xe5] & 1u) << 3 | (callback != 0 ? 16u : 0u);
            const uint32_t state = gpu_state | mode_on_start << 8 | mgr_state << 16;
            if (state == last) continue;
            last = state;
            CYP_LOGI(kTag, "Game frame generation state: mode at start %u (position in Off/FSR3/MetalFX; the renderer "
                     "wants 2 for FSR 3, ignored with the launcher's FSR 3 FG test) | FSR 3 "
                     "manager %s: enabled=%u, off for now=%u, swapchain replaced=%u, set up=%u, type in use %u | GPU "
                     "layer: enabled=%u, game renders into the generator's textures=%u, switch pending=%u, present "
                     "thread started=%u, dispatch callback %s, frames queued %d, presents in flight %d, minimum time "
                     "per shown frame %.1f ms",
                     mode_on_start, (mgr_state & 1u) ? "exists" : "absent", (mgr_state >> 1) & 1u, (mgr_state >> 2) & 1u,
                     (mgr_state >> 3) & 1u, (mgr_state >> 4) & 1u, mgr_state >> 8, gpu_state & 1u, (gpu_state >> 1) & 1u,
                     (gpu_state >> 2) & 1u, (gpu_state >> 3) & 1u, callback ? "set" : "not set", queued, in_flight,
                     static_cast<double>(min_duration) * 1000.0);
        }
    }).detach();
}

// Mesa's own output into this log, through pipes of ours named as files (/proc/self/fd/N): nothing reaches the disk.
//  - MESA_LOG_FILE (src/util/log.c: fopen(path, "w"), fflush per message; by default Mesa logs only to logcat, which
//    nobody reads): Turnip's TU_DEBUG=perf warnings, driver errors. Label "Driver messages".
//  - MESA_GPU_TRACEFILE with MESA_GPU_TRACES=print (src/util/perf/u_trace.c), only with TU_DEBUG=perf: Turnip's GPU
//    tracepoints, among them end_render_pass with the reason a pass was forced to sysmem / GMEM and why LRZ was
//    disabled (tu_cmd_buffer.cc trace_end_render_pass). They cost a GPU timestamp each. Label "GPU trace".
// A reader thread per pipe groups the lines by kind (digit runs and 0x numbers blanked: one kind per message site and
// argument set) because they repeat for every draw or pass; each new kind is logged once with its first full text
// (up to 300 kinds), and every 10 s a summary lists the 12 kinds seen most often in that window.
void start_mesa_capture(const char* label, const char* file_var) {
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) {
        CYP_LOGW(kTag, "%s capture off: pipe2 failed (errno %d)", label, errno);
        return;
    }
#ifdef F_SETPIPE_SZ
    ::fcntl(fds[1], F_SETPIPE_SZ, 1 << 20);  // room for bursts (a full pipe makes the driver wait for the reader)
#endif
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/fd/%d", fds[1]);
    ::setenv(file_var, path, 1);
    CYP_LOGI(kTag, "%s capture: %s=%s (Mesa drivers only; summary lines tagged CYP_MESA)", label, file_var, path);
    const int rfd = fds[0];  // fds[1] stays open: Mesa opens it again through the /proc path
    std::thread([rfd, label]() {
        struct Kind {
            uint64_t total = 0, window = 0;
            std::string example;
        };
        std::unordered_map<std::string, Kind> kinds;
        constexpr size_t kMaxKinds = 2000, kLogNewKinds = 300;
        std::string buf;
        char chunk[8192];
        uint64_t window_lines = 0, total_lines = 0;
        auto now_ns = [] {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
        };
        int64_t window_start = now_ns();
        // GPU trace: render passes summed by kind (start_render_pass + end_render_pass of u_trace's print format,
        // "<16-digit GPU ns> <delta>: <tracepoint> name=value, ..."). The kind is what decides the pass's cost on the
        // tiler: size, attachments, loads / stores, GMEM or sysmem and why, LRZ and why not.
        const bool rp_mode = std::strcmp(label, "GPU trace") == 0;
        struct PassKind {
            uint64_t count = 0, draws = 0;
            int64_t gpu_ns = 0;
        };
        std::unordered_map<std::string, PassKind> passes;
        std::string rp_start_key;
        int64_t rp_start_ns = -1;
        uint64_t rp_window_passes = 0;
        int64_t rp_window_ns = 0, rp_window_gmem_ns = 0;
        auto field = [](const std::string& s, const char* name) -> std::string {
            const std::string pat = std::string(name) + "=";
            size_t b = s.find(pat);
            if (b == std::string::npos) return {};
            b += pat.size();
            size_t e = s.find(',', b);
            return s.substr(b, e == std::string::npos ? std::string::npos : e - b);
        };
        auto line_ns = [](const std::string& s) -> int64_t {
            size_t i = 0;
            while (i < s.size() && s[i] == ' ') ++i;
            int64_t v = 0;
            size_t d = 0;
            for (; i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])); ++i, ++d) v = v * 10 + (s[i] - '0');
            return d >= 10 ? v : -1;
        };
        // Returns true when the line was a render pass record (not counted as a message kind).
        auto take_render_pass = [&](const std::string& line) -> bool {
            if (line.find(": start_render_pass ") != std::string::npos) {
                rp_start_ns = line_ns(line);
                rp_start_key = field(line, "width") + "x" + field(line, "height") + " att=" +
                               field(line, "attachment_count") + " depth=" + field(line, "hasDepth") +
                               " clear/load/store B/px=" + field(line, "clearCPP") + "/" + field(line, "loadCPP") + "/" +
                               field(line, "storeCPP") + " ubwc=" + field(line, "ubwc");
                return true;
            }
            if (line.find(": end_render_pass ") == std::string::npos) return false;
            const int64_t end_ns = line_ns(line);
            const bool tiled = field(line, "tiledRender") == "true";
            std::string reason = field(line, "forceRenderModeReason");
            std::string lrz_off = field(line, "lrzDisableReason");
            std::string lrz_w_off = field(line, "lrzWriteDisableReason");
            const std::string key = (rp_start_key.empty() ? std::string("?") : rp_start_key) + " | " +
                                    (tiled ? "GMEM" : "sysmem") + (reason.empty() ? "" : " (" + reason + ")") +
                                    " | LRZ " + field(line, "lrz") +
                                    (lrz_off.empty() ? "" : ", off: " + lrz_off) +
                                    (lrz_w_off.empty() ? "" : ", write off: " + lrz_w_off);
            PassKind& pk = passes.size() < kMaxKinds || passes.count(key) ? passes[key] : passes["(other passes)"];
            ++pk.count;
            pk.draws += std::strtoull(field(line, "drawCount").c_str(), nullptr, 10);
            if (rp_start_ns >= 0 && end_ns > rp_start_ns && end_ns - rp_start_ns < 1'000'000'000LL) {
                pk.gpu_ns += end_ns - rp_start_ns;
                rp_window_ns += end_ns - rp_start_ns;
                if (tiled) rp_window_gmem_ns += end_ns - rp_start_ns;
            }
            ++rp_window_passes;
            rp_start_ns = -1;
            rp_start_key.clear();
            return true;
        };
        for (;;) {
            pollfd p{rfd, POLLIN, 0};
            const int r = ::poll(&p, 1, 1000);
            if (r < 0 && errno != EINTR) break;
            if (r > 0) {
                const ssize_t n = ::read(rfd, chunk, sizeof(chunk));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                buf.append(chunk, static_cast<size_t>(n));
                size_t pos;
                while ((pos = buf.find('\n')) != std::string::npos) {
                    std::string line = buf.substr(0, pos);
                    buf.erase(0, pos + 1);
                    if (line.empty()) continue;
                    ++window_lines;
                    ++total_lines;
                    if (rp_mode && take_render_pass(line)) continue;
                    std::string key;
                    key.reserve(line.size());
                    for (size_t i = 0; i < line.size() && key.size() < 200;) {
                        if (line[i] == '0' && i + 1 < line.size() && (line[i + 1] == 'x' || line[i + 1] == 'X')) {
                            i += 2;
                            while (i < line.size() && std::isxdigit(static_cast<unsigned char>(line[i]))) ++i;
                            key += '#';
                        } else if (std::isdigit(static_cast<unsigned char>(line[i]))) {
                            while (i < line.size() && std::isdigit(static_cast<unsigned char>(line[i]))) ++i;
                            key += '#';
                        } else {
                            key += line[i++];
                        }
                    }
                    if (kinds.size() >= kMaxKinds && kinds.find(key) == kinds.end()) key = "(other kinds)";
                    Kind& k = kinds[key];
                    if (k.total == 0) {
                        k.example = line.substr(0, 400);
                        if (kinds.size() <= kLogNewKinds) {
                            CYP_LOGI("CYP_MESA", "%s, new kind #%zu: %s", label, kinds.size(), k.example.c_str());
                        }
                    }
                    ++k.total;
                    ++k.window;
                }
                if (buf.size() > 65536) buf.clear();  // a line without an end: drop it
            }
            const int64_t t = now_ns();
            if (t - window_start >= 10'000'000'000LL) {
                if (rp_window_passes > 0) {
                    std::vector<std::pair<int64_t, const std::string*>> top;
                    for (auto& [key, pk] : passes) {
                        if (pk.count) top.emplace_back(pk.gpu_ns, &key);
                    }
                    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                    const double secs = static_cast<double>(t - window_start) / 1e9;
                    CYP_LOGI("CYP_MESA", "GPU trace %.1fs: %llu render passes, %.1f ms GPU per second in them (%.0f %% "
                             "of it in GMEM passes); pass kinds by GPU time (count, draws, ms per second):", secs,
                             static_cast<unsigned long long>(rp_window_passes),
                             static_cast<double>(rp_window_ns) / 1e6 / secs,
                             rp_window_ns ? 100.0 * static_cast<double>(rp_window_gmem_ns) /
                                                static_cast<double>(rp_window_ns)
                                          : 0.0);
                    for (size_t i = 0; i < top.size() && i < 15; ++i) {
                        const PassKind& pk = passes[*top[i].second];
                        CYP_LOGI("CYP_MESA", "  rp %zu: %llu x, %llu draws, %.2f ms/s | %s", i + 1,
                                 static_cast<unsigned long long>(pk.count), static_cast<unsigned long long>(pk.draws),
                                 static_cast<double>(pk.gpu_ns) / 1e6 / secs, top[i].second->c_str());
                    }
                    for (auto& [key, pk] : passes) pk = PassKind{};
                    rp_window_passes = 0;
                    rp_window_ns = rp_window_gmem_ns = 0;
                }
                if (window_lines > 0) {
                    std::vector<std::pair<uint64_t, const std::string*>> top;
                    for (auto& [key, k] : kinds) {
                        if (k.window) top.emplace_back(k.window, &key);
                    }
                    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                    CYP_LOGI("CYP_MESA", "%s %.1fs: %llu lines in %zu kinds (%llu lines, %zu kinds since "
                             "start); most frequent:", label, static_cast<double>(t - window_start) / 1e9,
                             static_cast<unsigned long long>(window_lines), top.size(),
                             static_cast<unsigned long long>(total_lines), kinds.size());
                    for (size_t i = 0; i < top.size() && i < 12; ++i) {
                        CYP_LOGI("CYP_MESA", "  %llu x %s", static_cast<unsigned long long>(top[i].first),
                                 kinds[*top[i].second].example.c_str());
                    }
                    for (auto& [key, k] : kinds) k.window = 0;
                }
                window_lines = 0;
                window_start = t;
            }
        }
        CYP_LOGW("CYP_MESA", "%s capture stopped (errno %d)", label, errno);
    }).detach();
}
