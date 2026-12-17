// audio_shim.cpp, part: channel-layout downmix, AVAudio engine state.
// Included verbatim by audio_shim.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- AudioChannelLayout -> labels -> stereo downmix ---------------------------------------------------------------
// kAudioChannelLabel_* (CoreAudioBaseTypes.h)
enum : uint32_t {
    kLblUnknown = 0xFFFFFFFFu,
    kLblLeft = 1, kLblRight = 2, kLblCenter = 3, kLblLFE = 4, kLblLeftSurround = 5, kLblRightSurround = 6,
    kLblLeftCenter = 7, kLblRightCenter = 8, kLblCenterSurround = 9, kLblLeftSurroundDirect = 10,
    kLblRightSurroundDirect = 11, kLblTopCenterSurround = 12, kLblVerticalHeightLeft = 13,
    kLblVerticalHeightCenter = 14, kLblVerticalHeightRight = 15, kLblTopBackLeft = 16, kLblTopBackCenter = 17,
    kLblTopBackRight = 18, kLblRearSurroundLeft = 33, kLblRearSurroundRight = 34, kLblLeftWide = 35,
    kLblRightWide = 36, kLblLFE2 = 37, kLblLeftTotal = 38, kLblRightTotal = 39, kLblMono = 42,
    kLblLeftTopMiddle = 49, kLblRightTopMiddle = 51, kLblLeftTopRear = 52, kLblCenterTopRear = 53,
    kLblRightTopRear = 54, kLblAmbisonicW = 200, kLblAmbisonicX = 201, kLblAmbisonicY = 202,
    kLblAmbisonicZ = 203, kLblHeadphonesLeft = 301, kLblHeadphonesRight = 302,
    kLblHoaAcn0 = 2u << 16,  // kAudioChannelLabel_HOA_ACN_0 (| ACN index)
};
constexpr uint32_t kTagUseChannelDescriptions = 0;
constexpr uint32_t kTagUseChannelBitmap = 1u << 16;
constexpr uint32_t kTagHoaAcnSn3d = 190u << 16;
constexpr uint32_t kTagHoaAcnN3d = 191u << 16;

struct TagLabels {
    uint32_t tag_hi;  // tag >> 16
    std::vector<uint32_t> labels;
};

// Channel order of the fixed-layout tags (CoreAudioBaseTypes.h). The game's AkAVAudioEngineSink maps Wwise channel
// configs to Mono, Stereo, StereoHeadphones, DVD_4, MPEG_3_0_A, ITU_2_2, MPEG_5_1_A, WAVE_7_1, Atmos_5_1_2,
// Atmos_7_1_2, Atmos_7_1_4 (its table at 0x107ef6648) and otherwise to UseChannelBitmap or HOA_ACN_SN3D.
const std::vector<TagLabels>& tag_label_table() {
    constexpr uint32_t L = kLblLeft, R = kLblRight, C = kLblCenter, LFE = kLblLFE, Ls = kLblLeftSurround,
                       Rs = kLblRightSurround, Lc = kLblLeftCenter, Rc = kLblRightCenter, Cs = kLblCenterSurround,
                       Rls = kLblRearSurroundLeft, Rrs = kLblRearSurroundRight, Lw = kLblLeftWide, Rw = kLblRightWide,
                       Vhl = kLblVerticalHeightLeft, Vhr = kLblVerticalHeightRight, Ltm = kLblLeftTopMiddle,
                       Rtm = kLblRightTopMiddle, Ltr = kLblLeftTopRear, Rtr = kLblRightTopRear;
    static const std::vector<TagLabels> table = {
        {100, {kLblMono}},
        {101, {L, R}},
        {102, {kLblHeadphonesLeft, kLblHeadphonesRight}},
        {103, {kLblLeftTotal, kLblRightTotal}},
        {106, {L, R}},  // Binaural
        {107, {kLblAmbisonicW, kLblAmbisonicX, kLblAmbisonicY, kLblAmbisonicZ}},
        {108, {L, R, Ls, Rs}},
        {109, {L, R, Rls, Rrs, C}},
        {110, {L, R, Rls, Rrs, C, Cs}},
        {113, {L, R, C}},
        {114, {C, L, R}},
        {115, {L, R, C, Cs}},
        {116, {C, L, R, Cs}},
        {117, {L, R, C, Ls, Rs}},
        {118, {L, R, Ls, Rs, C}},
        {119, {L, C, R, Ls, Rs}},
        {120, {C, L, R, Ls, Rs}},
        {121, {L, R, C, LFE, Ls, Rs}},
        {122, {L, R, Ls, Rs, C, LFE}},
        {123, {L, C, R, Ls, Rs, LFE}},
        {124, {C, L, R, Ls, Rs, LFE}},
        {125, {L, R, C, LFE, Ls, Rs, Cs}},
        {126, {L, R, C, LFE, Ls, Rs, Lc, Rc}},
        {127, {C, Lc, Rc, L, R, Ls, Rs, LFE}},
        {128, {L, R, C, LFE, Ls, Rs, Rls, Rrs}},
        {131, {L, R, Cs}},
        {132, {L, R, Ls, Rs}},
        {133, {L, R, LFE}},
        {185, {L, R, Rls, Rrs}},
        {186, {L, R, C, Rls, Rrs}},
        {187, {L, R, C, LFE, Rls, Rrs}},
        {188, {L, R, C, LFE, Cs, Ls, Rs}},
        {189, {L, R, C, LFE, Rls, Rrs, Ls, Rs}},
        {192, {L, R, C, LFE, Ls, Rs, Rls, Rrs, Vhl, Vhr, Ltr, Rtr}},
        {193, {L, R, C, LFE, Ls, Rs, Rls, Rrs, Lw, Rw, Vhl, Vhr, Ltm, Rtm, Ltr, Rtr}},
        {194, {L, R, C, LFE, Ls, Rs, Ltm, Rtm}},
        {195, {L, R, C, LFE, Ls, Rs, Vhl, Vhr, Ltr, Rtr}},
        {196, {L, R, C, LFE, Ls, Rs, Rls, Rrs, Ltm, Rtm}},
    };
    return table;
}

