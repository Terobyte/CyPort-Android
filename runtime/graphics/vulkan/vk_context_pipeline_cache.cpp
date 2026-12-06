#include "vk_context.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../../core/logger.hpp"

namespace cyport::gfx::vk {
bool VkContext::load_pipeline_cache(const std::string& path) {
    if (device_ == VK_NULL_HANDLE || path.empty()) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        CYP_LOGI("CYP_VK", "Pipeline cache: no file at %s (cold start)", path.c_str());
        return false;
    }
    std::vector<uint8_t> data;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz > 32 && sz < (512L << 20)) {
        data.resize(static_cast<size_t>(sz));
        if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
    }
    std::fclose(f);
    // Header: u32 length, u32 version, u32 vendorID, u32 deviceID, u8[16] pipelineCacheUUID.
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical_device_, &props);
    if (data.size() < 32) {
        CYP_LOGW("CYP_VK", "Pipeline cache %s ignored (truncated: %zu bytes)", path.c_str(), data.size());
        return false;
    }
    const bool vendor_ok = std::memcmp(data.data() + 8, &props.vendorID, 4) == 0;
    const bool device_ok = std::memcmp(data.data() + 12, &props.deviceID, 4) == 0;
    const bool uuid_ok = std::memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
    if (!vendor_ok || !device_ok || !uuid_ok) {
        auto hex = [](const uint8_t* b) {
            char s[2 * VK_UUID_SIZE + 1] = {};
            for (uint32_t i = 0; i < VK_UUID_SIZE; ++i) std::snprintf(s + 2 * i, 3, "%02x", static_cast<unsigned>(b[i]));
            return std::string(s);
        };
        uint32_t fv = 0, fd = 0;
        std::memcpy(&fv, data.data() + 8, 4);
        std::memcpy(&fd, data.data() + 12, 4);
        CYP_LOGW("CYP_VK", "Pipeline cache %s ignored (%zu KiB), header mismatch:%s%s%s | file vendor 0x%x device 0x%x "
                 "uuid %s | driver vendor 0x%x device 0x%x uuid %s", path.c_str(), data.size() / 1024,
                 vendor_ok ? "" : " vendorID", device_ok ? "" : " deviceID", uuid_ok ? "" : " pipelineCacheUUID", fv, fd,
                 hex(data.data() + 16).c_str(), props.vendorID, props.deviceID, hex(props.pipelineCacheUUID).c_str());
        return false;
    }
    VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    pcci.initialDataSize = data.size();
    pcci.pInitialData = data.data();
    VkPipelineCache cache = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(device_, &pcci, nullptr, &cache) != VK_SUCCESS || cache == VK_NULL_HANDLE) {
        CYP_LOGW("CYP_VK", "Pipeline cache %s rejected by driver", path.c_str());
        return false;
    }
    if (pipeline_cache_ != VK_NULL_HANDLE) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
    pipeline_cache_ = cache;
    size_t loaded_sz = data.size();
    vkGetPipelineCacheData(device_, pipeline_cache_, &loaded_sz, nullptr);
    last_saved_cache_size_.store(loaded_sz, std::memory_order_relaxed);
    CYP_LOGI("CYP_VK", "Pipeline cache loaded: %s (%zu KiB)", path.c_str(), data.size() / 1024);
    return true;
}

bool VkContext::save_pipeline_cache(const std::string& path) {
    if (device_ == VK_NULL_HANDLE || pipeline_cache_ == VK_NULL_HANDLE || path.empty()) return false;
    size_t sz = 0;
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &sz, nullptr) != VK_SUCCESS || sz == 0) return false;
    if (sz == last_saved_cache_size_.load(std::memory_order_relaxed)) {
        return true;  // Cache binary size unchanged (all created PSOs hit existing cache entries): skip 135 MB disk write
    }
    std::vector<uint8_t> data(sz);
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &sz, data.data()) != VK_SUCCESS) return false;
    data.resize(sz);
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        CYP_LOGW("CYP_VK", "Pipeline cache: cannot write %s", tmp.c_str());
        return false;
    }
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (std::fclose(f) == 0) && ok;
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) {
        CYP_LOGW("CYP_VK", "Pipeline cache: write/rename failed for %s", path.c_str());
        std::remove(tmp.c_str());
        return false;
    }
    last_saved_cache_size_.store(data.size(), std::memory_order_relaxed);
    CYP_LOGI("CYP_VK", "Pipeline cache saved: %s (%zu KiB)", path.c_str(), data.size() / 1024);
    return true;
}
}  // namespace cyport::gfx::vk
