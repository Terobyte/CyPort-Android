// frameworks_core.cpp, part: registration: Foundation/AppKit/Screen/Window classes.
// Included verbatim by frameworks_core.cpp at its original position: one translation unit,
// so everything above the include is visible here.

    // Register core ObjC classes
    g_cls_nsstring = objc::register_class("NSString", nsobj, sizeof(CFStringObj));
    objc::register_class_method(g_cls_nsstring, "stringWithUTF8String:", reinterpret_cast<objc::IMP>(&nsstr_stringWithUTF8String));
    objc::register_class_method(g_cls_nsstring, "stringWithCString:encoding:", reinterpret_cast<objc::IMP>(&nsstr_stringWithCStringEncoding));
    objc::register_method(g_cls_nsstring, "initWithUTF8String:", reinterpret_cast<objc::IMP>(&nsstr_initWithUTF8String));
    objc::register_method(g_cls_nsstring, "initWithCString:encoding:", reinterpret_cast<objc::IMP>(&nsstr_initWithCStringEncoding));
    objc::register_method(g_cls_nsstring, "UTF8String", reinterpret_cast<objc::IMP>(&nsstr_UTF8String));
    objc::register_method(g_cls_nsstring, "fileSystemRepresentation", reinterpret_cast<objc::IMP>(&nsstr_UTF8String));
    objc::register_method(g_cls_nsstring, "cStringUsingEncoding:", reinterpret_cast<objc::IMP>(&nsstr_UTF8String));
    objc::register_method(g_cls_nsstring, "getFileSystemRepresentation:maxLength:", reinterpret_cast<objc::IMP>(&nsstr_getFileSystemRepresentation));
    objc::register_method(g_cls_nsstring, "length", reinterpret_cast<objc::IMP>(&nsstr_length));
    objc::register_method(g_cls_nsstring, "lengthOfBytesUsingEncoding:", reinterpret_cast<objc::IMP>(&nsstr_lengthOfBytesUsingEncoding));
    objc::register_method(g_cls_nsstring, "isEqualToString:", reinterpret_cast<objc::IMP>(&nsstr_isEqualToString));
    objc::register_method(g_cls_nsstring, "hasPrefix:", reinterpret_cast<objc::IMP>(&nsstr_hasPrefix));
    objc::register_method(g_cls_nsstring, "hasSuffix:", reinterpret_cast<objc::IMP>(&nsstr_hasSuffix));
    objc::register_method(g_cls_nsstring, "stringByAppendingString:", reinterpret_cast<objc::IMP>(&nsstr_stringByAppendingString));
    objc::register_method(g_cls_nsstring, "stringByAppendingPathComponent:", reinterpret_cast<objc::IMP>(&nsstr_stringByAppendingPathComponent));
    objc::register_method(g_cls_nsstring, "stringByDeletingLastPathComponent", reinterpret_cast<objc::IMP>(&nsstr_stringByDeletingLastPathComponent));
    objc::register_method(g_cls_nsstring, "lastPathComponent", reinterpret_cast<objc::IMP>(&nsstr_lastPathComponent));
    objc::register_method(g_cls_nsstring, "pathExtension", reinterpret_cast<objc::IMP>(&nsstr_pathExtension));
    objc::register_method(g_cls_nsstring, "stringByDeletingPathExtension", reinterpret_cast<objc::IMP>(&nsstr_stringByDeletingPathExtension));
    objc::register_method(g_cls_nsstring, "substringWithRange:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, uint64_t loc, uint64_t len) -> void* {
        std::string s = extract_cfstring(self);
        if (loc >= s.size()) return make_nsstring("");
        return make_nsstring(s.substr(static_cast<size_t>(loc), static_cast<size_t>(len)));
    }));
    objc::register_method(g_cls_nsstring, "stringByTrimmingCharactersInSet:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* self, objc::SEL, void*) -> void* {
        std::string s = extract_cfstring(self);
        const char* ws = " \t\n\r\f\v";
        auto first = s.find_first_not_of(ws);
        if (first == std::string::npos) return make_nsstring("");
        auto last = s.find_last_not_of(ws);
        return make_nsstring(s.substr(first, last - first + 1));
    }));

    g_cls_nsdata = objc::register_class("NSData", nsobj, sizeof(CFDataObj));
    objc::register_class_method(g_cls_nsdata, "dataWithBytes:length:", reinterpret_cast<objc::IMP>(&nsdata_dataWithBytes));
    objc::register_method(g_cls_nsdata, "bytes", reinterpret_cast<objc::IMP>(&nsdata_bytes));
    objc::register_method(g_cls_nsdata, "length", reinterpret_cast<objc::IMP>(&nsdata_length));
    g_cls_nsmutable_data = objc::register_class("NSMutableData", g_cls_nsdata, sizeof(CFDataObj));

    g_cls_nsarray = objc::register_class("NSArray", nsobj, sizeof(CFArrayObj));
    objc::register_class_method(g_cls_nsarray, "array", reinterpret_cast<objc::IMP>(&nsarr_cls_array));
    objc::register_method(g_cls_nsarray, "init", reinterpret_cast<objc::IMP>(&nsarr_init));
    objc::register_method(g_cls_nsarray, "count", reinterpret_cast<objc::IMP>(&nsarr_count));
    objc::register_method(g_cls_nsarray, "objectAtIndex:", reinterpret_cast<objc::IMP>(&nsarr_objectAtIndex));
    objc::register_method(g_cls_nsarray, "objectAtIndexedSubscript:", reinterpret_cast<objc::IMP>(&nsarr_objectAtIndex));
    objc::register_method(g_cls_nsarray, "firstObject", reinterpret_cast<objc::IMP>(+[](CFArrayObj* s, objc::SEL) -> void* {
        return (s && !s->items.empty()) ? s->items.front() : nullptr;
    }));
    objc::register_method(g_cls_nsarray, "lastObject", reinterpret_cast<objc::IMP>(+[](CFArrayObj* s, objc::SEL) -> void* {
        return (s && !s->items.empty()) ? s->items.back() : nullptr;
    }));
    objc::register_method(g_cls_nsarray, "containsObject:", reinterpret_cast<objc::IMP>(+[](CFArrayObj* s, objc::SEL, void* obj) -> bool {
        return s && std::find(s->items.begin(), s->items.end(), obj) != s->items.end();
    }));
    objc::register_method(g_cls_nsarray, "indexOfObject:", reinterpret_cast<objc::IMP>(+[](CFArrayObj* s, objc::SEL, void* obj) -> uint64_t {
        if (!s) return INT64_MAX;  // NSNotFound
        auto it = std::find(s->items.begin(), s->items.end(), obj);
        return it == s->items.end() ? static_cast<uint64_t>(INT64_MAX) : static_cast<uint64_t>(it - s->items.begin());
    }));
    objc::register_method(g_cls_nsarray, "countByEnumeratingWithState:objects:count:",
        reinterpret_cast<objc::IMP>(+[](CFArrayObj* s, objc::SEL, void* state_raw, void**, size_t) -> size_t {
            struct FastEnumState {
                unsigned long state;
                void** itemsPtr;
                unsigned long* mutationsPtr;
                unsigned long extra[5];
            };
            auto* st = static_cast<FastEnumState*>(state_raw);
            if (!s || !st || st->state != 0 || s->items.empty()) return 0;
            static unsigned long s_mut = 1;
            st->state = 1;
            st->itemsPtr = s->items.data();
            st->mutationsPtr = &s_mut;
            return s->items.size();
        }));
    struct CFEnumeratorObj : objc::ObjcObject {
        CFArrayObj* arr = nullptr;
        size_t idx = 0;
    };
    static objc::ObjcClass* cls_nsenum = objc::register_class("NSEnumerator", nsobj, sizeof(CFEnumeratorObj));
    objc::register_method(cls_nsenum, "nextObject", reinterpret_cast<objc::IMP>(+[](CFEnumeratorObj* e, objc::SEL) -> void* {
        if (!e || !e->arr || e->idx >= e->arr->items.size()) return nullptr;
        return e->arr->items[e->idx++];
    }));
    objc::register_method(cls_nsenum, "allObjects", reinterpret_cast<objc::IMP>(+[](CFEnumeratorObj* e, objc::SEL) -> void* {
        auto* out = static_cast<CFArrayObj*>(objc::alloc_object(g_cls_nsarray, sizeof(CFArrayObj)));
        new (&out->items) std::vector<void*>();
        if (e && e->arr && e->idx < e->arr->items.size()) {
            out->items.assign(e->arr->items.begin() + static_cast<ptrdiff_t>(e->idx), e->arr->items.end());
            e->idx = e->arr->items.size();
        }
        return out;
    }));
    objc::register_method(g_cls_nsarray, "objectEnumerator", reinterpret_cast<objc::IMP>(+[](CFArrayObj* s, objc::SEL) -> void* {
        auto* e = static_cast<CFEnumeratorObj*>(objc::alloc_object(cls_nsenum, sizeof(CFEnumeratorObj)));
        e->arr = s;
        e->idx = 0;
        return e;
    }));
    g_cls_nsmutable_array = objc::register_class("NSMutableArray", g_cls_nsarray, sizeof(CFArrayObj));
    objc::register_class_method(g_cls_nsmutable_array, "array", reinterpret_cast<objc::IMP>(&nsarr_cls_array));
    objc::register_class_method(g_cls_nsmutable_array, "arrayWithCapacity:", reinterpret_cast<objc::IMP>(&nsarr_cls_array));
    objc::register_method(g_cls_nsmutable_array, "addObject:", reinterpret_cast<objc::IMP>(&nsarr_addObject));
    objc::register_method(g_cls_nsmutable_array, "removeObject:", reinterpret_cast<objc::IMP>(&nsarr_removeObject));
    objc::register_method(g_cls_nsmutable_array, "removeAllObjects", reinterpret_cast<objc::IMP>(&nsarr_removeAll));

    g_cls_nsdict = objc::register_class("NSDictionary", nsobj, sizeof(CFDictObj));
    objc::register_class_method(g_cls_nsdict, "dictionary", reinterpret_cast<objc::IMP>(&nsdict_cls_dict));
    objc::register_class_method(g_cls_nsdict, "dictionaryWithObjects:forKeys:count:",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* cls, objc::SEL, void* const* vals, void* const* keys, uint64_t count) -> void* {
            auto* d = static_cast<CFDictObj*>(nsdict_cls_dict(cls, nullptr));
            for (uint64_t i = 0; i < count; ++i) {
                if (keys && vals && keys[i] && vals[i]) d->kv[cf_dictionary_key(keys[i])] = vals[i];
            }
            return d;
        }));
    objc::register_method(g_cls_nsdict, "init", reinterpret_cast<objc::IMP>(&nsdict_init));
    objc::register_method(g_cls_nsdict, "count", reinterpret_cast<objc::IMP>(+[](CFDictObj* self, objc::SEL) -> uint64_t {
        return self ? self->kv.size() : 0;
    }));
    objc::register_method(g_cls_nsdict, "objectForKey:", reinterpret_cast<objc::IMP>(&nsdict_objectForKey));
    objc::register_method(g_cls_nsdict, "objectForKeyedSubscript:", reinterpret_cast<objc::IMP>(&nsdict_objectForKey));
    g_cls_nsmutable_dict = objc::register_class("NSMutableDictionary", g_cls_nsdict, sizeof(CFDictObj));
    objc::register_class_method(g_cls_nsmutable_dict, "dictionary", reinterpret_cast<objc::IMP>(&nsdict_cls_dict));
    objc::register_class_method(g_cls_nsmutable_dict, "dictionaryWithCapacity:", reinterpret_cast<objc::IMP>(&nsdict_cls_dict));
    objc::register_method(g_cls_nsmutable_dict, "setObject:forKey:", reinterpret_cast<objc::IMP>(&nsdict_setObjectForKey));
    g_cls_nsnumber = objc::register_class("NSNumber", nsobj, sizeof(CFNumberObj));
    objc::register_class_method(g_cls_nsnumber, "numberWithInt:", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL, int v) -> void* {
        auto* n = static_cast<CFNumberObj*>(objc::alloc_object(c ? c : g_cls_nsnumber, sizeof(CFNumberObj)));
        n->i64 = v; n->f64 = static_cast<double>(v); n->is_float = false; return n;
    }));
    objc::register_class_method(g_cls_nsnumber, "numberWithUnsignedInt:", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL, uint32_t v) -> void* {
        auto* n = static_cast<CFNumberObj*>(objc::alloc_object(c ? c : g_cls_nsnumber, sizeof(CFNumberObj)));
        n->i64 = static_cast<int64_t>(v); n->f64 = static_cast<double>(v); n->is_float = false; return n;
    }));
    objc::register_class_method(g_cls_nsnumber, "numberWithInteger:", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL, int64_t v) -> void* {
        auto* n = static_cast<CFNumberObj*>(objc::alloc_object(c ? c : g_cls_nsnumber, sizeof(CFNumberObj)));
        n->i64 = v; n->f64 = static_cast<double>(v); n->is_float = false; return n;
    }));
    objc::register_method(g_cls_nsnumber, "intValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> int { return n ? static_cast<int>(n->i64) : 0; }));
    objc::register_method(g_cls_nsnumber, "unsignedIntValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> uint32_t { return n ? static_cast<uint32_t>(n->i64) : 0; }));
    objc::register_method(g_cls_nsnumber, "integerValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> int64_t { return n ? n->i64 : 0; }));
    objc::register_method(g_cls_nsnumber, "unsignedIntegerValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> uint64_t { return n ? static_cast<uint64_t>(n->i64) : 0; }));
    objc::register_method(g_cls_nsnumber, "doubleValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> double { return n ? n->f64 : 0.0; }));
    objc::register_method(g_cls_nsnumber, "floatValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> float { return n ? static_cast<float>(n->f64) : 0.0f; }));
    objc::register_method(g_cls_nsnumber, "boolValue", reinterpret_cast<objc::IMP>(+[](CFNumberObj* n, objc::SEL) -> bool {
        return n && (n->is_float ? n->f64 != 0.0 : n->i64 != 0);
    }));
    g_cls_cfboolean = objc::register_class("__NSCFBoolean", g_cls_nsnumber, sizeof(CFNumberObj));
    for (int b = 0; b < 2; ++b) {
        auto* obj = new (g_cf_boolean_storage[b] + kStaticObjPrefix) CFNumberObj{};
        obj->isa = g_cls_cfboolean;
        obj->i64 = b;
        obj->f64 = b;
        (b ? g_cf_boolean_true_ptr : g_cf_boolean_false_ptr) = obj;
    }
    g_cls_nsurl = objc::register_class("NSURL", nsobj, sizeof(CFStringObj));
    objc::register_class_method(g_cls_nsurl, "fileURLWithPath:", reinterpret_cast<objc::IMP>(&nsurl_fileURLWithPath));
    objc::register_method(g_cls_nsurl, "path", reinterpret_cast<objc::IMP>(&nsurl_path));

    g_cls_nserror = objc::register_class("NSError", nsobj);
    g_cls_nsprocessinfo = objc::register_class("NSProcessInfo", nsobj);
    objc::register_class_method(g_cls_nsprocessinfo, "processInfo", reinterpret_cast<objc::IMP>(&nspi_processInfo));
    objc::register_method(g_cls_nsprocessinfo, "physicalMemory", reinterpret_cast<objc::IMP>(&nspi_physicalMemory));
    objc::register_method(g_cls_nsprocessinfo, "processorCount", reinterpret_cast<objc::IMP>(&nspi_processorCount));
    objc::register_method(g_cls_nsprocessinfo, "activeProcessorCount", reinterpret_cast<objc::IMP>(&nspi_processorCount));
    objc::register_method(g_cls_nsprocessinfo, "operatingSystemVersion", reinterpret_cast<objc::IMP>(&nspi_operatingSystemVersion));
    objc::register_method(g_cls_nsprocessinfo, "operatingSystemVersionString", reinterpret_cast<objc::IMP>(&nspi_operatingSystemVersionString));

    g_cls_nsfilemanager = objc::register_class("NSFileManager", nsobj);
    objc::register_class_method(g_cls_nsfilemanager, "defaultManager", reinterpret_cast<objc::IMP>(&nsfm_defaultManager));

    g_cls_nsnotification_center = objc::register_class("NSNotificationCenter", nsobj);
    objc::register_class_method(g_cls_nsnotification_center, "defaultCenter", reinterpret_cast<objc::IMP>(&nsnc_defaultCenter));
    objc::register_method(g_cls_nsnotification_center, "addObserver:selector:name:object:", reinterpret_cast<objc::IMP>(&nsnc_addObserver));
    objc::register_method(g_cls_nsnotification_center, "addObserverForName:object:queue:usingBlock:", reinterpret_cast<objc::IMP>(&nsnc_addObserverForName));
    objc::register_method(g_cls_nsnotification_center, "removeObserver:", reinterpret_cast<objc::IMP>(&nsnc_removeObserver));
    objc::register_method(g_cls_nsnotification_center, "removeObserver:name:object:", reinterpret_cast<objc::IMP>(&nsnc_removeObserver));

    g_cls_nsapp = objc::register_class("NSApplication", nsobj);
    objc::register_class_method(g_cls_nsapp, "sharedApplication", reinterpret_cast<objc::IMP>(&nsapp_sharedApplication));
    objc::register_method(g_cls_nsapp, "setDelegate:", reinterpret_cast<objc::IMP>(&nsapp_setDelegate));
    objc::register_method(g_cls_nsapp, "delegate", reinterpret_cast<objc::IMP>(&nsapp_delegate));
    objc::register_method(g_cls_nsapp, "setActivationPolicy:", reinterpret_cast<objc::IMP>(&nsapp_setActivationPolicy));
    objc::register_method(g_cls_nsapp, "activateIgnoringOtherApps:", reinterpret_cast<objc::IMP>(&nsapp_activateIgnoringOtherApps));
    objc::register_method(g_cls_nsapp, "finishLaunching", reinterpret_cast<objc::IMP>(&nsapp_finishLaunching));
    objc::register_method(g_cls_nsapp, "run", reinterpret_cast<objc::IMP>(&nsapp_run));
    objc::register_method(g_cls_nsapp, "terminate:", reinterpret_cast<objc::IMP>(&nsapp_terminate));
    objc::register_method(g_cls_nsapp, "stop:", reinterpret_cast<objc::IMP>(&nsapp_terminate));
    objc::register_method(g_cls_nsapp, "nextEventMatchingMask:untilDate:inMode:dequeue:", reinterpret_cast<objc::IMP>(&nsapp_nextEventMatchingMask));
    {
        static uint64_t s_pres_opts = 0;
        static objc::ObjcObject* s_main_win = nullptr;
        objc::register_method(g_cls_nsapp, "presentationOptions", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> uint64_t { return s_pres_opts; }));
        objc::register_method(g_cls_nsapp, "setPresentationOptions:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, uint64_t opts) { s_pres_opts = opts; }));
        objc::register_method(g_cls_nsapp, "mainWindow", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* { return s_main_win; }));
        objc::register_method(g_cls_nsapp, "keyWindow", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* { return s_main_win; }));
        objc::register_method(g_cls_nsapp, "setMainMenu:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
        objc::register_method(g_cls_nsapp, "sendEvent:", reinterpret_cast<objc::IMP>(&nsapp_sendEvent));
    }
    g_shared_app = objc::alloc_object(g_cls_nsapp, sizeof(objc::ObjcObject));

    g_cls_nsscreen = objc::register_class("NSScreen", nsobj);
    objc::register_class_method(g_cls_nsscreen, "mainScreen", reinterpret_cast<objc::IMP>(&nsscreen_mainScreen));
    objc::register_class_method(g_cls_nsscreen, "screens", reinterpret_cast<objc::IMP>(&nsscreen_screens));
    objc::register_method(g_cls_nsscreen, "frame", reinterpret_cast<objc::IMP>(&nsscreen_frame));
    objc::register_method(g_cls_nsscreen, "visibleFrame", reinterpret_cast<objc::IMP>(&nsscreen_frame));
    objc::register_method(g_cls_nsscreen, "backingScaleFactor", reinterpret_cast<objc::IMP>(&nsscreen_backingScaleFactor));
    objc::register_method(g_cls_nsscreen, "maximumFramesPerSecond", reinterpret_cast<objc::IMP>(&nsscreen_maximumFramesPerSecond));
    objc::register_method(g_cls_nsscreen, "maximumExtendedDynamicRangeColorComponentValue",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> double { return 1.0; }));
    objc::register_method(g_cls_nsscreen, "maximumPotentialExtendedDynamicRangeColorComponentValue",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> double { return 1.0; }));
    objc::register_method(g_cls_nsscreen, "minimumRefreshInterval",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> double { return 1.0 / g_display.refresh_hz; }));
    objc::register_method(g_cls_nsscreen, "maximumRefreshInterval",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> double { return 1.0 / g_display.refresh_hz; }));
    objc::register_method(g_cls_nsscreen, "deviceDescription",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
            static void* const s_desc = [] {
                auto* d = static_cast<CFDictObj*>(nsdict_cls_dict(g_cls_nsdict, nullptr));
                auto* num = static_cast<CFNumberObj*>(objc::alloc_object(g_cls_nsnumber, sizeof(CFNumberObj)));
                num->i64 = 1;
                num->f64 = 1.0;
                d->kv["NSScreenNumber"] = num;
                return d;
            }();
            return s_desc;
        }));

    struct AppKitState {
        struct WindowState {
            void* content_view = nullptr;
            void* delegate = nullptr;
            void* first_responder = nullptr;
            uint64_t style_mask = 0;
            bool visible = true;
        };
        struct ViewState {
            void* layer = nullptr;
            void* window = nullptr;
            bool wants_layer = true;
            NSRect frame_rect{0.0, 0.0, static_cast<double>(g_display.width), static_cast<double>(g_display.height)};
        };
        static std::mutex& mtx() { static std::mutex m; return m; }
        static std::unordered_map<void*, WindowState>& windows() { static std::unordered_map<void*, WindowState> w; return w; }
        static std::unordered_map<void*, ViewState>& views() { static std::unordered_map<void*, ViewState> v; return v; }
        static std::unordered_map<void*, void*>& controllers() { static std::unordered_map<void*, void*> c; return c; }
        static void*& main_window() { static void* mw = nullptr; return mw; }
    };

    // Keep NSWindow & NSView instance_size == sizeof(ObjcObject) so guest subclasses
    // (GameWindow / GameView) never collide with host fields at +8/+16/+24.
    g_cls_nswindow = objc::register_class("NSWindow", nsobj, sizeof(objc::ObjcObject));
    objc::register_method(g_cls_nswindow, "initWithContentRect:styleMask:backing:defer:",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, NSRect, uint64_t style, uint64_t, bool) -> void* {
            if (w) {
                std::lock_guard lock(AppKitState::mtx());
                AppKitState::windows()[w].style_mask = style;
                AppKitState::main_window() = w;
            }
            return w;
        }));
    objc::register_method(g_cls_nswindow, "initWithContentRect:styleMask:backing:defer:screen:",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, NSRect, uint64_t style, uint64_t, bool, void*) -> void* {
            if (w) {
                std::lock_guard lock(AppKitState::mtx());
                AppKitState::windows()[w].style_mask = style;
                AppKitState::main_window() = w;
            }
            return w;
        }));
    objc::register_method(g_cls_nswindow, "setTitle:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
    objc::register_method(g_cls_nswindow, "setDelegate:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, void* d) {
        if (!w) return;
        std::lock_guard lock(AppKitState::mtx());
        AppKitState::windows()[w].delegate = d;
    }));
    objc::register_method(g_cls_nswindow, "delegate", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) -> void* {
        if (!w) return nullptr;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::windows()[w].delegate;
    }));
    objc::register_method(g_cls_nswindow, "setContentView:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, void* v) {
        if (!w) return;
        std::lock_guard lock(AppKitState::mtx());
        AppKitState::windows()[w].content_view = v;
        if (v) AppKitState::views()[v].window = w;
        if (v) g_event_view.store(v, std::memory_order_release);
    }));
    objc::register_method(g_cls_nswindow, "contentView", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) -> void* {
        if (!w) return nullptr;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::windows()[w].content_view;
    }));
    objc::register_method(g_cls_nswindow, "frame", reinterpret_cast<objc::IMP>(&nsscreen_frame));
    objc::register_method(g_cls_nswindow, "contentLayoutRect", reinterpret_cast<objc::IMP>(&nsscreen_frame));
    objc::register_method(g_cls_nswindow, "convertRectToBacking:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSRect r) -> NSRect { return r; }));
    objc::register_method(g_cls_nswindow, "convertPointFromScreen:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSPoint pt) -> NSPoint { return pt; }));
    objc::register_method(g_cls_nswindow, "convertPointToScreen:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSPoint pt) -> NSPoint { return pt; }));
    objc::register_method(g_cls_nswindow, "backingScaleFactor", reinterpret_cast<objc::IMP>(&nsscreen_backingScaleFactor));
    objc::register_method(g_cls_nswindow, "screen", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* { return nsscreen_mainScreen(nullptr, nullptr); }));
    objc::register_method(g_cls_nswindow, "styleMask", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) -> uint64_t {
        if (!w) return 0;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::windows()[w].style_mask;
    }));
    objc::register_method(g_cls_nswindow, "setStyleMask:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, uint64_t s) {
        if (!w) return;
        std::lock_guard lock(AppKitState::mtx());
        AppKitState::windows()[w].style_mask = s;
    }));
    objc::register_method(g_cls_nswindow, "isKeyWindow", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) -> bool {
        return w && (w == g_key_window.load(std::memory_order_acquire) || w == g_key_window_pending.load(std::memory_order_acquire)) &&
               !g_window_occluded.load(std::memory_order_relaxed);
    }));
    objc::register_method(g_cls_nswindow, "isMainWindow", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> bool { return true; }));
    objc::register_method(g_cls_nswindow, "windowNumber", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> int64_t { return 1; }));
    // makeKeyAndOrderFront: makes the window key; the didBecomeKey/occlusion callbacks follow from the run loop.
    objc::register_method(g_cls_nswindow, "makeKeyAndOrderFront:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, void*) {
        if (!w) return;
        AppKitState::main_window() = w;
        g_key_window_pending.store(w, std::memory_order_release);
        wake_main_run_loop();
        CYP_LOGI(kTag, "NSWindow makeKeyAndOrderFront: window=%p (becomes key on next run loop tick)", w);
    }));
    // NSWindowOcclusionStateVisible = 1 << 1.
    objc::register_method(g_cls_nswindow, "occlusionState", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> uint64_t {
        return g_window_occluded.load(std::memory_order_relaxed) ? 0 : 2;
    }));
    objc::register_method(g_cls_nswindow, "makeMainWindow", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) { if (w) AppKitState::main_window() = w; }));
    objc::register_method(g_cls_nswindow, "orderFront:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
    objc::register_method(g_cls_nswindow, "close", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) {}));
    objc::register_method(g_cls_nswindow, "setIsVisible:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, bool v) {
        if (!w) return;
        std::lock_guard lock(AppKitState::mtx());
        AppKitState::windows()[w].visible = v;
    }));
    objc::register_method(g_cls_nswindow, "isVisible", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) -> bool {
        if (!w) return true;
        std::lock_guard lock(AppKitState::mtx());
        return AppKitState::windows()[w].visible;
    }));
    objc::register_method(g_cls_nswindow, "makeFirstResponder:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, void* r) -> bool {
        if (w) { std::lock_guard lock(AppKitState::mtx()); AppKitState::windows()[w].first_responder = r; }
        g_first_responder.store(r, std::memory_order_release);
        return true;
    }));
    objc::register_method(g_cls_nswindow, "firstResponder", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL) -> void* {
        if (!w) return nullptr;
        std::lock_guard lock(AppKitState::mtx());
        auto& ws = AppKitState::windows()[w];
        return ws.first_responder ? ws.first_responder : ws.content_view;
    }));
    objc::register_method(g_cls_nswindow, "setAcceptsMouseMovedEvents:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, bool) {}));
    objc::register_method(g_cls_nswindow, "setCollectionBehavior:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, uint64_t) {}));
    // NSNotification (delegate callbacks receive one; -object is the window).
    g_cls_notification = objc::register_class("NSNotification", nsobj, sizeof(NSNotificationObj));
    objc::register_method(g_cls_notification, "name", reinterpret_cast<objc::IMP>(+[](NSNotificationObj* n, objc::SEL) -> void* { return n ? n->name : nullptr; }));
    objc::register_method(g_cls_notification, "object", reinterpret_cast<objc::IMP>(+[](NSNotificationObj* n, objc::SEL) -> void* { return n ? n->object : nullptr; }));
    objc::register_method(g_cls_notification, "userInfo", reinterpret_cast<objc::IMP>(+[](NSNotificationObj* n, objc::SEL) -> void* { return n ? n->user_info : nullptr; }));
    objc::register_method(g_cls_nsnotification_center, "postNotification:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSNotificationObj* n) {
        post_notification(n);
    }));
    objc::register_method(g_cls_nsnotification_center, "postNotificationName:object:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void* name, void* obj) {
        post_notification(make_notification(name, obj, nullptr));
    }));
    objc::register_method(g_cls_nsnotification_center, "postNotificationName:object:userInfo:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void* name, void* obj, void* info) {
        post_notification(make_notification(name, obj, info));
    }));

    // -[NSWindow toggleFullScreen:]. CP2077's -[GameWindow toggleWindowFullscreen:] (0x10458dc50) calls it
    // when m_isFullscreenMode differs from the wanted state, then pumps the run loop for up to 5 s until
    // its delegate's windowDidEnter/ExitFullScreen: handler updates m_isFullscreenMode. A no-op here cost a
    // 5 s stall per switch (the intro ran at 0.2 fps). The Android surface is always fullscreen, so the
    // transition completes at once: flip NSWindowStyleMaskFullScreen and send will/did to the delegate.
    objc::register_method(g_cls_nswindow, "toggleFullScreen:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject* w, objc::SEL, void*) {
        if (!w) return;
        constexpr uint64_t kStyleFullScreen = 1ULL << 14;
        void* delegate = nullptr;
        bool entering = false;
        {
            std::lock_guard lock(AppKitState::mtx());
            auto& ws = AppKitState::windows()[w];
            delegate = ws.delegate;
            entering = (ws.style_mask & kStyleFullScreen) == 0;
        }
        auto notify = [&](const char* sel, const char* note_name) {
            if (!object_responds(delegate, sel)) return false;
            auto* n = make_notification(make_nsstring(note_name), w, nullptr);
            objc::cyp_objc_msgSend(delegate, objc::register_selector(sel), n);
            return true;
        };
        const bool will = notify(entering ? "windowWillEnterFullScreen:" : "windowWillExitFullScreen:",
                                 entering ? "NSWindowWillEnterFullScreenNotification" : "NSWindowWillExitFullScreenNotification");
        {
            std::lock_guard lock(AppKitState::mtx());
            auto& ws = AppKitState::windows()[w];
            ws.style_mask = entering ? (ws.style_mask | kStyleFullScreen) : (ws.style_mask & ~kStyleFullScreen);
        }
        const bool did = notify(entering ? "windowDidEnterFullScreen:" : "windowDidExitFullScreen:",
                                entering ? "NSWindowDidEnterFullScreenNotification" : "NSWindowDidExitFullScreenNotification");
        static std::atomic<uint32_t> s_logs{0};
        if (s_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            CYP_LOGI(kTag, "NSWindow toggleFullScreen: %s fullscreen (delegate=%p will=%d did=%d)",
                     entering ? "entering" : "leaving", delegate, will ? 1 : 0, did ? 1 : 0);
        }
    }));
    objc::register_method(g_cls_nswindow, "setContentAspectRatio:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSPoint) {}));
    objc::register_method(g_cls_nswindow, "setMinSize:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSPoint) {}));
    objc::register_method(g_cls_nswindow, "setContentSize:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSPoint) {}));
    objc::register_method(g_cls_nswindow, "setFrameOrigin:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, NSPoint) {}));
    objc::register_method(g_cls_nswindow, "invalidateCursorRectsForView:", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*) {}));
