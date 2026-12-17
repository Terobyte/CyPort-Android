// frameworks_core.cpp, part: CF C API, NSString/NSData/NSArray/NS* IMPs, CoreGraphics, IOKit.
// Included verbatim by frameworks_core.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- CF C API ---
void* cf_string_create_cstr(void*, const char* cstr, uint32_t) {
    return make_nsstring(cstr ? cstr : "");
}
void* cf_string_create_bytes(void*, const uint8_t* bytes, long num_bytes, uint32_t, bool) {
    if (!bytes || num_bytes <= 0) return make_nsstring("");
    return make_nsstring(std::string(reinterpret_cast<const char*>(bytes), static_cast<size_t>(num_bytes)));
}
// UTF-8 copies of UTF-16 constant strings for CFStringGetCStringPtr / -UTF8String: made once per constant (constants
// are immortal), never freed.
const char* utf16_constant_as_utf8(const AppleCFConstantString* c) {
    static std::mutex s_mtx;
    static std::unordered_map<const void*, std::string> s_copies;
    std::lock_guard lock(s_mtx);
    auto it = s_copies.find(c);
    if (it == s_copies.end()) it = s_copies.emplace(c, cf_string_utf8(c)).first;
    return it->second.c_str();
}
const char* cf_string_get_cstr_ptr(void* s) {
    if (!s) return "";
    if (!cf_is_string(s)) {
        cf_log_once_per_class("CFStringGetCStringPtr / -UTF8String on a non-string (returns \"\")", s,
                              __builtin_return_address(0));
        return "";
    }
    auto* obj = static_cast<objc::ObjcObject*>(s);
    if (is_host_nsstring(obj)) return static_cast<CFStringObj*>(obj)->utf8.c_str();
    auto* cstr = static_cast<AppleCFConstantString*>(s);
    if (cstr->flags == kCFConstUtf16) return utf16_constant_as_utf8(cstr);
    return cstr->str ? cstr->str : "";
}
// CFString lengths are UTF-16 units (Apple); this was the UTF-8 byte count, so any non-ASCII string looked longer.
long cf_string_get_length(void* s) {
    return static_cast<long>(cf_string_utf16(s).size());
}
bool cf_string_get_cstr(void* s, char* buf, long buf_sz, uint32_t) {
    std::string str = extract_cfstring(s);
    if (!buf || buf_sz <= 0 || static_cast<long>(str.size() + 1) > buf_sz) return false;
    std::memcpy(buf, str.c_str(), str.size() + 1);
    return true;
}

// callbacks: NULL = the array does not own its values; anything else is kCFTypeArrayCallBacks here, and the array
// retains every value until it is released itself. Until 0.1.144 the values were never retained: the game builds
// its array of acceleration structure geometry descriptors this way and drops its own references, so the first
// -objectAtIndex: afterwards returned freed memory (crash in objc_msgSend, logs 165455 / 165642).
void* cf_array_create(void*, const void** vals, long count, void* callbacks) {
    auto* arr = static_cast<CFArrayObj*>(objc::alloc_object(g_cls_nsarray, sizeof(CFArrayObj)));
    new (&arr->items) std::vector<void*>();
    if (vals && count > 0) {
        arr->items.reserve(static_cast<size_t>(count));
        for (long i = 0; i < count; ++i) {
            arr->items.push_back(const_cast<void*>(vals[i]));
            if (callbacks) objc::retain_object(static_cast<objc::ObjcObject*>(const_cast<void*>(vals[i])));
        }
    }
    if (callbacks) {
        objc::set_object_dtor(arr, +[](objc::ObjcObject* o) {
            auto* a = static_cast<CFArrayObj*>(o);
            for (void* v : a->items) objc::release_object(static_cast<objc::ObjcObject*>(v));
            a->items.~vector();
        });
    }
    return arr;
}
long cf_array_get_count(void* arr_raw) {
    auto* arr = static_cast<CFArrayObj*>(arr_raw);
    return arr ? static_cast<long>(arr->items.size()) : 0;
}
const void* cf_array_get_value(void* arr_raw, long idx) {
    auto* arr = static_cast<CFArrayObj*>(arr_raw);
    if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->items.size()) return nullptr;
    return arr->items[static_cast<size_t>(idx)];
}

