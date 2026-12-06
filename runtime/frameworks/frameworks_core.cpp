#include "frameworks_core.hpp"

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../audio/audio_shim.hpp"
#include "../core/device_info.hpp"
#include "../core/logger.hpp"
#include "../darwin/thread_policy.hpp"
#include "../objc/objc_runtime.hpp"

extern "C" void* darwin_Block_copy(void* blk);
extern "C" void darwin_Block_release(void* blk);
extern "C" void darwin_dispatch_drain_main_queue();
extern "C" void darwin_dispatch_set_main_queue_waker(void (*waker)());

namespace cyport::frameworks {
namespace {

constexpr const char* kTag = "CYP_FW";

DisplayConfig g_display{};
std::string g_bundle_dir = "/Applications/Cyberpunk 2077/Cyberpunk2077.app";
std::string g_docs_dir = "/tmp";

struct NSRect {
    double x, y, w, h;
};
struct NSSize {
    double w, h;
};
struct NSPoint {
    double x, y;
};

// --- Minimal CoreFoundation / Foundation backing objects ---
struct CFStringObj : objc::ObjcObject {
    std::string utf8;
};

struct CFDataObj : objc::ObjcObject {
    std::vector<uint8_t> bytes;
};

struct CFArrayObj : objc::ObjcObject {
    std::vector<void*> items;
};

struct CFDictObj : objc::ObjcObject {
    std::unordered_map<std::string, void*> kv;
};

struct CFNumberObj : objc::ObjcObject {
    int64_t i64 = 0;
    double f64 = 0.0;
    bool is_float = false;
};

objc::ObjcClass* g_cls_nsstring = nullptr;
objc::ObjcClass* g_cls_nsdata = nullptr;
objc::ObjcClass* g_cls_nsmutable_data = nullptr;
objc::ObjcClass* g_cls_nsarray = nullptr;
objc::ObjcClass* g_cls_nsmutable_array = nullptr;
objc::ObjcClass* g_cls_nsdict = nullptr;
objc::ObjcClass* g_cls_nsmutable_dict = nullptr;
objc::ObjcClass* g_cls_nsnumber = nullptr;
objc::ObjcClass* g_cls_cfboolean = nullptr;           // __NSCFBoolean (kCFBooleanTrue / False)
objc::ObjcClass* g_cls_const_integer_number = nullptr;  // NSConstantIntegerNumber (the game's @123 literals)
objc::ObjcClass* g_cls_nsurl = nullptr;
objc::ObjcClass* g_cls_nserror = nullptr;
objc::ObjcClass* g_cls_nsprocessinfo = nullptr;
objc::ObjcClass* g_cls_nsfilemanager = nullptr;
objc::ObjcClass* g_cls_nsnotification_center = nullptr;
objc::ObjcClass* g_cls_nsapp = nullptr;
objc::ObjcClass* g_cls_nsscreen = nullptr;
objc::ObjcClass* g_cls_nswindow = nullptr;
objc::ObjcClass* g_cls_nsview = nullptr;
objc::ObjcClass* g_cls_nscursor = nullptr;
objc::ObjcClass* g_cls_nsworkspace = nullptr;
objc::ObjcClass* g_cls_cametallayer = nullptr;

objc::ObjcObject* g_shared_app = nullptr;
objc::ObjcObject* g_process_info = nullptr;
objc::ObjcObject* g_file_manager = nullptr;
objc::ObjcObject* g_notif_center = nullptr;
objc::ObjcObject* g_app_delegate = nullptr;
objc::ObjcObject* g_main_run_loop = nullptr;
std::atomic<bool> g_should_quit{false};
std::atomic<uint64_t> g_run_loop_max_ms{0};

struct NSTimerObj : objc::ObjcObject {
    double interval_sec = 0.0;
    void* target = nullptr;
    objc::SEL selector = nullptr;
    void* user_info = nullptr;
    bool repeats = false;
    bool valid = true;
    int64_t next_fire_ms = 0;
};

struct NotifEntry {
    void* observer = nullptr;
    objc::SEL sel = nullptr;
    void* block = nullptr;
    void* token = nullptr;
    std::string name;
    void* object = nullptr;
};

std::mutex g_timer_mtx;
std::vector<NSTimerObj*> g_timers;
std::mutex g_notif_mtx;
std::vector<NotifEntry> g_notif_entries;

int64_t now_steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void pump_virtual_gamepad();
void deliver_pending_window_events();

// One main run loop iteration: main-queue blocks, controller handlers, due NSTimers. AppKit drains an autorelease
// pool around every run loop iteration; what the callbacks autorelease dies here.
void tick_run_loop_timers() {
    objc::AutoreleasePoolScope pool;
    darwin_dispatch_drain_main_queue();
    pump_virtual_gamepad();
    deliver_pending_window_events();
    std::vector<NSTimerObj*> due;
    int64_t now = now_steady_ms();
    {
        std::lock_guard lock(g_timer_mtx);
        for (NSTimerObj* t : g_timers) {
            if (t && t->valid && now >= t->next_fire_ms) {
                due.push_back(t);
                if (t->repeats) {
                    int64_t step = static_cast<int64_t>(t->interval_sec * 1000.0);
                    t->next_fire_ms = now + (step > 0 ? step : 16);
                } else {
                    t->valid = false;
                }
            }
        }
    }
    for (NSTimerObj* t : due) {
        if (t->target && t->selector) {
            objc::cyp_objc_msgSend(t->target, t->selector, t);
        }
    }
}

// NSApp run sleeps until something for the main run loop arrives instead of polling every 4 ms (audit 5 Ch6,
// 0.1.192). Every source tick_run_loop_timers handles wakes it: main-queue dispatch_async (darwin_dispatch
// waker), virtual gamepad state, window / focus / resize events, a new NSTimer, quit. Due timers bound the wait;
// kRunLoopMaxWaitMs bounds it too, so a source that forgets to wake is late by at most that much, not lost.
constexpr int64_t kRunLoopMaxWaitMs = 50;
std::mutex g_wake_mtx;
std::condition_variable g_wake_cv;
bool g_wake_flag = false;
std::atomic<uint64_t> g_run_loop_waits{0}, g_run_loop_wakes{0};

void wake_main_run_loop() {
    {
        std::lock_guard lock(g_wake_mtx);
        g_wake_flag = true;
    }
    g_wake_cv.notify_one();
}

// Waits at most cap_ms, less if an NSTimer comes due sooner; returns at once if a wake-up came since the last wait.
void wait_main_run_loop(int64_t cap_ms) {
    int64_t wait_ms = cap_ms;
    {
        const int64_t now = now_steady_ms();
        std::lock_guard lock(g_timer_mtx);
        for (const NSTimerObj* t : g_timers) {
            if (t && t->valid) wait_ms = std::min(wait_ms, t->next_fire_ms - now);
        }
    }
    std::unique_lock lock(g_wake_mtx);
    if (wait_ms > 0 && !g_wake_flag) {
        g_run_loop_waits.fetch_add(1, std::memory_order_relaxed);
        if (g_wake_cv.wait_for(lock, std::chrono::milliseconds(wait_ms), [] { return g_wake_flag; })) {
            g_run_loop_wakes.fetch_add(1, std::memory_order_relaxed);
        }
    }
    g_wake_flag = false;
}

// CFConstantString layout emitted by Apple Clang
struct AppleCFConstantString {
    void* isa;
    uint64_t flags;
    const char* str;  // 8-bit: chars; UTF-16: const char16_t*
    uint64_t length;  // in chars / UTF-16 units
};
constexpr uint64_t kCFConst8Bit = 0x7c8;
constexpr uint64_t kCFConstUtf16 = 0x7d0;

// Pointer that can be an object at all: not a small integer or tagged value, 8-byte aligned (top byte ignored, as
// objc_msgSend does). Checked before an isa is read from something the game passed in.
bool plausible_object(const void* p) {
    const uintptr_t u = reinterpret_cast<uintptr_t>(p) & 0x00FFFFFFFFFFFFFFULL;
    return u >= 0x10000ULL && (u & 0x7ULL) == 0;
}

// Constant strings share the NSString isa with host CFStringObj: the game's __cfstring literals bind
// ___CFConstantStringClassReference to g_cls_nsstring, and frameworks_ext's make_cf_const (AppKit/CF
// constants such as NSWindowDidBecomeKeyNotification) uses the same class. They are told apart by the
// Apple layout's info word at +8: 0x7c8 (8-bit) / 0x7d0 (UTF-16). That value never starts a valid
// libc++ std::string (short mode would mean size 100 > 22; long mode has the low bit set).
bool is_host_nsstring(const objc::ObjcObject* obj) {
    if (obj->isa != g_cls_nsstring) return false;
    const uint64_t info = reinterpret_cast<const AppleCFConstantString*>(obj)->flags;
    return info != kCFConst8Bit && info != kCFConstUtf16;
}

std::string extract_cfstring(void* cfstr) { return cf_string_utf8(cfstr); }

CFStringObj* make_nsstring(const std::string& s) {
    auto* o = static_cast<CFStringObj*>(objc::alloc_object(g_cls_nsstring, sizeof(CFStringObj)));
    new (&o->utf8) std::string(s);
    return o;
}

// NSNotification / AppKit input events / key-window state: frameworks_core_notifications.inl
#include "frameworks_core_notifications.inl"

// CF C API, NSString/NSData/NSArray/NS* IMPs, CoreGraphics, IOKit: frameworks_core_cf.inl
#include "frameworks_core_cf.inl"

// virtual GameController, CF object helpers: frameworks_core_gamecontroller.inl
#include "frameworks_core_gamecontroller.inl"

// --- CoreFoundation object helpers (frameworks_core.hpp) ---------------------------------------------------------
std::u16string utf8_to_utf16(std::string_view s) {
    static constexpr uint32_t kMinOfLength[5] = {0, 0, 0x80, 0x800, 0x10000};  // overlong forms are invalid
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const auto lead = static_cast<uint8_t>(s[i]);
        uint32_t cp = lead;
        size_t n = 1;
        if (lead >= 0x80) {
            n = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4 : 0;
            bool ok = n != 0 && i + n <= s.size();
            if (ok) {
                cp = lead & (0x7F >> n);
                for (size_t k = 1; k < n && ok; ++k) {
                    const auto cont = static_cast<uint8_t>(s[i + k]);
                    ok = (cont & 0xC0) == 0x80;
                    cp = (cp << 6) | (cont & 0x3F);
                }
                ok = ok && cp >= kMinOfLength[n] && cp <= 0x10FFFF && (cp < 0xD800 || cp > 0xDFFF);
            }
            if (!ok) {  // one U+FFFD per bad byte, resynchronising on the next one
                out.push_back(u'�');
                ++i;
                continue;
            }
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
        } else {
            out.push_back(static_cast<char16_t>(cp));
        }
        i += n;
    }
    return out;
}

std::string utf16_to_utf8(const char16_t* u, size_t n) {
    std::string out;
    if (!u) return out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        uint32_t cp = u[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00);
            ++i;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        append_utf8(out, cp);
    }
    return out;
}

