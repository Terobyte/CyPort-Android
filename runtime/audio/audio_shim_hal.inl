// audio_shim.cpp, part: AUGraph, CoreAudio HAL.
// Included verbatim by audio_shim.cpp at its original position: one translation unit,
// so everything above the include is visible here.

int32_t new_au_graph(AUGraphInstance** out_graph) {
    if (out_graph) *out_graph = new AUGraphInstance();
    return 0;
}
int32_t dispose_au_graph(AUGraphInstance* g) {
    if (!g) return 0;
#ifdef __ANDROID__
    if (g->stream) {
        AAudioStream_requestStop(g->stream);
        AAudioStream_close(g->stream);
        g->stream = nullptr;
    }
#endif
    delete g;
    return 0;
}
int32_t au_graph_open(AUGraphInstance*) { return 0; }
int32_t au_graph_close(AUGraphInstance*) { return 0; }
int32_t au_graph_init(AUGraphInstance*) { return 0; }
int32_t au_graph_add_node(AUGraphInstance*, const void*, int32_t* out_node) {
    static std::atomic<int32_t> s_node{1};
    if (out_node) *out_node = s_node.fetch_add(1);
    return 0;
}
int32_t au_graph_node_info(AUGraphInstance* g, int32_t /*node*/, void*, void** out_unit) {
    if (out_unit) *out_unit = g;
    return 0;
}
int32_t au_graph_connect(AUGraphInstance*, int32_t, uint32_t, int32_t, uint32_t) { return 0; }
int32_t au_graph_set_input_cb(AUGraphInstance* g, int32_t /*node*/, uint32_t /*bus*/, const void* cb_struct) {
    if (g && cb_struct) {
        struct AURenderCallbackStruct {
            AURenderCallback inputProc;
            void* inputProcRefCon;
        };
        const auto* s = static_cast<const AURenderCallbackStruct*>(cb_struct);
        g->callback = s->inputProc;
        g->refcon = s->inputProcRefCon;
        CYP_LOGI(kTag, "AUGraphSetNodeInputCallback registered: proc=%p", reinterpret_cast<void*>(g->callback));
    }
    return 0;
}
int32_t au_graph_start(AUGraphInstance* g) {
    if (!g) return -50;
    g->running.store(true);
#ifdef __ANDROID__
    if (!g->stream) {
        AAudioStreamBuilder* builder = nullptr;
        if (AAudio_createStreamBuilder(&builder) == AAUDIO_OK && builder) {
            AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
            AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(g->sample_rate));
            AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(g->channels));
            AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
            AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
            AAudioStreamBuilder_setDataCallback(builder, aaudio_callback, g);
            if (AAudioStreamBuilder_openStream(builder, &g->stream) == AAUDIO_OK && g->stream) {
                AAudioStream_requestStart(g->stream);
                CYP_LOGI(kTag, "AAudio stream started (%u Hz, %u ch)", g->sample_rate, g->channels);
            }
            AAudioStreamBuilder_delete(builder);
        }
    }
#endif
    return 0;
}
int32_t au_graph_stop(AUGraphInstance* g) {
    if (g) g->running.store(false);
    return 0;
}

// --- CoreAudio HAL (AudioObject*) ---
// One system object (kAudioObjectSystemObject = 1) and one output device: the AAudio stream (stereo
// float32 @ 48 kHz). Answers follow the CoreAudio property contract (type and size per selector); an
// unknown selector returns kAudioHardwareUnknownPropertyError and is logged once. The previous stub
// wrote u32 1 for every property: kAudioDevicePropertyMute read as "muted", VolumeScalar (float) as
// 1.4e-45, and ASBD / AudioBufferList / channel-layout replies were 4 bytes of a larger struct.
struct AudioObjectPropertyAddress {
    uint32_t mSelector;
    uint32_t mScope;
    uint32_t mElement;
};

constexpr uint32_t fourcc(const char (&s)[5]) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24) | (static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8) | static_cast<uint32_t>(static_cast<uint8_t>(s[3]));
}

constexpr uint32_t kHalSystemObject = 1;
constexpr uint32_t kHalOutputDevice = 2;
constexpr uint32_t kHalOutputStream = 3;
constexpr uint32_t kHalScopeInput = fourcc("inpt");
constexpr int32_t kHalUnknownPropertyError = static_cast<int32_t>(fourcc("who?"));
constexpr int32_t kHalBadObjectError = 560947818;  // '!obj'
constexpr uint32_t kHalChannels = 2;
constexpr double kHalSampleRate = 48000.0;

std::string fourcc_str(uint32_t v) {
    std::string s;
    for (int sh = 24; sh >= 0; sh -= 8) {
        char c = static_cast<char>((v >> sh) & 0xFF);
        s.push_back((c >= 32 && c < 127) ? c : '?');
    }
    return s;
}

