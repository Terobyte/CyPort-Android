// objc_runtime.cpp, part: super lookup, cyp_objc_msgSend asm.
// Included verbatim by objc_runtime.cpp at its original position: one translation unit,
// so everything above the include is visible here.

namespace {
IMP super_lookup_locked(ObjcSuper* sup, SEL op) {
    ObjcClass* current = normalize_class(sup->super_class);
    // objc_msgSendSuper2 passes the CURRENT class (whose method invokes [super ...])
    // in sup->super_class, so lookup MUST start at current->superclass.
    ObjcClass* start = current ? normalize_class(current->superclass) : nullptr;
    std::lock_guard lock(g_objc_mtx);
    int depth = 0;
    for (ObjcClass* cur = start; cur != nullptr && depth < 64;
         cur = normalize_class(cur->superclass), ++depth) {
        if (auto it = cur->methods.find(std::string_view(op)); it != cur->methods.end()) {
            return it->second;
        }
    }
    return unimplemented_imp();
}
}  // namespace

// Lookup half of cyp_objc_msgSendSuper2. On the new paths (runtime audit O4) answered from g_super_cache without a
// lock: the result depends only on (super_class as passed, SEL), i.e. on the raw-class map, the superclass links and
// the method tables, and every change to those runs imp_cache_invalidate (which drops this table too). A miss looks
// up under g_objc_mtx as before and caches the result, the unimplemented-selector IMP included (as objc_msgSend's
// cache does), unless an invalidation ran meanwhile (epoch check in imp_cache_insert_into).
extern "C" IMP cyp_objc_lookup_super_imp(ObjcSuper* sup, SEL op) {
    if (!sup || !sup->receiver || !sup->super_class || !op) {
        return unimplemented_imp();
    }
    if (legacy()) return super_lookup_locked(sup, op);
    const auto key = reinterpret_cast<uintptr_t>(sup->super_class);
    const auto sel = reinterpret_cast<uintptr_t>(op);
    if (const ImpCache* c = g_super_cache.load(std::memory_order_acquire)) {
        if (const uintptr_t imp = imp_cache_probe(c, key, sel)) {
            stat_add(kStSuperHits);
            return reinterpret_cast<IMP>(imp);
        }
    }
    stat_add(kStSuperMisses);
    const uint64_t epoch = g_imp_epoch.load(std::memory_order_acquire);
    const IMP found = super_lookup_locked(sup, op);
    imp_cache_insert_into(g_super_cache, kSuperCacheMinCapacity, key, sel, reinterpret_cast<uintptr_t>(found), epoch);
    return found;
}

