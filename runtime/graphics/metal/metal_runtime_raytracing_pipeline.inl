// ---- Ray tracing pipelines: linked functions, function tables, the set of top-level structures ----
//
// A kernel that traces rays (CypMTLFunction::rt_kernel) is translated a second time when its pipeline is created,
// together with the functions of the descriptor's MTLLinkedFunctions (air_rt_link.cpp). A function's index in that
// list + 1 is its id: what a function handle carries and what a function table stores.

struct FunctionDesc : objc::ObjcObject {  // MTLFunctionDescriptor
    objc::ObjcObject* name = nullptr;  // retained NSString
    objc::ObjcObject* specialized_name = nullptr;
    objc::ObjcObject* constant_values = nullptr;
    uint64_t options = 0;
};
struct LinkedFunctions : objc::ObjcObject {
    objc::ObjcObject* functions = nullptr;  // retained NSArray of CypMTLFunction
};
struct FunctionHandle : objc::ObjcObject {
    uint32_t id = 0;
};
struct FunctionTableDesc : objc::ObjcObject {
    uint64_t function_count = 0;
};
// A visible or intersection function table: { u32 count; u32 id[count]; u32 zero; } in GPU memory, its address is
// the table's gpuResourceID (metal_shaders.hpp).
struct FunctionTable : objc::ObjcObject {
    vk::VkAllocatedBuffer buf{};
    uint32_t count = 0;
};

objc::ObjcClass* g_cls_fn_desc = nullptr;
objc::ObjcClass* g_cls_linked = nullptr;
objc::ObjcClass* g_cls_fn_handle = nullptr;
objc::ObjcClass* g_cls_vft_desc = nullptr;
objc::ObjcClass* g_cls_ift_desc = nullptr;
objc::ObjcClass* g_cls_fn_table = nullptr;

void set_retained(objc::ObjcObject*& slot, objc::ObjcObject* v) {
    if (slot == v) return;
    if (v) objc::retain_object(v);
    if (slot) objc::release_object(slot);
    slot = v;
}

std::mutex g_set_mtx;  // guards everything below
VkDescriptorSetLayout g_set_layout = VK_NULL_HANDLE;
VkPipelineLayout g_pipeline_layout = VK_NULL_HANDLE;
// The set is rewritten only when the top-level structures change (a structure created or freed, not rebuilt), and
// each rewrite takes another set of the ring: command buffers in flight keep the ones they were recorded with. A set
// that stops being the current one gets a retire ticket (make_retire_ticket: command buffers that bound it may still
// be recording, or queued); it is written again only once that ticket is ready. Up to 0.1.214 the ring was reused
// round-robin with no such check, i.e. a set still read by a pending command buffer could be rewritten.
// No set free: the ring grows by kSetRing sets (a pool of their own), logged. It never waits for one: the caller
// records under RecGuard (g_vk_cmd_mtx shared), and a ticket only advances through commits and presents, which a
// recording thread must not wait for (presenting commits take that lock exclusively).
constexpr uint32_t kSetRing = 64;              // sets per descriptor pool
constexpr uint32_t kSetRingMax = 16 * kSetRing;  // beyond this the dispatch is dropped (logged): something leaks
struct SetSlot {
    VkDescriptorSet set = VK_NULL_HANDLE;
    bool used = false;      // written at least once
    RetireTicket ticket{};  // taken when it stopped being the current set
};
std::vector<SetSlot> g_sets;
std::vector<VkDescriptorPool> g_set_pools;
uint32_t g_set_cur = UINT32_MAX;
VkAccelerationStructureKHR g_set_content[kRtAccelSlots]{};
uint64_t g_set_rewrites = 0;  // statistics for the log lines below
uint64_t g_set_skipped = 0;   // sets passed over because their ticket was not ready yet
uint64_t g_set_dropped = 0;   // dispatches dropped with the ring at kSetRingMax

// Adds kSetRing sets, from a descriptor pool of their own, to the ring (caller holds g_set_mtx).
bool grow_sets_locked(VkDevice dev) {
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, kSetRing * kRtAccelSlots};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = kSetRing;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &pool) != VK_SUCCESS) return false;
    VkDescriptorSetLayout per_set[kSetRing];
    for (VkDescriptorSetLayout& l : per_set) l = g_set_layout;
    VkDescriptorSet sets[kSetRing]{};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = kSetRing;
    ai.pSetLayouts = per_set;
    if (vkAllocateDescriptorSets(dev, &ai, sets) != VK_SUCCESS) {
        vkDestroyDescriptorPool(dev, pool, nullptr);
        return false;
    }
    g_set_pools.push_back(pool);
    for (VkDescriptorSet s : sets) g_sets.push_back(SetSlot{s});
    return true;
}