void warn_unknown_layout_once(const char* what, uint32_t value) {
    static std::mutex mtx;
    static std::vector<std::pair<const char*, uint32_t>> seen;
    const std::pair<const char*, uint32_t> key{what, value};
    {
        std::lock_guard lock(mtx);
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
        seen.push_back(key);
    }
    CYP_LOGW(kTag, "AudioChannelLayout: %s 0x%08x not decoded; its channels are mixed to the centre", what, value);
}

// Stereo downmix of one labelled channel: front channels at unity on their side, centre / surround / rear / height
// channels at -3 dB, LFE dropped (the AVAudioEngine mixer's downmix of a multichannel bed to a stereo device).
void label_gains(uint32_t label, uint32_t tag, float& gl, float& gr) {
    constexpr float k = 0.70710678f;
    switch (label) {
        case kLblLeft: case kLblLeftCenter: case kLblLeftWide: case kLblLeftTotal: case kLblHeadphonesLeft:
            gl = 1.0f; gr = 0.0f; return;
        case kLblRight: case kLblRightCenter: case kLblRightWide: case kLblRightTotal: case kLblHeadphonesRight:
            gl = 0.0f; gr = 1.0f; return;
        case kLblLeftSurround: case kLblLeftSurroundDirect: case kLblRearSurroundLeft: case kLblVerticalHeightLeft:
        case kLblTopBackLeft: case kLblLeftTopMiddle: case kLblLeftTopRear:
            gl = k; gr = 0.0f; return;
        case kLblRightSurround: case kLblRightSurroundDirect: case kLblRearSurroundRight: case kLblVerticalHeightRight:
        case kLblTopBackRight: case kLblRightTopMiddle: case kLblRightTopRear:
            gl = 0.0f; gr = k; return;
        case kLblCenter: case kLblCenterSurround: case kLblTopCenterSurround: case kLblVerticalHeightCenter:
        case kLblTopBackCenter: case kLblCenterTopRear: case kLblMono:
            gl = k; gr = k; return;
        case kLblLFE: case kLblLFE2:
            gl = 0.0f; gr = 0.0f; return;
        // First-order B-format (FuMa: W carries -3 dB, so it gets +3 dB here to match the ACN/SN3D decode below).
        case kLblAmbisonicW: gl = 1.0f; gr = 1.0f; return;
        case kLblAmbisonicY: gl = 0.5f; gr = -0.5f; return;
        case kLblAmbisonicX: case kLblAmbisonicZ: gl = 0.0f; gr = 0.0f; return;
        default: break;
    }
    // Higher-order ambisonics, ACN channel order (Wwise ambisonic bed: AmbiX = ACN + SN3D). Stereo decode from the
    // first-order components: L/R = 0.707*W +- 0.5*Y (Y, ACN 1, points left). A source straight ahead lands at
    // -3 dB per side like a centre channel, a source at 90 degrees mostly on its side. Orders >= 2 only sharpen the
    // image on a speaker array; a two-channel decode does not use them. N3D scales order 1 by sqrt(3).
    if ((label & 0xFFFF0000u) == kLblHoaAcn0) {
        const uint32_t acn = label & 0xFFFFu;
        const float y_scale = (tag & 0xFFFF0000u) == kTagHoaAcnN3d ? 0.57735027f : 1.0f;
        if (acn == 0) { gl = k; gr = k; return; }
        if (acn == 1) { gl = 0.5f * y_scale; gr = -0.5f * y_scale; return; }
        gl = 0.0f; gr = 0.0f;
        return;
    }
    gl = k; gr = k;
}