// Dictionary keys: cf_dictionary_key (string contents; numbers by value; other objects by identity, logged). Until
// the runtime audit of 2026-11-30 every key went through extract_cfstring, which read any non-string as a constant
// string (its +16 / +24 words as a char pointer and a length).
void* cf_dict_create(void*, const void** keys, const void** vals, long count, void*, void*) {
    auto* d = static_cast<CFDictObj*>(objc::alloc_object(g_cls_nsdict, sizeof(CFDictObj)));
    new (&d->kv) std::unordered_map<std::string, void*>();
    for (long i = 0; i < count; ++i) {
        if (keys && keys[i]) {
            d->kv[cf_dictionary_key(keys[i])] = vals ? const_cast<void*>(vals[i]) : nullptr;
        }
    }
    return d;
}
bool cf_dict_get_value_if_present(void* dict_raw, const void* key, const void** out_val) {
    auto* d = static_cast<CFDictObj*>(dict_raw);
    if (!d || !key) return false;
    auto it = d->kv.find(cf_dictionary_key(key));
    if (it == d->kv.end()) return false;
    if (out_val) *out_val = it->second;
    return true;
}

void cf_release(void* obj) {
    objc::release_object(static_cast<objc::ObjcObject*>(obj));
}

// --- NSString / NSData / NSArray / NSProcessInfo / NSApplication / NSScreen / NSWindow ObjC IMPs ---
void* nsstr_stringWithUTF8String(objc::ObjcClass*, objc::SEL, const char* s) {
    return make_nsstring(s ? s : "");
}
void* nsstr_stringWithCStringEncoding(objc::ObjcClass*, objc::SEL, const char* s, uint64_t /*enc*/) {
    return make_nsstring(s ? s : "");
}
void* nsstr_initWithUTF8String(objc::ObjcObject* self, objc::SEL, const char* s) {
    if (!self) return nullptr;
    auto* o = static_cast<CFStringObj*>(self);
    new (&o->utf8) std::string(s ? s : "");
    return o;
}
void* nsstr_initWithCStringEncoding(objc::ObjcObject* self, objc::SEL, const char* s, uint64_t /*enc*/) {
    return nsstr_initWithUTF8String(self, nullptr, s);
}
const char* nsstr_UTF8String(objc::ObjcObject* self, objc::SEL) {
    return cf_string_get_cstr_ptr(self);
}
bool nsstr_getFileSystemRepresentation(objc::ObjcObject* self, objc::SEL, char* buf, unsigned long max_len) {
    std::string s = extract_cfstring(self);
    if (!buf || max_len == 0 || s.size() + 1 > max_len) return false;
    std::memcpy(buf, s.c_str(), s.size() + 1);
    return true;
}
uint64_t nsstr_length(objc::ObjcObject* self, objc::SEL) {
    return extract_cfstring(self).size();
}
uint64_t nsstr_lengthOfBytesUsingEncoding(objc::ObjcObject* self, objc::SEL, uint64_t /*enc*/) {
    return extract_cfstring(self).size();
}
bool nsstr_isEqualToString(objc::ObjcObject* self, objc::SEL, void* other) {
    if (!other) return false;
    return extract_cfstring(self) == extract_cfstring(other);
}
bool nsstr_hasPrefix(objc::ObjcObject* self, objc::SEL, void* prefix) {
    std::string a = extract_cfstring(self);
    std::string p = extract_cfstring(prefix);
    return a.size() >= p.size() && a.compare(0, p.size(), p) == 0;
}
bool nsstr_hasSuffix(objc::ObjcObject* self, objc::SEL, void* suffix) {
    std::string a = extract_cfstring(self);
    std::string s = extract_cfstring(suffix);
    return a.size() >= s.size() && a.compare(a.size() - s.size(), s.size(), s) == 0;
}
void* nsstr_stringByAppendingString(objc::ObjcObject* self, objc::SEL, void* other) {
    return make_nsstring(extract_cfstring(self) + extract_cfstring(other));
}
void* nsstr_stringByAppendingPathComponent(objc::ObjcObject* self, objc::SEL, void* comp) {
    std::string a = extract_cfstring(self);
    std::string b = extract_cfstring(comp);
    if (!a.empty() && a.back() != '/' && !b.empty() && b.front() != '/') a += '/';
    return make_nsstring(a + b);
}
void* nsstr_stringByDeletingLastPathComponent(objc::ObjcObject* self, objc::SEL) {
    std::string a = extract_cfstring(self);
    while (a.size() > 1 && a.back() == '/') a.pop_back();
    auto pos = a.rfind('/');
    if (pos == std::string::npos) return make_nsstring("");
    if (pos == 0) return make_nsstring("/");
    return make_nsstring(a.substr(0, pos));
}
void* nsstr_lastPathComponent(objc::ObjcObject* self, objc::SEL) {
    std::string a = extract_cfstring(self);
    while (a.size() > 1 && a.back() == '/') a.pop_back();
    auto pos = a.rfind('/');
    if (pos == std::string::npos) return make_nsstring(a);
    return make_nsstring(a.substr(pos + 1));
}
void* nsstr_pathExtension(objc::ObjcObject* self, objc::SEL) {
    std::string a = extract_cfstring(self);
    auto slash = a.rfind('/');
    std::string base = (slash == std::string::npos) ? a : a.substr(slash + 1);
    auto dot = base.rfind('.');
    if (dot == std::string::npos || dot == 0) return make_nsstring("");
    return make_nsstring(base.substr(dot + 1));
}
void* nsstr_stringByDeletingPathExtension(objc::ObjcObject* self, objc::SEL) {
    std::string a = extract_cfstring(self);
    auto slash = a.rfind('/');
    auto dot = a.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return make_nsstring(a);
    return make_nsstring(a.substr(0, dot));
}

