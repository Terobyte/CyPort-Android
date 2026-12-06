// frameworks_core.cpp, part: virtual GameController, CF object helpers.
// Included verbatim by frameworks_core.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- GameController.framework: one virtual controller fed by the Android on-screen pad ---
// CP2077 never polls -value. -[GameApplicationDelegate setupController:] (0x100030c5c) installs
// -setValueChangedHandler: blocks on every extendedGamepad element (buttons/dpad/triggers/sticks) and
// forwards (value, pressed) / (x, y) to its InputPatternManager. Controllers come from
// +[GCController controllers] at startup (0x100032114) plus GCControllerDidConnectNotification;
// -productCategory is compared against _GCProductCategoryDualSense/DualShock4/XboxOne for glyphs.
// On macOS the handlers run on the controller's handlerQueue (main queue): here they fire from the
// main run loop pump (tick_run_loop_timers), never from the Android UI thread.
enum GcSlot : int {
    kSlotA, kSlotB, kSlotX, kSlotY, kSlotLB, kSlotRB, kSlotL3, kSlotR3, kSlotMenu, kSlotOptions, kSlotHome,
    kSlotLT, kSlotRT,
    kSlotPadBase,  // 3 pads (dpad, left stick, right stick) x {up, down, left, right, xAxis, yAxis}
    kSlotCount = kSlotPadBase + 3 * 6,
};
enum GcKind : int { kGcButton = 1, kGcAxis, kGcPad };

struct GCElementObj : objc::ObjcObject {
    int kind;
    int slot;                // button/axis: value slot; pad: pad index 0..2
    void* value_handler;     // Block_copy'd, atomically swapped
    void* pressed_handler;
    GCElementObj* parts[6];  // pad only: up, down, left, right, xAxis, yAxis
    const char* name;
    void* gamepad;
};
struct GCGamepadObj : objc::ObjcObject {
    GCElementObj* buttons[kSlotPadBase];  // indexed by GcSlot (A..RT)
    GCElementObj* pads[3];                // dpad, leftThumbstick, rightThumbstick
    void* value_handler;
    void* controller;
};
struct GCControllerObj : objc::ObjcObject {
    GCGamepadObj* gamepad;
    int64_t player_index;
    void* handler_queue;
};

std::mutex g_gp_mtx;
VirtualGamepadState g_gp_pending;
std::atomic<uint32_t> g_gp_seq{0};
uint32_t g_gp_seen_seq = 0;
std::atomic<float> g_gp_values[kSlotCount];  // state last delivered to the game (what -value reports)
GCControllerObj* g_vctrl = nullptr;

constexpr float kAnalogPressedThreshold = 0.25f;

float gp_slot_value(int slot) {
    return (slot >= 0 && slot < kSlotCount) ? g_gp_values[slot].load(std::memory_order_relaxed) : 0.0f;
}

void gp_compute(const VirtualGamepadState& s, float out[kSlotCount]) {
    auto bit = [&](uint32_t b) { return ((s.buttons >> b) & 1u) ? 1.0f : 0.0f; };
    auto c1 = [](float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); };
    auto c01 = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
    static constexpr uint32_t kMap[] = {kVgpA, kVgpB, kVgpX, kVgpY, kVgpLeftShoulder, kVgpRightShoulder,
                                        kVgpLeftThumbstickButton, kVgpRightThumbstickButton,
                                        kVgpMenu, kVgpOptions, kVgpHome};
    for (int i = 0; i < 11; ++i) out[i] = bit(kMap[i]);
    out[kSlotLT] = c01(s.lt);
    out[kSlotRT] = c01(s.rt);
    const float px[3] = {bit(kVgpDpadRight) - bit(kVgpDpadLeft), c1(s.lx), c1(s.rx)};
    const float py[3] = {bit(kVgpDpadUp) - bit(kVgpDpadDown), c1(s.ly), c1(s.ry)};
    for (int p = 0; p < 3; ++p) {
        float* o = out + kSlotPadBase + p * 6;
        o[0] = py[p] > 0.0f ? py[p] : 0.0f;
        o[1] = py[p] < 0.0f ? -py[p] : 0.0f;
        o[2] = px[p] < 0.0f ? -px[p] : 0.0f;
        o[3] = px[p] > 0.0f ? px[p] : 0.0f;
        o[4] = px[p];
        o[5] = py[p];
    }
}

