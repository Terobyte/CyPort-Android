// audio_shim.cpp, part: output mode, AudioQueue.
// Included verbatim by audio_shim.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- Output mode and the cost of the audio path (runtime audit O2, audio_shim.hpp) ---------------------------------
std::atomic<bool> g_legacy_spatial{false};

// What apply_output_mode did with the Wwise sink's spatial gate; shown in the engine-start and "Audio 10.0s" lines so
// a log proves which path the game took.
enum GateState : int { kGateNotApplied = 0, kGatePatched, kGateAlreadyPatched, kGateLegacy, kGateRefused };
std::atomic<int> g_gate_state{kGateNotApplied};

const char* output_mode_text() { return g_legacy_spatial.load(std::memory_order_relaxed) ? "spatial (legacy)" : "stereo"; }

const char* gate_state_text() {
    switch (g_gate_state.load(std::memory_order_relaxed)) {
        case kGatePatched: return "Wwise spatial gate patched";
        case kGateAlreadyPatched: return "Wwise spatial gate already patched";
        case kGateLegacy: return "Wwise spatial gate left as it is";
        case kGateRefused: return "Wwise spatial gate NOT patched: unexpected code, see the load-time warning";
        default: return "Wwise spatial gate NOT patched: apply_output_mode was not called";
    }
}

// Cost of the AAudio mixer callback (av_aaudio_callback), summed by the callback and taken by the stats thread.
std::atomic<uint64_t> g_mix_ns{0};
std::atomic<uint64_t> g_mix_max_ns{0};
std::atomic<uint64_t> g_mix_calls{0};
std::atomic<uint64_t> g_mix_pulls{0};  // render blocks invoked (live source nodes, per 2048-frame chunk)

int64_t monotonic_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

// --- AudioQueue (output) ------------------------------------------------------------------------------------
// Used by libBink2MacArm64 for movie sound (its only audio import). Apple semantics implemented: buffers are
// played in enqueue order once AudioQueueStart was called; every buffer that finished playing (or was discarded
// by AudioQueueReset) is handed back through the output callback, on a queue-owned thread (Bink passes no run
// loop). Bink paces playback by these returned buffers, so a queue that never returns them stalls the movie.
struct AQStreamDesc {  // AudioStreamBasicDescription
    double mSampleRate;
    uint32_t mFormatID;
    uint32_t mFormatFlags;
    uint32_t mBytesPerPacket;
    uint32_t mFramesPerPacket;
    uint32_t mBytesPerFrame;
    uint32_t mChannelsPerFrame;
    uint32_t mBitsPerChannel;
    uint32_t mReserved;
};
struct AQBuffer {  // AudioQueueBuffer (LP64 layout)
    uint32_t mAudioDataBytesCapacity;
    void* mAudioData;
    uint32_t mAudioDataByteSize;
    void* mUserData;
    uint32_t mPacketDescriptionCapacity;
    void* mPacketDescriptions;
    uint32_t mPacketDescriptionCount;
};
static_assert(sizeof(AQBuffer) == 56, "AudioQueueBuffer layout");
static_assert(offsetof(AQBuffer, mAudioDataByteSize) == 16, "AudioQueueBuffer layout");
using AQOutputCallback = void (*)(void* user, void* queue, AQBuffer* buffer);

constexpr uint32_t kFmtLinearPCM = 0x6C70636D;  // 'lpcm'
constexpr uint32_t kFmtFlagFloat = 1u << 0;
constexpr uint32_t kFmtFlagSignedInt = 1u << 2;
constexpr uint32_t kFmtFlagNonInterleaved = 1u << 5;

struct AudioQueueObj {
    AQStreamDesc fmt{};
    AQOutputCallback cb = nullptr;
    void* user = nullptr;
    uint32_t id = 0;
    enum class Sample { Unsupported, F32, S16, S32 } sample = Sample::Unsupported;
    uint32_t channels = 2;
    uint32_t bytes_per_frame = 0;

    std::mutex mtx;
    std::condition_variable cv;
    std::deque<AQBuffer*> queued;  // playing order; front is partially consumed up to front_off bytes
    uint32_t front_off = 0;
    std::deque<AQBuffer*> done;    // to hand back through cb
    std::vector<AQBuffer*> owned;
    bool started = false;
    bool quit = false;
    std::thread worker;
    std::thread::id worker_id;
    uint64_t frames_played = 0;
    uint64_t underrun_frames = 0;
    uint64_t enqueued = 0;
    uint64_t returned = 0;
#ifdef __ANDROID__
    AAudioStream* stream = nullptr;
#endif
};

std::atomic<uint32_t> g_aq_ids{0};