void* nsdata_dataWithBytes(objc::ObjcClass*, objc::SEL, const void* bytes, size_t len) {
    auto* d = static_cast<CFDataObj*>(objc::alloc_object(g_cls_nsdata, sizeof(CFDataObj)));
    new (&d->bytes) std::vector<uint8_t>();
    if (bytes && len > 0) {
        const auto* p = static_cast<const uint8_t*>(bytes);
        d->bytes.assign(p, p + len);
    }
    return d;
}
const void* nsdata_bytes(CFDataObj* self, objc::SEL) {
    return self && !self->bytes.empty() ? self->bytes.data() : nullptr;
}
size_t nsdata_length(CFDataObj* self, objc::SEL) {
    return self ? self->bytes.size() : 0;
}

void* nsarr_count(CFArrayObj* self, objc::SEL) {
    return reinterpret_cast<void*>(self ? self->items.size() : 0);
}
void* nsarr_objectAtIndex(CFArrayObj* self, objc::SEL, size_t idx) {
    return (self && idx < self->items.size()) ? self->items[idx] : nullptr;
}
void* nsarr_cls_array(objc::ObjcClass* cls, objc::SEL) {
    auto* arr = static_cast<CFArrayObj*>(objc::alloc_object(cls ? cls : g_cls_nsarray, sizeof(CFArrayObj)));
    new (&arr->items) std::vector<void*>();
    return arr;
}
void* nsarr_init(CFArrayObj* self, objc::SEL) {
    if (self) new (&self->items) std::vector<void*>();
    return self;
}
void nsarr_addObject(CFArrayObj* self, objc::SEL, void* obj) {
    if (self && obj) self->items.push_back(obj);
}
void nsarr_removeObject(CFArrayObj* self, objc::SEL, void* obj) {
    if (!self) return;
    auto& v = self->items;
    v.erase(std::remove(v.begin(), v.end(), obj), v.end());
}
void nsarr_removeAll(CFArrayObj* self, objc::SEL) {
    if (self) self->items.clear();
}

void* nsdict_cls_dict(objc::ObjcClass* cls, objc::SEL) {
    auto* d = static_cast<CFDictObj*>(objc::alloc_object(cls ? cls : g_cls_nsdict, sizeof(CFDictObj)));
    new (&d->kv) std::unordered_map<std::string, void*>();
    return d;
}
void* nsdict_init(CFDictObj* self, objc::SEL) {
    if (self) new (&self->kv) std::unordered_map<std::string, void*>();
    return self;
}
void* nsdict_objectForKey(CFDictObj* self, objc::SEL, void* key) {
    if (!self || !key) return nullptr;
    auto it = self->kv.find(cf_dictionary_key(key));
    return (it != self->kv.end()) ? it->second : nullptr;
}
void nsdict_setObjectForKey(CFDictObj* self, objc::SEL, void* val, void* key) {
    if (!self || !key) return;
    std::string k = cf_dictionary_key(key);
    if (val) self->kv[k] = val;
    else self->kv.erase(k);
}