void* gc_block_invoke(void* blk) {
    return blk ? *reinterpret_cast<void**>(static_cast<uint8_t*>(blk) + 0x10) : nullptr;
}

// Block signatures (Apple GameController headers):
//   GCControllerButtonValueChangedHandler   void (^)(GCControllerButtonInput*, float value, BOOL pressed)
//   GCControllerAxisValueChangedHandler     void (^)(GCControllerAxisInput*, float value)
//   GCControllerDirectionPadValueChangedHandler void (^)(GCControllerDirectionPad*, float x, float y)
//   GCExtendedGamepadValueChangedHandler    void (^)(GCExtendedGamepad*, GCControllerElement*)
using GcButtonFn = void (*)(void*, void*, float, bool);
using GcAxisFn = void (*)(void*, void*, float);
using GcPadFn = void (*)(void*, void*, float, float);
using GcGamepadFn = void (*)(void*, void*, void*);

void gc_set_handler(void** slot, void* block, const char* what, const char* elem) {
    void* copy = block ? darwin_Block_copy(block) : nullptr;
    void* old = __atomic_exchange_n(slot, copy, __ATOMIC_ACQ_REL);
    if (old) darwin_Block_release(old);
    CYP_LOGI(kTag, "GameController: %s %s on %s", what, block ? "set" : "cleared", elem ? elem : "?");
}

void gc_fire_gamepad(GCElementObj* e) {
    if (!g_vctrl || !g_vctrl->gamepad) return;
    void* blk = __atomic_load_n(&g_vctrl->gamepad->value_handler, __ATOMIC_ACQUIRE);
    if (auto fn = reinterpret_cast<GcGamepadFn>(gc_block_invoke(blk))) fn(blk, g_vctrl->gamepad, e);
}

void gc_fire_button(GCElementObj* e, float ov, float nv) {
    if (!e) return;
    const bool was = ov > kAnalogPressedThreshold, now = nv > kAnalogPressedThreshold;
    void* blk = __atomic_load_n(&e->value_handler, __ATOMIC_ACQUIRE);
    if (auto fn = reinterpret_cast<GcButtonFn>(gc_block_invoke(blk))) fn(blk, e, nv, now);
    if (was != now) {
        void* pblk = __atomic_load_n(&e->pressed_handler, __ATOMIC_ACQUIRE);
        if (auto fn = reinterpret_cast<GcButtonFn>(gc_block_invoke(pblk))) fn(pblk, e, nv, now);
    }
    gc_fire_gamepad(e);
}

