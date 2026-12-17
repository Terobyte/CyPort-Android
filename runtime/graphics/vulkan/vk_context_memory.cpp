#include "vk_context.hpp"

#ifdef __ANDROID__
#include <unistd.h>
#endif

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

#include "../../core/logger.hpp"
#include "gpu_allocator.hpp"
#include "vk_context_result.hpp"

namespace cyport::gfx::vk {
namespace {
constexpr const char* kTag = "CYP_VK";

// GpuAllocator's reserve thread: its vkAllocateMemory / vkFreeMemory are background work (VkContext::note_alloc_call).
thread_local bool t_background_alloc = false;

// Bytes a sub-allocated resource holds in its block (GpuAllocator rounds every range up to its granule).
VkDeviceSize pooled_bytes(VkDeviceSize req_size) {
    return (std::max<VkDeviceSize>(1, req_size) + GpuAllocator::kGranule - 1) & ~(GpuAllocator::kGranule - 1);
}
}  // namespace

void VkContext::note_alloc_call(AllocKind kind, uint64_t bytes, uint32_t mem_type, int64_t t0, int64_t t1,
                                bool is_free) {
    const uint64_t d = t1 > t0 ? static_cast<uint64_t>(t1 - t0) : 0;
    const int k = kind < kAllocKinds ? kind : kAllocBlock;
    if (!t_background_alloc) alloc_busy_ns_.fetch_add(d, std::memory_order_relaxed);
    std::lock_guard lk(alloc_stats_mtx_);
    AllocWindow& w = alloc_win_;
    if (t_background_alloc) {
        ++w.bg_n;
        w.bg_ns += d;
    }
    if (is_free) {
        ++w.free_n[k];
        w.free_ns[k] += d;
        w.free_max_ns = std::max(w.free_max_ns, d);
    } else {
        ++w.n[k];
        w.ns[k] += d;
        w.bytes[k] += bytes;
        w.max_ns = std::max(w.max_ns, d);
        static constexpr uint64_t kTimeEdges[kAllocTimeBuckets - 1] = {100'000, 500'000, 2'000'000, 8'000'000,
                                                                       32'000'000};
        int tb = 0;
        while (tb < kAllocTimeBuckets - 1 && d >= kTimeEdges[tb]) ++tb;
        ++w.time_hist[tb];
        static constexpr uint64_t kSizeEdges[kAllocSizeBuckets - 1] = {64ULL << 10, 1ULL << 20, 4ULL << 20,
                                                                       16ULL << 20, 64ULL << 20};
        int sb = 0;
        while (sb < kAllocSizeBuckets - 1 && bytes >= kSizeEdges[sb]) ++sb;
        ++w.size_hist[sb];
        w.size_ns[sb] += d;
    }
    if (d < 2'000'000) return;
    AllocSlow s;
    s.end_ns = t1;
    s.us = static_cast<uint32_t>(std::min<uint64_t>(d / 1000, UINT32_MAX));
    s.bytes = bytes;
    s.kind = static_cast<uint8_t>(k);
    s.mem_type = static_cast<uint8_t>(std::min<uint32_t>(mem_type, 255));
    s.is_free = is_free;
#ifdef __ANDROID__
    s.tid = static_cast<int>(gettid());
#endif
    if (w.slow.size() < kAllocSlowKept) {
        w.slow.push_back(s);
        return;
    }
    // Keep the longest: replace the shortest kept one.
    size_t lo = 0;
    for (size_t i = 1; i < w.slow.size(); ++i) {
        if (w.slow[i].us < w.slow[lo].us) lo = i;
    }
    if (w.slow[lo].us < s.us) w.slow[lo] = s;
}

VkContext::AllocWindow VkContext::take_alloc_window() {
    std::lock_guard lk(alloc_stats_mtx_);
    AllocWindow w = std::move(alloc_win_);
    alloc_win_ = AllocWindow{};
    return w;
}

VkResult VkContext::alloc_memory(const VkMemoryAllocateInfo& mai, VkDeviceMemory& out, AllocKind kind) {
    const int64_t t0 = steady_ns();
    const VkResult r = vkAllocateMemory(device_, &mai, nullptr, &out);
    note_alloc_call(kind, mai.allocationSize, mai.memoryTypeIndex, t0, steady_ns(), false);
    return r;
}

void VkContext::free_memory(VkDeviceMemory mem, VkDeviceSize bytes, AllocKind kind) {
    const int64_t t0 = steady_ns();
    vkFreeMemory(device_, mem, nullptr);
    note_alloc_call(kind, bytes, 255, t0, steady_ns(), true);
}

uint32_t VkContext::find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags props) const {
    for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) && ((mem_props_.memoryTypes[i].propertyFlags & props) == props)) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool VkContext::create_buffer(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    VkMemoryPropertyFlags mem_props,
    VkAllocatedBuffer& out_buf,
    const MemoryPlacer* placer) {
    if (size == 0) size = 16;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage | (has_bda_ ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
    // With ray queries any buffer of the game may be the vertex / index / transform / instance input of an
    // acceleration structure build; Metal has no usage to announce it.
    if (has_ray_query_ && !(usage & VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR)) {
        bci.usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (vkCreateBuffer(device_, &bci, nullptr, &out_buf.buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, out_buf.buffer, &req);
    // Constant buffers as UBOs (EXP): the runtime binds a buffer at its address rounded down to 256 bytes, which must
    // not fall before the buffer's start.
    if (ubo_cbuffers_ && (usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) {
        req.alignment = std::max<VkDeviceSize>(req.alignment, 256);
    }
    uint32_t mem_type = find_memory_type(req.memoryTypeBits, mem_props);
    if (mem_type == UINT32_MAX) {
        mem_type = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    if (mem_type == UINT32_MAX) {
        vkDestroyBuffer(device_, out_buf.buffer, nullptr);
        out_buf.buffer = VK_NULL_HANDLE;
        return false;
    }

    out_buf.suballoc = 0;
    out_buf.lazily_mapped = false;
    out_buf.host_mappable = (memory_type_flags(mem_type) & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    if (placer && placer->place) {
        MemoryPlaceRequest pr;
        pr.handle = reinterpret_cast<uint64_t>(out_buf.buffer);
        pr.req = req;
        pr.mem_type = mem_type;
        pr.is_buffer = true;
        pr.need_map = (mem_props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
        MemoryPlacement pl;
        if (placer->place(placer->ctx, pr, pl)) {
            if ((!pr.need_map || pl.mapped) &&
                vkBindBufferMemory(device_, out_buf.buffer, pl.memory, pl.offset) == VK_SUCCESS) {
                out_buf.memory = VK_NULL_HANDLE;  // the placer's
                out_buf.size = size;
                out_buf.alloc_bytes = req.size;
                out_buf.mapped = pl.mapped;
                if (has_bda_) {
                    VkBufferDeviceAddressInfo bda_info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
                    bda_info.buffer = out_buf.buffer;
                    out_buf.device_address = vkGetBufferDeviceAddress(device_, &bda_info);
                }
                return true;
            }
            if (placer->cancel) placer->cancel(placer->ctx, pr.handle);
            // A failed bind leaves the buffer unbound: a dedicated allocation below.
        }
    }

    // A buffer that is not bound, or asked for host-visible memory and has no mapping, is no buffer: many callers
    // write through `mapped` without checking it.
    const bool host_visible = (mem_props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    if (allocator_) {
        GpuAllocator::Allocation a;
        if (allocator_->allocate(GpuAllocator::kLinear, mem_type, host_visible, req, a)) {
            if ((!host_visible || a.mapped) &&
                vkBindBufferMemory(device_, out_buf.buffer, a.memory, a.offset) == VK_SUCCESS) {
                out_buf.memory = VK_NULL_HANDLE;  // the allocator's block
                out_buf.suballoc = a.handle;
                out_buf.size = size;
                out_buf.alloc_bytes = req.size;
                out_buf.mapped = a.mapped;
                mem_buffers_.fetch_add(req.size, std::memory_order_relaxed);
                if (a.mapped) mem_buffers_mapped_.fetch_add(req.size, std::memory_order_relaxed);
                mem_pool_used_.fetch_add(a.size, std::memory_order_relaxed);
                if (has_bda_) {
                    VkBufferDeviceAddressInfo bda_info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
                    bda_info.buffer = out_buf.buffer;
                    out_buf.device_address = vkGetBufferDeviceAddress(device_, &bda_info);
                }
                return true;
            }
            allocator_->release(a.handle);  // not bound: a dedicated allocation below
        }
    }

    VkMemoryAllocateFlagsInfo flags_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = mem_type;
    if (has_bda_) mai.pNext = &flags_info;

    if (alloc_memory(mai, out_buf.memory, kAllocBuffer) != VK_SUCCESS) {
        vkDestroyBuffer(device_, out_buf.buffer, nullptr);
        out_buf.buffer = VK_NULL_HANDLE;
        return false;
    }
    const VkResult bind_res = vkBindBufferMemory(device_, out_buf.buffer, out_buf.memory, 0);
    void* mapped = nullptr;
    const VkResult map_res = bind_res == VK_SUCCESS && host_visible
                                 ? vkMapMemory(device_, out_buf.memory, 0, size, 0, &mapped)
                                 : VK_SUCCESS;
    if (bind_res != VK_SUCCESS || map_res != VK_SUCCESS || (host_visible && !mapped)) {
        const VkResult bad = bind_res != VK_SUCCESS ? bind_res : map_res;
        CYP_LOGE(kTag, "create_buffer: %s failed: %s (%d), %llu bytes, memory type %u, usage 0x%x",
                 bind_res != VK_SUCCESS ? "vkBindBufferMemory" : "vkMapMemory", result_name(bad), static_cast<int>(bad),
                 static_cast<unsigned long long>(req.size), mem_type, static_cast<unsigned>(bci.usage));
        vkDestroyBuffer(device_, out_buf.buffer, nullptr);
        free_memory(out_buf.memory, req.size, kAllocBuffer);
        out_buf.buffer = VK_NULL_HANDLE;
        out_buf.memory = VK_NULL_HANDLE;
        return false;
    }
    out_buf.size = size;
    out_buf.alloc_bytes = req.size;
    out_buf.mapped = mapped;
    mem_buffers_.fetch_add(req.size, std::memory_order_relaxed);
    if (host_visible) mem_buffers_mapped_.fetch_add(req.size, std::memory_order_relaxed);
    if (has_bda_) {
        VkBufferDeviceAddressInfo bda_info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        bda_info.buffer = out_buf.buffer;
        out_buf.device_address = vkGetBufferDeviceAddress(device_, &bda_info);
    }
    return true;
}

void VkContext::destroy_buffer(VkAllocatedBuffer& buf) {
    if (device_ == VK_NULL_HANDLE) return;
    const bool own_memory = buf.memory != VK_NULL_HANDLE;
    const VkDeviceSize bytes = buf.alloc_bytes;
    if ((own_memory || buf.suballoc != 0) && bytes != 0) {
        mem_buffers_.fetch_sub(bytes, std::memory_order_relaxed);
        if (buf.mapped && !buf.lazily_mapped) mem_buffers_mapped_.fetch_sub(bytes, std::memory_order_relaxed);
    }
    if (buf.mapped) {
        // A placed or sub-allocated buffer (memory == null) points into its block's mapping: nothing of its own to
        // unmap.
        if (own_memory) vkUnmapMemory(device_, buf.memory);
        buf.mapped = nullptr;
    }
    if (buf.buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(device_, buf.buffer, nullptr);
        buf.buffer = VK_NULL_HANDLE;
    }
    if (buf.suballoc != 0) {
        if (allocator_) allocator_->release(buf.suballoc);
        mem_pool_used_.fetch_sub(pooled_bytes(bytes), std::memory_order_relaxed);
        buf.suballoc = 0;
    }
    if (own_memory) {
        // On the allocator's thread when it runs: vkFreeMemory of a large allocation takes milliseconds.
        if (allocator_) {
            allocator_->queue_free(buf.memory, bytes, kAllocBuffer);
        } else {
            free_memory(buf.memory, bytes, kAllocBuffer);
        }
        buf.memory = VK_NULL_HANDLE;
    }
    buf.alloc_bytes = 0;
    buf.lazily_mapped = false;
}

bool VkContext::allocate_pool_block(VkDeviceSize size, uint32_t mem_type, VkDeviceMemory& out) {
    out = VK_NULL_HANDLE;
    if (device_ == VK_NULL_HANDLE || size == 0 || mem_type >= mem_props_.memoryTypeCount) return false;
    VkMemoryAllocateFlagsInfo flags_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = size;
    mai.memoryTypeIndex = mem_type;
    if (has_bda_) mai.pNext = &flags_info;
    if (alloc_memory(mai, out, kAllocPool) != VK_SUCCESS) {
        out = VK_NULL_HANDLE;
        return false;
    }
    mem_pool_blocks_.fetch_add(size, std::memory_order_relaxed);
    return true;
}

void VkContext::free_pool_block(VkDeviceMemory mem, VkDeviceSize size, bool /*mapped: unmapped by the caller*/) {
    if (device_ == VK_NULL_HANDLE || mem == VK_NULL_HANDLE) return;
    free_memory(mem, size, kAllocPool);
    mem_pool_blocks_.fetch_sub(std::min<uint64_t>(size, mem_pool_blocks_.load(std::memory_order_relaxed)),
                               std::memory_order_relaxed);
}

void VkContext::free_device_memory(VkDeviceMemory mem, VkDeviceSize bytes, uint8_t kind) {
    if (device_ == VK_NULL_HANDLE || mem == VK_NULL_HANDLE) return;
    free_memory(mem, bytes, static_cast<AllocKind>(kind < kAllocKinds ? kind : kAllocBlock));
}

void VkContext::mark_background_alloc_thread() { t_background_alloc = true; }

bool VkContext::suballoc_range(uint64_t handle, VkBuffer& whole, VkDeviceSize& offset, VkDeviceSize& size) const {
    whole = VK_NULL_HANDLE;
    offset = size = 0;
    return allocator_ && handle != 0 && allocator_->range(handle, whole, offset, size);
}

void* VkContext::map_lazily(VkAllocatedBuffer& buf) {
    void* p = __atomic_load_n(&buf.mapped, __ATOMIC_ACQUIRE);
    if (p || !buf.host_mappable || device_ == VK_NULL_HANDLE) return p;
    std::lock_guard lk(lazy_map_mtx_);
    p = __atomic_load_n(&buf.mapped, __ATOMIC_ACQUIRE);
    if (p) return p;
    if (buf.suballoc != 0) {
        if (allocator_) p = allocator_->map(buf.suballoc);
    } else if (buf.memory != VK_NULL_HANDLE) {
        if (vkMapMemory(device_, buf.memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) p = nullptr;
    }
    if (!p) return nullptr;
    buf.lazily_mapped = true;
    __atomic_store_n(&buf.mapped, p, __ATOMIC_RELEASE);
    return p;
}

void VkContext::trim_memory() {
    if (allocator_) allocator_->trim();
}

bool VkContext::allocate_block(VkDeviceSize size, uint32_t mem_type, VkDeviceMemory& out) {
    out = VK_NULL_HANDLE;
    if (device_ == VK_NULL_HANDLE || size == 0 || mem_type >= mem_props_.memoryTypeCount) return false;
    VkMemoryAllocateFlagsInfo flags_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = size;
    mai.memoryTypeIndex = mem_type;
    if (has_bda_) mai.pNext = &flags_info;
    if (alloc_memory(mai, out, kAllocBlock) != VK_SUCCESS) {
        out = VK_NULL_HANDLE;
        return false;
    }
    mem_heaps_.fetch_add(size, std::memory_order_relaxed);
    return true;
}

void* VkContext::map_block(VkDeviceMemory mem, VkDeviceSize size) {
    if (device_ == VK_NULL_HANDLE || mem == VK_NULL_HANDLE) return nullptr;
    void* p = nullptr;
    if (vkMapMemory(device_, mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) return nullptr;
    mem_heaps_mapped_.fetch_add(size, std::memory_order_relaxed);
    return p;
}

void VkContext::free_block(VkDeviceMemory mem, VkDeviceSize size, bool mapped) {
    if (device_ == VK_NULL_HANDLE || mem == VK_NULL_HANDLE) return;
    if (mapped) {
        vkUnmapMemory(device_, mem);
        mem_heaps_mapped_.fetch_sub(size, std::memory_order_relaxed);
    }
    free_memory(mem, size, kAllocBlock);
    mem_heaps_.fetch_sub(size, std::memory_order_relaxed);
}

std::vector<VkFormat> reinterpret_view_formats(VkFormat f) {
    // Size classes with RGBA channel order only. 2-byte R8G8 and R16 are separate lists: Turnip demotes an image
    // that reinterprets between them to linear tiling.
    static const std::vector<VkFormat> k4 = {
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM,   VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R8G8B8A8_SRGB,  VK_FORMAT_R16G16_UNORM,     VK_FORMAT_R16G16_SNORM,  VK_FORMAT_R16G16_UINT,
        VK_FORMAT_R16G16_SINT,    VK_FORMAT_R16G16_SFLOAT,    VK_FORMAT_R32_UINT,      VK_FORMAT_R32_SINT,
        VK_FORMAT_R32_SFLOAT,
    };
    static const std::vector<VkFormat> k8 = {
        VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UINT,
        VK_FORMAT_R16G16B16A16_SINT,  VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32G32_UINT,
        VK_FORMAT_R32G32_SINT,        VK_FORMAT_R32G32_SFLOAT,
    };
    static const std::vector<VkFormat> k16 = {
        VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT, VK_FORMAT_R32G32B32A32_SFLOAT,
    };
    static const std::vector<VkFormat> k2rg = {
        VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT,
    };
    static const std::vector<VkFormat> k2r = {
        VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16_SFLOAT,
    };
    static const std::vector<VkFormat> k1 = {
        VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT,
    };
    for (const auto* cls : {&k4, &k8, &k16, &k2rg, &k2r, &k1}) {
        for (VkFormat c : *cls) {
            if (c == f) return *cls;
        }
    }
    return {};
}

bool VkContext::create_image(
    uint32_t width,
    uint32_t height,
    uint32_t mip_levels,
    uint32_t array_layers,
    VkFormat format,
    VkImageUsageFlags usage,
    VkImageAspectFlags aspect,
    VkAllocatedImage& out_img,
    uint32_t depth,
    VkImageCreateFlags flags,
    VkImageUsageFlags view_usage,
    bool reinterpret_views,
    const MemoryPlacer* placer) {
    const bool is_3d = depth > 1;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.flags = flags;
    ici.imageType = is_3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {std::max(1u, width), std::max(1u, height), is_3d ? depth : 1u};
    ici.mipLevels = std::max(1u, mip_levels);
    ici.arrayLayers = is_3d ? 1u : std::max(1u, array_layers);
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // MUTABLE_FORMAT images list the formats their views use (sRGB <-> UNORM twin): a bounded format
    // list lets the driver keep framebuffer compression (UBWC on Adreno) instead of disabling it. The pairs are those
    // of srgb_to_unorm / srgb_twin in metal_runtime.cpp.
    VkFormat view_formats[2] = {format, format};
    switch (format) {
        case VK_FORMAT_R8G8B8A8_SRGB: view_formats[1] = VK_FORMAT_R8G8B8A8_UNORM; break;
        case VK_FORMAT_R8G8B8A8_UNORM: view_formats[1] = VK_FORMAT_R8G8B8A8_SRGB; break;
        case VK_FORMAT_B8G8R8A8_SRGB: view_formats[1] = VK_FORMAT_B8G8R8A8_UNORM; break;
        case VK_FORMAT_B8G8R8A8_UNORM: view_formats[1] = VK_FORMAT_B8G8R8A8_SRGB; break;
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: view_formats[1] = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; break;
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: view_formats[1] = VK_FORMAT_BC1_RGBA_SRGB_BLOCK; break;
        case VK_FORMAT_BC2_SRGB_BLOCK: view_formats[1] = VK_FORMAT_BC2_UNORM_BLOCK; break;
        case VK_FORMAT_BC2_UNORM_BLOCK: view_formats[1] = VK_FORMAT_BC2_SRGB_BLOCK; break;
        case VK_FORMAT_BC3_SRGB_BLOCK: view_formats[1] = VK_FORMAT_BC3_UNORM_BLOCK; break;
        case VK_FORMAT_BC3_UNORM_BLOCK: view_formats[1] = VK_FORMAT_BC3_SRGB_BLOCK; break;
        case VK_FORMAT_BC7_SRGB_BLOCK: view_formats[1] = VK_FORMAT_BC7_UNORM_BLOCK; break;
        case VK_FORMAT_BC7_UNORM_BLOCK: view_formats[1] = VK_FORMAT_BC7_SRGB_BLOCK; break;
        default: break;
    }
    VkImageFormatListCreateInfo fmt_list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    const std::vector<VkFormat> class_formats =
        reinterpret_views ? reinterpret_view_formats(format) : std::vector<VkFormat>{};
    if ((flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) && !class_formats.empty()) {
        fmt_list.viewFormatCount = static_cast<uint32_t>(class_formats.size());
        fmt_list.pViewFormats = class_formats.data();
        ici.pNext = &fmt_list;
    } else if ((flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) && view_formats[1] != format) {
        fmt_list.viewFormatCount = 2;
        fmt_list.pViewFormats = view_formats;
        ici.pNext = &fmt_list;
    }

    if (VkResult r = vkCreateImage(device_, &ici, nullptr, &out_img.image); r != VK_SUCCESS) {
        static int warn = 0;
        if (warn++ < 20) {
            CYP_LOGW(kTag, "vkCreateImage failed (%d): fmt=%d %ux%ux%u mips=%u layers=%u usage=0x%x flags=0x%x",
                     static_cast<int>(r), static_cast<int>(format), ici.extent.width, ici.extent.height,
                     ici.extent.depth, ici.mipLevels, ici.arrayLayers, usage, flags);
        }
        out_img.image = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, out_img.image, &req);
    uint32_t mem_type = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mem_type == UINT32_MAX) mem_type = find_memory_type(req.memoryTypeBits, 0);

    out_img.suballoc = 0;
    bool prefers_dedicated = false, requires_dedicated = false;
    if (((placer && placer->place) || allocator_) && mem_type != UINT32_MAX && vkGetImageMemoryRequirements2) {
        VkMemoryDedicatedRequirements dr{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 r2{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
        r2.pNext = &dr;
        VkImageMemoryRequirementsInfo2 ri{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
        ri.image = out_img.image;
        vkGetImageMemoryRequirements2(device_, &ri, &r2);
        prefers_dedicated = dr.prefersDedicatedAllocation == VK_TRUE;
        requires_dedicated = dr.requiresDedicatedAllocation == VK_TRUE;
    }

    bool placed = false;  // in the placer's memory (a MTLHeap's block)
    if (placer && placer->place && mem_type != UINT32_MAX) {
        MemoryPlaceRequest pr;
        pr.handle = reinterpret_cast<uint64_t>(out_img.image);
        pr.req = req;
        pr.mem_type = mem_type;
        pr.prefers_dedicated = prefers_dedicated;
        pr.requires_dedicated = requires_dedicated;
        MemoryPlacement pl;
        if (placer->place(placer->ctx, pr, pl)) {
            if (vkBindImageMemory(device_, out_img.image, pl.memory, pl.offset) == VK_SUCCESS) {
                placed = true;
                out_img.memory = VK_NULL_HANDLE;  // the placer's
                out_img.alloc_bytes = req.size;
            } else if (placer->cancel) {
                placer->cancel(placer->ctx, pr.handle);
            }
        }
    }
    // Phase 3 M1/M3: a range of the allocator's image blocks. Lazily allocated memory (transient attachments) and
    // images the driver wants alone keep a dedicated allocation.
    if (!placed && allocator_ && mem_type != UINT32_MAX &&
        (memory_type_flags(mem_type) & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) == 0) {
        if (prefers_dedicated || requires_dedicated) {
            img_dedicated_pref_.fetch_add(1, std::memory_order_relaxed);
        } else {
            GpuAllocator::Allocation a;
            if (allocator_->allocate(GpuAllocator::kOptimal, mem_type, false, req, a)) {
                if (vkBindImageMemory(device_, out_img.image, a.memory, a.offset) == VK_SUCCESS) {
                    out_img.memory = VK_NULL_HANDLE;  // the allocator's block
                    out_img.suballoc = a.handle;
                    out_img.alloc_bytes = req.size;
                    mem_images_.fetch_add(req.size, std::memory_order_relaxed);
                    mem_pool_used_.fetch_add(pooled_bytes(req.size), std::memory_order_relaxed);
                } else {
                    allocator_->release(a.handle);
                }
            }
        }
    }
    if (!placed && out_img.suballoc == 0) {
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = mem_type;
        if (alloc_memory(mai, out_img.memory, kAllocImage) != VK_SUCCESS) {
            vkDestroyImage(device_, out_img.image, nullptr);
            out_img.image = VK_NULL_HANDLE;
            return false;
        }
        vkBindImageMemory(device_, out_img.image, out_img.memory, 0);
        out_img.alloc_bytes = req.size;
        mem_images_.fetch_add(req.size, std::memory_order_relaxed);
    }

    VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ivci.image = out_img.image;
    ivci.viewType = is_3d ? VK_IMAGE_VIEW_TYPE_3D : ((array_layers > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
    ivci.format = format;
    ivci.subresourceRange = {aspect, 0, ici.mipLevels, 0, ici.arrayLayers};
    VkImageViewUsageCreateInfo ivuci{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    if (view_usage != 0) {
        ivuci.usage = view_usage & usage;
        ivci.pNext = &ivuci;
    }
    if (vkCreateImageView(device_, &ivci, nullptr, &out_img.view) != VK_SUCCESS) {
        if (placed && placer->cancel) placer->cancel(placer->ctx, reinterpret_cast<uint64_t>(out_img.image));
        destroy_image(out_img);
        return false;
    }

    out_img.format = format;
    out_img.width = ici.extent.width;
    out_img.height = ici.extent.height;
    out_img.depth = ici.extent.depth;
    out_img.mip_levels = ici.mipLevels;
    out_img.array_layers = ici.arrayLayers;
    out_img.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void VkContext::destroy_image(VkAllocatedImage& img) {
    if (device_ == VK_NULL_HANDLE) return;
    if (img.view != VK_NULL_HANDLE) {
        vkDestroyImageView(device_, img.view, nullptr);
        img.view = VK_NULL_HANDLE;
    }
    if (img.image != VK_NULL_HANDLE) {
        vkDestroyImage(device_, img.image, nullptr);
        img.image = VK_NULL_HANDLE;
    }
    if (img.suballoc != 0) {
        if (allocator_) allocator_->release(img.suballoc);
        if (img.alloc_bytes != 0) {
            mem_images_.fetch_sub(img.alloc_bytes, std::memory_order_relaxed);
            mem_pool_used_.fetch_sub(pooled_bytes(img.alloc_bytes), std::memory_order_relaxed);
            img.alloc_bytes = 0;
        }
        img.suballoc = 0;
    }
    if (img.memory != VK_NULL_HANDLE) {
        const VkDeviceSize freed_bytes = img.alloc_bytes;
        if (img.alloc_bytes != 0) {
            mem_images_.fetch_sub(img.alloc_bytes, std::memory_order_relaxed);
            img.alloc_bytes = 0;
        }
        // On the allocator's thread when it runs: vkFreeMemory of a large image takes milliseconds.
        if (allocator_) {
            allocator_->queue_free(img.memory, freed_bytes, kAllocImage);
        } else {
            free_memory(img.memory, freed_bytes, kAllocImage);
        }
        img.memory = VK_NULL_HANDLE;
    }
}

}  // namespace cyport::gfx::vk