void nsnc_addObserver(objc::ObjcObject*, objc::SEL, void* observer, objc::SEL sel, void* name, void* obj) {
    if (!observer || !sel) return;
    std::lock_guard lock(g_notif_mtx);
    g_notif_entries.push_back({observer, sel, nullptr, nullptr, name ? extract_cfstring(name) : "", obj});
}
void* nsnc_addObserverForName(objc::ObjcObject*, objc::SEL, void* name, void* obj, void*, void* block) {
    auto* tok = objc::alloc_object(objc::lookup_class("NSObject"), sizeof(objc::ObjcObject));
    std::lock_guard lock(g_notif_mtx);
    g_notif_entries.push_back({nullptr, nullptr, block, tok, name ? extract_cfstring(name) : "", obj});
    return tok;
}
void nsnc_removeObserver(objc::ObjcObject*, objc::SEL, void* obs) {
    if (!obs) return;
    std::lock_guard lock(g_notif_mtx);
    g_notif_entries.erase(
        std::remove_if(g_notif_entries.begin(), g_notif_entries.end(),
                       [obs](const NotifEntry& e) { return e.observer == obs || e.token == obs; }),
        g_notif_entries.end());
}

void* nstimer_scheduled(objc::ObjcClass* cls, objc::SEL, double ti, void* target, objc::SEL selector, void* user_info, bool repeats) {
    auto* t = static_cast<NSTimerObj*>(objc::alloc_object(cls, sizeof(NSTimerObj)));
    t->interval_sec = ti;
    t->target = target;
    t->selector = selector;
    t->user_info = user_info;
    t->repeats = repeats;
    t->valid = true;
    int64_t step = static_cast<int64_t>(ti * 1000.0);
    t->next_fire_ms = now_steady_ms() + (step > 0 ? step : 1);
    {
        std::lock_guard lock(g_timer_mtx);
        g_timers.push_back(t);
    }
    wake_main_run_loop();  // a timer due sooner than the current wait
    CYP_LOGI(kTag, "NSTimer scheduled: ti=%.4f target=%p sel=%s repeats=%d",
             ti, target, selector ? selector : "?", repeats ? 1 : 0);
    return t;
}

void* nspi_processInfo(objc::ObjcClass*, objc::SEL) {
    if (!g_process_info) g_process_info = objc::alloc_object(g_cls_nsprocessinfo, sizeof(objc::ObjcObject));
    return g_process_info;
}
extern "C" uint64_t darwin_reported_memory_override();  // darwin_sysctl_env.cpp: 0 = no override

uint64_t nspi_physicalMemory(objc::ObjcObject*, objc::SEL) {
    // The launcher's "memory the game sees" (same value as sysctl hw.memsize then). Otherwise 10 GiB as it has always
    // been on 12 GB phones, but never more than the device has: a 6 or 8 GB phone was told 10 GiB here while hw.memsize
    // said its real size.
    if (const uint64_t forced = darwin_reported_memory_override()) return forced;
    constexpr uint64_t kCap = 10ULL * 1024 * 1024 * 1024;
    const uint64_t ram = device::info().ram_bytes;
    return ram ? std::min(kCap, ram) : kCap;
}
// The CPU count the game is told everywhere (docs/runtime-audit.md D4c: the system's, or the launcher's experiment).
uint64_t nspi_processorCount(objc::ObjcObject*, objc::SEL) {
    return static_cast<uint64_t>(darwin_reported_cpu_count());
}
struct NSOperatingSystemVersion {
    int64_t majorVersion;
    int64_t minorVersion;
    int64_t patchVersion;
};
NSOperatingSystemVersion nspi_operatingSystemVersion(objc::ObjcObject*, objc::SEL) {
    return {15, 5, 0};
}
void* nspi_operatingSystemVersionString(objc::ObjcObject*, objc::SEL) {
    // The macOS version the game is told, with the phone's real Android release after it.
    static const std::string s_text = "Version 15.5 (CyPort-Android Android " +
                                      (device::info().android_release.empty() ? std::string("?")
                                                                              : device::info().android_release) + ")";
    return make_nsstring(s_text.c_str());
}