// Fills `out` with the property value; false = unknown property for that object.
bool hal_property(uint32_t obj, const AudioObjectPropertyAddress& a, std::vector<uint8_t>& out) {
    auto put = [&out](const auto& v) {
        out.resize(sizeof(v));
        std::memcpy(out.data(), &v, sizeof(v));
    };
    const bool input = a.mScope == kHalScopeInput;
    const uint32_t sel = a.mSelector;
    if (obj == kHalSystemObject) {
        if (sel == fourcc("dOut") || sel == fourcc("sOut")) { put(kHalOutputDevice); return true; }
        if (sel == fourcc("dIn ")) { put(uint32_t{0}); return true; }  // no input device (kAudioObjectUnknown)
        if (sel == fourcc("dev#")) { put(kHalOutputDevice); return true; }
        return false;
    }
    if (obj != kHalOutputDevice && obj != kHalOutputStream) return false;
    if (sel == fourcc("name")) {                                                     // DeviceName: C string
        static constexpr char kName[] = "Built-in Output";
        out.assign(kName, kName + sizeof(kName));
        return true;
    }
    if (sel == fourcc("nsrt")) { put(kHalSampleRate); return true; }                // NominalSampleRate (Float64)
    if (sel == fourcc("fsiz")) { put(uint32_t{512}); return true; }                 // BufferFrameSize
    if (sel == fourcc("livn") || sel == fourcc("goin") || sel == fourcc("gone")) { put(uint32_t{1}); return true; }
    if (sel == fourcc("mute")) { put(uint32_t{0}); return true; }
    if (sel == fourcc("volm") || sel == fourcc("vmvc")) { put(1.0f); return true; }  // VolumeScalar / VirtualMainVolume
    if (sel == fourcc("tran")) { put(fourcc("bltn")); return true; }                // TransportType: built-in
    if (sel == fourcc("ssrc")) { put(fourcc("ispk")); return true; }                // DataSource: internal speaker
    if (sel == fourcc("ltnc") || sel == fourcc("saft")) { put(uint32_t{0}); return true; }
    if (sel == fourcc("stm#")) {
        if (input) { out.clear(); return true; }
        put(kHalOutputStream);
        return true;
    }
    if (sel == fourcc("dch2")) { put(std::array<uint32_t, 2>{1, 2}); return true; }  // PreferredChannelsForStereo
    if (sel == fourcc("slay")) {                                                     // StreamConfiguration
        struct { uint32_t n; uint32_t pad; uint32_t ch; uint32_t bytes; void* data; } abl{};
        abl.n = input ? 0 : 1;
        abl.ch = input ? 0 : kHalChannels;
        if (input) { put(uint32_t{0}); out.resize(8); } else { put(abl); }
        return true;
    }
    if (sel == fourcc("srnd")) {                                                     // PreferredChannelLayout
        struct { uint32_t tag; uint32_t bitmap; uint32_t ndesc; uint8_t desc[20]; } lay{};
        lay.tag = (101U << 16) | 2U;  // kAudioChannelLayoutTag_Stereo
        put(lay);
        return true;
    }
    if (sel == fourcc("sfmt") || sel == fourcc("pft ")) {                           // Stream (virtual/physical) format
        struct { double sr; uint32_t id, flags, bpp, fpp, bpf, cpf, bpc, res; } asbd{
            kHalSampleRate, fourcc("lpcm"), 0x9U /* float | packed */, 4 * kHalChannels, 1, 4 * kHalChannels,
            kHalChannels, 32, 0};
        put(asbd);
        return true;
    }
    return false;
}

// Logs a property the HAL shim does not implement, once per (call, object, selector, scope).
void log_hal_query(const char* what, uint32_t obj, const AudioObjectPropertyAddress* a, bool known) {
    if (known || !a) return;
    static std::mutex mtx;
    static std::vector<uint64_t> seen;
    const uint64_t key = (static_cast<uint64_t>(a->mSelector) << 32) ^ (static_cast<uint64_t>(a->mScope) << 8) ^ obj ^
                         (std::string_view(what).size() << 60);
    {
        std::lock_guard lock(mtx);
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
        seen.push_back(key);
    }
    CYP_LOGW(kTag, "%s(obj=%u, '%s' scope='%s' elem=%u): property not implemented -> 'who?'", what, obj,
             fourcc_str(a->mSelector).c_str(), fourcc_str(a->mScope).c_str(), a->mElement);
}