#if defined(__aarch64__)
// cyp_objc_msgSend fast path: probe cyp_objc_imp_cache for (isa, SEL) and tail-jump to the IMP. Only x9-x17 are
// touched, so the argument registers (x0-x8, q0-q7) reach the IMP unchanged. A null table, an empty slot (miss) or
// a receiver that fails the heap-pointer check (misaligned / below 64 KiB, the C++ is_valid_heap_objc_ptr test)
// goes to the slow path, which saves the argument registers around cyp_objc_lookup_imp.
__asm__(
    ".text\n"
    ".align 4\n"
    ".global cyp_objc_msgSend\n"
    ".type cyp_objc_msgSend, %function\n"
    "cyp_objc_msgSend:\n"
    "  cbz x0, 1f\n"
    "  tst x0, #7\n"
    "  b.ne 3f\n"
    "  and x9, x0, #0x00ffffffffffffff\n"
    "  cmp x9, #16, lsl #12\n" /* 0x10000 */
    "  b.lo 3f\n"
    "  ldr x9, [x0]\n"                       /* isa */
    "  adrp x10, cyp_objc_imp_cache\n"
    "  ldr x10, [x10, :lo12:cyp_objc_imp_cache]\n"
    "  cbz x10, 3f\n"
    "  ldp x11, x12, [x10]\n"                /* mask, shift */
    "  ldr x14, [x10, #16]\n"                /* hash multiplier */
    "  eor x13, x9, x1, lsl #7\n"
    "  mul x13, x13, x14\n"
    "  lsr x13, x13, x12\n"
    "  add x15, x10, #32\n"                  /* entries */
    "4:\n"
    "  add x16, x15, x13, lsl #5\n"
    "  ldar x17, [x16]\n"                    /* entry isa (acquire: sel / imp are published before it) */
    "  cbz x17, 3f\n"
    "  cmp x17, x9\n"
    "  b.ne 5f\n"
    "  ldr x17, [x16, #8]\n"
    "  cmp x17, x1\n"
    "  b.ne 5f\n"
    "  ldr x16, [x16, #16]\n"
    "  br x16\n"
    "5:\n"
    "  add x13, x13, #1\n"
    "  and x13, x13, x11\n"
    "  b 4b\n"
    "3:\n"
    "  stp x29, x30, [sp, #-224]!\n"
    "  mov x29, sp\n"
    "  stp x0, x1, [sp, #16]\n"
    "  stp x2, x3, [sp, #32]\n"
    "  stp x4, x5, [sp, #48]\n"
    "  stp x6, x7, [sp, #64]\n"
    "  str x8, [sp, #80]\n"
    "  stp q0, q1, [sp, #96]\n"
    "  stp q2, q3, [sp, #128]\n"
    "  stp q4, q5, [sp, #160]\n"
    "  stp q6, q7, [sp, #192]\n"
    "  bl  cyp_objc_lookup_imp\n"
    "  mov x16, x0\n"
    "  ldp q6, q7, [sp, #192]\n"
    "  ldp q4, q5, [sp, #160]\n"
    "  ldp q2, q3, [sp, #128]\n"
    "  ldp q0, q1, [sp, #96]\n"
    "  ldr x8, [sp, #80]\n"
    "  ldp x6, x7, [sp, #64]\n"
    "  ldp x4, x5, [sp, #48]\n"
    "  ldp x2, x3, [sp, #32]\n"
    "  ldp x0, x1, [sp, #16]\n"
    "  ldp x29, x30, [sp], #224\n"
    "  br  x16\n"
    /* nil receiver: objc4 returns 0 in x0 / x1 and d0-d3 (integer pairs, double and HFA struct returns such as an
       NSRect of four doubles). Memory behind x8 (larger struct returns) is left as it is, as in objc4. */
    "1:\n"
    "  mov x0, #0\n"
    "  mov x1, #0\n"
    "  fmov d0, xzr\n"
    "  fmov d1, xzr\n"
    "  fmov d2, xzr\n"
    "  fmov d3, xzr\n"
    "  ret\n"

    ".align 4\n"
    ".global cyp_objc_msgSendSuper2\n"
    ".type cyp_objc_msgSendSuper2, %function\n"
    "cyp_objc_msgSendSuper2:\n"
    "  cbz x0, 2f\n"
    "  ldr x16, [x0]\n"
    "  cbz x16, 2f\n"
    "  stp x29, x30, [sp, #-224]!\n"
    "  mov x29, sp\n"
    "  stp x0, x1, [sp, #16]\n"
    "  stp x2, x3, [sp, #32]\n"
    "  stp x4, x5, [sp, #48]\n"
    "  stp x6, x7, [sp, #64]\n"
    "  str x8, [sp, #80]\n"
    "  stp q0, q1, [sp, #96]\n"
    "  stp q2, q3, [sp, #128]\n"
    "  stp q4, q5, [sp, #160]\n"
    "  stp q6, q7, [sp, #192]\n"
    "  bl  cyp_objc_lookup_super_imp\n"
    "  mov x16, x0\n"
    "  ldp q6, q7, [sp, #192]\n"
    "  ldp q4, q5, [sp, #160]\n"
    "  ldp q2, q3, [sp, #128]\n"
    "  ldp q0, q1, [sp, #96]\n"
    "  ldr x8, [sp, #80]\n"
    "  ldp x6, x7, [sp, #64]\n"
    "  ldp x4, x5, [sp, #48]\n"
    "  ldp x2, x3, [sp, #32]\n"
    "  ldp x0, x1, [sp, #16]\n"
    "  ldp x29, x30, [sp], #224\n"
    "  ldr x0, [x0]\n" /* replace ObjcSuper* with receiver in x0 */
    "  br  x16\n"
    "2:\n"
    "  mov x0, #0\n"
    "  mov x1, #0\n"
    "  fmov d0, xzr\n"
    "  fmov d1, xzr\n"
    "  fmov d2, xzr\n"
    "  fmov d3, xzr\n"
    "  ret\n"

    /* IMP of unimplemented selectors. Reached by br from objc_msgSend / objc_msgSendSuper2, so x30 is the guest call
       site. Logs (cyp_objc_log_unimplemented, once per class + selector), then returns like a message to nil: 0 in
       x0 / x1 and d0-d3 whatever the method's return type. */
    ".align 4\n"
    ".global cyp_objc_unimplemented_sel\n"
    ".type cyp_objc_unimplemented_sel, %function\n"
    "cyp_objc_unimplemented_sel:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  mov x2, x30\n"
    "  bl  cyp_objc_log_unimplemented\n"
    "  ldp x29, x30, [sp], #16\n"
    "  mov x0, #0\n"
    "  mov x1, #0\n"
    "  fmov d0, xzr\n"
    "  fmov d1, xzr\n"
    "  fmov d2, xzr\n"
    "  fmov d3, xzr\n"
    "  ret\n"
);
#else
// No objc_msgSend outside AArch64; the symbol only keeps the lookup functions above linkable.
extern "C" void cyp_objc_unimplemented_sel() {}
#endif