void cf_log_once_per_class(const char* what, const void* obj, const void* caller) {
    struct PairHash {
        size_t operator()(const std::pair<const void*, const void*>& p) const noexcept {
            return std::hash<const void*>{}(p.first) * 31 ^ std::hash<const void*>{}(p.second);
        }
    };
    static std::mutex s_mtx;
    static std::unordered_set<std::pair<const void*, const void*>, PairHash> s_seen;
    const bool is_obj = obj && plausible_object(obj);
    const objc::ObjcClass* cls = is_obj ? objc::object_class(obj) : nullptr;
    // nil and non-object pointers each share one key per message
    const void* key = !obj ? nullptr : is_obj ? static_cast<const void*>(cls) : reinterpret_cast<const void*>(1);
    {
        std::lock_guard lock(s_mtx);
        if (s_seen.size() >= 1024 || !s_seen.insert({what, key}).second) return;
    }
    const char* cls_name = !obj ? "<nil>" : !is_obj ? "<not an object>" : (cls && cls->name) ? cls->name : "<no class>";
    char thread[32] = "?";
    pthread_getname_np(pthread_self(), thread, sizeof(thread));
    if (const uint64_t vm = objc::game_vm_address(caller)) {
        CYP_LOGW(kTag, "%s: object %p of class %s, called from game vm 0x%llx, thread %d '%s' (logged once per class)",
                 what, obj, cls_name, static_cast<unsigned long long>(vm), static_cast<int>(gettid()), thread);
    } else {
        CYP_LOGW(kTag, "%s: object %p of class %s, called from %p, thread %d '%s' (logged once per class)", what, obj,
                 cls_name, caller, static_cast<int>(gettid()), thread);
    }
}

