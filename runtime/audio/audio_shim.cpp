#include "audio_shim.hpp"

#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../core/logger.hpp"
#include "../darwin/thread_policy.hpp"
#include "../loader/macho_mapper.hpp"
#include "../objc/objc_runtime.hpp"

namespace cyport::audio {
namespace {

constexpr const char* kTag = "CYP_AUD";

// Apple AudioToolbox AURenderCallback / AudioBufferList minimal ABI
struct AudioBuffer {
    uint32_t mNumberChannels;
    uint32_t mDataByteSize;
    void* mData;
};

struct AudioBufferList {
    uint32_t mNumberBuffers;
    AudioBuffer mBuffers[1];
};

struct AudioTimeStamp {
    double mSampleTime;
    uint64_t mHostTime;
    double mRateScalar;
    uint64_t mWordClockTime;
    uint8_t mSMPTETime[24];
    uint32_t mFlags;
    uint32_t mReserved;
};

using AURenderCallback = int32_t (*)(
    void* inRefCon,
    uint32_t* ioActionFlags,
    const AudioTimeStamp* inTimeStamp,
    uint32_t inBusNumber,
    uint32_t inNumberFrames,
    AudioBufferList* ioData);

struct AUGraphInstance {
    AURenderCallback callback = nullptr;
    void* refcon = nullptr;
    uint32_t sample_rate = 48000;
    uint32_t channels = 2;
    std::atomic<bool> running{false};
#ifdef __ANDROID__
    AAudioStream* stream = nullptr;
#endif
};

#ifdef __ANDROID__
aaudio_data_callback_result_t aaudio_callback(
    AAudioStream* /*stream*/,
    void* user_data,
    void* audio_data,
    int32_t num_frames) {
    auto* g = static_cast<AUGraphInstance*>(user_data);
    if (!g || !g->callback || !g->running.load(std::memory_order_relaxed)) {
        std::memset(audio_data, 0, static_cast<size_t>(num_frames) * 2 * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    uint32_t flags = 0;
    AudioTimeStamp ts{};
    AudioBufferList abl{};
    abl.mNumberBuffers = 1;
    abl.mBuffers[0].mNumberChannels = g->channels;
    abl.mBuffers[0].mDataByteSize = static_cast<uint32_t>(num_frames) * g->channels * sizeof(float);
    abl.mBuffers[0].mData = audio_data;

    int32_t err = g->callback(g->refcon, &flags, &ts, 0, static_cast<uint32_t>(num_frames), &abl);
    if (err != 0) {
        std::memset(audio_data, 0, abl.mBuffers[0].mDataByteSize);
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
#endif

// AUGraph, CoreAudio HAL: audio_shim_hal.inl
#include "audio_shim_hal.inl"

// output mode, AudioQueue: audio_shim_queue.inl
#include "audio_shim_queue.inl"

// channel-layout downmix, AVAudio engine state: audio_shim_layout.inl
#include "audio_shim_layout.inl"

ChannelLayoutDesc describe_channel_layout_tag(uint32_t tag) {
    ChannelLayoutDesc d;
    d.tag = tag;
    const uint32_t hi = tag >> 16;
    if (tag == kTagUseChannelDescriptions || tag == kTagUseChannelBitmap) return d;  // need the full struct
    if ((tag & 0xFFFF0000u) == kTagHoaAcnSn3d || (tag & 0xFFFF0000u) == kTagHoaAcnN3d) {
        d.channels = tag & 0xFFFFu;
        for (uint32_t i = 0; i < d.channels; ++i) d.labels.push_back(kLblHoaAcn0 | i);
        d.known = true;
        return d;
    }
    for (const auto& t : tag_label_table()) {
        if (t.tag_hi == hi && t.labels.size() == (tag & 0xFFFFu)) {
            d.labels.assign(t.labels.begin(), t.labels.end());
            d.channels = static_cast<uint32_t>(d.labels.size());
            d.known = true;
            return d;
        }
    }
    d.channels = tag & 0xFFFFu;
    d.labels.assign(d.channels, kLblUnknown);
    warn_unknown_layout_once("tag", tag);
    return d;
}

ChannelLayoutDesc describe_channel_layout(const void* acl) {
    if (!acl) return {};
    const auto* p = static_cast<const uint8_t*>(acl);
    uint32_t tag, bitmap, ndesc;
    std::memcpy(&tag, p, 4);
    std::memcpy(&bitmap, p + 4, 4);
    std::memcpy(&ndesc, p + 8, 4);
    if (tag == kTagUseChannelBitmap) {
        ChannelLayoutDesc d;
        d.tag = tag;
        for (uint32_t bit = 0; bit < 18; ++bit) {
            if (bitmap & (1u << bit)) d.labels.push_back(bit + 1);  // kAudioChannelBit_X == 1 << (label X - 1)
        }
        if (bitmap >> 18) warn_unknown_layout_once("channel bitmap", bitmap);
        d.channels = static_cast<uint32_t>(d.labels.size());
        d.known = d.channels > 0;
        return d;
    }
    if (tag == kTagUseChannelDescriptions) {
        ChannelLayoutDesc d;
        d.tag = tag;
        d.known = true;
        for (uint32_t i = 0; i < ndesc && i < 64; ++i) {  // AudioChannelDescription: label, flags, coordinates[3]
            uint32_t label;
            std::memcpy(&label, p + 12 + static_cast<size_t>(i) * 20, 4);
            if (label == 0 || label == kLblUnknown) {
                d.known = false;
                warn_unknown_layout_once("channel description label", label);
            }
            d.labels.push_back(label);
        }
        d.channels = static_cast<uint32_t>(d.labels.size());
        return d;
    }
    return describe_channel_layout_tag(tag);
}

ChannelLayoutDesc default_channel_layout(uint32_t channels) {
    if (channels == 1) return describe_channel_layout_tag((100u << 16) | 1);
    if (channels == 2) return describe_channel_layout_tag((101u << 16) | 2);
    ChannelLayoutDesc d;
    d.tag = (147u << 16) | channels;  // kAudioChannelLayoutTag_DiscreteInOrder
    d.channels = channels;
    d.labels.assign(channels, kLblUnknown);
    return d;
}

extern "C" void* darwin_Block_copy(void* blk);

void av_source_register(void* node, void* render_block, double sample_rate, const ChannelLayoutDesc& layout,
                        bool interleaved) {
    auto& st = av_audio_state();
    AVBlockLiteral* copied = render_block ? static_cast<AVBlockLiteral*>(darwin_Block_copy(render_block)) : nullptr;
    if (!copied || !copied->invoke) {
        CYP_LOGW(kTag, "AVAudioSourceNode %p: render block %p has no invoke; node stays silent", node, render_block);
        return;
    }
    const uint32_t channels = layout.channels;
    if (channels < 1 || channels > kAvMaxChannels) {
        CYP_LOGW(kTag, "AVAudioSourceNode %p: %u channels (layout tag 0x%08x) not supported (max %u); node stays silent",
                 node, channels, layout.tag, kAvMaxChannels);
        return;
    }
    std::lock_guard lock(st.mtx);
    if (sample_rate >= 8000.0 && sample_rate <= 192000.0) st.sample_rate = static_cast<uint32_t>(sample_rate);
    AVSourceEntry* e = find_source(st, node);
    if (!e) {
        st.sources.push_back({});
        e = &st.sources.back();
        e->node = node;
    }
    e->block = copied;
    e->sample_rate = st.sample_rate;
    e->channels = channels;
    e->layout_tag = layout.tag;
    e->interleaved = interleaved;
    e->connected = false;
    e->labels.fill(kLblUnknown);
    for (uint32_t c = 0; c < channels && c < layout.labels.size(); ++c) e->labels[c] = layout.labels[c];
    recompute_gains(*e);

    if (channels >= 2) {  // the bus nodes (main mix, passthrough); mono object voices come by the hundred
        CYP_LOGI(kTag, "AVAudioSourceNode %p: %u Hz, %u ch, layout tag 0x%08x%s", node, e->sample_rate, channels,
                 layout.tag, layout.known ? "" : " (channel labels not decoded)");
    }
}

void av_source_forget(void* node) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    st.sources.erase(std::remove_if(st.sources.begin(), st.sources.end(), [&](const AVSourceEntry& e) { return e.node == node; }),
                     st.sources.end());
}

void av_source_set_position(void* node, float x, float y, float z) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    if (AVSourceEntry* e = find_source(st, node)) {
        e->pos[0] = x;
        e->pos[1] = y;
        e->pos[2] = z;
        e->positioned = true;
        recompute_gains(*e);
    }
}

void av_source_get_position(void* node, float* x, float* y, float* z) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    const AVSourceEntry* e = find_source(st, node);
    *x = e ? e->pos[0] : 0.0f;
    *y = e ? e->pos[1] : 0.0f;
    *z = e ? e->pos[2] : 0.0f;
}

void av_source_set_volume(void* node, float volume) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    if (AVSourceEntry* e = find_source(st, node)) {
        e->volume = volume;
        recompute_gains(*e);
    }
}

float av_source_volume(void* node) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    const AVSourceEntry* e = find_source(st, node);
    return e ? e->volume : 1.0f;
}

void av_engine_attach(void* engine, void* node) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    engine_entry(st, engine);
    if (AVSourceEntry* e = find_source(st, node)) e->engine = engine;
}