// Equal-power pan of a mono AVAudio3DMixing point source. AVAudioEnvironmentNode coordinates: listener at the
// origin facing -Z, +X to the right. The sink sets rolloffFactor 0 (Wwise applies distance attenuation itself),
// so only the direction matters; sources behind the listener fold to the front.
void pan_gains(const float pos[3], float& gl, float& gr) {
    const float x = pos[0], z = pos[2];
    float pan = 0.0f;
    const float r = std::sqrt(x * x + z * z);
    if (r > 1e-6f) pan = std::clamp(x / r, -1.0f, 1.0f);
    const float theta = (pan + 1.0f) * 0.78539816f;  // 0 .. pi/2
    gl = std::cos(theta);
    gr = std::sin(theta);
}

void recompute_gains(AVSourceEntry& e) {
    e.gain_l.fill(0.0f);
    e.gain_r.fill(0.0f);
    if (e.channels == 1) {
        float gl = 0.70710678f, gr = 0.70710678f;
        if (e.positioned) pan_gains(e.pos, gl, gr);
        e.gain_l[0] = gl * e.volume;
        e.gain_r[0] = gr * e.volume;
        return;
    }
    for (uint32_t c = 0; c < e.channels && c < kAvMaxChannels; ++c) {
        float gl, gr;
        label_gains(e.labels[c], e.layout_tag, gl, gr);
        e.gain_l[c] = gl * e.volume;
        e.gain_r[c] = gr * e.volume;
    }
}

AVSourceEntry* find_source(AVAudioState& st, void* node) {
    for (auto& e : st.sources) {
        if (e.node == node) return &e;
    }
    return nullptr;
}

AVEngineEntry& engine_entry(AVAudioState& st, void* engine) {
    for (auto& e : st.engines) {
        if (e.engine == engine) return e;
    }
    st.engines.push_back({engine, false});
    return st.engines.back();
}

bool engine_running(const AVAudioState& st, void* engine) {
    for (const auto& e : st.engines) {
        if (e.engine == engine) return e.running;
    }
    return false;
}

bool source_live(const AVAudioState& st, const AVSourceEntry& e) {
    return e.connected && e.block && e.block->invoke && engine_running(st, e.engine);
}

#ifdef __ANDROID__
constexpr uint32_t kMaxChunk = 2048;