// The set to write the new top-level structures into: the first one after the current set (the oldest first) that
// no command buffer can still use; the ring grows when there is none. UINT32_MAX = none (logged).
uint32_t free_set_locked() {
    const uint32_t n = static_cast<uint32_t>(g_sets.size());
    const uint32_t start = g_set_cur == UINT32_MAX ? 0 : g_set_cur + 1;
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t i = (start + k) % n;
        if (i == g_set_cur) continue;
        SetSlot& s = g_sets[i];
        if (!s.used || retire_ticket_ready(s.ticket)) return i;
        ++g_set_skipped;
    }
    if (n + kSetRing <= kSetRingMax && grow_sets_locked(g_vk->device())) {
        CYP_LOGW(kTag, "RT: none of the %u sets of top-level structures is retired yet (rewrite %llu, %llu sets passed "
                 "over so far; present %llu, submission %llu, completed %llu): ring grown to %u sets", n,
                 static_cast<unsigned long long>(g_set_rewrites + 1), static_cast<unsigned long long>(g_set_skipped),
                 static_cast<unsigned long long>(g_present_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_last_submitted_seq.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_completed_seq.load(std::memory_order_acquire)), n + kSetRing);
        return n;  // the first of the new sets
    }
    if (g_set_dropped++ % 100 == 0) {
        CYP_LOGE(kTag, "RT: none of the %u sets of top-level structures is retired and the ring cannot grow (limit %u): "
                 "ray tracing dispatch dropped (%llu so far; present %llu, submission %llu, completed %llu)", n,
                 kSetRingMax, static_cast<unsigned long long>(g_set_dropped),
                 static_cast<unsigned long long>(g_present_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_last_submitted_seq.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_completed_seq.load(std::memory_order_acquire)));
    }
    return UINT32_MAX;
}

static_assert(kRtAccelSet == 1, "the ray tracing pipeline layout is [shared set 0, top-level structures]");