void av_engine_detach(void* engine, void* node) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    if (AVSourceEntry* e = find_source(st, node); e && e->engine == engine) {
        e->engine = nullptr;
        e->connected = false;
    }
}

void av_engine_set_connected(void* engine, void* node, bool connected) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    AVSourceEntry* e = find_source(st, node);
    if (!e) return;  // not a source node (environment / mixer node)
    if (connected && !e->engine) e->engine = engine;
    e->connected = connected;
}

void av_engine_start(void* engine) {
    start_audio_stats_once();  // outside st.mtx: it may create a thread
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    AVEngineEntry& en = engine_entry(st, engine);
    if (!en.running) {
        // What Wwise renders into this engine (runtime audit O2): its connected multichannel busses (the main mix and,
        // in the spatial path, the stereo passthrough) and its mono object voices (spatial path only; they are
        // connected one by one while they play). Stereo mode shows one "2 ch stereo" bus and no voices.
        size_t attached = 0, connected = 0, mono = 0, mono_connected = 0;
        std::string busses;
        for (const auto& s : st.sources) {
            if (s.engine != engine) continue;
            ++attached;
            if (s.connected) ++connected;
            if (s.channels == 1) {
                ++mono;
                if (s.connected) ++mono_connected;
                continue;
            }
            if (!s.connected) continue;
            if (!busses.empty()) busses += " + ";
            busses += bus_text(s.layout_tag, s.channels);
        }
        if (busses.empty()) busses = "no multichannel bus connected";
        CYP_LOGI(kTag,
                 "AVAudioEngine %p start: %zu source nodes attached, %zu connected; Wwise renders %s, %zu mono object "
                 "voices (%zu connected); audio output mode %s, %s",
                 engine, attached, connected, busses.c_str(), mono, mono_connected, output_mode_text(),
                 gate_state_text());
    }
    en.running = true;
#ifdef __ANDROID__
    open_av_stream_locked(st);
#endif
}