float aq_sample(const AudioQueueObj& q, const uint8_t* frame, uint32_t ch) {
    switch (q.sample) {
        case AudioQueueObj::Sample::F32: {
            float v;
            std::memcpy(&v, frame + ch * 4, 4);
            return v;
        }
        case AudioQueueObj::Sample::S16: {
            int16_t v;
            std::memcpy(&v, frame + ch * 2, 2);
            return static_cast<float>(v) * (1.0f / 32768.0f);
        }
        case AudioQueueObj::Sample::S32: {
            int32_t v;
            std::memcpy(&v, frame + ch * 4, 4);
            return static_cast<float>(v) * (1.0f / 2147483648.0f);
        }
        default:
            return 0.0f;
    }
}

#ifdef __ANDROID__
aaudio_data_callback_result_t aq_aaudio_callback(AAudioStream*, void* user, void* audio_data, int32_t num_frames) {
    auto* q = static_cast<AudioQueueObj*>(user);
    float* out = static_cast<float*>(audio_data);
    const uint32_t ch = q->channels;
    uint32_t written = 0;
    bool returned_any = false;
    {
        std::lock_guard lock(q->mtx);
        while (written < static_cast<uint32_t>(num_frames) && q->started && !q->queued.empty()) {
            AQBuffer* b = q->queued.front();
            const uint32_t size = std::min(b->mAudioDataByteSize, b->mAudioDataBytesCapacity);
            const uint32_t avail_frames = q->bytes_per_frame ? (size - std::min(size, q->front_off)) / q->bytes_per_frame : 0;
            const uint32_t n = std::min(avail_frames, static_cast<uint32_t>(num_frames) - written);
            const auto* src = static_cast<const uint8_t*>(b->mAudioData) + q->front_off;
            for (uint32_t f = 0; f < n; ++f) {
                for (uint32_t c = 0; c < ch; ++c) out[(written + f) * ch + c] = aq_sample(*q, src + f * q->bytes_per_frame, c);
            }
            written += n;
            q->front_off += n * q->bytes_per_frame;
            if (avail_frames == n) {  // buffer drained (or empty / partial trailing frame)
                q->queued.pop_front();
                q->front_off = 0;
                q->done.push_back(b);
                returned_any = true;
            }
        }
        q->frames_played += written;
        if (q->started) q->underrun_frames += static_cast<uint32_t>(num_frames) - written;
    }
    if (written < static_cast<uint32_t>(num_frames)) {
        std::memset(out + written * ch, 0, (static_cast<size_t>(num_frames) - written) * ch * sizeof(float));
    }
    if (returned_any) q->cv.notify_one();
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
#endif

void aq_worker(AudioQueueObj* q) {
    cyport::darwin::apply_runtime_thread_policy("audio-queue");  // docs/runtime-audit.md D4
    std::unique_lock lock(q->mtx);
    while (true) {
        q->cv.wait(lock, [&] { return q->quit || !q->done.empty(); });
        if (q->quit) break;
        AQBuffer* b = q->done.front();
        q->done.pop_front();
        ++q->returned;
        lock.unlock();
        if (q->cb) q->cb(q->user, q, b);
        lock.lock();
    }
}

int32_t aq_new_output(const AQStreamDesc* fmt, AQOutputCallback cb, void* user, void* run_loop, void* run_loop_mode,
                      uint32_t flags, void** out) {
    if (!fmt || !out) return -50;  // kAudio_ParamError
    auto* q = new AudioQueueObj();
    q->fmt = *fmt;
    q->cb = cb;
    q->user = user;
    q->id = g_aq_ids.fetch_add(1) + 1;
    q->channels = std::clamp(fmt->mChannelsPerFrame, 1u, 8u);
    q->bytes_per_frame = fmt->mBytesPerFrame;
    if (fmt->mFormatID == kFmtLinearPCM && !(fmt->mFormatFlags & kFmtFlagNonInterleaved)) {
        if ((fmt->mFormatFlags & kFmtFlagFloat) && fmt->mBitsPerChannel == 32) q->sample = AudioQueueObj::Sample::F32;
        else if ((fmt->mFormatFlags & kFmtFlagSignedInt) && fmt->mBitsPerChannel == 16) q->sample = AudioQueueObj::Sample::S16;
        else if ((fmt->mFormatFlags & kFmtFlagSignedInt) && fmt->mBitsPerChannel == 32) q->sample = AudioQueueObj::Sample::S32;
    }
    if (q->bytes_per_frame == 0) q->bytes_per_frame = q->channels * std::max(1u, fmt->mBitsPerChannel / 8);
    CYP_LOGI(kTag, "AudioQueueNewOutput #%u: %.0f Hz fmt='%c%c%c%c' flags=0x%x %u ch %u bits %u B/frame cb=%p user=%p "
             "runloop=%p mode=%p qflags=0x%x -> %s", q->id, fmt->mSampleRate, (fmt->mFormatID >> 24) & 0xFF,
             (fmt->mFormatID >> 16) & 0xFF, (fmt->mFormatID >> 8) & 0xFF, fmt->mFormatID & 0xFF, fmt->mFormatFlags,
             fmt->mChannelsPerFrame, fmt->mBitsPerChannel, fmt->mBytesPerFrame, reinterpret_cast<void*>(cb), user,
             run_loop, run_loop_mode, flags,
             q->sample == AudioQueueObj::Sample::Unsupported ? "UNSUPPORTED sample format (plays silence)" : "ok");
    if (run_loop) {
        CYP_LOGW(kTag, "AudioQueue #%u: callback run loop %p requested; callbacks run on the queue thread instead",
                 q->id, run_loop);
    }
    q->worker = std::thread(aq_worker, q);
    q->worker_id = q->worker.get_id();
    *out = q;
    return 0;
}

int32_t aq_allocate_buffer(void* aq, uint32_t size, AQBuffer** out) {
    auto* q = static_cast<AudioQueueObj*>(aq);
    if (!q || !out) return -50;
    auto* b = static_cast<AQBuffer*>(std::calloc(1, sizeof(AQBuffer)));
    b->mAudioDataBytesCapacity = size;
    b->mAudioData = std::calloc(1, std::max<uint32_t>(size, 16));
    {
        std::lock_guard lock(q->mtx);
        q->owned.push_back(b);
    }
    *out = b;
    return 0;
}

int32_t aq_enqueue_buffer(void* aq, AQBuffer* b, uint32_t, const void*) {
    auto* q = static_cast<AudioQueueObj*>(aq);
    if (!q || !b) return -50;
    std::lock_guard lock(q->mtx);
    q->queued.push_back(b);
    ++q->enqueued;
    return 0;
}

int32_t aq_start(void* aq, const void*) {
    auto* q = static_cast<AudioQueueObj*>(aq);
    if (!q) return -50;
#ifdef __ANDROID__
    if (!q->stream) {
        AAudioStreamBuilder* builder = nullptr;
        if (AAudio_createStreamBuilder(&builder) == AAUDIO_OK && builder) {
            AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
            AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(q->fmt.mSampleRate));
            AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(q->channels));
            AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
            AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
            AAudioStreamBuilder_setDataCallback(builder, aq_aaudio_callback, q);
            const aaudio_result_t r = AAudioStreamBuilder_openStream(builder, &q->stream);
            if (r != AAUDIO_OK) {
                CYP_LOGW(kTag, "AudioQueue #%u: AAudio openStream failed (%d)", q->id, r);
                q->stream = nullptr;
            }
            AAudioStreamBuilder_delete(builder);
        }
    }