aaudio_data_callback_result_t av_aaudio_callback(
    AAudioStream*,
    void*,
    void* audio_data,
    int32_t num_frames) {
    auto& st = av_audio_state();
    float* out = static_cast<float*>(audio_data);
    if (num_frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    // Timed from before the lock: a wait for st.mtx is part of what this callback costs the device's deadline.
    const int64_t t0 = monotonic_ns();
    uint64_t pulls = 0;
    std::memset(out, 0, static_cast<size_t>(num_frames) * kAvOutChannels * sizeof(float));

    std::lock_guard lock(st.mtx);
    float* scratch = st.scratch.data();

    uint32_t remaining = static_cast<uint32_t>(num_frames);
    uint32_t offset = 0;
    while (remaining > 0) {
        const uint32_t chunk = std::min(remaining, kMaxChunk);
        float* dst = out + offset * kAvOutChannels;

        CoreAudioTimeStamp ts{};
        const uint64_t cur = st.sample_cursor.fetch_add(chunk, std::memory_order_relaxed);
        ts.mSampleTime = static_cast<double>(cur);
        ts.mHostTime = cur * 1000000000ULL / std::max(1u, st.sample_rate);

        for (const auto& src : st.sources) {
            if (!source_live(st, src)) continue;
            const uint32_t sch = std::clamp(src.channels, 1u, kAvMaxChannels);
            uint8_t is_silence = 0;
            CoreAudioBufferListN abl{};
            if (src.interleaved) {
                std::memset(scratch, 0, static_cast<size_t>(chunk) * sch * sizeof(float));
                abl.mNumberBuffers = 1;
                abl.mBuffers[0].mNumberChannels = sch;
                abl.mBuffers[0].mDataByteSize = chunk * sch * sizeof(float);
                abl.mBuffers[0].mData = scratch;
            } else {
                abl.mNumberBuffers = sch;
                for (uint32_t c = 0; c < sch; ++c) {
                    float* plane = scratch + static_cast<size_t>(c) * kMaxChunk;
                    std::memset(plane, 0, static_cast<size_t>(chunk) * sizeof(float));
                    abl.mBuffers[c].mNumberChannels = 1;
                    abl.mBuffers[c].mDataByteSize = chunk * sizeof(float);
                    abl.mBuffers[c].mData = plane;
                }
            }
            const int32_t rc = src.block->invoke(src.block, &is_silence, &ts, chunk, &abl);
            ++pulls;
            if (rc != 0 || is_silence) continue;
            for (uint32_t c = 0; c < sch; ++c) {
                const float gl = src.gain_l[c], gr = src.gain_r[c];
                if (gl == 0.0f && gr == 0.0f) continue;
                const float* in = src.interleaved ? scratch + c : scratch + static_cast<size_t>(c) * kMaxChunk;
                const size_t stride = src.interleaved ? sch : 1;
                for (uint32_t f = 0; f < chunk; ++f) {
                    const float s = in[f * stride];
                    dst[f * 2] += s * gl;
                    dst[f * 2 + 1] += s * gr;
                }
            }
        }
        offset += chunk;
        remaining -= chunk;
    }
    // Two vDSO clock reads and four relaxed atomics per ~10 ms callback. The max is only raised here and reset by
    // the stats thread, hence the compare-exchange.
    const uint64_t dt = static_cast<uint64_t>(std::max<int64_t>(0, monotonic_ns() - t0));
    g_mix_ns.fetch_add(dt, std::memory_order_relaxed);
    g_mix_calls.fetch_add(1, std::memory_order_relaxed);
    g_mix_pulls.fetch_add(pulls, std::memory_order_relaxed);
    uint64_t prev_max = g_mix_max_ns.load(std::memory_order_relaxed);
    while (dt > prev_max && !g_mix_max_ns.compare_exchange_weak(prev_max, dt, std::memory_order_relaxed)) {
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void open_av_stream_locked(AVAudioState& st);

// AAudio reports a dead stream here (AAUDIO_ERROR_DISCONNECTED when the output device changes: headphones plugged
// or pulled, Bluetooth connecting, ...). Until 0.1.95 no error callback was set, so the game went silent until the
// next launch. The stream must not be closed from this callback: a worker closes it and opens a new one on the
// current default device.
std::atomic<bool> g_av_restart_pending{false};

void av_stream_restart_worker() {
    auto& st = av_audio_state();
    AAudioStream* old = nullptr;
    {
        std::lock_guard lock(st.mtx);
        old = st.stream;
        st.stream = nullptr;
    }
    if (old) {
        // Outside the lock: close waits for a running data callback, and the callback takes st.mtx.
        AAudioStream_requestStop(old);
        AAudioStream_close(old);
    }
    {
        std::lock_guard lock(st.mtx);
        bool any_running = false;
        for (const auto& e : st.engines) any_running = any_running || e.running;
        if (any_running) open_av_stream_locked(st);
        CYP_LOGI(kTag, "AVAudioEngine AAudio stream reopened after an error: %s",
                 st.stream ? "ok" : (any_running ? "FAILED (silent until the next engine start)" : "no engine running"));
    }
    g_av_restart_pending.store(false, std::memory_order_release);
}

void av_aaudio_error_callback(AAudioStream* /*stream*/, void* /*user*/, aaudio_result_t error) {
    CYP_LOGW(kTag, "AVAudioEngine AAudio stream error %d (%s): reopening the stream", static_cast<int>(error),
             AAudio_convertResultToText(error));
    if (g_av_restart_pending.exchange(true, std::memory_order_acq_rel)) return;
    std::thread(av_stream_restart_worker).detach();
}

void open_av_stream_locked(AVAudioState& st) {
    if (st.stream) return;
    st.scratch.assign(static_cast<size_t>(kAvMaxChannels) * kMaxChunk, 0.0f);
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
        CYP_LOGW(kTag, "AVAudioEngine: AAudio_createStreamBuilder failed");
        return;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(st.sample_rate));
    AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(kAvOutChannels));
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    // Pull 512 frames per callback like a default macOS IO buffer (the device burst is 192 frames).
    AAudioStreamBuilder_setFramesPerDataCallback(builder, kAvFramesPerCallback);
    AAudioStreamBuilder_setDataCallback(builder, av_aaudio_callback, nullptr);
    AAudioStreamBuilder_setErrorCallback(builder, av_aaudio_error_callback, nullptr);
    if (AAudioStreamBuilder_openStream(builder, &st.stream) == AAUDIO_OK && st.stream) {
        AAudioStream_requestStart(st.stream);
        CYP_LOGI(kTag, "AVAudioEngine AAudio stream started (%u Hz, %u ch, sources=%zu, %d frames/callback, burst %d)",
                 st.sample_rate, kAvOutChannels, st.sources.size(), AAudioStream_getFramesPerDataCallback(st.stream),
                 AAudioStream_getFramesPerBurst(st.stream));
    } else {
        st.stream = nullptr;
        CYP_LOGW(kTag, "AVAudioEngine AAudio openStream failed");
    }
    AAudioStreamBuilder_delete(builder);
}
#endif

// One source bus as the log shows it: "36 ch ambisonic order 5 ACN/SN3D (tag 0x00be0024)", "2 ch stereo (tag ...)".
std::string bus_text(uint32_t tag, uint32_t channels) {
    char b[96];
    const uint32_t hi = tag & 0xFFFF0000u;
    if (hi == kTagHoaAcnSn3d || hi == kTagHoaAcnN3d) {
        const auto order = static_cast<int>(std::lround(std::sqrt(static_cast<double>(channels)))) - 1;
        std::snprintf(b, sizeof(b), "%u ch ambisonic order %d %s (tag 0x%08x)", channels, order,
                      hi == kTagHoaAcnSn3d ? "ACN/SN3D" : "ACN/N3D", tag);
        return b;
    }
    const char* name = nullptr;
    switch (tag >> 16) {
        case 100: name = "mono"; break;
        case 101: name = "stereo"; break;
        case 102: name = "stereo headphones"; break;
        case 106: name = "binaural"; break;
        case 0: name = "channel descriptions"; break;
        case 1: name = "channel bitmap"; break;
        default: name = "layout"; break;
    }
    std::snprintf(b, sizeof(b), "%u ch %s (tag 0x%08x)", channels, name, tag);
    return b;
}

// --- "Audio 10.0s (O2)" line --------------------------------------------------------------------------------------
// The point of the stereo mode is CPU time on Wwise's own thread, AK::AudioMgr (it renders the busses and voices).
// The metal runtime's per-thread lines only show the busiest threads, so AK::AudioMgr can drop out of them once it is
// cheaper; this line always names it. It also shows the other Wwise threads (names starting "AK::") and what our
// AAudio mixer costs, so both ends of the path are in one place. Runs on its own thread (cyp-aud-stats), started by
// the first AVAudioEngine start; one /proc/self/task walk (~75 threads) every 10 s.

// The CPU clock of one thread of this process (run time in ns, the first field of /proc/<tid>/schedstat):
// MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED) of the kernel's include/linux/posix-timers.h, as in perf_hint.cpp. The
// kernel lets a process read the clocks of its own threads; a thread that has ended answers EINVAL.
bool thread_cpu_ns(int tid, int64_t* out) {
    const auto clock = static_cast<clockid_t>((~static_cast<uint32_t>(tid) << 3) | 6u);
    timespec ts{};
    if (clock_gettime(clock, &ts) != 0) return false;
    *out = static_cast<int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
    return true;
}

std::string thread_comm(int tid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/comm", tid);
    std::string name;
    if (FILE* f = std::fopen(path, "re")) {
        char b[64] = {};
        if (std::fgets(b, sizeof(b), f)) name = b;
        std::fclose(f);
    }
    while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) name.pop_back();
    return name;
}