void* nsfm_defaultManager(objc::ObjcClass*, objc::SEL) {
    if (!g_file_manager) g_file_manager = objc::alloc_object(g_cls_nsfilemanager, sizeof(objc::ObjcObject));
    return g_file_manager;
}
void* nsnc_defaultCenter(objc::ObjcClass*, objc::SEL) {
    if (!g_notif_center) g_notif_center = objc::alloc_object(g_cls_nsnotification_center, sizeof(objc::ObjcObject));
    return g_notif_center;
}
void* nsapp_sharedApplication(objc::ObjcClass*, objc::SEL) {
    if (!g_shared_app) g_shared_app = objc::alloc_object(g_cls_nsapp, sizeof(objc::ObjcObject));
    return g_shared_app;
}
void nsapp_setDelegate(objc::ObjcObject*, objc::SEL, objc::ObjcObject* del) {
    g_app_delegate = del;
}
objc::ObjcObject* nsapp_delegate(objc::ObjcObject*, objc::SEL) {
    return g_app_delegate;
}
bool nsapp_setActivationPolicy(objc::ObjcObject*, objc::SEL, int64_t) { return true; }
void nsapp_activateIgnoringOtherApps(objc::ObjcObject*, objc::SEL, bool) {}
void nsapp_finishLaunching(objc::ObjcObject*, objc::SEL) {
    if (g_app_delegate) {
        // NSApplicationDelegate methods are optional: AppKit only sends the ones the delegate implements
        // (GameApplicationDelegate has no applicationWillFinishLaunching:, which logged as unimplemented).
        objc::SEL will_sel = objc::register_selector("applicationWillFinishLaunching:");
        const bool has_will = reinterpret_cast<bool (*)(void*, objc::SEL, objc::SEL)>(objc::cyp_objc_msgSend)(
            g_app_delegate, objc::register_selector("respondsToSelector:"), will_sel);
        if (has_will) objc::cyp_objc_msgSend(g_app_delegate, will_sel, g_shared_app);
        objc::SEL did_sel = objc::register_selector("applicationDidFinishLaunching:");
        CYP_LOGI(kTag, "Invoking [delegate applicationDidFinishLaunching:]");
        objc::cyp_objc_msgSend(g_app_delegate, did_sel, g_shared_app);
        CYP_LOGI(kTag, "Returned from [delegate applicationDidFinishLaunching:]");
    }
}
void nsapp_run(objc::ObjcObject* self, objc::SEL sel) {
    CYP_LOGI(kTag, "nsapp_run entered");
    nsapp_finishLaunching(self, sel);
    int64_t start_ms = now_steady_ms();
    uint64_t max_ms = g_run_loop_max_ms.load(std::memory_order_relaxed);
    CYP_LOGI(kTag, "nsapp_run loop start (should_quit=%d, max_ms=%llu)",
             g_should_quit.load() ? 1 : 0, static_cast<unsigned long long>(max_ms));
    darwin_dispatch_set_main_queue_waker(&wake_main_run_loop);
    int64_t stats_ms = start_ms;
    uint64_t ticks = 0;
    while (!g_should_quit.load(std::memory_order_relaxed)) {
        tick_run_loop_timers();
        ++ticks;
        const int64_t now = now_steady_ms();
        int64_t cap = kRunLoopMaxWaitMs;
        if (max_ms > 0) {
            const int64_t left = static_cast<int64_t>(max_ms) - (now - start_ms);
            if (left <= 0) break;
            cap = std::min(cap, left);
        }
        if (now - stats_ms >= 60000) {
            const uint64_t waits = g_run_loop_waits.exchange(0, std::memory_order_relaxed);
            const uint64_t wakes = g_run_loop_wakes.exchange(0, std::memory_order_relaxed);
            CYP_LOGI(kTag, "Main run loop %.0fs (Ch6): %llu ticks, %llu waits, %llu ended by a wake-up, rest by a "
                     "timer or the %lld ms cap", (now - stats_ms) / 1000.0, static_cast<unsigned long long>(ticks),
                     static_cast<unsigned long long>(waits), static_cast<unsigned long long>(wakes),
                     static_cast<long long>(kRunLoopMaxWaitMs));
            stats_ms = now;
            ticks = 0;
        }
        wait_main_run_loop(cap);
    }
    darwin_dispatch_set_main_queue_waker(nullptr);
    CYP_LOGI(kTag, "nsapp_run exited (should_quit=%d)", g_should_quit.load() ? 1 : 0);
}
void nsapp_terminate(objc::ObjcObject*, objc::SEL sel, void*) {
    CYP_LOGW(kTag, "nsapp_terminate called via selector %s", sel ? sel : "?");
    g_should_quit.store(true, std::memory_order_relaxed);
    wake_main_run_loop();
}
// The game calls this in a loop until nil (0x104eb974c) with untilDate = distantPast: never waits. The run loop
// sources are serviced once per pump, on the first call (no event handed out since the last nil).
void* nsapp_nextEventMatchingMask(objc::ObjcObject*, objc::SEL, uint64_t mask, void*, void*, bool dequeue) {
    static bool s_mid_pump = false;  // main thread only
    if (!s_mid_pump) tick_run_loop_timers();
    void* ev = input_next_event(mask, dequeue);
    s_mid_pump = ev != nullptr;
    return ev;
}