int32_t audio_object_get_size(uint32_t obj, const AudioObjectPropertyAddress* a, uint32_t, const void*, uint32_t* out_size) {
    if (!a || !out_size) return kHalUnknownPropertyError;
    std::vector<uint8_t> v;
    const bool known = hal_property(obj, *a, v);
    log_hal_query("AudioObjectGetPropertyDataSize", obj, a, known);
    if (!known) return (obj == kHalSystemObject || obj == kHalOutputDevice || obj == kHalOutputStream) ? kHalUnknownPropertyError : kHalBadObjectError;
    *out_size = static_cast<uint32_t>(v.size());
    return 0;
}
int32_t audio_object_get_data(uint32_t obj, const AudioObjectPropertyAddress* a, uint32_t, const void*, uint32_t* io_size, void* out_data) {
    if (!a || !io_size) return kHalUnknownPropertyError;
    std::vector<uint8_t> v;
    const bool known = hal_property(obj, *a, v);
    log_hal_query("AudioObjectGetPropertyData", obj, a, known);
    if (!known) return (obj == kHalSystemObject || obj == kHalOutputDevice || obj == kHalOutputStream) ? kHalUnknownPropertyError : kHalBadObjectError;
    const uint32_t n = std::min<uint32_t>(*io_size, static_cast<uint32_t>(v.size()));
    if (out_data && n) std::memcpy(out_data, v.data(), n);
    *io_size = n;
    return 0;
}
int32_t audio_object_set_data(uint32_t obj, const AudioObjectPropertyAddress* a, uint32_t, const void*, uint32_t size, const void*) {
    if (a) {
        CYP_LOGI(kTag, "AudioObjectSetPropertyData(obj=%u, '%s' scope='%s' elem=%u, %u bytes): accepted, not applied", obj,
                 fourcc_str(a->mSelector).c_str(), fourcc_str(a->mScope).c_str(), a->mElement, size);
    }
    return 0;
}

struct AVBlockLiteral {
    void* isa;
    int flags;
    int reserved;
    int32_t (*invoke)(void* block, uint8_t* is_silence, const void* ts, uint32_t frame_count, void* output_data);
    void* descriptor;
};

struct CoreAudioTimeStamp {
    double mSampleTime = 0.0;
    uint64_t mHostTime = 0;
    double mRateScalar = 1.0;
    uint64_t mWordClockTime = 0;
    uint32_t mSMPTETime[6]{};
    uint32_t mFlags = 0x7;  // SampleTimeValid | HostTimeValid | RateScalarValid
    uint32_t mReserved = 0;
};

struct CoreAudioBuffer {
    uint32_t mNumberChannels = 1;
    uint32_t mDataByteSize = 0;
    void* mData = nullptr;
};

// Largest channel count of a source node. Wwise's ambisonic main mix is HOA_ACN_SN3D with (order+1)^2 channels:
// the game's default config 0x224 is 5th order = 36 channels; 64 covers 7th order (Atmos 9.1.6 is only 16).
constexpr uint32_t kAvMaxChannels = 64;
constexpr uint32_t kAvOutChannels = 2;  // the AAudio stream is stereo float32

struct CoreAudioBufferListN {
    uint32_t mNumberBuffers = 0;
    CoreAudioBuffer mBuffers[kAvMaxChannels]{};
};

struct AVSourceEntry {
    void* node = nullptr;     // AVAudioSourceNode instance
    void* engine = nullptr;   // AVAudioEngine it is attached to
    AVBlockLiteral* block = nullptr;
    uint32_t sample_rate = 48000;
    uint32_t channels = 2;
    uint32_t layout_tag = 0;
    bool interleaved = false;
    bool connected = false;
    bool positioned = false;
    float pos[3]{};
    float volume = 1.0f;
    std::array<uint32_t, kAvMaxChannels> labels{};
    // Stereo downmix of every source channel (layout labels, AVAudio3DMixing position for mono, volume).
    std::array<float, kAvMaxChannels> gain_l{};
    std::array<float, kAvMaxChannels> gain_r{};
};

struct AVEngineEntry {
    void* engine = nullptr;
    bool running = false;
};

// The AAudio data callback runs on a real-time thread and shares AVAudioState::mtx with ordinary game threads
// (every -setPosition: / -setVolume: of a voice takes it). With a plain mutex a game thread that is preempted while
// holding it stalls the callback until the scheduler gets back to that thread (priority inversion: an audible
// dropout under CPU load). A priority-inheriting mutex lends the holder the callback's priority for that moment.
class PiMutex {
public:
    PiMutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
        pthread_mutex_init(&m_, &attr);
        pthread_mutexattr_destroy(&attr);
    }
    ~PiMutex() { pthread_mutex_destroy(&m_); }
    PiMutex(const PiMutex&) = delete;
    PiMutex& operator=(const PiMutex&) = delete;
    void lock() { pthread_mutex_lock(&m_); }
    void unlock() { pthread_mutex_unlock(&m_); }

private:
    pthread_mutex_t m_;
};

struct AVAudioState {
    // Held by the AAudio callback for the whole mix: once a graph mutator (stop, disconnect, node/engine dealloc)
    // returns, no render block it removed is still running.
    PiMutex mtx;
    std::vector<AVSourceEntry> sources;
    std::vector<AVEngineEntry> engines;
    uint32_t sample_rate = 48000;
    std::atomic<uint64_t> sample_cursor{0};
    std::vector<float> scratch;  // kAvMaxChannels planes of kMaxChunk frames (also used interleaved)
#ifdef __ANDROID__
    AAudioStream* stream = nullptr;
#endif
};

AVAudioState& av_audio_state() {
    static AVAudioState s;
    return s;
}