struct WwiseThread {
    int tid = 0;
    bool audio_mgr = false;  // comm is exactly "AK::AudioMgr"
    int64_t last_ns = 0;
};

// The process's threads named "AK::*", with their CPU clocks now. Threads seen in `prev` keep their old reading in
// last_ns (the caller takes the delta); new ones start from now and are counted from the next window.
std::vector<WwiseThread> scan_wwise_threads(const std::vector<WwiseThread>& prev, std::vector<int64_t>* now_ns) {
    std::vector<WwiseThread> out;
    now_ns->clear();
    DIR* d = opendir("/proc/self/task");
    if (!d) return out;
    while (const dirent* e = readdir(d)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        const int tid = std::atoi(e->d_name);
        const std::string n = thread_comm(tid);
        if (n.rfind("AK::", 0) != 0) continue;
        int64_t cur = 0;
        if (!thread_cpu_ns(tid, &cur)) continue;  // ended between readdir and now
        WwiseThread t;
        t.tid = tid;
        t.audio_mgr = n == "AK::AudioMgr";
        t.last_ns = cur;
        for (const auto& p : prev) {
            if (p.tid == tid) t.last_ns = p.last_ns;
        }
        out.push_back(t);
        now_ns->push_back(cur);
    }
    closedir(d);
    return out;
}