// The one screen, its +[NSScreen screens] array and its -deviceDescription are made once and live for ever, as AppKit
// keeps them while the screen set does not change. Until the runtime audit of 2026-11-30 -screens and
// -deviceDescription built new objects on every call that nobody released (+0 results, never autoreleased), and the
// main screen was created without a guard against two threads asking at once. Function-local statics: initialised
// once even when threads race.
void* nsscreen_mainScreen(objc::ObjcClass*, objc::SEL) {
    static objc::ObjcObject* const s_screen = objc::alloc_object(g_cls_nsscreen, sizeof(objc::ObjcObject));
    return s_screen;
}
void* nsscreen_screens(objc::ObjcClass*, objc::SEL) {
    static void* const s_screens = [] {
        const void* arr[1] = {nsscreen_mainScreen(nullptr, nullptr)};
        return cf_array_create(nullptr, arr, 1, nullptr);
    }();
    return s_screens;
}
NSRect nsscreen_frame(objc::ObjcObject*, objc::SEL) {
    return {0.0, 0.0, static_cast<double>(g_display.width), static_cast<double>(g_display.height)};
}
double nsscreen_backingScaleFactor(objc::ObjcObject*, objc::SEL) {
    return g_display.scale_factor;
}
int64_t nsscreen_maximumFramesPerSecond(objc::ObjcObject*, objc::SEL) {
    return static_cast<int64_t>(g_display.refresh_hz);
}

void* nsurl_fileURLWithPath(objc::ObjcClass*, objc::SEL, void* path) {
    return make_nsstring(extract_cfstring(path));
}
void* nsurl_path(objc::ObjcObject* self, objc::SEL) {
    return self;
}

void* nsbundle_bundlePath(objc::ObjcObject*, objc::SEL) {
    return make_nsstring(g_bundle_dir);
}