bool cf_is_string(const void* obj) {
    return obj && plausible_object(obj) && instance_of(obj, g_cls_nsstring);
}

std::string cf_string_utf8(const void* s) {
    if (!s) return {};
    if (!cf_is_string(s)) {
        cf_log_once_per_class("CFString / NSString contents of a non-string (read as \"\")", s,
                              __builtin_return_address(0));
        return {};
    }
    const auto* obj = static_cast<const objc::ObjcObject*>(s);
    if (is_host_nsstring(obj)) return static_cast<const CFStringObj*>(obj)->utf8;
    const auto* c = static_cast<const AppleCFConstantString*>(s);
    if (!c->str || c->length >= (1u << 24)) return {};
    if (c->flags == kCFConstUtf16) return utf16_to_utf8(reinterpret_cast<const char16_t*>(c->str), c->length);
    return std::string(c->str, c->length);
}

std::u16string cf_string_utf16(const void* s) {
    if (s && cf_is_string(s) && !is_host_nsstring(static_cast<const objc::ObjcObject*>(s))) {
        const auto* c = static_cast<const AppleCFConstantString*>(s);
        if (c->flags == kCFConstUtf16 && c->str && c->length < (1u << 24)) {
            return std::u16string(reinterpret_cast<const char16_t*>(c->str), c->length);
        }
    }
    return utf8_to_utf16(cf_string_utf8(s));
}

