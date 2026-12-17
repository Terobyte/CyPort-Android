#include "vk_context.hpp"

#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../core/logger.hpp"

namespace cyport::gfx::vk {
namespace {
constexpr const char* kTag = "CYP_VK";
}  // namespace

namespace {
// Validation messages: each message id is logged in full its first 3 times, then at powers of two with its count, so
// a hazard repeated every frame does not drown the log. Synchronization hazards are what this run is for.
std::mutex g_val_mtx;
std::unordered_map<int32_t, uint64_t> g_val_counts;
VKAPI_ATTR VkBool32 VKAPI_CALL validation_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                  VkDebugUtilsMessageTypeFlagsEXT /*types*/,
                                                  const VkDebugUtilsMessengerCallbackDataEXT* data, void* /*user*/) {
    if (!data) return VK_FALSE;
    uint64_t n = 0;
    {
        std::lock_guard lock(g_val_mtx);
        n = ++g_val_counts[data->messageIdNumber];
    }
    if (n > 3 && (n & (n - 1)) != 0) return VK_FALSE;
    const char* msg = data->pMessage ? data->pMessage : "";
    const bool err = severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    if (err) {
        CYP_LOGE("CYP_VKVAL", "[%s x%llu] %.1800s", data->pMessageIdName ? data->pMessageIdName : "?",
                 static_cast<unsigned long long>(n), msg);
    } else {
        CYP_LOGW("CYP_VKVAL", "[%s x%llu] %.1800s", data->pMessageIdName ? data->pMessageIdName : "?",
                 static_cast<unsigned long long>(n), msg);
    }
    return VK_FALSE;
}
}  // namespace

void VkContext::install_validation_messenger() {
    if (!validation_ || instance_ == VK_NULL_HANDLE) return;
    auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
    if (!create) {
        CYP_LOGE(kTag, "Validation: vkCreateDebugUtilsMessengerEXT missing; messages go to logcat only");
        return;
    }
    VkDebugUtilsMessengerCreateInfoEXT ci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    ci.pfnUserCallback = validation_message;
    const VkResult r = create(instance_, &ci, nullptr, &val_messenger_);
    CYP_LOGW(kTag, "Validation messenger: %s (%d)", r == VK_SUCCESS ? "installed" : "FAILED", static_cast<int>(r));
}