// The layout of ray tracing pipelines: the shared bindless set, the same push constants, and the array of top-level
// structures as a second set. Compatible with g_shared_pipeline_layout for set 0, so everything the compute encoder
// binds through that layout stays valid. VK_NULL_HANDLE when ray queries are off or creation failed (logged).
VkPipelineLayout pipeline_layout() {
    std::lock_guard lock(g_set_mtx);
    if (g_pipeline_layout != VK_NULL_HANDLE || !available() || g_bindless_set_layout == VK_NULL_HANDLE) {
        return g_pipeline_layout;
    }
    VkDevice dev = g_vk->device();
    const VkDescriptorSetLayoutBinding b{kRtAccelBinding, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, kRtAccelSlots,
                                         VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &b;
    const VkPushConstantRange pcr{VK_SHADER_STAGE_ALL, 0, sizeof(PushConstantsData)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pcr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    // A retry after a failure keeps what the earlier attempt created (the sets belong to g_set_layout).
    bool ok = (g_set_layout != VK_NULL_HANDLE ||
               vkCreateDescriptorSetLayout(dev, &li, nullptr, &g_set_layout) == VK_SUCCESS) &&
              (!g_sets.empty() || grow_sets_locked(dev));
    if (ok) {
        const VkDescriptorSetLayout sets[2] = {g_bindless_set_layout, g_set_layout};
        pl.pSetLayouts = sets;
        ok = vkCreatePipelineLayout(dev, &pl, nullptr, &layout) == VK_SUCCESS;
    }
    if (!ok) {
        CYP_LOGE(kTag, "RT: the pipeline layout with the set of top-level structures could not be created");
        return VK_NULL_HANDLE;
    }
    g_pipeline_layout = layout;
    return g_pipeline_layout;
}

// Binds the set of top-level structures for a dispatch of a ray tracing pipeline (the caller records into `cmd`).
// false = there is nothing to trace against, and the dispatch must not be recorded: the pipeline reads the set.
// Recording mode (RecGuard) at least: it never waits for a retire ticket (see free_set_locked).
bool bind_top_level_locked(VkCommandBuffer cmd) CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    VkAccelerationStructureKHR want[kRtAccelSlots];
    if (!top_level_slots(want)) {
        refuse("a ray tracing dispatch before any top-level structure was built", 0);
        return false;
    }
    std::lock_guard lock(g_set_mtx);
    if (g_pipeline_layout == VK_NULL_HANDLE) return false;
    if (g_set_cur == UINT32_MAX || std::memcmp(want, g_set_content, sizeof(want)) != 0) {
        const uint32_t next = free_set_locked();
        if (next == UINT32_MAX) return false;  // logged; the current set keeps its (old) structures
        if (g_set_cur != UINT32_MAX) g_sets[g_set_cur].ticket = make_retire_ticket();
        g_set_cur = next;
        g_sets[next].used = true;
        ++g_set_rewrites;
        VkWriteDescriptorSetAccelerationStructureKHR was{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        was.accelerationStructureCount = kRtAccelSlots;
        was.pAccelerationStructures = want;
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.pNext = &was;
        w.dstSet = g_sets[next].set;
        w.dstBinding = kRtAccelBinding;
        w.descriptorCount = kRtAccelSlots;
        w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        vkUpdateDescriptorSets(g_vk->device(), 1, &w, 0, nullptr);
        std::memcpy(g_set_content, want, sizeof(want));
    }
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeline_layout, kRtAccelSet, 1,
                            &g_sets[g_set_cur].set, 0, nullptr);
    return true;
}

// Does the bitcode name the intrinsic that traces rays? (Names sit in the module's string table as plain bytes.)
bool bitcode_traces_rays(const std::vector<uint8_t>& bc) {
    static const char kName[] = "air.intersect.";
    return std::search(bc.begin(), bc.end(), kName, kName + sizeof(kName) - 1) != bc.end();
}

void pso_release(CypMTLComputePipelineState* pso) {
    if (!pso || !pso->rt_linked) return;
    for (CypMTLFunction* f : *pso->rt_linked) objc::release_object(f);
    delete pso->rt_linked;
    pso->rt_linked = nullptr;
}

// The compute pipeline state of a kernel that traces rays. `linked`: the descriptor's MTLLinkedFunctions or nullptr.
void* new_pipeline_state(CypMTLDevice* dev, CypMTLFunction* kernel, objc::ObjcObject* linked, void** err) {
    if (!available() || !kernel || kernel->meta.bitcode.empty() || pipeline_layout() == VK_NULL_HANDLE) {
        CYP_LOGE(kTag, "RT: no pipeline for kernel %s: %s", kernel ? kernel->meta.name.c_str() : "?",
                 !available() ? "ray queries are off" : !kernel || kernel->meta.bitcode.empty() ? "its AIR is gone" : "no layout");
        return nullptr;
    }
    auto held = std::make_unique<std::vector<CypMTLFunction*>>();
    std::vector<const MetallibFunction*> metas;
    objc::ObjcObject* arr = (linked && linked->isa == g_cls_linked) ? static_cast<LinkedFunctions*>(linked)->functions : nullptr;
    const uint64_t n = array_count(arr);
    for (uint64_t i = 0; i < n; ++i) {
        CypMTLFunction* f = valid_fn(static_cast<CypMTLFunction*>(array_at(arr, i)));
        if (!f || f->meta.bitcode.empty()) {
            refuse("a linked function that is not a function with its AIR, index", i);
            continue;  // ids are positions in `held`, the same list function handles are looked up in
        }
        held->push_back(f);
        metas.push_back(&f->meta);
    }
    std::vector<uint32_t> spirv, uses;
    std::string e;
    const int64_t t0 = steady_now_ns();
    if (!lower_air_bitcode_to_spirv(kernel->meta, spirv, e, &metas, &uses)) {
        CYP_LOGE(kTag, "RT: kernel %s with %zu linked functions does not translate: %s", kernel->meta.name.c_str(),
                 metas.size(), e.c_str());
        return nullptr;
    }
    uint32_t unused = 0;
    for (uint32_t u : uses) unused += u == 0;
    auto* variant = objc::make_object<CypMTLFunction>(g_cls_function);
    variant->meta.name = kernel->meta.name;
    variant->meta.stage = kernel->meta.stage;
    variant->meta.hash = kernel->meta.hash;
    variant->spirv = std::move(spirv);
    variant->spirv_words = static_cast<uint32_t>(variant->spirv.size());
    variant->rt_linked = true;
    set_fn_trace_tag(variant);
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = variant->spirv.size() * sizeof(uint32_t);
    smci.pCode = variant->spirv.data();
    void* pso_v = nullptr;
    if (vkCreateShaderModule(g_vk->device(), &smci, nullptr, &variant->module) != VK_SUCCESS) {
        CYP_LOGE(kTag, "RT: vkCreateShaderModule failed for kernel %s", kernel->meta.name.c_str());
    } else {
        pso_v = dev_new_compute_pso(dev, nullptr, variant, err);
    }
    objc::release_object(variant);  // the pipeline state holds it
    if (!pso_v) return nullptr;
    CYP_LOGI(kTag, "RT: pipeline for kernel %s %s: %zu functions linked (%u reached by no call), %zu words, translated "
             "in %.0f ms", kernel->meta.name.c_str(), trace_fn_tag(kernel).c_str(), metas.size(), unused,
             static_cast<size_t>(static_cast<CypMTLComputePipelineState*>(pso_v)->fn->spirv_words),
             static_cast<double>(steady_now_ns() - t0) * 1e-6);
    for (CypMTLFunction* f : *held) objc::retain_object(f);
    static_cast<CypMTLComputePipelineState*>(pso_v)->rt_linked = held.release();
    return pso_v;
}

void* pso_function_handle(CypMTLComputePipelineState* pso, objc::SEL, CypMTLFunction* fn) {
    auto* h = alloc_with_defaults<FunctionHandle>(g_cls_fn_handle);
    fn = valid_fn(fn);
    if (pso && pso->rt_linked && fn) {
        const auto& l = *pso->rt_linked;
        for (size_t i = 0; i < l.size() && h->id == 0; ++i) {
            // The same object, or another object of the same function (asked from the library twice).
            if (l[i] == fn || (l[i]->meta.hash == fn->meta.hash && l[i]->meta.name == fn->meta.name)) {
                h->id = static_cast<uint32_t>(i + 1);
            }
        }
    }
    if (h->id == 0) {
        // Seen once in the 0.1.144 runs without any context; the handle reads as id 0 ("no function") in the
        // table. Logged once per (pipeline kernel, function) with what is needed to tell the cases apart: nil or
        // a non-function argument, a pipeline that links nothing, or a function the linker left out.
        static std::mutex mtx;
        static std::unordered_set<std::string> seen;
        const std::string kname = pso && pso->fn ? pso->fn->meta.name + " " + trace_fn_tag(pso->fn) : "?";
        const std::string fname = fn ? fn->meta.name + " " + trace_fn_tag(fn) : "nil or not a function";
        const std::string links = !pso || !pso->rt_linked
                                      ? std::string("links no functions")
                                      : "links " + std::to_string(pso->rt_linked->size()) + " functions, not this one";
        std::lock_guard lock(mtx);
        if (seen.insert(kname + "|" + fname).second) {
            CYP_LOGE(kTag, "RT: functionHandleWithFunction: on the pipeline of %s for %s: the pipeline %s; the handle "
                     "is id 0 (calls through it reach no function)", kname.c_str(), fname.c_str(), links.c_str());
        }
    }
    return objc::autorelease_object(h);
}

void fn_table_dtor(objc::ObjcObject* obj) {
    auto* t = static_cast<FunctionTable*>(obj);
    if (t->buf.buffer == VK_NULL_HANDLE) return;
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    d.buf = t->buf;
    std::lock_guard lock(g_release_mtx);
    g_releases.push_back(std::move(d));
}

void* pso_new_table(CypMTLComputePipelineState*, objc::SEL, FunctionTableDesc* d) {
    if (!available()) return nullptr;
    auto* t = alloc_with_defaults<FunctionTable>(g_cls_fn_table);
    t->count = d ? static_cast<uint32_t>(d->function_count) : 0;
    const uint64_t bytes = (static_cast<uint64_t>(t->count) + 2) * 4;
    if (!g_vk->create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, t->buf) ||
        !t->buf.mapped) {
        CYP_LOGE(kTag, "RT: no memory for a function table of %u entries", t->count);
        objc::release_object(t);
        return nullptr;
    }
    std::memset(t->buf.mapped, 0, static_cast<size_t>(bytes));
    std::memcpy(t->buf.mapped, &t->count, 4);
    register_buffer_range(t->buf.device_address, t->buf.size, "function table (" + std::to_string(t->count) + ")");
    objc::set_object_dtor(t, &fn_table_dtor);
    return t;
}