void pump_virtual_gamepad() {
    if (!g_vctrl || !g_vctrl->gamepad) return;
    const uint32_t seq = g_gp_seq.load(std::memory_order_acquire);
    if (seq == g_gp_seen_seq) return;
    // The game's handlers index its 4 player slots with -playerIndex and abort() on anything else
    // (0x101903a4c: cmp x1,#4; b.hs abort). -assignControllerToPlayers sets it once the input system is up
    // (main-queue block from the 0x100030aa0 waiter). Until then the state stays pending, not dropped.
    const int64_t player = g_vctrl->player_index;
    if (player < 0 || player >= 4) {
        static std::atomic<bool> s_logged{false};
        if (!s_logged.exchange(true)) {
            CYP_LOGW(kTag, "Virtual gamepad: input held, game has not assigned a player index yet (playerIndex=%lld)",
                     static_cast<long long>(player));
        }
        return;
    }
    static thread_local bool s_in_pump = false;  // a handler that pumps the run loop must not recurse
    if (s_in_pump) return;
    s_in_pump = true;
    VirtualGamepadState st;
    {
        std::lock_guard lock(g_gp_mtx);
        st = g_gp_pending;
    }
    g_gp_seen_seq = seq;
    float nv[kSlotCount], ov[kSlotCount];
    gp_compute(st, nv);
    // Publish the whole snapshot first: a handler may read -value of other elements.
    for (int i = 0; i < kSlotCount; ++i) ov[i] = g_gp_values[i].exchange(nv[i], std::memory_order_relaxed);
    GCGamepadObj* gp = g_vctrl->gamepad;
    for (int s = 0; s < kSlotPadBase; ++s) {
        if (nv[s] != ov[s]) gc_fire_button(gp->buttons[s], ov[s], nv[s]);
    }
    for (int p = 0; p < 3; ++p) {
        GCElementObj* pad = gp->pads[p];
        const int base = kSlotPadBase + p * 6;
        for (int k = 0; k < 4; ++k) {
            if (nv[base + k] != ov[base + k]) gc_fire_button(pad->parts[k], ov[base + k], nv[base + k]);
        }
        for (int k = 4; k < 6; ++k) {
            if (nv[base + k] == ov[base + k]) continue;
            GCElementObj* ax = pad->parts[k];
            void* blk = __atomic_load_n(&ax->value_handler, __ATOMIC_ACQUIRE);
            if (auto fn = reinterpret_cast<GcAxisFn>(gc_block_invoke(blk))) fn(blk, ax, nv[base + k]);
        }
        if (nv[base + 4] != ov[base + 4] || nv[base + 5] != ov[base + 5]) {
            void* blk = __atomic_load_n(&pad->value_handler, __ATOMIC_ACQUIRE);
            if (auto fn = reinterpret_cast<GcPadFn>(gc_block_invoke(blk))) fn(blk, pad, nv[base + 4], nv[base + 5]);
            gc_fire_gamepad(pad);
        }
    }
    static std::atomic<uint32_t> s_logs{0};
    if (s_logs.fetch_add(1, std::memory_order_relaxed) < 24) {
        CYP_LOGI(kTag, "Virtual gamepad -> game: buttons=0x%x L=(%.2f,%.2f) R=(%.2f,%.2f) LT=%.2f RT=%.2f",
                 st.buttons, st.lx, st.ly, st.rx, st.ry, st.lt, st.rt);
    }
    s_in_pump = false;
}