void* cf_make_string(const std::string& utf8) { return make_nsstring(utf8); }

std::string cf_dictionary_key(const void* key) {
    if (cf_is_string(key)) return cf_string_utf8(key);
    // NSNumber keys compare by value in Foundation (-isEqual:): @1 and @1.0 are the same key.
    char buf[40];
    CfNumberValue v;
    if (cf_number_value(key, &v)) {
        if (v.is_unsigned) {
            std::snprintf(buf, sizeof(buf), "\x02%llu", static_cast<unsigned long long>(v.i));
        } else if (!v.is_float) {
            std::snprintf(buf, sizeof(buf), "\x02%lld", static_cast<long long>(v.i));
        } else if (v.f == static_cast<double>(static_cast<long long>(v.f)) && std::abs(v.f) < 9.0e18) {
            std::snprintf(buf, sizeof(buf), "\x02%lld", static_cast<long long>(v.f));
        } else {
            std::snprintf(buf, sizeof(buf), "\x02%.17g", v.f);
        }
        return buf;
    }
    cf_log_once_per_class("Dictionary key that is neither a string nor a number (keyed by identity)", key,
                          __builtin_return_address(0));
    std::snprintf(buf, sizeof(buf), "\x01%p", key);
    return buf;
}

CfKind cf_kind_of(const void* obj) {
    if (!obj) return CfKind::kNull;
    if (!plausible_object(obj)) return CfKind::kOther;
    if (instance_of(obj, g_cls_nsstring)) return CfKind::kString;
    if (instance_of(obj, g_cls_cfboolean)) return CfKind::kBoolean;  // before NSNumber, its superclass
    if (instance_of(obj, g_cls_nsnumber) || instance_of(obj, g_cls_const_integer_number)) return CfKind::kNumber;
    if (instance_of(obj, g_cls_nsdata)) return CfKind::kData;
    if (instance_of(obj, g_cls_nsarray)) return CfKind::kArray;
    if (instance_of(obj, g_cls_nsdict)) return CfKind::kDictionary;
    return CfKind::kOther;
}