void av_engine_stop(void* engine) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    engine_entry(st, engine).running = false;
    CYP_LOGI(kTag, "AVAudioEngine %p stop", engine);
}

void av_engine_forget(void* engine) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    for (auto& s : st.sources) {
        if (s.engine == engine) {
            s.engine = nullptr;
            s.connected = false;
        }
    }
    st.engines.erase(std::remove_if(st.engines.begin(), st.engines.end(), [&](const AVEngineEntry& e) { return e.engine == engine; }),
                     st.engines.end());
}

bool av_engine_is_running(void* engine) {
    auto& st = av_audio_state();
    std::lock_guard lock(st.mtx);
    return engine_running(st, engine);
}

void set_legacy_spatial_output(bool legacy) {
    g_legacy_spatial.store(legacy, std::memory_order_relaxed);
    // Usually called before the log file is open: this line then only reaches logcat, apply_output_mode repeats it.
    CYP_LOGI(kTag, "Audio output mode set: %s",
             legacy ? "spatial (legacy: Wwise renders its 36-channel ambisonic bed + object voices, folded to stereo)"
                    : "stereo (Wwise renders a 2-channel main mix)");
}

bool legacy_spatial_output() { return g_legacy_spatial.load(std::memory_order_relaxed); }

void apply_output_mode(const loader::LoadedImage& main_img) {
    // AkAVAudioEngineSink spatial gate (function vm 0x100498f5c, called from Init at 0x10049865c), after it has read
    // [[engine outputNode] outputFormatForBus:0].channelCount into w23:
    //   ldr w9,[x20,#4]  (requested AkChannelConfig) ; ldr x8,[x19,#0x10] ; ldrb w10,[x8,#8] (Allow3DAudio)
    //   cmp w10,#1 ; ccmp w23,#2,#0,eq ; mov w10,#0x4101 (mono) ; ccmp w9,w10,#4,eq
    //   b.ne 0x100499034        <- all true: go ask the context for its panning rule (vtable +0x98), spatial if 1
    //   mov w9,#0 ; ...         <- spatial = 0: clears flag bits 1|2 at sink+0x93, then the non-spatial setup
    // The b.ne becomes a nop, so the sink always takes the non-spatial path. The words around it, the panning-rule
    // call included, are compared first; another build of the game is left as it is.
    constexpr uint64_t kWindowVm = 0x100498ff4ULL;
    constexpr uint64_t kBranchVm = 0x100499010ULL;
    constexpr uint32_t kNop = 0xd503201fu;
    static constexpr std::array<uint32_t, 20> kExpected = {
        0xb9400689u, 0xf9400a68u, 0x3940210au, 0x7100055fu, 0x7a420ae0u, 0x5288202au, 0x7a4a0124u,
        0x54000121u,  // vm 0x100499010: b.ne 0x100499034
        0x52800009u, 0x39424e6au, 0x121d754au, 0x2a09054au, 0x2a09014au, 0x39024e6au, 0x35000209u, 0x1400001cu,
        0xf9400660u, 0xf9400008u, 0xf9404d08u, 0xd63f0100u,
    };
    constexpr size_t kBranchIdx = (kBranchVm - kWindowVm) / 4;
    static_assert(kBranchIdx < kExpected.size());

    if (g_legacy_spatial.load(std::memory_order_relaxed)) {
        g_gate_state.store(kGateLegacy, std::memory_order_relaxed);
        CYP_LOGI(kTag, "Audio output mode: spatial (legacy) - the Wwise sink keeps its spatial gate (vm 0x%llx); with "
                 "headphones panning it renders a 36-channel ambisonic bed + object voices, folded to stereo here",
                 static_cast<unsigned long long>(kBranchVm));
        return;
    }

    auto* first = static_cast<uint32_t*>(main_img.vm_to_host(kWindowVm));
    const auto* last = static_cast<const uint8_t*>(main_img.vm_to_host(kWindowVm + kExpected.size() * 4 - 1));
    if (!first || last != reinterpret_cast<const uint8_t*>(first) + kExpected.size() * 4 - 1) {
        g_gate_state.store(kGateRefused, std::memory_order_relaxed);
        CYP_LOGW(kTag, "Audio output mode: stereo requested, but vm 0x%llx..0x%llx is not inside the game image; "
                 "nothing patched (the game renders its spatial mix when it asks for headphones panning)",
                 static_cast<unsigned long long>(kWindowVm),
                 static_cast<unsigned long long>(kWindowVm + kExpected.size() * 4));
        return;
    }

    bool already = false;
    for (size_t i = 0; i < kExpected.size(); ++i) {
        if (i == kBranchIdx && first[i] == kNop) {
            already = true;
            continue;
        }
        if (first[i] == kExpected[i]) continue;
        g_gate_state.store(kGateRefused, std::memory_order_relaxed);
        char found[20 * 9 + 1] = {};
        for (size_t j = 0; j < kExpected.size(); ++j) {
            std::snprintf(found + j * 9, sizeof(found) - j * 9, "%08x%s", first[j], j + 1 < kExpected.size() ? " " : "");
        }
        CYP_LOGW(kTag, "Audio output mode: stereo requested, but the Wwise sink code differs at vm 0x%llx (0x%08x, "
                 "expected 0x%08x; another game build?); nothing patched, the game renders its spatial mix when it "
                 "asks for headphones panning. Words at vm 0x%llx: %s",
                 static_cast<unsigned long long>(kWindowVm + i * 4), first[i], kExpected[i],
                 static_cast<unsigned long long>(kWindowVm), found);
        return;
    }
    if (already) {
        g_gate_state.store(kGateAlreadyPatched, std::memory_order_relaxed);
        CYP_LOGI(kTag, "Audio output mode: stereo - Wwise spatial gate at vm 0x%llx already a nop (20 words checked)",
                 static_cast<unsigned long long>(kBranchVm));
        return;
    }

    // Same sequence as cp2077_runner's apply_patch_group: RW, write, flush, back to R-X. The game's code has not run
    // yet, so no thread executes this page while it is not executable.
    uint32_t* insn = first + kBranchIdx;
    const auto page_sz = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    void* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(insn) & ~(page_sz - 1));
    if (mprotect(page, page_sz, PROT_READ | PROT_WRITE) != 0) {
        g_gate_state.store(kGateRefused, std::memory_order_relaxed);
        CYP_LOGE(kTag, "Audio output mode: stereo requested, but mprotect(%p, RW) failed (errno %d); nothing patched",
                 page, errno);
        return;
    }
    *insn = kNop;
    __builtin___clear_cache(reinterpret_cast<char*>(insn), reinterpret_cast<char*>(insn + 1));
    if (mprotect(page, page_sz, PROT_READ | PROT_EXEC) != 0) {
        CYP_LOGE(kTag, "Audio output mode: restoring r-x on page %p failed (errno %d); running code there will fault",
                 page, errno);
    }
    g_gate_state.store(kGatePatched, std::memory_order_relaxed);
    CYP_LOGI(kTag, "Audio output mode: stereo - Wwise spatial gate patched (vm 0x%llx b.ne -> nop @ %p, 20 words "
             "verified): the sink takes its non-spatial path and renders the output node's stereo layout",
             static_cast<unsigned long long>(kBranchVm), static_cast<void*>(insn));
}