void table_set(FunctionTable* t, uint64_t index, uint32_t id) {
    if (!t || !t->buf.mapped || index >= t->count) {
        refuse("a function table entry beyond functionCount, index", index);
        return;
    }
    std::memcpy(static_cast<uint8_t*>(t->buf.mapped) + 4 + index * 4, &id, 4);
}

template <typename T>
objc::IMP make_descriptor_imp() {  // +descriptor: a +0 convenience constructor
    return reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        return objc::autorelease_object(alloc_with_defaults<T>(c));
    });
}

void prim_desc_dtor(objc::ObjcObject* obj) {
    if (auto* g = static_cast<PrimitiveDesc*>(obj)->geometries) objc::release_object(g);
}

#define CYP_RT_PROP(cls, T, setter, getter, type, field)                                                          \
    objc::register_method(cls, setter, reinterpret_cast<objc::IMP>(+[](T* d, objc::SEL, type v) { if (d) d->field = v; })); \
    objc::register_method(cls, getter, reinterpret_cast<objc::IMP>(+[](T* d, objc::SEL) -> type { return d ? d->field : decltype(d->field){}; }));

// `heap_cls`: MTLHeap, which creates acceleration structures as the device does.
void register_classes(objc::ObjcClass* nsobj, objc::ObjcClass* heap_cls) {
    g_cls_tri_geo = objc::register_class("MTLAccelerationStructureTriangleGeometryDescriptor", nsobj, sizeof(TriangleGeometryDesc));
    objc::register_method(g_cls_tri_geo, "init", default_init_imp<TriangleGeometryDesc>());
    objc::register_class_method(g_cls_tri_geo, "descriptor", make_descriptor_imp<TriangleGeometryDesc>());
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setVertexBuffer:", "vertexBuffer", CypMTLBuffer*, vertex_buffer)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setVertexBufferOffset:", "vertexBufferOffset", uint64_t, vertex_offset)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setVertexStride:", "vertexStride", uint64_t, vertex_stride)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setVertexFormat:", "vertexFormat", uint64_t, vertex_format)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setIndexBuffer:", "indexBuffer", CypMTLBuffer*, index_buffer)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setIndexBufferOffset:", "indexBufferOffset", uint64_t, index_offset)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setIndexType:", "indexType", uint64_t, index_type)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setTriangleCount:", "triangleCount", uint64_t, triangle_count)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setOpaque:", "opaque", bool, opaque)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setTransformationMatrixBuffer:", "transformationMatrixBuffer", CypMTLBuffer*, transform_buffer)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setTransformationMatrixBufferOffset:", "transformationMatrixBufferOffset", uint64_t, transform_offset)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setTransformationMatrixLayout:", "transformationMatrixLayout", uint64_t, transform_layout)
    CYP_RT_PROP(g_cls_tri_geo, TriangleGeometryDesc, "setIntersectionFunctionTableOffset:", "intersectionFunctionTableOffset", uint64_t, table_offset)
    objc::register_method(g_cls_tri_geo, "setLabel:", reinterpret_cast<objc::IMP>(+[](TriangleGeometryDesc*, objc::SEL, void*) {}));

    g_cls_prim_desc = objc::register_class("MTLPrimitiveAccelerationStructureDescriptor", nsobj, sizeof(PrimitiveDesc));
    objc::register_method(g_cls_prim_desc, "init", reinterpret_cast<objc::IMP>(+[](PrimitiveDesc* d, objc::SEL) -> void* {
        construct_defaults(d);
        if (d) objc::set_object_dtor(d, &prim_desc_dtor);
        return d;
    }));
    objc::register_class_method(g_cls_prim_desc, "descriptor", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        auto* d = alloc_with_defaults<PrimitiveDesc>(c);
        objc::set_object_dtor(d, &prim_desc_dtor);
        return objc::autorelease_object(d);
    }));
    CYP_RT_PROP(g_cls_prim_desc, PrimitiveDesc, "setUsage:", "usage", uint64_t, usage)
    objc::register_method(g_cls_prim_desc, "setGeometryDescriptors:", reinterpret_cast<objc::IMP>(+[](PrimitiveDesc* d, objc::SEL, objc::ObjcObject* arr) {
        if (!d || d->geometries == arr) return;
        if (arr) objc::retain_object(arr);
        if (d->geometries) objc::release_object(d->geometries);
        d->geometries = arr;
    }));
    objc::register_method(g_cls_prim_desc, "geometryDescriptors", reinterpret_cast<objc::IMP>(+[](PrimitiveDesc* d, objc::SEL) -> void* {
        return d ? d->geometries : nullptr;
    }));

    g_cls_inst_desc = objc::register_class("MTLInstanceAccelerationStructureDescriptor", nsobj, sizeof(InstanceDesc));
    objc::register_method(g_cls_inst_desc, "init", default_init_imp<InstanceDesc>());
    objc::register_class_method(g_cls_inst_desc, "descriptor", make_descriptor_imp<InstanceDesc>());
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setUsage:", "usage", uint64_t, usage)
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setInstanceCount:", "instanceCount", uint64_t, instance_count)
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setInstanceDescriptorBuffer:", "instanceDescriptorBuffer", CypMTLBuffer*, instance_buffer)
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setInstanceDescriptorBufferOffset:", "instanceDescriptorBufferOffset", uint64_t, instance_offset)
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setInstanceDescriptorStride:", "instanceDescriptorStride", uint64_t, instance_stride)
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setInstanceDescriptorType:", "instanceDescriptorType", uint64_t, descriptor_type)
    CYP_RT_PROP(g_cls_inst_desc, InstanceDesc, "setInstanceTransformationMatrixLayout:", "instanceTransformationMatrixLayout", uint64_t, matrix_layout)

    g_cls_accel = objc::register_class("CypMTLAccelerationStructure", nsobj, sizeof(AccelStruct));
    objc::register_method(g_cls_accel, "size", reinterpret_cast<objc::IMP>(+[](AccelStruct* a, objc::SEL) -> uint64_t { return a ? a->size : 0; }));
    objc::register_method(g_cls_accel, "allocatedSize", reinterpret_cast<objc::IMP>(+[](AccelStruct* a, objc::SEL) -> uint64_t { return a ? a->size : 0; }));
    objc::register_method(g_cls_accel, "gpuResourceID", reinterpret_cast<objc::IMP>(+[](AccelStruct* a, objc::SEL) -> uint64_t { return a ? a->gpu_id : 0; }));
    objc::register_method(g_cls_accel, "setLabel:", reinterpret_cast<objc::IMP>(+[](AccelStruct*, objc::SEL, void*) {}));
    objc::register_method(g_cls_accel, "label", reinterpret_cast<objc::IMP>(+[](AccelStruct*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(g_cls_accel, "setPurgeableState:", reinterpret_cast<objc::IMP>(+[](AccelStruct*, objc::SEL, uint64_t) -> uint64_t { return 2; }));

    g_cls_accel_enc = objc::register_class("CypMTLAccelerationStructureCommandEncoder", nsobj, sizeof(AccelEncoder));
    objc::register_method(g_cls_accel_enc, "buildAccelerationStructure:descriptor:scratchBuffer:scratchBufferOffset:", reinterpret_cast<objc::IMP>(&enc_build));
    objc::register_method(g_cls_accel_enc, "refitAccelerationStructure:descriptor:destination:scratchBuffer:scratchBufferOffset:", reinterpret_cast<objc::IMP>(&enc_refit));
    objc::register_method(g_cls_accel_enc, "writeCompactedAccelerationStructureSize:toBuffer:offset:sizeDataType:", reinterpret_cast<objc::IMP>(&enc_write_compacted));
    objc::register_method(g_cls_accel_enc, "copyAndCompactAccelerationStructure:toAccelerationStructure:", reinterpret_cast<objc::IMP>(+[](AccelEncoder* e, objc::SEL, AccelStruct* s, AccelStruct* d) { enc_copy(e, s, d, true); }));
    objc::register_method(g_cls_accel_enc, "copyAccelerationStructure:toAccelerationStructure:", reinterpret_cast<objc::IMP>(+[](AccelEncoder* e, objc::SEL, AccelStruct* s, AccelStruct* d) { enc_copy(e, s, d, false); }));
    objc::register_method(g_cls_accel_enc, "endEncoding", reinterpret_cast<objc::IMP>(+[](AccelEncoder*, objc::SEL) {}));
    objc::register_method(g_cls_accel_enc, "setLabel:", reinterpret_cast<objc::IMP>(+[](AccelEncoder*, objc::SEL, void*) {}));
    objc::register_method(g_cls_accel_enc, "useResource:usage:", reinterpret_cast<objc::IMP>(+[](AccelEncoder*, objc::SEL, void*, uint64_t) {}));
    objc::register_method(g_cls_accel_enc, "useResources:count:usage:", reinterpret_cast<objc::IMP>(+[](AccelEncoder*, objc::SEL, void*, uint64_t, uint64_t) {}));
    objc::register_method(g_cls_accel_enc, "useHeap:", reinterpret_cast<objc::IMP>(+[](AccelEncoder*, objc::SEL, void*) {}));

    objc::register_method(g_cls_device, "accelerationStructureSizesWithDescriptor:", reinterpret_cast<objc::IMP>(&dev_accel_sizes));
    objc::register_method(g_cls_device, "newAccelerationStructureWithSize:", reinterpret_cast<objc::IMP>(&dev_new_accel));
    // The size and alignment an acceleration structure of `size` bytes takes in a heap.
    objc::register_method(g_cls_device, "heapAccelerationStructureSizeAndAlignWithSize:",
        reinterpret_cast<objc::IMP>(+[](CypMTLDevice*, objc::SEL, uint64_t size) -> MTLSizeAndAlign {
            return {(size + 255) & ~255ULL, 256};
        }));
    if (heap_cls) {
        objc::register_method(heap_cls, "newAccelerationStructureWithSize:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL s, uint64_t size) -> void* {
                return dev_new_accel(g_default_device, s, size);
            }));
        objc::register_method(heap_cls, "newAccelerationStructureWithSize:offset:",
            reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL s, uint64_t size, uint64_t) -> void* {
                return dev_new_accel(g_default_device, s, size);
            }));
    }
    objc::register_method(g_cls_cmd_buf, "accelerationStructureCommandEncoder", reinterpret_cast<objc::IMP>(&cb_accel_encoder));

    // Functions by descriptor or with constant values. No shader in either of the game's caches declares a function
    // constant (the caches hold no "function_constant" at all), so the name alone selects the function and the
    // values the game passes have nothing to apply to.
    g_cls_fn_desc = objc::register_class("MTLFunctionDescriptor", nsobj, sizeof(FunctionDesc));
    static const auto fn_desc_dtor = +[](objc::ObjcObject* o) {
        auto* d = static_cast<FunctionDesc*>(o);
        set_retained(d->name, nullptr);
        set_retained(d->specialized_name, nullptr);
        set_retained(d->constant_values, nullptr);
    };
    objc::register_method(g_cls_fn_desc, "init", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL) -> void* {
        construct_defaults(d);
        if (d) objc::set_object_dtor(d, fn_desc_dtor);
        return d;
    }));
    objc::register_class_method(g_cls_fn_desc, "functionDescriptor", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        auto* d = alloc_with_defaults<FunctionDesc>(c);
        objc::set_object_dtor(d, fn_desc_dtor);
        return objc::autorelease_object(d);
    }));
    objc::register_method(g_cls_fn_desc, "setName:", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL, objc::ObjcObject* v) { if (d) set_retained(d->name, v); }));
    objc::register_method(g_cls_fn_desc, "name", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL) -> void* { return d ? d->name : nullptr; }));
    objc::register_method(g_cls_fn_desc, "setSpecializedName:", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL, objc::ObjcObject* v) { if (d) set_retained(d->specialized_name, v); }));
    objc::register_method(g_cls_fn_desc, "specializedName", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL) -> void* { return d ? d->specialized_name : nullptr; }));
    objc::register_method(g_cls_fn_desc, "setConstantValues:", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL, objc::ObjcObject* v) { if (d) set_retained(d->constant_values, v); }));
    objc::register_method(g_cls_fn_desc, "constantValues", reinterpret_cast<objc::IMP>(+[](FunctionDesc* d, objc::SEL) -> void* { return d ? d->constant_values : nullptr; }));
    CYP_RT_PROP(g_cls_fn_desc, FunctionDesc, "setOptions:", "options", uint64_t, options)
    objc::register_method(g_cls_library, "newFunctionWithDescriptor:error:",
        reinterpret_cast<objc::IMP>(+[](CypMTLLibrary* lib, objc::SEL s, FunctionDesc* d, void** err) -> void* {
            if (err) *err = nullptr;
            if (!d || !d->name) return nullptr;
            return lib_new_function_with_name(lib, s, d->name);
        }));
    objc::register_method(g_cls_library, "newFunctionWithName:constantValues:error:",
        reinterpret_cast<objc::IMP>(+[](CypMTLLibrary* lib, objc::SEL s, void* name, void*, void** err) -> void* {
            if (err) *err = nullptr;
            return lib_new_function_with_name(lib, s, name);
        }));
    // The asynchronous form the game's ray tracing pipeline code also uses: the pipeline is built right here and the
    // handler ^(pipelineState, reflection, error) runs before the call returns. The state is the handler's to
    // retain, as with Metal.
    objc::register_method(g_cls_device, "newComputePipelineStateWithFunction:options:completionHandler:",
        reinterpret_cast<objc::IMP>(+[](CypMTLDevice* dev, objc::SEL s, CypMTLFunction* fn, uint64_t, void* block) {
            struct Block {
                void* isa;
                int32_t flags, reserved;
                void (*invoke)(void*, void*, void*, void*);
            };
            void* pso = dev_new_compute_pso(dev, s, fn, nullptr);
            if (auto* b = static_cast<Block*>(block); b && b->invoke) b->invoke(b, pso, nullptr, nullptr);
            if (pso) objc::release_object(static_cast<objc::ObjcObject*>(pso));
        }));

    g_cls_linked = objc::register_class("MTLLinkedFunctions", nsobj, sizeof(LinkedFunctions));
    static const auto linked_dtor = +[](objc::ObjcObject* o) { set_retained(static_cast<LinkedFunctions*>(o)->functions, nullptr); };
    objc::register_method(g_cls_linked, "init", reinterpret_cast<objc::IMP>(+[](LinkedFunctions* l, objc::SEL) -> void* {
        construct_defaults(l);
        if (l) objc::set_object_dtor(l, linked_dtor);
        return l;
    }));
    objc::register_class_method(g_cls_linked, "linkedFunctions", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        auto* l = alloc_with_defaults<LinkedFunctions>(c);
        objc::set_object_dtor(l, linked_dtor);
        return objc::autorelease_object(l);
    }));
    objc::register_method(g_cls_linked, "setFunctions:", reinterpret_cast<objc::IMP>(+[](LinkedFunctions* l, objc::SEL, objc::ObjcObject* v) { if (l) set_retained(l->functions, v); }));
    objc::register_method(g_cls_linked, "functions", reinterpret_cast<objc::IMP>(+[](LinkedFunctions* l, objc::SEL) -> void* { return l ? l->functions : nullptr; }));

    g_cls_fn_handle = objc::register_class("CypMTLFunctionHandle", nsobj, sizeof(FunctionHandle));
    for (auto [cls, name, ctor] : {std::tuple{&g_cls_vft_desc, "MTLVisibleFunctionTableDescriptor", "visibleFunctionTableDescriptor"},
                                   std::tuple{&g_cls_ift_desc, "MTLIntersectionFunctionTableDescriptor", "intersectionFunctionTableDescriptor"}}) {
        *cls = objc::register_class(name, nsobj, sizeof(FunctionTableDesc));
        objc::register_method(*cls, "init", default_init_imp<FunctionTableDesc>());
        objc::register_class_method(*cls, ctor, make_descriptor_imp<FunctionTableDesc>());
        CYP_RT_PROP(*cls, FunctionTableDesc, "setFunctionCount:", "functionCount", uint64_t, function_count)
    }
    g_cls_fn_table = objc::register_class("CypMTLFunctionTable", nsobj, sizeof(FunctionTable));
    objc::register_method(g_cls_fn_table, "setFunction:atIndex:", reinterpret_cast<objc::IMP>(+[](FunctionTable* t, objc::SEL, FunctionHandle* h, uint64_t i) {
        table_set(t, i, h && h->isa == g_cls_fn_handle ? h->id : 0);
    }));
    // An entry served by Metal's own triangle test: no function, the candidate is a hit.
    objc::register_method(g_cls_fn_table, "setOpaqueTriangleIntersectionFunctionWithSignature:atIndex:",
        reinterpret_cast<objc::IMP>(+[](FunctionTable* t, objc::SEL, uint64_t, uint64_t i) { table_set(t, i, 0); }));
    // Buffers bound to the table's functions: the game's intersection functions take everything from the payload.
    objc::register_method(g_cls_fn_table, "setBuffer:offset:atIndex:", reinterpret_cast<objc::IMP>(+[](FunctionTable*, objc::SEL, void* b, uint64_t, uint64_t i) {
        if (b) refuse("a buffer bound to an intersection function table (ignored), index", i);
    }));
    objc::register_method(g_cls_fn_table, "gpuResourceID", reinterpret_cast<objc::IMP>(+[](FunctionTable* t, objc::SEL) -> uint64_t { return t ? t->buf.device_address : 0; }));
    objc::register_method(g_cls_fn_table, "setLabel:", reinterpret_cast<objc::IMP>(+[](FunctionTable*, objc::SEL, void*) {}));

    objc::register_method(g_cls_compute_pso, "functionHandleWithFunction:", reinterpret_cast<objc::IMP>(&pso_function_handle));
    objc::register_method(g_cls_compute_pso, "newVisibleFunctionTableWithDescriptor:", reinterpret_cast<objc::IMP>(&pso_new_table));
    objc::register_method(g_cls_compute_pso, "newIntersectionFunctionTableWithDescriptor:", reinterpret_cast<objc::IMP>(&pso_new_table));
    // The kernel reads its tables and its top-level structure through the ids the game writes into memory; binding
    // them at a buffer index adds nothing here.
    for (const char* sel : {"setIntersectionFunctionTable:atBufferIndex:", "setVisibleFunctionTable:atBufferIndex:",
                            "setAccelerationStructure:atBufferIndex:"}) {
        objc::register_method(g_cls_compute_enc, sel, reinterpret_cast<objc::IMP>(+[](objc::ObjcObject*, objc::SEL, void*, uint64_t) {}));
    }
}
#undef CYP_RT_PROP

}  // namespace rt
}  // namespace
