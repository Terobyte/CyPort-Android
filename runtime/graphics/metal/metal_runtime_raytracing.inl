// Metal acceleration structures on VK_KHR_acceleration_structure. Included by metal_runtime.cpp.
//
// Only what the game calls (tools/metal_sel_scan.py, docs/raytracing.md section 2): primitive structures of
// triangle geometry, instance structures whose instances are MTLIndirectAccelerationStructureInstanceDescriptor
// (type 3) with row-major matrices, build / refit / compacted size / copy-and-compact. Everything else is refused
// with a log line naming it. Active only on a device created with ray queries (VkContext::supports_ray_query()).
namespace {  // the same unnamed namespace as the declarations of these hooks in metal_runtime.cpp
namespace rt {

constexpr uint64_t kAccelGpuIdBase = 0x30000001ULL;  // textures 0x1..., samplers 0x2...

// MTLAccelerationStructureUsage
constexpr uint64_t kUsageRefit = 1, kUsagePreferFastBuild = 2;

struct TriangleGeometryDesc : objc::ObjcObject {
    CypMTLBuffer* vertex_buffer = nullptr;
    uint64_t vertex_offset = 0;
    uint64_t vertex_stride = 0;   // 0 = the format's size
    uint64_t vertex_format = 30;  // MTLAttributeFormatFloat3
    CypMTLBuffer* index_buffer = nullptr;
    uint64_t index_offset = 0;
    uint64_t index_type = 1;  // MTLIndexTypeUInt32
    uint64_t triangle_count = 0;
    bool opaque = true;
    CypMTLBuffer* transform_buffer = nullptr;
    uint64_t transform_offset = 0;
    uint64_t transform_layout = 0;  // MTLMatrixLayoutColumnMajor; the game sets RowMajor (1)
    uint64_t table_offset = 0;      // intersectionFunctionTableOffset (the game never sets it)
};
struct PrimitiveDesc : objc::ObjcObject {
    uint64_t usage = 0;
    objc::ObjcObject* geometries = nullptr;  // retained NSArray of TriangleGeometryDesc
};
struct InstanceDesc : objc::ObjcObject {
    uint64_t usage = 0;
    uint64_t instance_count = 0;
    CypMTLBuffer* instance_buffer = nullptr;
    uint64_t instance_offset = 0;
    uint64_t instance_stride = 0;    // 0 = the descriptor type's size
    uint64_t descriptor_type = 0;    // MTLAccelerationStructureInstanceDescriptorType; the game sets Indirect (3)
    uint64_t matrix_layout = 0;      // the game sets RowMajor (1)
};
struct AccelStruct : objc::ObjcObject {
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    vk::VkAllocatedBuffer storage{};
    uint64_t size = 0;
    uint64_t gpu_id = 0;
    VkDeviceAddress address = 0;
    bool top_level = false;  // set by its first build
    bool built = false;      // a build (or a copy from a built structure) was encoded into it; guarded by g_accel_mtx
    uint64_t built_seq = 0;  // order of top-level builds (newest wins a descriptor slot)
};
struct AccelEncoder : objc::ObjcObject {
    CypMTLCommandBuffer* cmd_buf = nullptr;
};
struct MTLAccelerationStructureSizes {
    uint64_t accelerationStructureSize, buildScratchBufferSize, refitScratchBufferSize;
};

objc::ObjcClass* g_cls_tri_geo = nullptr;
objc::ObjcClass* g_cls_prim_desc = nullptr;
objc::ObjcClass* g_cls_inst_desc = nullptr;
objc::ObjcClass* g_cls_accel = nullptr;
objc::ObjcClass* g_cls_accel_enc = nullptr;

std::mutex g_accel_mtx;                   // guards the table and the query pool below
std::vector<AccelStruct*> g_accel_table;  // index = gpu_id - kAccelGpuIdBase; nullptr = free
std::vector<uint32_t> g_accel_free;
uint64_t g_tlas_builds = 0;
VkQueryPool g_compact_pool = VK_NULL_HANDLE;  // ACCELERATION_STRUCTURE_COMPACTED_SIZE queries, used as a ring
constexpr uint32_t kCompactQueries = 4096;
uint32_t g_compact_next = 0;

bool available() { return g_vk && g_vk->device() != VK_NULL_HANDLE && g_vk->supports_ray_query(); }

// Once per `what`: something the game asked for that this file does not do.
void refuse(const char* what, uint64_t value) {
    static std::mutex mtx;
    static std::unordered_set<std::string> seen;
    std::lock_guard lock(mtx);
    if (!seen.insert(std::string(what) + ":" + std::to_string(value)).second) return;
    CYP_LOGE(kTag, "RT: %s = %llu is not supported (docs/raytracing.md, section 2)", what,
             static_cast<unsigned long long>(value));
}

uint64_t array_count(objc::ObjcObject* arr) {
    if (!arr) return 0;
    return reinterpret_cast<uint64_t (*)(void*, objc::SEL)>(objc::cyp_objc_msgSend)(arr, objc::register_selector("count"));
}
objc::ObjcObject* array_at(objc::ObjcObject* arr, uint64_t i) {
    return static_cast<objc::ObjcObject*>(reinterpret_cast<void* (*)(void*, objc::SEL, uint64_t)>(objc::cyp_objc_msgSend)(
        arr, objc::register_selector("objectAtIndex:"), i));
}

// The acceleration structure a gpuResourceID names (caller holds g_accel_mtx).
AccelStruct* accel_of_locked(uint64_t gpu_id) {
    if (gpu_id < kAccelGpuIdBase || gpu_id - kAccelGpuIdBase >= g_accel_table.size()) return nullptr;
    return g_accel_table[gpu_id - kAccelGpuIdBase];
}

// A Metal descriptor as a Vulkan build. `staging` receives the converted instance array of an instance descriptor
// when `with_data` is set (a build); a size query needs the counts only.
struct Build {
    VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    std::vector<VkAccelerationStructureGeometryKHR> geos;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    std::vector<uint32_t> counts;
    vk::VkAllocatedBuffer staging{};
    bool top_level = false;
};

bool translate(objc::ObjcObject* desc, Build& b, bool with_data) {
    if (!desc) return false;
    uint64_t usage = 0;
    if (desc->isa == g_cls_prim_desc) {
        auto* pd = static_cast<PrimitiveDesc*>(desc);
        usage = pd->usage;
        const uint64_t n = array_count(pd->geometries);
        for (uint64_t i = 0; i < n; ++i) {
            objc::ObjcObject* g = array_at(pd->geometries, i);
            if (!g || g->isa != g_cls_tri_geo) {
                refuse("a geometry descriptor that is not triangle geometry, index", i);
                return false;
            }
            const auto* tg = static_cast<const TriangleGeometryDesc*>(g);
            const MtlVertexFormatInfo vf = mtl_vertex_format_info(tg->vertex_format);
            if (vf.vk == VK_FORMAT_UNDEFINED) {
                refuse("triangle geometry vertexFormat", tg->vertex_format);
                return false;
            }
            if (tg->transform_buffer && tg->transform_layout != 1) {
                refuse("triangle geometry transformationMatrixLayout (only RowMajor)", tg->transform_layout);
                return false;
            }
            const uint64_t stride = tg->vertex_stride ? tg->vertex_stride : 12;
            VkAccelerationStructureGeometryKHR vg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            vg.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            vg.flags = tg->opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
            auto& t = vg.geometry.triangles;
            t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            t.vertexFormat = vf.vk;
            t.vertexStride = stride;
            t.indexType = !tg->index_buffer ? VK_INDEX_TYPE_NONE_KHR
                                            : (tg->index_type == 0 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
            // Metal has no vertex count: the bound is what the buffer holds from the offset on.
            uint64_t max_vertex = tg->triangle_count * 3;
            if (tg->vertex_buffer && tg->vertex_buffer->vk_buf.size > tg->vertex_offset) {
                max_vertex = (tg->vertex_buffer->vk_buf.size - tg->vertex_offset) / stride;
            }
            t.maxVertex = static_cast<uint32_t>(max_vertex ? max_vertex - 1 : 0);
            if (with_data) {
                if (!tg->vertex_buffer || tg->vertex_buffer->vk_buf.device_address == 0) {
                    refuse("triangle geometry without a vertex buffer, index", i);
                    return false;
                }
                t.vertexData.deviceAddress = tg->vertex_buffer->vk_buf.device_address + tg->vertex_offset;
                if (tg->index_buffer) t.indexData.deviceAddress = tg->index_buffer->vk_buf.device_address + tg->index_offset;
            }
            // Vulkan sizes a build by whether there is a transform, not by its address.
            if (tg->transform_buffer) {
                t.transformData.deviceAddress = tg->transform_buffer->vk_buf.device_address + tg->transform_offset;
            }
            b.geos.push_back(vg);
            b.ranges.push_back({static_cast<uint32_t>(tg->triangle_count), 0, 0, 0});
            b.counts.push_back(static_cast<uint32_t>(tg->triangle_count));
        }
        b.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        // Metal compacts any primitive structure on request, so every one is built to allow it.
        b.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    } else if (desc->isa == g_cls_inst_desc) {
        auto* id = static_cast<InstanceDesc*>(desc);
        usage = id->usage;
        if (id->descriptor_type != 3) {
            refuse("instanceDescriptorType (only Indirect)", id->descriptor_type);
            return false;
        }
        if (id->matrix_layout != 1) {
            refuse("instanceTransformationMatrixLayout (only RowMajor)", id->matrix_layout);
            return false;
        }
        VkAccelerationStructureGeometryKHR vg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        vg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        vg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        const uint32_t count = static_cast<uint32_t>(id->instance_count);
        if (with_data && count != 0) {
            // MTLIndirectAccelerationStructureInstanceDescriptor (72 bytes): float[12] row-major 3x4 transform,
            // u32 options, u32 mask, u32 intersectionFunctionTableOffset, u32 userID, u64 accelerationStructureID.
            // VkAccelerationStructureInstanceKHR (64 bytes): the same transform, 24-bit custom index + 8-bit mask,
            // 24-bit shader binding table offset + 8-bit flags, u64 device address. The option bits (disable
            // culling 1, counter-clockwise front 2, opaque 4, non-opaque 8) have the same values in both.
            // The instance buffer is read here, on the CPU, when the build is encoded: the game must have written
            // it by then (it does on a Mac too, unless a shader fills it; that case would show up as garbage).
            const uint64_t stride = id->instance_stride ? id->instance_stride : 72;
            // A Private instance buffer has no host mapping since M2 (phase 3): mapped here on first use.
            CypMTLBuffer* src_buf = const_cast<CypMTLBuffer*>(id->instance_buffer);
            const void* src_map = src_buf ? g_vk->map_lazily(src_buf->vk_buf) : nullptr;
            if (!src_buf || !src_map || id->instance_offset + stride * count > src_buf->vk_buf.size) {
                refuse("instance descriptor buffer missing, unmapped or too small for instanceCount", count);
                return false;
            }
            if (!g_vk->create_buffer(sizeof(VkAccelerationStructureInstanceKHR) * count, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, b.staging) ||
                !b.staging.mapped) {
                CYP_LOGE(kTag, "RT: no memory for %u converted instances", count);
                return false;
            }
            const uint8_t* src = static_cast<const uint8_t*>(src_map) + id->instance_offset;
            auto* dst = static_cast<VkAccelerationStructureInstanceKHR*>(b.staging.mapped);
            uint32_t unknown = 0, wide_ids = 0;
            std::lock_guard lock(g_accel_mtx);
            for (uint32_t i = 0; i < count; ++i, src += stride) {
                uint32_t f[4];
                uint64_t as_id;
                std::memcpy(f, src + 48, 16);
                std::memcpy(&as_id, src + 64, 8);
                VkAccelerationStructureInstanceKHR vi{};
                std::memcpy(&vi.transform, src, 48);
                vi.flags = f[0] & 0xF;
                vi.mask = f[1] & 0xFF;
                vi.instanceShaderBindingTableRecordOffset = f[2] & 0xFFFFFF;
                vi.instanceCustomIndex = f[3] & 0xFFFFFF;
                wide_ids += f[3] > 0xFFFFFF;
                const AccelStruct* blas = accel_of_locked(as_id);
                vi.accelerationStructureReference = blas ? blas->address : 0;  // 0 = an inactive instance
                unknown += as_id != 0 && !blas;
                dst[i] = vi;
            }
            if (unknown) refuse("instances naming an acceleration structure that does not exist, count", unknown);
            if (wide_ids) refuse("instance userID above 24 bits (Vulkan keeps 24), count", wide_ids);
            vg.geometry.instances.data.deviceAddress = b.staging.device_address;
        }
        b.geos.push_back(vg);
        b.ranges.push_back({count, 0, 0, 0});
        b.counts.push_back(count);
        b.info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        b.top_level = true;
    } else {
        refuse("an acceleration structure descriptor of an unknown class", 0);
        return false;
    }
    if (usage & kUsageRefit) b.info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    b.info.flags |= (usage & kUsagePreferFastBuild) ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
                                                    : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    b.info.geometryCount = static_cast<uint32_t>(b.geos.size());
    b.info.pGeometries = b.geos.data();
    return true;
}

MTLAccelerationStructureSizes dev_accel_sizes(CypMTLDevice*, objc::SEL, objc::ObjcObject* desc) {
    Build b;
    if (!available() || !translate(desc, b, false)) return {0, 0, 0};
    VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(g_vk->device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b.info,
                                            b.counts.data(), &sz);
    // The scratch buffer is the game's, at an offset of its choice: the build rounds the address up to the
    // device's alignment, so the sizes it is told include that slack.
    const uint64_t slack = g_vk->accel_scratch_alignment();
    return {sz.accelerationStructureSize, sz.buildScratchSize + slack, sz.updateScratchSize + slack};
}

void accel_dtor(objc::ObjcObject* obj) {
    auto* a = static_cast<AccelStruct*>(obj);
    {
        std::lock_guard lock(g_accel_mtx);
        if (a->gpu_id >= kAccelGpuIdBase && a->gpu_id - kAccelGpuIdBase < g_accel_table.size()) {
            g_accel_table[a->gpu_id - kAccelGpuIdBase] = nullptr;
            g_accel_free.push_back(static_cast<uint32_t>(a->gpu_id - kAccelGpuIdBase));
        }
    }
    if (a->handle == VK_NULL_HANDLE && a->storage.buffer == VK_NULL_HANDLE) return;
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    d.buf = a->storage;
    d.accel = a->handle;
    std::lock_guard lock(g_release_mtx);
    g_releases.push_back(std::move(d));
}

// -[MTLDevice newAccelerationStructureWithSize:] (also on MTLHeap). The kind is not known yet: Vulkan's generic
// type leaves it to the first build.
void* dev_new_accel(CypMTLDevice*, objc::SEL, uint64_t size) {
    if (!available() || size == 0) {
        CYP_LOGE(kTag, "RT: newAccelerationStructureWithSize:%llu refused (ray queries %s)",
                 static_cast<unsigned long long>(size), available() ? "on" : "off");
        return nullptr;
    }
    auto* a = alloc_with_defaults<AccelStruct>(g_cls_accel);
    a->size = size;
    if (!g_vk->create_buffer(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, a->storage)) {
        CYP_LOGE(kTag, "RT: no memory for an acceleration structure of %llu bytes", static_cast<unsigned long long>(size));
        objc::release_object(a);
        return nullptr;
    }
    VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = a->storage.buffer;
    ci.size = size;
    ci.type = VK_ACCELERATION_STRUCTURE_TYPE_GENERIC_KHR;
    if (vkCreateAccelerationStructureKHR(g_vk->device(), &ci, nullptr, &a->handle) != VK_SUCCESS) {
        CYP_LOGE(kTag, "RT: vkCreateAccelerationStructureKHR failed for %llu bytes", static_cast<unsigned long long>(size));
        g_vk->destroy_buffer(a->storage);
        objc::release_object(a);
        return nullptr;
    }
    VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    ai.accelerationStructure = a->handle;
    a->address = vkGetAccelerationStructureDeviceAddressKHR(g_vk->device(), &ai);
    {
        std::lock_guard lock(g_accel_mtx);
        uint32_t idx;
        if (!g_accel_free.empty()) {
            idx = g_accel_free.back();
            g_accel_free.pop_back();
        } else {
            idx = static_cast<uint32_t>(g_accel_table.size());
            g_accel_table.push_back(nullptr);
        }
        g_accel_table[idx] = a;
        a->gpu_id = kAccelGpuIdBase + idx;
    }
    objc::set_object_dtor(a, &accel_dtor);
    return a;
}

void* cb_accel_encoder(CypMTLCommandBuffer* cb, objc::SEL) {
    auto* e = static_cast<AccelEncoder*>(objc::alloc_object(g_cls_accel_enc, sizeof(AccelEncoder)));
    e->cmd_buf = cb;
    if (cb) {
        RecGuard rg(cb);
        flush_compute_writes_locked(cb);  // the buffers a build reads may have been written by dispatches / copies
        ++cb->enc_since_rp;
    }
    return adopt_cb_transient(cb, e);
}

bool encoder_ready(const AccelEncoder* e, const char* what) {
    if (available() && e && e->cmd_buf && e->cmd_buf->cmd != VK_NULL_HANDLE) return true;
    refuse(what, 0);
    return false;
}

// What the game asks to be built, once per 10 s while it builds anything. The sizes decide what a driver has to
// carry: Turnip's A8xx stack builds a structure correctly up to 8192 leaves and hangs above (docs/raytracing.md,
// section 4), so the counts above that line are the part of the scene such a driver cannot take as it is.
constexpr uint32_t kTurnipLeafLimit = 8192;
void note_build(const Build& b, bool refit) {
    struct Stats {
        uint64_t blas_builds = 0, blas_refits = 0, triangles = 0, blas_large = 0, tlas_builds = 0, tlas_large = 0;
        uint32_t blas_max = 0, geos_max = 0, tlas_last = 0, tlas_max = 0;
    };
    static Stats s;
    static std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    uint64_t leaves = 0;
    for (uint32_t c : b.counts) leaves += c;
    std::lock_guard lock(g_accel_mtx);
    if (b.top_level) {
        ++s.tlas_builds;
        s.tlas_last = static_cast<uint32_t>(leaves);
        s.tlas_max = std::max(s.tlas_max, s.tlas_last);
        s.tlas_large += leaves > kTurnipLeafLimit;
    } else {
        ++(refit ? s.blas_refits : s.blas_builds);
        s.triangles += leaves;
        s.blas_max = std::max(s.blas_max, static_cast<uint32_t>(leaves));
        s.geos_max = std::max(s.geos_max, static_cast<uint32_t>(b.counts.size()));
        s.blas_large += leaves > kTurnipLeafLimit;
    }
    const auto now = std::chrono::steady_clock::now();
    const double sec = std::chrono::duration<double>(now - since).count();
    if (sec < 10.0) return;
    CYP_LOGI(kTag, "RT structures %.1fs: bottom-level %llu builds + %llu refits, %llu triangles (largest %u, %llu "
             "above %u, up to %u geometries) | top-level %llu builds, %u instances in the last, largest %u (%llu "
             "above %u)", sec, static_cast<unsigned long long>(s.blas_builds),
             static_cast<unsigned long long>(s.blas_refits), static_cast<unsigned long long>(s.triangles), s.blas_max,
             static_cast<unsigned long long>(s.blas_large), kTurnipLeafLimit, s.geos_max,
             static_cast<unsigned long long>(s.tlas_builds), s.tlas_last, s.tlas_max,
             static_cast<unsigned long long>(s.tlas_large), kTurnipLeafLimit);
    s = Stats{};
    since = now;
}

// Acceleration-structure work as a GPU unit of its own (diagnosis 2026-12-01, docs/workarounds.md section 23). Before,
// a build, refit, copy or size query had no breadcrumb: its GPU time went to the next dispatch / render pass in the
// "GPU top" rows, and when the driver hung inside a build the DEVICE_LOST dump blamed that unit's shader (on DD-Turnip
// v1.0.0 cs:1f1b7b125ade, a plain scatter, which then counted towards running as a stub). Each operation is now a
// unit whose description starts with "accel <kind> <level>": profile_unit_key gives each kind one row, and
// dump_breadcrumbs never auto-disables a shader for a hang in or right behind one. `trace_item` names the kind in the
// command buffer's fault trace ("Last 8 submitted command buffers"; consecutive equal items collapse). `stages`: where
// the recorded command runs; in forensic mode the breadcrumb's slot write waits for them, so a landed breadcrumb means
// the operation finished. Caller holds the command buffer's RecGuard.
void accel_unit_locked(CypMTLCommandBuffer* cb, VkPipelineStageFlags stages, const char* trace_item, std::string desc)
    CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    trace_cb(cb, trace_item);
    cb->last_traced_pso.store(nullptr, std::memory_order_relaxed);  // the next dispatch names its shader again
    if (!bc_wanted(cb)) return;
    if (g_bc_forensic) {
        vkCmdPipelineBarrier(cb->cmd, stages, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
    }
    breadcrumb(cb, cb->cmd, std::move(desc));
}

// Once per kind: work on a structure that no build was encoded for before it (recording order; the driver reads an
// empty or stale structure), or a build into memory smaller than the driver asks for.
void warn_accel_once(const char* kind, const std::string& detail) {
    static std::mutex mtx;
    static std::unordered_set<std::string> seen;
    {
        std::lock_guard lock(mtx);
        if (!seen.insert(kind).second) return;
    }
    CYP_LOGE(kTag, "RT: %s (%s); logged once", kind, detail.c_str());
}

// build (src == nullptr) or refit of `dst` from `src`.
void encode_build(AccelEncoder* e, AccelStruct* src, AccelStruct* dst, objc::ObjcObject* desc, CypMTLBuffer* scratch,
                  uint64_t scratch_offset) {
    if (!encoder_ready(e, "acceleration structure build outside a command buffer") || !dst || !scratch) return;
    Build b;
    if (!translate(desc, b, true)) return;
    note_build(b, src != nullptr);
    const uint64_t align = g_vk->accel_scratch_alignment();
    b.info.mode = src ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    b.info.srcAccelerationStructure = src ? src->handle : VK_NULL_HANDLE;
    b.info.dstAccelerationStructure = dst->handle;
    b.info.scratchData.deviceAddress = (scratch->vk_buf.device_address + scratch_offset + align - 1) / align * align;
    // What the driver needs against what the game gave (the game sizes both from dev_accel_sizes): a build past the
    // end of either writes into other memory.
    VkAccelerationStructureBuildSizesInfoKHR need{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(g_vk->device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b.info,
                                            b.counts.data(), &need);
    const uint64_t scratch_used = b.info.scratchData.deviceAddress - scratch->vk_buf.device_address;
    const uint64_t scratch_have = scratch->vk_buf.size > scratch_used ? scratch->vk_buf.size - scratch_used : 0;
    const uint64_t scratch_need = src ? need.updateScratchSize : need.buildScratchSize;
    uint64_t leaves = 0;
    for (uint32_t c : b.counts) leaves += c;
    bool src_built = true;
    if (src) {
        std::lock_guard lock(g_accel_mtx);
        src_built = src->built;
    }
    char txt[288];
    std::snprintf(txt, sizeof(txt), "accel %s %s id=0x%llx", src ? "refit" : "build", b.top_level ? "TLAS" : "BLAS",
                  static_cast<unsigned long long>(dst->gpu_id));
    std::string desc_str = txt;
    if (src && src != dst) {
        std::snprintf(txt, sizeof(txt), " from=0x%llx", static_cast<unsigned long long>(src->gpu_id));
        desc_str += txt;
    }
    std::snprintf(txt, sizeof(txt), " %s=%llu geos=%zu flags=0x%x struct=%llu/%llu scratch=%llu/%llu%s%s%s",
                  b.top_level ? "instances" : "tris", static_cast<unsigned long long>(leaves), b.counts.size(),
                  static_cast<unsigned>(b.info.flags), static_cast<unsigned long long>(need.accelerationStructureSize),
                  static_cast<unsigned long long>(dst->size), static_cast<unsigned long long>(scratch_need),
                  static_cast<unsigned long long>(scratch_have), leaves == 0 ? " EMPTY" : "",
                  need.accelerationStructureSize > dst->size || scratch_need > scratch_have ? " TOO SMALL" : "",
                  src_built ? "" : " SOURCE NEVER BUILT");
    desc_str += txt;
    if (need.accelerationStructureSize > dst->size) warn_accel_once("a build into a structure smaller than it needs", desc_str);
    if (scratch_need > scratch_have) warn_accel_once("a build with less scratch memory than it needs", desc_str);
    if (!src_built) warn_accel_once("a refit of a structure no build was encoded for", desc_str);
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = b.ranges.data();
    {
        RecGuard rg(e->cmd_buf);
        flush_compute_writes_locked(e->cmd_buf);
        vkCmdBuildAccelerationStructuresKHR(e->cmd_buf->cmd, 1, &b.info, &ranges);
        // Later commands of this command buffer read the structure (a top-level build its instances' structures,
        // a dispatch the top level), and the next build may reuse the scratch memory.
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                           VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(e->cmd_buf->cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        accel_unit_locked(e->cmd_buf, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                          b.top_level ? (src ? "as:tlas-refit" : "as:tlas-build") : (src ? "as:blas-refit" : "as:blas-build"),
                          std::move(desc_str));
    }
    if (b.staging.buffer != VK_NULL_HANDLE) {  // the converted instances live until the GPU has run the build
        DeferredRelease d;
        d.ticket = make_retire_ticket();
        d.buf = b.staging;
        std::lock_guard lock(g_release_mtx);
        g_releases.push_back(std::move(d));
    }
    std::lock_guard lock(g_accel_mtx);
    dst->built = true;
    if (b.top_level) {
        dst->top_level = true;
        dst->built_seq = ++g_tlas_builds;
    }
}

void enc_build(AccelEncoder* e, objc::SEL, AccelStruct* dst, objc::ObjcObject* desc, CypMTLBuffer* scratch, uint64_t off) {
    encode_build(e, nullptr, dst, desc, scratch, off);
}
void enc_refit(AccelEncoder* e, objc::SEL, AccelStruct* src, objc::ObjcObject* desc, AccelStruct* dst,
               CypMTLBuffer* scratch, uint64_t off) {
    if (!src) return;
    encode_build(e, src, dst ? dst : src, desc, scratch, off);  // destination nil = refit in place
}

// writeCompactedAccelerationStructureSize:toBuffer:offset:sizeDataType: - the size lands in the buffer when the GPU
// gets there, as on Metal: a query, then a copy of its result.
void enc_write_compacted(AccelEncoder* e, objc::SEL, AccelStruct* a, CypMTLBuffer* buf, uint64_t offset, uint64_t data_type) {
    if (!encoder_ready(e, "compacted size query outside a command buffer") || !a || !buf) return;
    const bool wide = data_type == 0x55;  // MTLDataTypeULong (the game); MTLDataTypeUInt = 0x21
    if (!wide && data_type != 0x21) {
        refuse("writeCompactedAccelerationStructureSize sizeDataType", data_type);
        return;
    }
    uint32_t query;
    {
        std::lock_guard lock(g_accel_mtx);
        if (g_compact_pool == VK_NULL_HANDLE) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
            qi.queryCount = kCompactQueries;
            if (vkCreateQueryPool(g_vk->device(), &qi, nullptr, &g_compact_pool) != VK_SUCCESS) {
                CYP_LOGE(kTag, "RT: vkCreateQueryPool(compacted size) failed");
                g_compact_pool = VK_NULL_HANDLE;
                return;
            }
        }
        query = g_compact_next;
        g_compact_next = (g_compact_next + 1) % kCompactQueries;
    }
    bool built, top_level;
    {
        std::lock_guard lock(g_accel_mtx);
        built = a->built;
        top_level = a->top_level;
    }
    char txt[128];
    std::snprintf(txt, sizeof(txt), "accel size-query %s id=0x%llx%s", top_level ? "TLAS" : "BLAS",
                  static_cast<unsigned long long>(a->gpu_id), built ? "" : " NEVER BUILT");
    if (!built) warn_accel_once("a compacted-size query of a structure no build was encoded for", txt);
    uint64_t wb, we;
    xfer_range(buf->vk_buf, offset, wide ? 8 : 4, wb, we);
    RecGuard rg(e->cmd_buf);
    flush_compute_writes_locked(e->cmd_buf);
    vkCmdResetQueryPool(e->cmd_buf->cmd, g_compact_pool, query, 1);
    vkCmdWriteAccelerationStructuresPropertiesKHR(e->cmd_buf->cmd, 1, &a->handle,
                                                  VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, g_compact_pool, query);
    // The copy of the result is a transfer write into the game's buffer, ordered and made visible like the blit
    // encoder's buffer copies.
    xfer_begin_locked(e->cmd_buf, 0, 0, wb, we);
    vkCmdCopyQueryPoolResults(e->cmd_buf->cmd, g_compact_pool, query, 1, buf->vk_buf.buffer, offset, wide ? 8 : 4,
                              (wide ? VK_QUERY_RESULT_64_BIT : 0) | VK_QUERY_RESULT_WAIT_BIT);
    accel_unit_locked(e->cmd_buf, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      "as:size-query", txt);
}

void enc_copy(AccelEncoder* e, AccelStruct* src, AccelStruct* dst, bool compact) {
    if (!encoder_ready(e, "acceleration structure copy outside a command buffer") || !src || !dst) return;
    VkCopyAccelerationStructureInfoKHR ci{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
    ci.src = src->handle;
    ci.dst = dst->handle;
    ci.mode = compact ? VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR : VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR;
    bool src_built, src_top;
    {
        std::lock_guard lock(g_accel_mtx);
        src_built = src->built;
        src_top = src->top_level;
    }
    char txt[160];
    std::snprintf(txt, sizeof(txt), "accel %s %s id=0x%llx from=0x%llx size=%llu->%llu%s", compact ? "compact" : "clone",
                  src_top ? "TLAS" : "BLAS", static_cast<unsigned long long>(dst->gpu_id),
                  static_cast<unsigned long long>(src->gpu_id), static_cast<unsigned long long>(src->size),
                  static_cast<unsigned long long>(dst->size), src_built ? "" : " SOURCE NEVER BUILT");
    if (!src_built) warn_accel_once("a copy from a structure no build was encoded for", txt);
    {
        RecGuard rg(e->cmd_buf);
        vkCmdCopyAccelerationStructureKHR(e->cmd_buf->cmd, &ci);
        accel_unit_locked(e->cmd_buf, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                          compact ? "as:compact" : "as:clone", txt);
    }
    std::lock_guard lock(g_accel_mtx);
    dst->built = src->built;
    dst->top_level = src->top_level;
    if (dst->top_level) dst->built_seq = ++g_tlas_builds;
}

// The top-level structures for the descriptor array of ray tracing pipelines (metal_shaders.hpp, kRtAccelSlots):
// slot = gpuResourceID & (kRtAccelSlots - 1). An empty slot gets the newest top-level structure (with one scene
// structure alive, whatever id it has is found). Returns false when there is none at all.
bool top_level_slots(VkAccelerationStructureKHR out[kRtAccelSlots]) {
    std::lock_guard lock(g_accel_mtx);
    const AccelStruct* slot[kRtAccelSlots] = {};
    const AccelStruct* newest = nullptr;
    for (const AccelStruct* a : g_accel_table) {
        if (!a || !a->top_level) continue;
        const AccelStruct*& s = slot[a->gpu_id & (kRtAccelSlots - 1)];
        if (s) refuse("two live top-level structures share a descriptor slot, slot", a->gpu_id & (kRtAccelSlots - 1));
        if (!s || a->built_seq > s->built_seq) s = a;
        if (!newest || a->built_seq > newest->built_seq) newest = a;
    }
    if (!newest) return false;
    for (uint32_t i = 0; i < kRtAccelSlots; ++i) out[i] = (slot[i] ? slot[i] : newest)->handle;
    return true;
}

#include "metal_runtime_raytracing_pipeline.inl"