#endif
    {
        std::lock_guard lock(q->mtx);
        q->started = true;
    }
#ifdef __ANDROID__
    if (q->stream) {
        AAudioStream_requestStart(q->stream);
        CYP_LOGI(kTag, "AudioQueueStart #%u: AAudio %d Hz %d ch, %zu buffers queued", q->id,
                 AAudioStream_getSampleRate(q->stream), AAudioStream_getChannelCount(q->stream), q->queued.size());
    }
#endif
    return 0;
}

// Discards the queued buffers; each goes back through the output callback (Apple: the callback is invoked for
// every buffer the reset removed).
int32_t aq_reset(void* aq) {
    auto* q = static_cast<AudioQueueObj*>(aq);
    if (!q) return -50;
    size_t n;
    {
        std::lock_guard lock(q->mtx);
        n = q->queued.size();
        while (!q->queued.empty()) {
            q->done.push_back(q->queued.front());
            q->queued.pop_front();
        }
        q->front_off = 0;
    }
    q->cv.notify_one();
    CYP_LOGI(kTag, "AudioQueueReset #%u: %zu queued buffers returned", q->id, n);
    return 0;
}

int32_t aq_dispose(void* aq, bool /*immediate*/) {
    auto* q = static_cast<AudioQueueObj*>(aq);
    if (!q) return -50;
#ifdef __ANDROID__
    if (q->stream) {
        AAudioStream_requestStop(q->stream);
        AAudioStream_close(q->stream);  // waits for a running data callback
        q->stream = nullptr;
    }
#endif
    {
        std::lock_guard lock(q->mtx);
        q->quit = true;
        q->started = false;
    }
    q->cv.notify_one();
    CYP_LOGI(kTag, "AudioQueueDispose #%u: %llu enqueued, %llu returned, %llu frames played, %llu underrun", q->id,
             static_cast<unsigned long long>(q->enqueued), static_cast<unsigned long long>(q->returned),
             static_cast<unsigned long long>(q->frames_played), static_cast<unsigned long long>(q->underrun_frames));
    if (std::this_thread::get_id() == q->worker_id) {
        // Disposed from inside its own output callback: the worker exits after the callback returns. Leak the
        // queue object (tiny) instead of freeing memory the running worker still uses.
        q->worker.detach();
        return 0;
    }
    if (q->worker.joinable()) q->worker.join();
    for (AQBuffer* b : q->owned) {
        std::free(b->mAudioData);
        std::free(b);
    }
    delete q;
    return 0;
}

constexpr int32_t kAvFramesPerCallback = 512;