// --- CoreGraphics Display Shims ---
uint32_t cg_main_display_id() {
    return 1;
}
uint32_t cg_get_active_display_list(uint32_t max_displays, uint32_t* displays, uint32_t* count) {
    if (displays && max_displays >= 1) displays[0] = 1;
    if (count) *count = 1;
    return 0;
}
NSRect cg_display_bounds(uint32_t) {
    return {0.0, 0.0, static_cast<double>(g_display.width), static_cast<double>(g_display.height)};
}
size_t cg_display_pixels_wide(uint32_t) { return g_display.width; }
size_t cg_display_pixels_high(uint32_t) { return g_display.height; }
bool cg_display_is_builtin(uint32_t) { return true; }
bool cg_display_is_in_mirror_set(uint32_t) { return false; }
// Built-in display vendor / model: the GPU's Vulkan vendor and model code (device_info.cpp), as these always were for
// the Adreno 825 (0x5143 Qualcomm, 0x825). Vulkan is up before the game starts (pipeline warm-up), so 0 is not seen.
uint32_t cg_display_vendor(uint32_t) { return device::gpu_vendor_id() & 0xFFFFu; }
uint32_t cg_display_model(uint32_t) { return device::gpu_model_code(); }
uint32_t cg_display_serial(uint32_t) { return 1; }
void* cg_display_copy_mode(uint32_t) { return reinterpret_cast<void*>(1); }
void* cg_display_copy_all_modes(uint32_t, void*) {
    const void* modes[1] = {reinterpret_cast<void*>(1)};
    return cf_array_create(nullptr, modes, 1, nullptr);
}
size_t cg_mode_get_width(void*) { return g_display.width; }
size_t cg_mode_get_height(void*) { return g_display.height; }
double cg_mode_get_refresh(void*) { return g_display.refresh_hz; }
void cg_mode_release(void*) {}
// The GameView's ClipCursor / UnLockCursor: (0x10458ebcc) disassociate the mouse in gameplay (the mouse turns the
// camera, the cursor stays put) and associate it in menus. The touch scheme reads this to pick its layout.
int cg_associate_mouse(bool connected) {
    const int mode = connected ? kCursorFree : kCursorLocked;
    if (g_cursor_mode.exchange(mode, std::memory_order_acq_rel) != mode) {
        CYP_LOGI(kTag, "CGAssociateMouseAndMouseCursorPosition(%d): cursor %s", connected ? 1 : 0,
                 connected ? "free (menu)" : "locked (gameplay)");
    }
    return 0;
}
// Quartz global display coordinates: origin top-left. The game warps the cursor to the window centre when it locks it.
int cg_warp_mouse(NSPoint p) {
    std::lock_guard lock(g_input_mtx);
    g_cursor_x = std::clamp(p.x, 0.0, view_w());
    g_cursor_y = std::clamp(view_h() - p.y, 0.0, view_h());
    return 0;
}

// --- IOKit / NSLog / Globals ---
uint32_t g_io_main_port = 0;
void* g_cf_allocator_default = nullptr;
// kCFBooleanTrue / kCFBooleanFalse: real objects of class __NSCFBoolean (an NSNumber subclass, as on Apple: NSNumber
// methods, CFGetTypeID, CFNumberGetValue work on them). Each sits kStaticObjPrefix bytes into zeroed storage, where
// alloc_object's header would be: retain / release / autorelease find no header magic there and leave the object
// alone, so the booleans are immortal like Apple's. Until the runtime audit of 2026-11-30 kCFBooleanTrue pointed to a
// lone byte 1 (its "isa" was whatever followed it in memory) and kCFBooleanFalse was not exported.
constexpr size_t kStaticObjPrefix = 64;  // >= the 32-byte host object header
alignas(16) uint8_t g_cf_boolean_storage[2][kStaticObjPrefix + sizeof(CFNumberObj)] = {};
void* g_cf_boolean_true_ptr = nullptr;   // the values of the _kCFBooleanTrue / _kCFBooleanFalse globals
void* g_cf_boolean_false_ptr = nullptr;
AppleCFConstantString g_ns_default_runloop_mode = {nullptr, 0x7c8, "kCFRunLoopDefaultMode", 21};
AppleCFConstantString g_ns_common_modes = {nullptr, 0x7c8, "kCFRunLoopCommonModes", 21};
AppleCFConstantString g_ns_event_tracking_mode = {nullptr, 0x7c8, "NSEventTrackingRunLoopMode", 26};
AppleCFConstantString g_cocoa_err = {nullptr, 0x7c8, "NSCocoaErrorDomain", 18};
AppleCFConstantString g_posix_err = {nullptr, 0x7c8, "NSPOSIXErrorDomain", 18};
AppleCFConstantString g_osstatus_err = {nullptr, 0x7c8, "NSOSStatusErrorDomain", 21};
AppleCFConstantString g_mach_err = {nullptr, 0x7c8, "NSMachErrorDomain", 17};
AppleCFConstantString g_gc_ctrl_conn = {nullptr, 0x7c8, "GCControllerDidConnectNotification", 34};
AppleCFConstantString g_gc_ctrl_disc = {nullptr, 0x7c8, "GCControllerDidDisconnectNotification", 37};
alignas(16) uint8_t g_empty_nsarray_storage[64] = {};
void* g_empty_nsarray_ptr = g_empty_nsarray_storage;

void darwin_nslog(void* fmt, ...) {
    std::string s = extract_cfstring(fmt);
    CYP_LOGI(kTag, "[NSLog] %s", s.c_str());
}

void* foundation_temp_dir() { return make_nsstring(g_docs_dir + "/tmp/"); }
