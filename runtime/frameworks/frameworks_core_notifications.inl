// frameworks_core.cpp, part: NSNotification / AppKit input events / key-window state.
// Included verbatim by frameworks_core.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- NSNotification / NSNotificationCenter posting ---
struct NSNotificationObj : objc::ObjcObject {
    void* name;
    void* object;
    void* user_info;
};
objc::ObjcClass* g_cls_notification = nullptr;

bool object_responds(void* obj, const char* sel) {
    if (!obj) return false;
    for (auto* c = static_cast<objc::ObjcObject*>(obj)->isa; c; c = c->superclass) {
        if (c->methods.count(sel)) return true;
    }
    return false;
}

NSNotificationObj* make_notification(void* name, void* object, void* user_info) {
    auto* n = static_cast<NSNotificationObj*>(objc::alloc_object(g_cls_notification, sizeof(NSNotificationObj)));
    n->name = name;
    n->object = object;
    n->user_info = user_info;
    return n;
}

// --- AppKit mouse / keyboard events (touch scheme, docs/touch_controls.md) ---
// The game pumps events itself (0x104eb974c): [NSApp nextEventMatchingMask:~0 untilDate:distantPast ...] until nil,
// [NSApp sendEvent:] for each. Its GameView (first responder, content view of the GameWindow) implements the
// handlers and reads only these NSEvent fields (disassembly, 2026-12-03): mouse* / *MouseDragged: locationInWindow,
// deltaX, deltaY; scrollWheel: scrollingDeltaX / Y; keyDown: / keyUp: keyCode, modifierFlags; flagsChanged: type
// (== 12), keyCode, modifierFlags (Shift 1<<17 = keys 56 / 60, Control 1<<18 = 59 / 62, Option 1<<19 = 58 / 61,
// Command 1<<20 = 55, Caps Lock 1<<16 = 57). Coordinates are view points with the origin bottom-left; the view and
// the window cover the screen the game sees (g_display), and screen = window coordinates.
enum NSEventType : uint64_t {
    kEvLeftMouseDown = 1, kEvLeftMouseUp = 2, kEvRightMouseDown = 3, kEvRightMouseUp = 4, kEvMouseMoved = 5,
    kEvLeftMouseDragged = 6, kEvRightMouseDragged = 7, kEvKeyDown = 10, kEvKeyUp = 11, kEvFlagsChanged = 12,
    kEvScrollWheel = 22, kEvOtherMouseDown = 25, kEvOtherMouseUp = 26, kEvOtherMouseDragged = 27,
};

struct NSEventObj : objc::ObjcObject {
    uint64_t type;
    double x, y;      // locationInWindow
    double dx, dy;    // deltaX / deltaY
    double sdx, sdy;  // scrollingDeltaX / Y
    uint64_t flags;   // modifierFlags
    uint16_t key_code;
    int64_t button;   // buttonNumber
    double timestamp;
};

struct PendingInputEvent {
    uint64_t type = 0;
    double x = 0.0, y = 0.0, dx = 0.0, dy = 0.0, sdx = 0.0, sdy = 0.0;
    uint64_t flags = 0;
    uint16_t key_code = 0;
    int64_t button = 0;
};

objc::ObjcClass* g_cls_nsevent = nullptr;
std::atomic<void*> g_event_view{nullptr};       // -[NSWindow setContentView:]: mouse events go here
std::atomic<void*> g_first_responder{nullptr};  // -[NSWindow makeFirstResponder:]: key events go here
std::atomic<int> g_cursor_mode{kCursorUnknown};

std::mutex g_input_mtx;
std::vector<PendingInputEvent> g_input_queue;  // FIFO, popped from the front (short: coalesced, capped)
size_t g_input_head = 0;
double g_cursor_x = -1.0, g_cursor_y = -1.0;   // < 0: not placed yet (centre)
uint32_t g_mouse_buttons = 0;                  // bit MouseButton
uint64_t g_modifier_flags = 0;
constexpr size_t kInputQueueCap = 512;
std::atomic<uint64_t> g_input_pushed{0}, g_input_delivered{0}, g_input_dropped{0};

double view_w() { return static_cast<double>(g_display.width); }
double view_h() { return static_cast<double>(g_display.height); }