void register_audio_shims(loader::SymbolResolver& resolver) {
    auto reg_at = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("AudioToolbox", name, reinterpret_cast<void*>(ptr));
    };
    reg_at("_NewAUGraph", &new_au_graph);
    reg_at("_DisposeAUGraph", &dispose_au_graph);
    reg_at("_AUGraphOpen", &au_graph_open);
    reg_at("_AUGraphClose", &au_graph_close);
    reg_at("_AUGraphInitialize", &au_graph_init);
    reg_at("_AUGraphAddNode", &au_graph_add_node);
    reg_at("_AUGraphNodeInfo", &au_graph_node_info);
    reg_at("_AUGraphConnectNodeInput", &au_graph_connect);
    reg_at("_AUGraphSetNodeInputCallback", &au_graph_set_input_cb);
    reg_at("_AUGraphStart", &au_graph_start);
    reg_at("_AUGraphStop", &au_graph_stop);
    reg_at("_AudioUnitSetProperty", +[](void*, uint32_t, uint32_t, uint32_t, const void*, uint32_t) -> int32_t { return 0; });
    reg_at("_AudioUnitGetProperty", +[](void*, uint32_t, uint32_t, uint32_t, void* out_data, uint32_t* io_size) -> int32_t {
        if (out_data && io_size && *io_size > 0) {
            std::memset(out_data, 0, *io_size);
        }
        return 0;
    });
    reg_at("_AudioUnitInitialize", +[](void*) -> int32_t { return 0; });
    reg_at("_AudioUnitSetParameter", +[](void*, uint32_t, uint32_t, uint32_t, float, uint32_t) -> int32_t { return 0; });
    reg_at("_AudioUnitUninitialize", +[](void*) -> int32_t { return 0; });
    reg_at("_AudioOutputUnitStart", +[](void*) -> int32_t { return 0; });
    reg_at("_AudioOutputUnitStop", +[](void*) -> int32_t { return 0; });
    reg_at("_AudioComponentFindNext", +[](void*, const void*) -> void* { return reinterpret_cast<void*>(1); });
    reg_at("_AudioComponentInstanceNew", +[](void*, void** out_unit) -> int32_t {
        if (out_unit) *out_unit = new AUGraphInstance();
        return 0;
    });
    reg_at("_AudioComponentInstanceDispose", +[](void* unit) -> int32_t {
        delete static_cast<AUGraphInstance*>(unit);
        return 0;
    });
    reg_at("_AudioQueueNewOutput", &aq_new_output);
    reg_at("_AudioQueueAllocateBuffer", &aq_allocate_buffer);
    reg_at("_AudioQueueEnqueueBuffer", &aq_enqueue_buffer);
    reg_at("_AudioQueueStart", &aq_start);
    reg_at("_AudioQueueReset", &aq_reset);
    reg_at("_AudioQueueDispose", &aq_dispose);

    auto reg_ca = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("CoreAudio", name, reinterpret_cast<void*>(ptr));
    };
    reg_ca("_AudioObjectGetPropertyDataSize", &audio_object_get_size);
    reg_ca("_AudioObjectGetPropertyData", &audio_object_get_data);
    reg_ca("_AudioObjectSetPropertyData", &audio_object_set_data);

    // NSString constant (Apple CFConstantString layout; isa = NSString). It was a nil pointer: an observer
    // registered for it with name:nil would receive every notification posted.
    struct ConstStr {
        void* isa;
        uint64_t flags;
        const char* str;
        uint64_t len;
    };
    static constexpr char kCfgChange[] = "AVAudioEngineConfigurationChangeNotification";
    static ConstStr s_cfg_change{objc::lookup_class("NSString"), 0x7c8, kCfgChange, sizeof(kCfgChange) - 1};
    static void* s_cfg_change_ptr = &s_cfg_change;
    resolver.register_host_library_symbol("AVFAudio", "_AVAudioEngineConfigurationChangeNotification", &s_cfg_change_ptr);
}

}  // namespace cyport::audio