std::string VkContext::pipeline_executable_stats(VkPipeline pipe) {
    if (!has_exec_props_ || device_ == VK_NULL_HANDLE || pipe == VK_NULL_HANDLE) return {};
    static auto get_props = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
        vkGetDeviceProcAddr(device_, "vkGetPipelineExecutablePropertiesKHR"));
    static auto get_stats = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
        vkGetDeviceProcAddr(device_, "vkGetPipelineExecutableStatisticsKHR"));
    if (!get_props || !get_stats) return {};

    VkPipelineInfoKHR pinfo{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    pinfo.pipeline = pipe;
    uint32_t exe_count = 0;
    if (get_props(device_, &pinfo, &exe_count, nullptr) != VK_SUCCESS || exe_count == 0) return {};
    std::vector<VkPipelineExecutablePropertiesKHR> exes(exe_count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    if (get_props(device_, &pinfo, &exe_count, exes.data()) != VK_SUCCESS) return {};

    auto initials = [](const char* name) {
        std::string s;
        bool word_start = true;
        for (const char* p = name; *p; ++p) {
            const char c = *p;
            const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
            if (!alnum) { word_start = true; continue; }
            if (word_start || (c >= '0' && c <= '9')) s += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            word_start = false;
        }
        return s;
    };

    std::string out, legend;
    const bool want_legend = !exec_legend_logged_.exchange(true);
    for (uint32_t i = 0; i < exe_count; ++i) {
        VkPipelineExecutableInfoKHR einfo{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        einfo.pipeline = pipe;
        einfo.executableIndex = i;
        uint32_t n = 0;
        if (get_stats(device_, &einfo, &n, nullptr) != VK_SUCCESS || n == 0) continue;
        std::vector<VkPipelineExecutableStatisticKHR> st(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        if (get_stats(device_, &einfo, &n, st.data()) != VK_SUCCESS) continue;
        if (!out.empty()) out += ' ';
        out += exes[i].name;
        out += '[';
        for (uint32_t k = 0; k < n; ++k) {
            char val[48];
            switch (st[k].format) {
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                    std::snprintf(val, sizeof(val), "%u", st[k].value.b32 ? 1u : 0u); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                    std::snprintf(val, sizeof(val), "%lld", static_cast<long long>(st[k].value.i64)); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                    std::snprintf(val, sizeof(val), "%llu", static_cast<unsigned long long>(st[k].value.u64)); break;
                default:
                    std::snprintf(val, sizeof(val), "%.2f", st[k].value.f64); break;
            }
            const std::string key = initials(st[k].name);
            if (k) out += ' ';
            out += key + "=" + val;
            if (want_legend && i == 0) legend += key + "='" + st[k].name + "' ";
        }
        out += ']';
    }
    if (!legend.empty()) CYP_LOGI(kTag, "Driver shader statistics legend: %s", legend.c_str());
    return out;
}

std::vector<VkContext::ExecutableIr> VkContext::pipeline_executable_ir(VkPipeline pipe, const char* ir_filter) {
    std::vector<ExecutableIr> out;
    if (!has_exec_props_ || device_ == VK_NULL_HANDLE || pipe == VK_NULL_HANDLE) return out;
    static auto get_props = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
        vkGetDeviceProcAddr(device_, "vkGetPipelineExecutablePropertiesKHR"));
    static auto get_ir = reinterpret_cast<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(
        vkGetDeviceProcAddr(device_, "vkGetPipelineExecutableInternalRepresentationsKHR"));
    if (!get_props || !get_ir) return out;
    VkPipelineInfoKHR pinfo{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    pinfo.pipeline = pipe;
    uint32_t exe_count = 0;
    if (get_props(device_, &pinfo, &exe_count, nullptr) != VK_SUCCESS || exe_count == 0) return out;
    std::vector<VkPipelineExecutablePropertiesKHR> exes(exe_count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    if (get_props(device_, &pinfo, &exe_count, exes.data()) != VK_SUCCESS) return out;
    for (uint32_t i = 0; i < exe_count; ++i) {
        VkPipelineExecutableInfoKHR einfo{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        einfo.pipeline = pipe;
        einfo.executableIndex = i;
        uint32_t n = 0;
        if (get_ir(device_, &einfo, &n, nullptr) != VK_SUCCESS || n == 0) continue;
        std::vector<VkPipelineExecutableInternalRepresentationKHR> irs(
            n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR});
        if (get_ir(device_, &einfo, &n, irs.data()) != VK_SUCCESS) continue;  // sizes only
        std::vector<std::string> bufs(n);
        for (uint32_t k = 0; k < n; ++k) {
            bufs[k].assign(irs[k].dataSize, '\0');
            irs[k].pData = irs[k].dataSize ? bufs[k].data() : nullptr;
        }
        const VkResult r = get_ir(device_, &einfo, &n, irs.data());
        if (r != VK_SUCCESS && r != VK_INCOMPLETE) continue;
        for (uint32_t k = 0; k < n; ++k) {
            if (ir_filter && !std::strstr(irs[k].name, ir_filter)) continue;
            std::string text = bufs[k];
            while (!text.empty() && text.back() == '\0') text.pop_back();
            out.push_back({exes[i].name, irs[k].name, std::move(text)});
        }
    }
    return out;
}

std::vector<uint64_t> VkContext::log_device_fault() {
    std::vector<uint64_t> out;
    if (!has_device_fault_ || device_ == VK_NULL_HANDLE) {
        CYP_LOGW(kTag, "Device fault report unavailable (VK_EXT_device_fault not enabled)");
        return out;
    }
    auto get_info = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(vkGetDeviceProcAddr(device_, "vkGetDeviceFaultInfoEXT"));
    if (!get_info) return out;
    VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    if (get_info(device_, &counts, nullptr) != VK_SUCCESS) {
        CYP_LOGW(kTag, "vkGetDeviceFaultInfoEXT(counts) failed");
        return out;
    }
    std::vector<VkDeviceFaultAddressInfoEXT> addrs(counts.addressInfoCount);
    std::vector<VkDeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
    counts.vendorBinarySize = 0;
    VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
    info.pAddressInfos = addrs.empty() ? nullptr : addrs.data();
    info.pVendorInfos = vendors.empty() ? nullptr : vendors.data();
    VkResult r = get_info(device_, &counts, &info);
    CYP_LOGE(kTag, "GPU fault report (r=%d): \"%s\" addresses=%u vendor=%u", static_cast<int>(r), info.description,
             counts.addressInfoCount, counts.vendorInfoCount);
    static const char* kAddrType[] = {"none", "read-invalid", "write-invalid", "execute-invalid",
                                      "ip-unknown", "ip-invalid", "ip-fault"};
    for (uint32_t i = 0; i < counts.addressInfoCount && i < addrs.size(); ++i) {
        const auto& a = addrs[i];
        const uint64_t mask = a.addressPrecision ? ~(a.addressPrecision - 1) : ~0ULL;
        CYP_LOGE(kTag, "  fault[%u] %s addr=0x%llx (range 0x%llx..0x%llx)", i,
                 a.addressType < 7 ? kAddrType[a.addressType] : "?",
                 static_cast<unsigned long long>(a.reportedAddress),
                 static_cast<unsigned long long>(a.reportedAddress & mask),
                 static_cast<unsigned long long>((a.reportedAddress & mask) + (a.addressPrecision ? a.addressPrecision : 1) - 1));
        if (a.reportedAddress != 0) out.push_back(a.reportedAddress);
    }
    for (uint32_t i = 0; i < counts.vendorInfoCount && i < vendors.size(); ++i) {
        CYP_LOGE(kTag, "  vendor[%u] \"%s\" code=0x%llx data=0x%llx", i, vendors[i].description,
                 static_cast<unsigned long long>(vendors[i].vendorFaultCode),
                 static_cast<unsigned long long>(vendors[i].vendorFaultData));
    }
    return out;
}

}  // namespace cyport::gfx::vk