// Caller holds g_input_mtx.
void cursor_place_default_locked() {
    if (g_cursor_x < 0.0) {
        g_cursor_x = view_w() * 0.5;
        g_cursor_y = view_h() * 0.5;
    }
}

NSPoint current_mouse_location() {
    std::lock_guard lock(g_input_mtx);
    cursor_place_default_locked();
    return {g_cursor_x, g_cursor_y};
}

double event_timestamp() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Caller holds g_input_mtx. Consecutive moves / scrolls of one kind merge (AppKit coalesces mouse moves too).
void input_enqueue_locked(const PendingInputEvent& e, bool coalesce) {
    if (coalesce && g_input_queue.size() > g_input_head) {
        PendingInputEvent& last = g_input_queue.back();
        if (last.type == e.type) {
            last.dx += e.dx;
            last.dy += e.dy;
            last.sdx += e.sdx;
            last.sdy += e.sdy;
            last.x = e.x;
            last.y = e.y;
            last.flags = e.flags;
            return;
        }
    }
    if (g_input_queue.size() - g_input_head >= kInputQueueCap) {
        g_input_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (g_input_head > 0 && g_input_head == g_input_queue.size()) {
        g_input_queue.clear();
        g_input_head = 0;
    }
    g_input_queue.push_back(e);
    g_input_pushed.fetch_add(1, std::memory_order_relaxed);
}

uint64_t move_type_locked() {
    if (g_mouse_buttons & (1u << kMouseLeft)) return kEvLeftMouseDragged;
    if (g_mouse_buttons & (1u << kMouseRight)) return kEvRightMouseDragged;
    if (g_mouse_buttons & (1u << kMouseOther)) return kEvOtherMouseDragged;
    return kEvMouseMoved;
}

void enqueue_move_locked(double dx, double dy) {
    PendingInputEvent e;
    e.type = move_type_locked();
    e.x = g_cursor_x;
    e.y = g_cursor_y;
    e.dx = dx;
    e.dy = dy;
    e.flags = g_modifier_flags;
    e.button = (e.type == kEvRightMouseDragged) ? 1 : (e.type == kEvOtherMouseDragged ? 2 : 0);
    input_enqueue_locked(e, true);
}

// The modifier bit of a modifier key code, 0 for any other key.
uint64_t modifier_bit(uint16_t key) {
    switch (key) {
        case 56: case 60: return 1ull << 17;  // Shift (left / right)
        case 59: case 62: return 1ull << 18;  // Control
        case 58: case 61: return 1ull << 19;  // Option
        case 55: case 54: return 1ull << 20;  // Command
        case 57: return 1ull << 16;           // Caps Lock
        default: return 0;
    }
}

const char* event_selector(uint64_t type) {
    switch (type) {
        case kEvLeftMouseDown: return "mouseDown:";
        case kEvLeftMouseUp: return "mouseUp:";
        case kEvRightMouseDown: return "rightMouseDown:";
        case kEvRightMouseUp: return "rightMouseUp:";
        case kEvMouseMoved: return "mouseMoved:";
        case kEvLeftMouseDragged: return "mouseDragged:";
        case kEvRightMouseDragged: return "rightMouseDragged:";
        case kEvKeyDown: return "keyDown:";
        case kEvKeyUp: return "keyUp:";
        case kEvFlagsChanged: return "flagsChanged:";
        case kEvScrollWheel: return "scrollWheel:";
        case kEvOtherMouseDown: return "otherMouseDown:";
        case kEvOtherMouseUp: return "otherMouseUp:";
        case kEvOtherMouseDragged: return "otherMouseDragged:";
        default: return nullptr;
    }
}

// Next queued event as an NSEvent, nullptr when none matches `mask`. Objects come from a ring that is never freed:
// the game handles each event inside -sendEvent: and keeps none, so a slot is free again long before it comes round.
void* input_next_event(uint64_t mask, bool dequeue) {
    if (!g_cls_nsevent) return nullptr;
    PendingInputEvent e;
    {
        std::lock_guard lock(g_input_mtx);
        if (g_input_head >= g_input_queue.size()) return nullptr;
        e = g_input_queue[g_input_head];
        if (e.type < 64 && !(mask & (1ull << e.type))) return nullptr;
        if (dequeue) ++g_input_head;
    }
    constexpr size_t kRing = 128;
    static NSEventObj* s_ring[kRing] = {};
    static size_t s_next = 0;  // main thread only (the game's event pump)
    NSEventObj*& slot = s_ring[s_next++ % kRing];
    if (!slot) slot = static_cast<NSEventObj*>(objc::alloc_object(g_cls_nsevent, sizeof(NSEventObj)));
    slot->type = e.type;
    slot->x = e.x;
    slot->y = e.y;
    slot->dx = e.dx;
    slot->dy = e.dy;
    slot->sdx = e.sdx;
    slot->sdy = e.sdy;
    slot->flags = e.flags;
    slot->key_code = e.key_code;
    slot->button = e.button;
    slot->timestamp = event_timestamp();
    return slot;
}

// -[NSApplication sendEvent:]: what AppKit's window would do with it. Mouse events go to the content view (the
// GameView fills the window), key events and flagsChanged: to the first responder.
void nsapp_sendEvent(objc::ObjcObject*, objc::SEL, void* ev) {
    if (!ev || !g_cls_nsevent || static_cast<objc::ObjcObject*>(ev)->isa != g_cls_nsevent) return;
    auto* e = static_cast<NSEventObj*>(ev);
    const char* sel = event_selector(e->type);
    const bool key = e->type == kEvKeyDown || e->type == kEvKeyUp || e->type == kEvFlagsChanged;
    void* target = nullptr;
    if (key) target = g_first_responder.load(std::memory_order_acquire);
    if (!target || (sel && !object_responds(target, sel))) target = g_event_view.load(std::memory_order_acquire);
    if (!sel || !target || !object_responds(target, sel)) {
        static std::atomic<uint32_t> s_logs{0};
        if (s_logs.fetch_add(1, std::memory_order_relaxed) < 16) {
            CYP_LOGW(kTag, "AppKit sendEvent: type %llu (%s) dropped: no view that implements it (view=%p)",
                     static_cast<unsigned long long>(e->type), sel ? sel : "?", target);
        }
        return;
    }
    g_input_delivered.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<uint32_t> s_logs{0};
    if (s_logs.fetch_add(1, std::memory_order_relaxed) < 40) {
        CYP_LOGI(kTag, "AppKit event -> %p %s loc=(%.0f,%.0f) d=(%.1f,%.1f) scroll=(%.1f,%.1f) key=%u flags=0x%llx",
                 target, sel, e->x, e->y, e->dx, e->dy, e->sdx, e->sdy, e->key_code,
                 static_cast<unsigned long long>(e->flags));
    }
    objc::cyp_objc_msgSend(target, objc::register_selector(sel), ev);
}

// Deliver a notification to NSNotificationCenter observers whose name/object filter matches
// (empty name / nil object = any). Observers are called on the posting thread, outside the lock.
size_t post_notification(NSNotificationObj* n) {
    if (!n) return 0;
    const std::string name = extract_cfstring(n->name);
    std::vector<NotifEntry> hits;
    {
        std::lock_guard lock(g_notif_mtx);
        for (const NotifEntry& e : g_notif_entries) {
            if (!e.name.empty() && e.name != name) continue;
            if (e.object && e.object != n->object) continue;
            hits.push_back(e);
        }
    }
    for (const NotifEntry& e : hits) {
        if (e.observer && e.sel) {
            objc::cyp_objc_msgSend(e.observer, e.sel, n);
        } else if (e.block) {
            auto fn = *reinterpret_cast<void (**)(void*, void*)>(static_cast<uint8_t*>(e.block) + 0x10);
            if (fn) fn(e.block, n);
        }
    }
    return hits.size();
}

// --- Key-window state (AppKit focus) ---
// On macOS a window ordered front with makeKeyAndOrderFront: becomes the key window of the active app and
// AppKit then sends windowDidBecomeKey: to its delegate + posts NSWindowDidBecomeKeyNotification, and reports
// NSWindowOcclusionStateVisible via windowDidChangeOcclusionState:. CP2077 depends on these: GameWindowDelegate
// sets GameWindow.m_isActive, GameWindowController (observer of the notification) calls the engine's focus
// handler (0x103c4b1e4 -> 0x103e9dce4), which drives the Wwise "window focus" RTPC (1.0 focused, 0 when
// background-muted). Without them the game believed it was never focused and Wwise mixed silence.
// Delivered from the main run loop (as AppKit does from its event loop), not inside makeKeyAndOrderFront:.
std::atomic<void*> g_key_window_pending{nullptr};
std::atomic<void*> g_key_window{nullptr};
std::atomic<bool> g_window_occluded{false};
std::atomic<int> g_focus_change_pending{0};  // +1 become key / -1 resign key (Android resume / pause)

void send_window_event(void* w, const char* delegate_sel, const char* note_name) {
    void* delegate = objc::cyp_objc_msgSend(w, objc::register_selector("delegate"));
    NSNotificationObj* n = make_notification(make_nsstring(note_name), w, nullptr);
    const bool to_delegate = object_responds(delegate, delegate_sel);
    if (to_delegate) objc::cyp_objc_msgSend(delegate, objc::register_selector(delegate_sel), n);
    const size_t observers = post_notification(n);
    CYP_LOGI(kTag, "AppKit: %s window=%p delegate=%p (delegate %s, %zu observer(s))", note_name, w, delegate,
             to_delegate ? "notified" : "does not implement it", observers);
}

// Screen size change asked for while the game runs (request_display_resize: the in-game "widescreen" switch):
// (width << 32) | height, 0 = none. Delivered on the main run loop like the focus events: the screen the game sees
// (NSScreen / NSWindow / NSView frame, CGDisplay mode) takes the new size, then the game is told the way AppKit
// tells an app whose display mode or window size changed.
std::atomic<uint64_t> g_display_resize_pending{0};

void deliver_pending_window_events() {
    if (const uint64_t rs = g_display_resize_pending.exchange(0, std::memory_order_acq_rel)) {
        const uint32_t nw = static_cast<uint32_t>(rs >> 32), nh = static_cast<uint32_t>(rs);
        const uint32_t ow = g_display.width, oh = g_display.height;
        g_display.width = nw;
        g_display.height = nh;
        NSNotificationObj* n = make_notification(make_nsstring("NSApplicationDidChangeScreenParametersNotification"),
                                                 nullptr, nullptr);
        const size_t observers = post_notification(n);
        CYP_LOGI(kTag, "Display resized %ux%u -> %ux%u: NSApplicationDidChangeScreenParametersNotification to %zu "
                 "observer(s); the game has to set its drawable size itself", ow, oh, nw, nh, observers);
        if (void* w = g_key_window.load(std::memory_order_acquire)) {
            send_window_event(w, "windowDidResize:", "NSWindowDidResizeNotification");
            send_window_event(w, "windowDidChangeScreen:", "NSWindowDidChangeScreenNotification");
        }
    }
    if (void* w = g_key_window_pending.exchange(nullptr, std::memory_order_acq_rel)) {
        void* prev = g_key_window.exchange(w, std::memory_order_acq_rel);
        if (prev != w) {
            if (prev) send_window_event(prev, "windowDidResignKey:", "NSWindowDidResignKeyNotification");
            g_window_occluded.store(false, std::memory_order_relaxed);
            send_window_event(w, "windowDidChangeOcclusionState:", "NSWindowDidChangeOcclusionStateNotification");
            send_window_event(w, "windowDidBecomeKey:", "NSWindowDidBecomeKeyNotification");
        }
    }
    const int change = g_focus_change_pending.exchange(0, std::memory_order_acq_rel);
    void* w = g_key_window.load(std::memory_order_acquire);
    if (!change || !w) return;
    const bool active = change > 0;
    g_window_occluded.store(!active, std::memory_order_relaxed);
    if (active) {
        send_window_event(w, "windowDidChangeOcclusionState:", "NSWindowDidChangeOcclusionStateNotification");
        send_window_event(w, "windowDidBecomeKey:", "NSWindowDidBecomeKeyNotification");
    } else {
        send_window_event(w, "windowDidResignKey:", "NSWindowDidResignKeyNotification");
        send_window_event(w, "windowDidChangeOcclusionState:", "NSWindowDidChangeOcclusionStateNotification");
    }
}