bool cf_number_value(const void* obj, CfNumberValue* out) {
    if (!obj || !out || !plausible_object(obj)) return false;
    if (instance_of(obj, g_cls_nsnumber)) {  // NSNumber and __NSCFBoolean
        const auto* n = static_cast<const CFNumberObj*>(obj);
        *out = CfNumberValue{n->i64, n->f64, n->is_float, false};
        return true;
    }
    if (instance_of(obj, g_cls_const_integer_number)) {
        // Clang's layout for an @123 literal (objc constant literals): {isa, @encode of the type, long long value}.
        struct ConstantIntegerNumber {
            void* isa;
            const char* encoding;
            long long value;
        };
        const auto* c = static_cast<const ConstantIntegerNumber*>(obj);
        const char e = c->encoding ? c->encoding[0] : 'q';
        const bool is_unsigned = e == 'C' || e == 'S' || e == 'I' || e == 'L' || e == 'Q';
        const double f = is_unsigned ? static_cast<double>(static_cast<uint64_t>(c->value))
                                     : static_cast<double>(c->value);
        *out = CfNumberValue{c->value, f, false, is_unsigned};
        return true;
    }
    return false;
}

void set_app_focused(bool focused) {
    g_focus_change_pending.store(focused ? 1 : -1, std::memory_order_release);
    wake_main_run_loop();
}

void request_display_resize(uint32_t width, uint32_t height) {
    if (width < 160 || height < 90) return;
    g_display_resize_pending.store((static_cast<uint64_t>(width) << 32) | height, std::memory_order_release);
    wake_main_run_loop();
}

void set_virtual_gamepad_state(const VirtualGamepadState& st) {
    {
        std::lock_guard lock(g_gp_mtx);
        g_gp_pending = st;
    }
    g_gp_seq.fetch_add(1, std::memory_order_release);
    wake_main_run_loop();
}

VirtualGamepadState current_virtual_gamepad_state() {
    std::lock_guard lock(g_gp_mtx);
    return g_gp_pending;
}

void push_mouse_move_relative(float dx, float dy) {
    // A zero move is allowed: the touch scheme sends one now and then so the game re-checks its cursor lock.
    if (!std::isfinite(dx) || !std::isfinite(dy)) return;
    {
        std::lock_guard lock(g_input_mtx);
        cursor_place_default_locked();
        // Locked (gameplay): the cursor stays where the game warped it, only the deltas count.
        if (g_cursor_mode.load(std::memory_order_relaxed) != kCursorLocked) {
            g_cursor_x = std::clamp(g_cursor_x + dx, 0.0, view_w());
            g_cursor_y = std::clamp(g_cursor_y - dy, 0.0, view_h());
        }
        enqueue_move_locked(dx, dy);
    }
    wake_main_run_loop();
}

void push_mouse_move_absolute(float nx, float ny) {
    if (!std::isfinite(nx) || !std::isfinite(ny)) return;
    {
        std::lock_guard lock(g_input_mtx);
        cursor_place_default_locked();
        const double x = std::clamp(static_cast<double>(nx), 0.0, 1.0) * view_w();
        const double y = (1.0 - std::clamp(static_cast<double>(ny), 0.0, 1.0)) * view_h();
        const double dx = x - g_cursor_x, dy = g_cursor_y - y;  // deltaY: + = down
        g_cursor_x = x;
        g_cursor_y = y;
        enqueue_move_locked(dx, dy);
    }
    wake_main_run_loop();
}

void push_mouse_button(int button, bool down) {
    if (button < kMouseLeft || button > kMouseOther) return;
    {
        std::lock_guard lock(g_input_mtx);
        cursor_place_default_locked();
        const uint32_t bit = 1u << button;
        if (((g_mouse_buttons & bit) != 0) == down) return;
        g_mouse_buttons = down ? (g_mouse_buttons | bit) : (g_mouse_buttons & ~bit);
        PendingInputEvent e;
        static constexpr uint64_t kDown[3] = {kEvLeftMouseDown, kEvRightMouseDown, kEvOtherMouseDown};
        static constexpr uint64_t kUp[3] = {kEvLeftMouseUp, kEvRightMouseUp, kEvOtherMouseUp};
        e.type = down ? kDown[button] : kUp[button];
        e.x = g_cursor_x;
        e.y = g_cursor_y;
        e.flags = g_modifier_flags;
        e.button = button;
        input_enqueue_locked(e, false);
    }
    wake_main_run_loop();
}

