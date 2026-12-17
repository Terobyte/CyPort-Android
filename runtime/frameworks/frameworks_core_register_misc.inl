// frameworks_core.cpp, part: registration: sources/formats, cursor, events, symbols.
// Included verbatim by frameworks_core.cpp at its original position: one translation unit,
// so everything above the include is visible here.

        // The output device is the stereo AAudio stream.
        auto stereo_format = +[](objc::ObjcObject*, objc::SEL, uint64_t) -> void* {
            static objc::ObjcObject* fmt = nullptr;
            static std::once_flag once;
            std::call_once(once, [] {
                fmt = objc::alloc_object(objc::lookup_class("AVAudioFormat"), sizeof(objc::ObjcObject));
                AVHelpers::init_format(fmt, 1, 48000.0, false, s_stereo_desc, nullptr);
            });
            return fmt;
        };
        objc::register_method(cls_av_env, "outputFormatForBus:", reinterpret_cast<objc::IMP>(stereo_format));
        objc::register_method(cls_av_env, "inputFormatForBus:", reinterpret_cast<objc::IMP>(stereo_format));
        objc::register_method(cls_av_env, "setOutputVolume:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, float) {}));
        objc::register_method(cls_av_env, "outputVolume", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> float { return 1.0f; }));
        objc::register_method(cls_av_env, "setOutputType:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, uint64_t) {}));
        objc::register_method(cls_av_env, "setListenerHeadTrackingEnabled:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, bool) {}));
        objc::register_method(cls_av_env, "distanceAttenuationParameters", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
            static objc::ObjcObject* p = objc::alloc_object(objc::lookup_class("AVAudioEnvironmentDistanceAttenuationParameters"), sizeof(objc::ObjcObject));
            return p;
        }));
        objc::register_method(cls_av_env, "reverbParameters", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
            static objc::ObjcObject* p = objc::alloc_object(objc::lookup_class("AVAudioEnvironmentReverbParameters"), sizeof(objc::ObjcObject));
            return p;
        }));
    }
    if (auto* cls_av_src = objc::lookup_class("AVAudioSourceNode")) {
        objc::register_method(cls_av_src, "initWithFormat:renderBlock:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* fmt, void* block) -> void* {
            AVFmtParams fp{};
            bool found = false;
            {
                std::lock_guard lock(s_av_mtx);
                if (auto it = s_av_fmts.find(fmt); it != s_av_fmts.end()) {
                    fp = it->second;
                    found = true;
                }
            }
            if (!found) {
                CYP_LOGW(kTag, "AVAudioSourceNode %p: format %p unknown; assuming 48 kHz stereo planar float", self, fmt);
                fp.layout = s_stereo_desc;
            }
            if (self && block) {
                audio::av_source_register(self, block, fp.sample_rate, fp.layout, fp.interleaved);
                objc::set_object_dtor(self, +[](objc::ObjcObject* o) { audio::av_source_forget(o); });
            }
            return self;
        }));
        struct AVAudio3DPoint { float x, y, z; };
        objc::register_method(cls_av_src, "setSourceMode:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, uint64_t) {}));
        objc::register_method(cls_av_src, "setRenderingAlgorithm:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, uint64_t) {}));
        objc::register_method(cls_av_src, "setPosition:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, AVAudio3DPoint p) {
            audio::av_source_set_position(self, p.x, p.y, p.z);
        }));
        objc::register_method(cls_av_src, "position", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> AVAudio3DPoint {
            AVAudio3DPoint p{};
            audio::av_source_get_position(self, &p.x, &p.y, &p.z);
            return p;
        }));
        objc::register_method(cls_av_src, "setVolume:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, float v) {
            audio::av_source_set_volume(self, v);
        }));
        objc::register_method(cls_av_src, "volume", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> float {
            return audio::av_source_volume(self);
        }));
    }
    if (auto* cls_av_ch = objc::lookup_class("AVAudioChannelLayout")) {
        objc::register_method(cls_av_ch, "initWithLayoutTag:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, uint32_t tag) -> void* {
            return AVHelpers::register_layout(self, AVHelpers::make_layout(audio::describe_channel_layout_tag(tag), nullptr));
        }));
        objc::register_method(cls_av_ch, "initWithLayout:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, const void* acl) -> void* {
            if (!acl) return self;
            return AVHelpers::register_layout(self, AVHelpers::make_layout(audio::describe_channel_layout(acl), acl));
        }));
        objc::register_class_method(cls_av_ch, "layoutWithLayoutTag:", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL, uint32_t tag) -> void* {
            return AVHelpers::register_layout(objc::alloc_object(c, sizeof(objc::ObjcObject)),
                                              AVHelpers::make_layout(audio::describe_channel_layout_tag(tag), nullptr));
        }));
        objc::register_method(cls_av_ch, "layoutTag", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> uint32_t {
            std::lock_guard lock(s_av_mtx);
            const AVLayoutParams* lp = AVHelpers::layout_of(self);
            return lp ? lp->desc.tag : s_stereo_desc.tag;
        }));
        objc::register_method(cls_av_ch, "layout", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> const void* {
            static const AVLayoutParams s_stereo = AVHelpers::make_layout(s_stereo_desc, nullptr);
            std::lock_guard lock(s_av_mtx);
            const AVLayoutParams* lp = AVHelpers::layout_of(self);
            return lp ? lp->raw.data() : s_stereo.raw.data();
        }));
        objc::register_method(cls_av_ch, "channelCount", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> uint32_t {
            std::lock_guard lock(s_av_mtx);
            const AVLayoutParams* lp = AVHelpers::layout_of(self);
            return lp ? lp->desc.channels : 2;
        }));
        objc::register_method(cls_av_ch, "isEqual:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* other) -> bool {
            if (self == other) return true;
            std::lock_guard lock(s_av_mtx);
            const AVLayoutParams* a = AVHelpers::layout_of(self);
            const AVLayoutParams* b = AVHelpers::layout_of(other);
            const audio::ChannelLayoutDesc& da = a ? a->desc : s_stereo_desc;
            const audio::ChannelLayoutDesc& db = b ? b->desc : s_stereo_desc;
            return da.channels == db.channels && da.labels == db.labels;
        }));
    }
    if (auto* cls_av_fmt = objc::lookup_class("AVAudioFormat")) {
        objc::register_method(cls_av_fmt, "initWithCommonFormat:sampleRate:channels:interleaved:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, uint64_t common, double sr, uint32_t ch, bool inter) -> void* {
                return AVHelpers::init_format(self, common, sr, inter, audio::default_channel_layout(ch), nullptr);
            }));
        objc::register_method(cls_av_fmt, "initWithCommonFormat:sampleRate:interleaved:channelLayout:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, uint64_t common, double sr, bool inter, void* layout) -> void* {
                return AVHelpers::init_format_with_layout(self, common, sr, inter, layout);
            }));
        objc::register_method(cls_av_fmt, "initStandardFormatWithSampleRate:channels:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, double sr, uint32_t ch) -> void* {
                return AVHelpers::init_format(self, 1, sr, false, audio::default_channel_layout(ch), nullptr);
            }));
        objc::register_method(cls_av_fmt, "initStandardFormatWithSampleRate:channelLayout:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, double sr, void* layout) -> void* {
                return AVHelpers::init_format_with_layout(self, 1, sr, false, layout);
            }));
        objc::register_method(cls_av_fmt, "sampleRate", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> double {
            std::lock_guard lock(s_av_mtx);
            auto it = s_av_fmts.find(self);
            return it != s_av_fmts.end() ? it->second.sample_rate : 48000.0;
        }));
        objc::register_method(cls_av_fmt, "channelCount", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> uint32_t {
            std::lock_guard lock(s_av_mtx);
            auto it = s_av_fmts.find(self);
            return it != s_av_fmts.end() ? it->second.layout.channels : 2;
        }));
        objc::register_method(cls_av_fmt, "commonFormat", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> uint64_t {
            std::lock_guard lock(s_av_mtx);
            auto it = s_av_fmts.find(self);
            return it != s_av_fmts.end() ? it->second.common_format : 1ULL;
        }));
        objc::register_method(cls_av_fmt, "isInterleaved", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> bool {
            std::lock_guard lock(s_av_mtx);
            auto it = s_av_fmts.find(self);
            return it != s_av_fmts.end() ? it->second.interleaved : false;
        }));
        objc::register_method(cls_av_fmt, "streamDescription", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> const void* {
            static const CoreAudioASBD s_default{48000.0, 0x6C70636DU, 0x29U /* float|packed|non-interleaved */, 4, 1, 4, 2, 32, 0};
            std::lock_guard lock(s_av_mtx);
            auto it = s_av_fmts.find(self);
            return it != s_av_fmts.end() ? static_cast<const void*>(&it->second.asbd) : &s_default;
        }));
        objc::register_method(cls_av_fmt, "channelLayout", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> void* {
            audio::ChannelLayoutDesc desc = s_stereo_desc;
            {
                std::lock_guard lock(s_av_mtx);
                auto it = s_av_fmts.find(self);
                if (it == s_av_fmts.end()) {
                    static objc::ObjcObject* s_stereo_obj = nullptr;
                    if (!s_stereo_obj) {
                        s_stereo_obj = objc::alloc_object(objc::lookup_class("AVAudioChannelLayout"), sizeof(objc::ObjcObject));
                        s_av_layouts[s_stereo_obj] = AVHelpers::make_layout(s_stereo_desc, nullptr);
                    }
                    return s_stereo_obj;
                }
                if (it->second.layout_obj) return it->second.layout_obj;
                desc = it->second.layout;
            }
            // Formats made from a channel count get a layout object of their own on first request.
            auto* obj = objc::alloc_object(objc::lookup_class("AVAudioChannelLayout"), sizeof(objc::ObjcObject));
            AVHelpers::register_layout(obj, AVHelpers::make_layout(desc, nullptr));
            std::lock_guard lock(s_av_mtx);
            auto it = s_av_fmts.find(self);
            if (it == s_av_fmts.end() || it->second.layout_obj) {
                void* existing = it != s_av_fmts.end() ? it->second.layout_obj : nullptr;
                s_av_layouts.erase(obj);
                objc::set_object_dtor(obj, nullptr);
                objc::release_object(obj);
                return existing;
            }
            it->second.layout_obj = obj;  // owned by the format, released by its dtor
            return obj;
        }));
    }
    if (auto* cls_wc = objc::lookup_class("NSWindowController")) {
        static std::unordered_map<void*, void*> wc_wins;
        objc::register_method(cls_wc, "initWithWindow:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* win) -> void* {
            if (self) wc_wins[self] = win;
            return self;
        }));
        objc::register_method(cls_wc, "setWindow:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void* win) {
            if (self) wc_wins[self] = win;
        }));
        objc::register_method(cls_wc, "window", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL) -> void* {
            return (self && wc_wins.count(self)) ? wc_wins[self] : AppKitState::main_window();
        }));
    }
    if (auto* cls_cs = objc::lookup_class("NSCharacterSet")) {
        objc::register_class_method(cls_cs, "whitespaceAndNewlineCharacterSet", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
            static objc::ObjcObject* ws = objc::alloc_object(c, sizeof(objc::ObjcObject));
            return ws;
        }));
    }
    if (auto* cls_img = objc::lookup_class("NSImage")) {
        objc::register_method(cls_img, "initWithSize:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, NSPoint) -> void* { return self; }));
        objc::register_method(cls_img, "lockFocus", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
        objc::register_method(cls_img, "unlockFocus", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
        objc::register_method(cls_img, "drawInRect:fromRect:operation:fraction:respectFlipped:hints:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSRect, NSRect, uint64_t, double, bool, void*) {}));
    }
    objc::register_method(g_cls_nscursor, "initWithImage:hotSpot:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void*, NSPoint) -> void* { return self; }));
    if (auto* cls_ev = objc::lookup_class("NSEvent")) {
        // Screen coordinates = window coordinates here (the window covers the screen); centre until a touch moves it.
        objc::register_class_method(cls_ev, "mouseLocation", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL) -> NSPoint {
            return current_mouse_location();
        }));
        objc::register_class_method(cls_ev, "setMouseCoalescingEnabled:", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL, bool) {}));
        // Events made by input_next_event (touch scheme). The game's handlers read type, locationInWindow, deltaX / Y,
        // scrollingDeltaX / Y, modifierFlags and keyCode; the rest is what AppKit reports for a plain mouse / key.
        g_cls_nsevent = cls_ev;
        objc::register_method(cls_ev, "type", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> uint64_t { return e ? e->type : 0; }));
        objc::register_method(cls_ev, "locationInWindow", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> NSPoint {
            return e ? NSPoint{e->x, e->y} : NSPoint{0.0, 0.0};
        }));
        objc::register_method(cls_ev, "deltaX", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> double { return e ? e->dx : 0.0; }));
        objc::register_method(cls_ev, "deltaY", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> double { return e ? e->dy : 0.0; }));
        objc::register_method(cls_ev, "deltaZ", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> double { return 0.0; }));
        objc::register_method(cls_ev, "scrollingDeltaX", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> double { return e ? e->sdx : 0.0; }));
        objc::register_method(cls_ev, "scrollingDeltaY", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> double { return e ? e->sdy : 0.0; }));
        // A wheel mouse (line steps), not a trackpad.
        objc::register_method(cls_ev, "hasPreciseScrollingDeltas", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> bool { return false; }));
        objc::register_method(cls_ev, "isDirectionInvertedFromDevice", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> bool { return false; }));
        objc::register_method(cls_ev, "phase", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> uint64_t { return 0; }));
        objc::register_method(cls_ev, "momentumPhase", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> uint64_t { return 0; }));
        objc::register_method(cls_ev, "modifierFlags", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> uint64_t { return e ? e->flags : 0; }));
        objc::register_method(cls_ev, "keyCode", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> uint16_t { return e ? e->key_code : 0; }));
        objc::register_method(cls_ev, "isARepeat", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> bool { return false; }));
        objc::register_method(cls_ev, "buttonNumber", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> int64_t { return e ? e->button : 0; }));
        objc::register_method(cls_ev, "clickCount", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> int64_t { return 1; }));
        objc::register_method(cls_ev, "pressure", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> float { return 1.0f; }));
        objc::register_method(cls_ev, "subtype", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> int16_t { return 0; }));
        objc::register_method(cls_ev, "timestamp", reinterpret_cast<objc::IMP>(+[](NSEventObj* e, objc::SEL) -> double { return e ? e->timestamp : 0.0; }));
        objc::register_method(cls_ev, "windowNumber", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> int64_t { return 1; }));
        objc::register_method(cls_ev, "window", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> void* {
            return g_key_window.load(std::memory_order_acquire);
        }));
        // Text is not typed through these events (no IME): -characters is an empty string.
        objc::register_method(cls_ev, "characters", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> void* {
            static void* const s_empty = make_nsstring("");
            return s_empty;
        }));
        objc::register_method(cls_ev, "charactersIgnoringModifiers", reinterpret_cast<objc::IMP>(+[](NSEventObj*, objc::SEL) -> void* {
            static void* const s_empty = make_nsstring("");
            return s_empty;
        }));
    }
    // NSCursor: the game sets its own cursor images (initWithImage:hotSpot: + -set); there is no system cursor on
    // Android, so they are accepted and not drawn. +currentCursor is one constant object.
    objc::register_class_method(g_cls_nscursor, "currentCursor", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        static objc::ObjcObject* const s_cursor = objc::alloc_object(c, sizeof(objc::ObjcObject));
        return s_cursor;
    }));
    objc::register_class_method(g_cls_nscursor, "arrowCursor", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        static objc::ObjcObject* const s_cursor = objc::alloc_object(c, sizeof(objc::ObjcObject));
        return s_cursor;
    }));
    objc::register_method(g_cls_nscursor, "set", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
    objc::register_class_method(g_cls_nscursor, "hide", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL) {}));
    objc::register_class_method(g_cls_nscursor, "unhide", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL) {}));
    // -[GameView keyDown:] hands text-input keys to [self inputContext] handleEvent:. No IME here: nil (the
    // message to nil does nothing), keys still reach the engine through keyDown: itself.
    objc::register_method(g_cls_nsview, "inputContext", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* { return nullptr; }));
    if (auto* cls_mx = objc::lookup_class("MXMetricManager")) {
        objc::register_class_method(cls_mx, "sharedManager", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
            static objc::ObjcObject* mgr = objc::alloc_object(c, sizeof(objc::ObjcObject));
            return mgr;
        }));
        objc::register_method(cls_mx, "addSubscriber:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
        objc::register_method(cls_mx, "removeSubscriber:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
    }

    if (auto* cls_nsdate = objc::lookup_class("NSDate")) {
        objc::register_class_method(cls_nsdate, "date",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) {
                struct NSDateObj : objc::ObjcObject { double abs_time; };
                auto* d = static_cast<NSDateObj*>(objc::alloc_object(c, sizeof(NSDateObj)));
                d->abs_time = 0.0;
                return static_cast<objc::ObjcObject*>(d);
            }));
        // +distantPast / +distantFuture are constants: one object each for the whole run, holding the creation
        // reference so a balanced retain / release by the caller never frees it. They used to allocate a new object
        // per call that nothing released ("ObjC objects" in log 225127: NSDate +1.0 per frame, 12 319 live after 8
        // minutes; an event-loop poll passes distantPast every frame).
        objc::register_class_method(cls_nsdate, "distantPast",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) {
                struct NSDateObj : objc::ObjcObject { double abs_time; };
                static objc::ObjcObject* const past = [c] {
                    auto* d = static_cast<NSDateObj*>(objc::alloc_object(c, sizeof(NSDateObj)));
                    d->abs_time = -63114076800.0;
                    return static_cast<objc::ObjcObject*>(d);
                }();
                return past;
            }));
        objc::register_class_method(cls_nsdate, "distantFuture",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) {
                struct NSDateObj : objc::ObjcObject { double abs_time; };
                static objc::ObjcObject* const future = [c] {
                    auto* d = static_cast<NSDateObj*>(objc::alloc_object(c, sizeof(NSDateObj)));
                    d->abs_time = 63114076800.0;
                    return static_cast<objc::ObjcObject*>(d);
                }();
                return future;
            }));
        objc::register_class_method(cls_nsdate, "dateWithTimeIntervalSinceNow:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL, double sec) {
                struct NSDateObj : objc::ObjcObject { double abs_time; };
                auto* d = static_cast<NSDateObj*>(objc::alloc_object(c, sizeof(NSDateObj)));
                d->abs_time = sec;
                return static_cast<objc::ObjcObject*>(d);
            }));
    }

    if (auto* cls_gc = objc::lookup_class("GCController")) {
        register_virtual_game_controller();
        objc::register_class_method(cls_gc, "startWirelessControllerDiscoveryWithCompletionHandler:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL, void*) {}));
        objc::register_class_method(cls_gc, "stopWirelessControllerDiscovery",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL) {}));
    }

    if (auto* cls_ev = objc::lookup_class("NSEvent")) {
        objc::register_class_method(cls_ev, "addLocalMonitorForEventsMatchingMask:handler:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL, uint64_t, void*) -> void* {
                return reinterpret_cast<void*>(1);
            }));
        objc::register_class_method(cls_ev, "removeMonitor:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL, void*) {}));
    }

    if (auto* cls_timer = objc::lookup_class("NSTimer")) {
        objc::register_class_method(cls_timer, "scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:",
            reinterpret_cast<objc::IMP>(&nstimer_scheduled));
        objc::register_class_method(cls_timer, "timerWithTimeInterval:target:selector:userInfo:repeats:",
            reinterpret_cast<objc::IMP>(&nstimer_scheduled));
        objc::register_method(cls_timer, "invalidate",
            reinterpret_cast<objc::IMP>(+[](NSTimerObj* t, objc::SEL) { if (t) t->valid = false; }));
        objc::register_method(cls_timer, "isValid",
            reinterpret_cast<objc::IMP>(+[](NSTimerObj* t, objc::SEL) -> bool { return t && t->valid; }));
        objc::register_method(cls_timer, "userInfo",
            reinterpret_cast<objc::IMP>(+[](NSTimerObj* t, objc::SEL) -> void* { return t ? t->user_info : nullptr; }));
        objc::register_method(cls_timer, "fire",
            reinterpret_cast<objc::IMP>(+[](NSTimerObj* t, objc::SEL) {
                if (t && t->valid && t->target && t->selector) {
                    objc::cyp_objc_msgSend(t->target, t->selector, t);
                    if (!t->repeats) t->valid = false;
                }
            }));
    }

    if (auto* cls_rl = objc::lookup_class("NSRunLoop")) {
        auto get_rl = +[](objc::ObjcClass* c, objc::SEL) -> void* {
            if (!g_main_run_loop) g_main_run_loop = objc::alloc_object(c, sizeof(objc::ObjcObject));
            return g_main_run_loop;
        };
        objc::register_class_method(cls_rl, "mainRunLoop", reinterpret_cast<objc::IMP>(get_rl));
        objc::register_class_method(cls_rl, "currentRunLoop", reinterpret_cast<objc::IMP>(get_rl));
        objc::register_method(cls_rl, "addTimer:forMode:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*, void*) {}));
        objc::register_method(cls_rl, "runMode:beforeDate:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*, void*) -> bool {
                tick_run_loop_timers();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return true;
            }));
    }

    g_ns_default_runloop_mode.isa = g_cls_nsstring;
    g_ns_common_modes.isa = g_cls_nsstring;
    g_ns_event_tracking_mode.isa = g_cls_nsstring;
    g_cocoa_err.isa = g_cls_nsstring;
    g_posix_err.isa = g_cls_nsstring;
    g_osstatus_err.isa = g_cls_nsstring;
    g_mach_err.isa = g_cls_nsstring;
    g_gc_ctrl_conn.isa = g_cls_nsstring;
    g_gc_ctrl_disc.isa = g_cls_nsstring;

    // Bind _OBJC_CLASS_$_* and _OBJC_METACLASS_$_* for all registered classes
    auto reg_cls = [&](const char* name) {
        if (auto* c = objc::lookup_class(name)) {
            resolver.register_host_symbol(std::string("_OBJC_CLASS_$_") + name, c);
            resolver.register_host_symbol(std::string("_OBJC_METACLASS_$_") + name, c->isa);
        }
    };
    for (const char* cname : {
             "NSString", "NSData", "NSMutableData", "NSArray", "NSMutableArray",
             "NSDictionary", "NSMutableDictionary", "NSNumber", "NSURL", "NSError",
             "NSProcessInfo", "NSFileManager", "NSNotificationCenter", "NSApplication",
             "NSScreen", "NSWindow", "NSView", "NSCursor", "NSWorkspace", "CAMetalLayer"}) {
        reg_cls(cname);
    }
    for (const char* cname : extra_classes) {
        reg_cls(cname);
    }

    auto reg_cf_str_ptr = [&](const char* lib, const char* sym, AppleCFConstantString* val) {
        auto** slot = new void*(val);
        resolver.register_host_library_symbol(lib, sym, slot);
    };
    auto reg_cf_new_str = [&](const char* lib, const char* sym, const char* text) {
        auto** slot = new void*(make_nsstring(text));
        resolver.register_host_library_symbol(lib, sym, slot);
    };
    auto reg_cf = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("CoreFoundation", name, reinterpret_cast<void*>(ptr));
    };
    reg_cf("___CFConstantStringClassReference", g_cls_nsstring);
    reg_cf("_kCFAllocatorDefault", &g_cf_allocator_default);
    reg_cf("_kCFBooleanTrue", &g_cf_boolean_true_ptr);
    reg_cf("_kCFBooleanFalse", &g_cf_boolean_false_ptr);
    reg_cf("_CFAllocatorGetDefault", +[]() -> void* { return &g_cf_allocator_default; });
    reg_cf("_CFStringCreateWithCString", &cf_string_create_cstr);
    reg_cf("_CFStringCreateWithBytes", &cf_string_create_bytes);
    reg_cf("_CFStringGetCStringPtr", &cf_string_get_cstr_ptr);
    reg_cf("_CFStringGetLength", &cf_string_get_length);
    reg_cf("_CFStringGetCString", &cf_string_get_cstr);
    reg_cf("_CFArrayCreate", &cf_array_create);
    reg_cf("_CFArrayGetCount", &cf_array_get_count);
    reg_cf("_CFArrayGetValueAtIndex", &cf_array_get_value);
    reg_cf("_CFDictionaryCreate", &cf_dict_create);
    reg_cf("_CFDictionaryGetValueIfPresent", &cf_dict_get_value_if_present);
    reg_cf("_CFRelease", &cf_release);
    reg_cf_str_ptr("CoreFoundation", "_NSDefaultRunLoopMode", &g_ns_default_runloop_mode);
    reg_cf_str_ptr("CoreFoundation", "_NSRunLoopCommonModes", &g_ns_common_modes);
    static_assert(sizeof(CFArrayObj) <= sizeof(g_empty_nsarray_storage), "CFArrayObj fits in g_empty_nsarray_storage");
    auto* empty_arr = new (g_empty_nsarray_storage) CFArrayObj{};
    empty_arr->isa = g_cls_nsarray;
    g_empty_nsarray_ptr = g_empty_nsarray_storage;
    reg_cf("___NSArray0__", &g_empty_nsarray_ptr);
    reg_cf("___NSArray0__struct", g_empty_nsarray_storage);

    auto reg_fd = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("Foundation", name, reinterpret_cast<void*>(ptr));
    };
    reg_fd("_NSLog", &darwin_nslog);
    reg_fd("_NSTemporaryDirectory", &foundation_temp_dir);
    reg_cf_str_ptr("Foundation", "_NSCocoaErrorDomain", &g_cocoa_err);
    reg_cf_str_ptr("Foundation", "_NSPOSIXErrorDomain", &g_posix_err);
    reg_cf_str_ptr("Foundation", "_NSOSStatusErrorDomain", &g_osstatus_err);
    reg_cf_str_ptr("Foundation", "_NSMachErrorDomain", &g_mach_err);
    reg_cf_new_str("Foundation", "_NSProcessInfoPerformanceProfileDidChangeNotification", "NSProcessInfoPerformanceProfileDidChangeNotification");

    auto reg_ak = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("AppKit", name, reinterpret_cast<void*>(ptr));
    };
    reg_ak("_NSApp", &g_shared_app);
    reg_cf_str_ptr("AppKit", "_NSEventTrackingRunLoopMode", &g_ns_event_tracking_mode);

    auto reg_cg = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("CoreGraphics", name, reinterpret_cast<void*>(ptr));
    };
    reg_cg("_CGMainDisplayID", &cg_main_display_id);
    reg_cg("_CGGetActiveDisplayList", &cg_get_active_display_list);
    reg_cg("_CGDisplayBounds", &cg_display_bounds);
    reg_cg("_CGDisplayPixelsWide", &cg_display_pixels_wide);
    reg_cg("_CGDisplayPixelsHigh", &cg_display_pixels_high);
    reg_cg("_CGDisplayIsBuiltin", &cg_display_is_builtin);
    reg_cg("_CGDisplayIsInMirrorSet", &cg_display_is_in_mirror_set);
    reg_cg("_CGDisplayVendorNumber", &cg_display_vendor);
    reg_cg("_CGDisplayModelNumber", &cg_display_model);
    reg_cg("_CGDisplaySerialNumber", &cg_display_serial);
    reg_cg("_CGDisplayCopyDisplayMode", &cg_display_copy_mode);
    reg_cg("_CGDisplayCopyAllDisplayModes", &cg_display_copy_all_modes);
    reg_cg("_CGDisplayModeGetWidth", &cg_mode_get_width);
    reg_cg("_CGDisplayModeGetPixelWidth", &cg_mode_get_width);
    reg_cg("_CGDisplayModeGetHeight", &cg_mode_get_height);
    reg_cg("_CGDisplayModeGetPixelHeight", &cg_mode_get_height);
    reg_cg("_CGDisplayModeGetRefreshRate", &cg_mode_get_refresh);
    reg_cg("_CGDisplayModeRelease", &cg_mode_release);
    reg_cg("_CGAssociateMouseAndMouseCursorPosition", &cg_associate_mouse);
    reg_cg("_CGWarpMouseCursorPosition", &cg_warp_mouse);

    auto reg_io = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("IOKit", name, reinterpret_cast<void*>(ptr));
    };
    reg_io("_kIOMainPortDefault", &g_io_main_port);
    reg_io("_IOServiceMatching", +[](const char*) -> void* { return nullptr; });
    reg_io("_IOServiceGetMatchingServices", +[](uint32_t, void*, uint32_t* it) -> int { if (it) *it = 0; return 0; });
    reg_io("_IOIteratorNext", +[](uint32_t) -> uint32_t { return 0; });
    reg_io("_IOObjectRelease", +[](uint32_t) -> int { return 0; });

    reg_cf_str_ptr("GameController", "_GCControllerDidConnectNotification", &g_gc_ctrl_conn);
    reg_cf_str_ptr("GameController", "_GCControllerDidDisconnectNotification", &g_gc_ctrl_disc);
    // Compared with -[GCController productCategory] in -[GameApplicationDelegate assignControllerToPlayers]
    // (0x100031b84..): glyph set selection. Were unresolved (nil) before the virtual controller existed.
    reg_cf_new_str("GameController", "_GCProductCategoryDualSense", "DualSense");
    reg_cf_new_str("GameController", "_GCProductCategoryDualShock4", "DualShock 4");
    reg_cf_new_str("GameController", "_GCProductCategoryXboxOne", "Xbox One");
    reg_cf_new_str("GameController", "_GCMouseDidConnectNotification", "GCMouseDidConnectNotification");
    reg_cf_new_str("GameController", "_GCMouseDidDisconnectNotification", "GCMouseDidDisconnectNotification");
    reg_cf_new_str("AVFAudio", "_AVAudioEngineConfigurationChangeNotification", "AVAudioEngineConfigurationChangeNotification");
    reg_cf_new_str("Metal", "_MTLCommandBufferEncoderInfoErrorKey", "MTLCommandBufferEncoderInfoErrorKey");
    reg_cf_new_str("Metal", "_MTLCounterErrorDomain", "MTLCounterErrorDomain");
    reg_cf_new_str("Metal", "_MTLIOErrorDomain", "MTLIOErrorDomain");
    reg_cf_new_str("Metal", "_MTLLogStateErrorDomain", "MTLLogStateErrorDomain");
    reg_cf_new_str("Metal", "_MTLDeviceWasAddedNotification", "MTLDeviceWasAddedNotification");
    reg_cf_new_str("Metal", "_MTLDeviceRemovalRequestedNotification", "MTLDeviceRemovalRequestedNotification");
    reg_cf_new_str("Metal", "_MTLDeviceWasRemovedNotification", "MTLDeviceWasRemovedNotification");