void register_virtual_game_controller() {
    objc::ObjcClass* nsobj = objc::lookup_class("NSObject");
    objc::ObjcClass* cls_ctrl = objc::lookup_class("GCController");
    objc::ObjcClass* cls_elem = objc::register_class("GCControllerElement", nsobj, sizeof(GCElementObj));
    objc::ObjcClass* cls_btn = objc::register_class("GCControllerButtonInput", cls_elem, sizeof(GCElementObj));
    objc::ObjcClass* cls_axis = objc::register_class("GCControllerAxisInput", cls_elem, sizeof(GCElementObj));
    objc::ObjcClass* cls_pad = objc::register_class("GCControllerDirectionPad", cls_elem, sizeof(GCElementObj));
    objc::ObjcClass* cls_profile = objc::register_class("GCPhysicalInputProfile", nsobj, sizeof(GCGamepadObj));
    objc::ObjcClass* cls_gp = objc::register_class("GCExtendedGamepad", cls_profile, sizeof(GCGamepadObj));
    if (!cls_ctrl || !cls_btn || !cls_axis || !cls_pad || !cls_gp) {
        CYP_LOGE(kTag, "GameController: class registration failed, virtual controller disabled");
        return;
    }
    for (auto& v : g_gp_values) v.store(0.0f, std::memory_order_relaxed);

    auto new_elem = [](objc::ObjcClass* cls, int kind, int slot, const char* name, void* gp) {
        auto* e = static_cast<GCElementObj*>(objc::alloc_object(cls, sizeof(GCElementObj)));
        e->kind = kind;
        e->slot = slot;
        e->name = name;
        e->gamepad = gp;
        return e;
    };
    auto* gp = static_cast<GCGamepadObj*>(objc::alloc_object(cls_gp, sizeof(GCGamepadObj)));
    static const char* kButtonNames[kSlotPadBase] = {
        "buttonA", "buttonB", "buttonX", "buttonY", "leftShoulder", "rightShoulder",
        "leftThumbstickButton", "rightThumbstickButton", "buttonMenu", "buttonOptions", "buttonHome",
        "leftTrigger", "rightTrigger"};
    for (int s = 0; s < kSlotPadBase; ++s) gp->buttons[s] = new_elem(cls_btn, kGcButton, s, kButtonNames[s], gp);
    static const char* kPadNames[3] = {"dpad", "leftThumbstick", "rightThumbstick"};
    static const char* kPartNames[3][6] = {
        {"dpad.up", "dpad.down", "dpad.left", "dpad.right", "dpad.xAxis", "dpad.yAxis"},
        {"leftThumbstick.up", "leftThumbstick.down", "leftThumbstick.left", "leftThumbstick.right",
         "leftThumbstick.xAxis", "leftThumbstick.yAxis"},
        {"rightThumbstick.up", "rightThumbstick.down", "rightThumbstick.left", "rightThumbstick.right",
         "rightThumbstick.xAxis", "rightThumbstick.yAxis"}};
    for (int p = 0; p < 3; ++p) {
        GCElementObj* pad = new_elem(cls_pad, kGcPad, p, kPadNames[p], gp);
        const int base = kSlotPadBase + p * 6;
        for (int k = 0; k < 4; ++k) pad->parts[k] = new_elem(cls_btn, kGcButton, base + k, kPartNames[p][k], gp);
        for (int k = 4; k < 6; ++k) pad->parts[k] = new_elem(cls_axis, kGcAxis, base + k, kPartNames[p][k], gp);
        gp->pads[p] = pad;
    }
    auto* ctrl = static_cast<GCControllerObj*>(objc::alloc_object(cls_ctrl, sizeof(GCControllerObj)));
    ctrl->gamepad = gp;
    ctrl->player_index = -1;  // GCControllerPlayerIndexUnset
    gp->controller = ctrl;
    g_vctrl = ctrl;

    using objc::IMP;
    // GCControllerElement / ButtonInput / AxisInput
    objc::register_method(cls_elem, "localizedName", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* {
        return make_nsstring(e && e->name ? e->name : "");
    }));
    objc::register_method(cls_elem, "unmappedLocalizedName", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* {
        return make_nsstring(e && e->name ? e->name : "");
    }));
    objc::register_method(cls_elem, "sfSymbolsName", reinterpret_cast<IMP>(+[](GCElementObj*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(cls_elem, "collection", reinterpret_cast<IMP>(+[](GCElementObj*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(cls_elem, "isBoundToSystemGesture", reinterpret_cast<IMP>(+[](GCElementObj*, objc::SEL) -> bool { return false; }));
    objc::register_method(cls_elem, "isAnalog", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> bool {
        if (!e) return false;
        if (e->kind == kGcButton) return e->slot == kSlotLT || e->slot == kSlotRT || e->slot >= kSlotPadBase + 6;
        return e->kind == kGcAxis ? e->slot >= kSlotPadBase + 6 : e->slot > 0;
    }));
    objc::register_method(cls_btn, "value", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> float {
        return e ? gp_slot_value(e->slot) : 0.0f;
    }));
    objc::register_method(cls_btn, "isPressed", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> bool {
        return e && gp_slot_value(e->slot) > kAnalogPressedThreshold;
    }));
    objc::register_method(cls_btn, "isTouched", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> bool {
        return e && gp_slot_value(e->slot) > 0.0f;
    }));
    objc::register_method(cls_btn, "setValueChangedHandler:", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL, void* blk) {
        if (e) gc_set_handler(&e->value_handler, blk, "valueChangedHandler", e->name);
    }));
    objc::register_method(cls_btn, "valueChangedHandler", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* {
        return e ? __atomic_load_n(&e->value_handler, __ATOMIC_ACQUIRE) : nullptr;
    }));
    objc::register_method(cls_btn, "setPressedChangedHandler:", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL, void* blk) {
        if (e) gc_set_handler(&e->pressed_handler, blk, "pressedChangedHandler", e->name);
    }));
    objc::register_method(cls_btn, "pressedChangedHandler", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* {
        return e ? __atomic_load_n(&e->pressed_handler, __ATOMIC_ACQUIRE) : nullptr;
    }));
    objc::register_method(cls_axis, "value", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> float {
        return e ? gp_slot_value(e->slot) : 0.0f;
    }));
    objc::register_method(cls_axis, "setValueChangedHandler:", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL, void* blk) {
        if (e) gc_set_handler(&e->value_handler, blk, "valueChangedHandler", e->name);
    }));
    objc::register_method(cls_axis, "valueChangedHandler", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* {
        return e ? __atomic_load_n(&e->value_handler, __ATOMIC_ACQUIRE) : nullptr;
    }));
    // GCControllerDirectionPad
    static const char* kPartSels[6] = {"up", "down", "left", "right", "xAxis", "yAxis"};
    static const IMP kPartImps[6] = {
        reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* { return e ? e->parts[0] : nullptr; }),
        reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* { return e ? e->parts[1] : nullptr; }),
        reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* { return e ? e->parts[2] : nullptr; }),
        reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* { return e ? e->parts[3] : nullptr; }),
        reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* { return e ? e->parts[4] : nullptr; }),
        reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* { return e ? e->parts[5] : nullptr; }),
    };
    for (int k = 0; k < 6; ++k) objc::register_method(cls_pad, kPartSels[k], kPartImps[k]);
    objc::register_method(cls_pad, "setValueChangedHandler:", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL, void* blk) {
        if (e) gc_set_handler(&e->value_handler, blk, "valueChangedHandler", e->name);
    }));
    objc::register_method(cls_pad, "valueChangedHandler", reinterpret_cast<IMP>(+[](GCElementObj* e, objc::SEL) -> void* {
        return e ? __atomic_load_n(&e->value_handler, __ATOMIC_ACQUIRE) : nullptr;
    }));

    // GCExtendedGamepad (also returned as -physicalInputProfile; not a GCDualSenseGamepad, so the
    // game skips the adaptive-trigger / touchpad paths).
    static const char* kGpSels[kSlotPadBase] = {
        "buttonA", "buttonB", "buttonX", "buttonY", "leftShoulder", "rightShoulder",
        "leftThumbstickButton", "rightThumbstickButton", "buttonMenu", "buttonOptions", "buttonHome",
        "leftTrigger", "rightTrigger"};