[[noreturn]] void audio_stats_loop() {
    pthread_setname_np(pthread_self(), "cyp-aud-stats");
    std::vector<WwiseThread> threads;
    std::vector<int64_t> now_ns;
    threads = scan_wwise_threads({}, &now_ns);  // baseline: the first window already has a value
    int64_t t_prev = monotonic_ns();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        const int64_t t_now = monotonic_ns();
        const double win_ns = static_cast<double>(std::max<int64_t>(1, t_now - t_prev));
        t_prev = t_now;

        threads = scan_wwise_threads(threads, &now_ns);
        int64_t mgr_ns = 0, other_ns = 0;
        int mgr_tid = 0;
        size_t others = 0;
        for (size_t i = 0; i < threads.size(); ++i) {
            const int64_t delta = std::max<int64_t>(0, now_ns[i] - threads[i].last_ns);
            if (threads[i].audio_mgr) {
                mgr_ns += delta;
                mgr_tid = threads[i].tid;
            } else {
                other_ns += delta;
                ++others;
            }
            threads[i].last_ns = now_ns[i];
        }

        const uint64_t mix_ns = g_mix_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t mix_max = g_mix_max_ns.exchange(0, std::memory_order_relaxed);
        const uint64_t calls = g_mix_calls.exchange(0, std::memory_order_relaxed);
        const uint64_t pulls = g_mix_pulls.exchange(0, std::memory_order_relaxed);
        if (calls == 0 && mgr_ns == 0 && other_ns == 0) continue;  // nothing played (paused / in the background)

        char mgr[96];
        if (mgr_tid != 0) {
            std::snprintf(mgr, sizeof(mgr), "AK::AudioMgr %.1f %% of a core (tid %d)", 100.0 * mgr_ns / win_ns, mgr_tid);
        } else {
            std::snprintf(mgr, sizeof(mgr), "AK::AudioMgr not found among the process's threads");
        }
        CYP_LOGI(kTag,
                 "Audio %.1fs (O2): output %s, %s; %s; other AK:: threads %.1f %% (%zu); mixer callback %.1f %% "
                 "(%llu calls, avg %.0f us, max %.0f us, %.1f sources/call)",
                 win_ns / 1e9, output_mode_text(), gate_state_text(), mgr, 100.0 * other_ns / win_ns, others,
                 100.0 * static_cast<double>(mix_ns) / win_ns, static_cast<unsigned long long>(calls),
                 calls ? static_cast<double>(mix_ns) / 1e3 / static_cast<double>(calls) : 0.0,
                 static_cast<double>(mix_max) / 1e3,
                 calls ? static_cast<double>(pulls) / static_cast<double>(calls) : 0.0);
    }
}

void start_audio_stats_once() {
    static std::atomic<bool> started{false};
    if (started.exchange(true, std::memory_order_acq_rel)) return;
    std::thread(audio_stats_loop).detach();
}

}  // namespace
