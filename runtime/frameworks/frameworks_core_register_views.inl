// frameworks_core.cpp, part: registration: NSView, AVAudio engine/env nodes.
// Included verbatim by frameworks_core.cpp at its original position: one translation unit,
// so everything above the include is visible here.

    g_cls_nsview = objc::register_class("NSView", nsobj, sizeof(objc::ObjcObject));
    objc::register_method(g_cls_nsview, "initWithFrame:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL, NSRect r) -> void* {
        if (v) { std::lock_guard lock(AppKitState::mtx()); AppKitState::views()[v].frame_rect = r; }
        return v;
    }));
    objc::register_method(g_cls_nsview, "frame", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> NSRect { return nsscreen_frame(nullptr, nullptr); }));
    objc::register_method(g_cls_nsview, "bounds", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> NSRect { return nsscreen_frame(nullptr, nullptr); }));
    objc::register_method(g_cls_nsview, "setFrame:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL, NSRect r) {
        if (v) { std::lock_guard lock(AppKitState::mtx()); AppKitState::views()[v].frame_rect = r; }
    }));
    objc::register_method(g_cls_nsview, "convertRectToBacking:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSRect r) -> NSRect { return r; }));
    objc::register_method(g_cls_nsview, "setWantsLayer:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL, bool b) {
        if (v) { std::lock_guard lock(AppKitState::mtx()); AppKitState::views()[v].wants_layer = b; }
    }));
    objc::register_method(g_cls_nsview, "wantsLayer", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL) -> bool {
        if (!v) return true;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::views()[v].wants_layer;
    }));
    objc::register_method(g_cls_nsview, "setLayer:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL, void* l) {
        if (v) { std::lock_guard lock(AppKitState::mtx()); AppKitState::views()[v].layer = l; }
    }));
    objc::register_method(g_cls_nsview, "layer", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL) -> void* {
        if (!v) return nullptr;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::views()[v].layer;
    }));
    objc::register_method(g_cls_nsview, "makeBackingLayer", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL) -> void* {
        if (!v) return nullptr;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::views()[v].layer;
    }));
    objc::register_method(g_cls_nsview, "window", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* v, objc::SEL) -> void* {
        if (!v) return AppKitState::main_window();
        std::lock_guard lock(AppKitState::mtx());
        void* w = AppKitState::views()[v].window;
        return w ? w : AppKitState::main_window();
    }));
    objc::register_method(g_cls_nsview, "addTrackingArea:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
    objc::register_method(g_cls_nsview, "removeTrackingArea:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
    objc::register_method(g_cls_nsview, "setAutoresizingMask:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_nsview, "setWantsBestResolutionOpenGLSurface:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, bool) {}));
    // -[NSView resetCursorRects]: AppKit's base implementation does nothing (subclasses add cursor rects).
    objc::register_method(g_cls_nsview, "resetCursorRects", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
    objc::register_method(g_cls_nsview, "addCursorRect:cursor:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSRect, void*) {}));
    g_cls_nscursor = objc::register_class("NSCursor", nsobj);
    g_cls_nsworkspace = objc::register_class("NSWorkspace", nsobj);
    g_cls_cametallayer = objc::register_class("CAMetalLayer", nsobj);

    // Additional ObjC classes from cyberpunk's 62 imports
    const char* extra_classes[] = {
        "NSAttributedString", "NSCharacterSet", "NSConstantIntegerNumber", "NSDate",
        "NSHTTPURLResponse", "NSMutableURLRequest", "NSOperationQueue", "NSRunLoop",
        "NSThread", "NSTimer", "NSURLSession", "NSURLSessionConfiguration",
        "NSUUID", "NSValue", "NSBezierPath", "NSButton", "NSColor", "NSEvent",
        "NSFont", "NSImage", "NSMenu", "NSScrollView", "NSScroller", "NSTextView",
        "NSTrackingArea", "NSWindowController", "CAMetalDisplayLink",
        "GCController", "GCDualSenseGamepad", "GCDualShockGamepad",
        "CHHapticDynamicParameter", "CHHapticEngine", "CHHapticEvent",
        "CHHapticEventParameter", "CHHapticPattern",
        "AVAudioChannelLayout", "AVAudioEngine", "AVAudioEnvironmentNode",
        "AVAudioFormat", "AVAudioSourceNode", "MXMetricManager",
    };
    for (const char* cname : extra_classes) {
        objc::register_class(cname, nsobj);
    }
    g_cls_const_integer_number = objc::lookup_class("NSConstantIntegerNumber");
    // +[NSMenu setMenuBarVisible:] (fullscreen setup): there is no menu bar on Android.
    objc::register_class_method(objc::lookup_class("NSMenu"), "setMenuBarVisible:",
                                reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL, bool) {}));

    // AVFAudio objects. Channel counts come from the AudioChannelLayout the caller supplies: Wwise's
    // AkAVAudioEngineSink builds its main-mix bed format with
    // -initWithCommonFormat:sampleRate:interleaved:channelLayout: (e.g. kAudioChannelLayoutTag_Atmos_7_1_4, 12 ch)
    // and sizes the bed ring by -[AVAudioFormat channelCount].
    struct CoreAudioASBD {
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
    struct AVLayoutParams {
        audio::ChannelLayoutDesc desc;
        std::vector<uint8_t> raw;  // AudioChannelLayout returned by -layout
    };
    struct AVFmtParams {
        double sample_rate = 48000.0;
        uint64_t common_format = 1;  // AVAudioPCMFormatFloat32
        bool interleaved = false;
        audio::ChannelLayoutDesc layout;
        void* layout_obj = nullptr;  // retained AVAudioChannelLayout (given at init or created by -channelLayout)
        CoreAudioASBD asbd{};
    };
    static std::mutex s_av_mtx;
    static std::unordered_map<void*, AVFmtParams> s_av_fmts;
    static std::unordered_map<void*, AVLayoutParams> s_av_layouts;

    struct AVHelpers {
        static AVLayoutParams make_layout(const audio::ChannelLayoutDesc& desc, const void* acl) {
            AVLayoutParams lp;
            lp.desc = desc;
            size_t size = 32;  // header + one AudioChannelDescription, like AVAudioChannelLayout's own storage
            if (acl && desc.tag == 0) size = 12 + 20 * std::max<size_t>(1, desc.labels.size());
            lp.raw.assign(size, 0);
            if (acl) {
                std::memcpy(lp.raw.data(), acl, desc.tag == 0 ? size : 12);
            } else {
                std::memcpy(lp.raw.data(), &desc.tag, 4);
            }
            return lp;
        }
        static void* register_layout(objc::ObjcObject* self, AVLayoutParams lp) {
            if (!self) return nullptr;
            {
                std::lock_guard lock(s_av_mtx);
                s_av_layouts[self] = std::move(lp);
            }
            objc::set_object_dtor(self, +[](objc::ObjcObject* o) {
                std::lock_guard lock(s_av_mtx);
                s_av_layouts.erase(o);
            });
            return self;
        }
        // Caller holds s_av_mtx.
        static AVLayoutParams* layout_of(void* obj) {
            auto it = s_av_layouts.find(obj);
            return it != s_av_layouts.end() ? &it->second : nullptr;
        }
        static void* init_format(objc::ObjcObject* self, uint64_t common, double sr, bool inter,
                                 const audio::ChannelLayoutDesc& layout, void* layout_obj) {
            if (!self) return nullptr;
            AVFmtParams p;
            p.sample_rate = sr;
            p.common_format = common;
            p.interleaved = inter;
            p.layout = layout;
            p.layout_obj = layout_obj;
            if (layout_obj) objc::retain_object(static_cast<objc::ObjcObject*>(layout_obj));
            const uint32_t ch = layout.channels;
            const bool is_float = common == 1 || common == 2;
            const uint32_t bytes = common == 2 ? 8 : common == 3 ? 2 : 4;
            const uint32_t flags = (is_float ? 0x1u : 0x4u) | 0x8u /* packed */ | (inter ? 0u : 0x20u);
            const uint32_t bpf = inter ? bytes * ch : bytes;
            p.asbd = {sr, 0x6C70636DU /* 'lpcm' */, flags, bpf, 1, bpf, ch, bytes * 8, 0};
            void* old_layout = nullptr;
            {
                std::lock_guard lock(s_av_mtx);
                auto it = s_av_fmts.find(self);
                if (it != s_av_fmts.end()) old_layout = it->second.layout_obj;
                s_av_fmts[self] = std::move(p);
            }
            if (old_layout) objc::release_object(static_cast<objc::ObjcObject*>(old_layout));
            objc::set_object_dtor(self, +[](objc::ObjcObject* o) {
                void* lo = nullptr;
                {
                    std::lock_guard lock(s_av_mtx);
                    auto it = s_av_fmts.find(o);
                    if (it == s_av_fmts.end()) return;
                    lo = it->second.layout_obj;
                    s_av_fmts.erase(it);
                }
                if (lo) objc::release_object(static_cast<objc::ObjcObject*>(lo));
            });
            return self;
        }
        static void* init_format_with_layout(objc::ObjcObject* self, uint64_t common, double sr, bool inter,
                                             void* layout_obj) {
            audio::ChannelLayoutDesc desc;
            bool found = false;
            {
                std::lock_guard lock(s_av_mtx);
                if (AVLayoutParams* lp = layout_of(layout_obj)) {
                    desc = lp->desc;
                    found = true;
                }
            }
            if (!found || desc.channels == 0) {
                CYP_LOGW(kTag, "AVAudioFormat %p: channel layout %p unknown or empty; using stereo", self, layout_obj);
                desc = audio::default_channel_layout(2);
                layout_obj = nullptr;
            }
            return init_format(self, common, sr, inter, desc, layout_obj);
        }
    };
    static const audio::ChannelLayoutDesc s_stereo_desc = audio::default_channel_layout(2);

    if (auto* cls_av_eng = objc::lookup_class("AVAudioEngine")) {
        static auto engine_dtor = +[](objc::ObjcObject* o) { audio::av_engine_forget(o); };
        // The output node reports the stereo AAudio device (outputFormatForBus: below). Whether the game's Wwise sink
        // then renders stereo or its 36-channel spatial mix does not depend on this node or its class (the sink never
        // checks either); audio::apply_output_mode decides that (runtime audit O2, audio_shim.hpp).
        objc::register_method(cls_av_eng, "outputNode", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
            static objc::ObjcObject* out_node = objc::alloc_object(objc::lookup_class("AVAudioEnvironmentNode"), sizeof(objc::ObjcObject));
            return out_node;
        }));
        objc::register_method(cls_av_eng, "mainMixerNode", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
            static objc::ObjcObject* mixer_node = objc::alloc_object(objc::lookup_class("AVAudioEnvironmentNode"), sizeof(objc::ObjcObject));
            return mixer_node;
        }));
        objc::register_method(cls_av_eng, "attachNode:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* node) {
            objc::set_object_dtor(self, engine_dtor);
            audio::av_engine_attach(self, node);
        }));
        objc::register_method(cls_av_eng, "detachNode:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* node) {
            audio::av_engine_detach(self, node);
        }));
        objc::register_method(cls_av_eng, "connect:to:format:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* src, void*, void*) {
            audio::av_engine_set_connected(self, src, true);
        }));
        objc::register_method(cls_av_eng, "disconnectNodeOutput:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* node) {
            audio::av_engine_set_connected(self, node, false);
        }));
        objc::register_method(cls_av_eng, "disconnectNodeInput:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
        objc::register_method(cls_av_eng, "startAndReturnError:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void** error) -> bool {
            objc::set_object_dtor(self, engine_dtor);
            if (error) *error = nullptr;
            audio::av_engine_start(self);
            return true;
        }));
        objc::register_method(cls_av_eng, "stop", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) {
            audio::av_engine_stop(self);
        }));
        objc::register_method(cls_av_eng, "isRunning", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> bool {
            return audio::av_engine_is_running(self);
        }));
        objc::register_method(cls_av_eng, "isInManualRenderingMode", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> bool {
            return false;
        }));
        objc::register_method(cls_av_eng, "prepare", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
        objc::register_method(cls_av_eng, "reset", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
    }
    if (auto* cls_av_env = objc::lookup_class("AVAudioEnvironmentNode")) {
        auto* cls_dist = objc::register_class("AVAudioEnvironmentDistanceAttenuationParameters", nsobj, sizeof(objc::ObjcObject));
        objc::register_method(cls_dist, "setDistanceAttenuationModel:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, int64_t) {}));
        objc::register_method(cls_dist, "setRolloffFactor:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, float) {}));
        objc::register_method(cls_dist, "setMaximumDistance:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, float) {}));
        objc::register_method(cls_dist, "setReferenceDistance:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, float) {}));

        auto* cls_reverb = objc::register_class("AVAudioEnvironmentReverbParameters", nsobj, sizeof(objc::ObjcObject));
        objc::register_method(cls_reverb, "setEnable:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, bool) {}));
        objc::register_method(cls_reverb, "setLevel:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, float) {}));
        objc::register_method(cls_reverb, "loadFactoryReverbPreset:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, int64_t) {}));