#define CYP_GP_BTN(i) reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* { return g ? g->buttons[i] : nullptr; })
    static const IMP kGpImps[kSlotPadBase] = {
        CYP_GP_BTN(0), CYP_GP_BTN(1), CYP_GP_BTN(2), CYP_GP_BTN(3), CYP_GP_BTN(4), CYP_GP_BTN(5), CYP_GP_BTN(6),
        CYP_GP_BTN(7), CYP_GP_BTN(8), CYP_GP_BTN(9), CYP_GP_BTN(10), CYP_GP_BTN(11), CYP_GP_BTN(12)};
#undef CYP_GP_BTN
    for (int s = 0; s < kSlotPadBase; ++s) objc::register_method(cls_gp, kGpSels[s], kGpImps[s]);
    objc::register_method(cls_gp, "dpad", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* { return g ? g->pads[0] : nullptr; }));
    objc::register_method(cls_gp, "leftThumbstick", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* { return g ? g->pads[1] : nullptr; }));
    objc::register_method(cls_gp, "rightThumbstick", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* { return g ? g->pads[2] : nullptr; }));
    objc::register_method(cls_gp, "controller", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* { return g ? g->controller : nullptr; }));
    objc::register_method(cls_gp, "device", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* { return g ? g->controller : nullptr; }));
    objc::register_method(cls_gp, "setValueChangedHandler:", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL, void* blk) {
        if (g) gc_set_handler(&g->value_handler, blk, "valueChangedHandler", "extendedGamepad");
    }));
    objc::register_method(cls_gp, "valueChangedHandler", reinterpret_cast<IMP>(+[](GCGamepadObj* g, objc::SEL) -> void* {
        return g ? __atomic_load_n(&g->value_handler, __ATOMIC_ACQUIRE) : nullptr;
    }));
    objc::register_method(cls_gp, "lastEventTimestamp", reinterpret_cast<IMP>(+[](GCGamepadObj*, objc::SEL) -> double {
        return static_cast<double>(now_steady_ms()) / 1000.0;
    }));
    objc::register_method(cls_gp, "hasRemappedElements", reinterpret_cast<IMP>(+[](GCGamepadObj*, objc::SEL) -> bool { return false; }));

    // GCController
    objc::register_class_method(cls_ctrl, "controllers", reinterpret_cast<IMP>(+[](objc::ObjcClass*, objc::SEL) -> void* {
        const void* items[1] = {g_vctrl};
        return cf_array_create(nullptr, items, g_vctrl ? 1 : 0, nullptr);
    }));
    objc::register_class_method(cls_ctrl, "current", reinterpret_cast<IMP>(+[](objc::ObjcClass*, objc::SEL) -> void* { return g_vctrl; }));
    objc::register_class_method(cls_ctrl, "shouldMonitorBackgroundEvents", reinterpret_cast<IMP>(+[](objc::ObjcClass*, objc::SEL) -> bool { return true; }));
    objc::register_class_method(cls_ctrl, "setShouldMonitorBackgroundEvents:", reinterpret_cast<IMP>(+[](objc::ObjcClass*, objc::SEL, bool) {}));
    objc::register_method(cls_ctrl, "extendedGamepad", reinterpret_cast<IMP>(+[](GCControllerObj* c, objc::SEL) -> void* { return c ? c->gamepad : nullptr; }));
    objc::register_method(cls_ctrl, "physicalInputProfile", reinterpret_cast<IMP>(+[](GCControllerObj* c, objc::SEL) -> void* { return c ? c->gamepad : nullptr; }));
    objc::register_method(cls_ctrl, "microGamepad", reinterpret_cast<IMP>(+[](GCControllerObj*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(cls_ctrl, "productCategory", reinterpret_cast<IMP>(+[](GCControllerObj*, objc::SEL) -> void* {
        static void* s_cat = make_nsstring("Xbox One");  // == GCProductCategoryXboxOne
        return s_cat;
    }));
    objc::register_method(cls_ctrl, "vendorName", reinterpret_cast<IMP>(+[](GCControllerObj*, objc::SEL) -> void* {
        static void* s_name = make_nsstring("CyPort-Android Virtual Controller");
        return s_name;
    }));
    objc::register_method(cls_ctrl, "playerIndex", reinterpret_cast<IMP>(+[](GCControllerObj* c, objc::SEL) -> int64_t {
        return c ? c->player_index : -1;
    }));
    objc::register_method(cls_ctrl, "setPlayerIndex:", reinterpret_cast<IMP>(+[](GCControllerObj* c, objc::SEL, int64_t idx) {
        if (c) c->player_index = idx;
        CYP_LOGI(kTag, "GameController: setPlayerIndex:%lld", static_cast<long long>(idx));
    }));
    objc::register_method(cls_ctrl, "isAttachedToDevice", reinterpret_cast<IMP>(+[](GCControllerObj*, objc::SEL) -> bool { return true; }));
    objc::register_method(cls_ctrl, "isSnapshot", reinterpret_cast<IMP>(+[](GCControllerObj*, objc::SEL) -> bool { return false; }));
    objc::register_method(cls_ctrl, "handlerQueue", reinterpret_cast<IMP>(+[](GCControllerObj* c, objc::SEL) -> void* { return c ? c->handler_queue : nullptr; }));
    objc::register_method(cls_ctrl, "setHandlerQueue:", reinterpret_cast<IMP>(+[](GCControllerObj* c, objc::SEL, void* q) {
        if (c) c->handler_queue = q;
        if (q) CYP_LOGW(kTag, "GameController: custom handlerQueue %p ignored, handlers run on the main run loop", q);
    }));
    for (const char* nil_sel : {"haptics", "light", "motion", "battery"}) {
        objc::register_method(cls_ctrl, nil_sel, reinterpret_cast<IMP>(+[](GCControllerObj*, objc::SEL) -> void* { return nullptr; }));
    }
    CYP_LOGI(kTag, "GameController: virtual controller %p (extendedGamepad %p) registered", ctrl, gp);
}

// Whether `obj` (already checked by plausible_object) is an instance of `cls` or of a subclass. Superclass links sit
// at +8 in both the host ObjcClass and a guest class_t, so guest subclasses of the host classes are found too.
bool instance_of(const void* obj, const objc::ObjcClass* cls) {
    if (!cls) return false;
    const objc::ObjcClass* c = static_cast<const objc::ObjcObject*>(obj)->isa;
    for (int depth = 0; c && depth < 16; ++depth) {
        if (c == cls) return true;
        if (!plausible_object(c)) return false;
        c = c->superclass;
    }
    return false;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

}  // namespace