void push_mouse_scroll(float dx, float dy) {
    if (!std::isfinite(dx) || !std::isfinite(dy) || (dx == 0.0f && dy == 0.0f)) return;
    {
        std::lock_guard lock(g_input_mtx);
        cursor_place_default_locked();
        PendingInputEvent e;
        e.type = kEvScrollWheel;
        e.x = g_cursor_x;
        e.y = g_cursor_y;
        e.sdx = dx;
        e.sdy = dy;
        e.flags = g_modifier_flags;
        input_enqueue_locked(e, true);
    }
    wake_main_run_loop();
}

void push_key(uint16_t key, bool down) {
    {
        std::lock_guard lock(g_input_mtx);
        cursor_place_default_locked();
        PendingInputEvent e;
        e.x = g_cursor_x;
        e.y = g_cursor_y;
        e.key_code = key;
        if (const uint64_t bit = modifier_bit(key)) {
            const uint64_t flags = down ? (g_modifier_flags | bit) : (g_modifier_flags & ~bit);
            if (flags == g_modifier_flags) return;
            g_modifier_flags = flags;
            e.type = kEvFlagsChanged;
        } else {
            e.type = down ? kEvKeyDown : kEvKeyUp;
        }
        e.flags = g_modifier_flags;
        input_enqueue_locked(e, false);
    }
    wake_main_run_loop();
}

int cursor_mode() { return g_cursor_mode.load(std::memory_order_acquire); }

void set_display_config(const DisplayConfig& cfg) { g_display = cfg; }
DisplayConfig get_display_config() { return g_display; }
void set_app_paths(const std::string& bundle_dir, const std::string& docs_dir) {
    g_bundle_dir = bundle_dir;
    g_docs_dir = docs_dir;
}
void set_run_loop_max_ms(uint64_t max_ms) { g_run_loop_max_ms.store(max_ms, std::memory_order_relaxed); }
void request_app_quit() {
    g_should_quit.store(true, std::memory_order_relaxed);
    wake_main_run_loop();
}

void register_framework_shims(loader::SymbolResolver& resolver) {
    objc::ObjcClass* nsobj = objc::lookup_class("NSObject");

// registration: Foundation/AppKit/Screen/Window classes: frameworks_core_register_appkit.inl
#include "frameworks_core_register_appkit.inl"

// registration: NSView, AVAudio engine/env nodes: frameworks_core_register_views.inl
#include "frameworks_core_register_views.inl"

// registration: sources/formats, cursor, events, symbols: frameworks_core_register_misc.inl
#include "frameworks_core_register_misc.inl"

    // Also expose NSBundle mainBundle path helper if needed
    objc::ObjcClass* cls_bundle = objc::register_class("NSBundle", nsobj);
    objc::register_class_method(cls_bundle, "mainBundle", reinterpret_cast<objc::IMP>(+[]() -> void* {
        static objc::ObjcObject* b = objc::alloc_object(objc::lookup_class("NSBundle"), sizeof(objc::ObjcObject));
        return b;
    }));
    objc::register_method(cls_bundle, "bundlePath", reinterpret_cast<objc::IMP>(&nsbundle_bundlePath));
    objc::register_method(cls_bundle, "resourcePath", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
        return make_nsstring(g_bundle_dir + "/Contents/Resources");
    }));
    objc::register_method(cls_bundle, "executablePath", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
        return make_nsstring(g_bundle_dir + "/Contents/MacOS/Cyberpunk2077");
    }));
    objc::register_method(cls_bundle, "bundleIdentifier", reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL) -> void* {
        return make_nsstring("com.cdprojektred.Cyberpunk2077");
    }));
    reg_cls("NSBundle");
}

}  // namespace cyport::frameworks
