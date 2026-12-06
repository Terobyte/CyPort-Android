#include "vk_context.hpp"

#ifdef __ANDROID__
#include <android/native_window.h>
#endif

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "../../core/logger.hpp"
#include "gpu_turbo.hpp"
#include "vk_context_result.hpp"

namespace cyport::gfx::vk {
namespace {
constexpr const char* kTag = "CYP_VK";
}  // namespace

bool VkContext::create_swapchain(ANativeWindow* /*window*/, uint32_t width, uint32_t height) {
    if (surface_ == VK_NULL_HANDLE || device_ == VK_NULL_HANDLE) return false;
    // The swapchain this one replaces (recreate_swapchain: OUT_OF_DATE, a resize, a rotation) is named as oldSwapchain
    // and destroyed only once the new one exists: Android refuses a second swapchain on a window that still has one
    // unless it names it (VK_ERROR_NATIVE_WINDOW_IN_USE_KHR), and hands the window's buffers over from the old one.
    // vkCreateSwapchainKHR retires the old swapchain even when it fails, so every failure below drops it as well: the
    // caller is left without a swapchain, as when the old one was destroyed first. Callers guarantee the device is
    // idle (no GPU work on the old images). replace_surface destroys the old swapchain itself (another surface).
    VkSwapchainKHR old_swapchain = swapchain_;
    const bool replacing = old_swapchain != VK_NULL_HANDLE;
    std::vector<VkImageView> old_views;
    old_views.swap(swapchain_views_);
    swapchain_images_.clear();
    swapchain_ = VK_NULL_HANDLE;
    auto drop_old = [&] {
        for (VkImageView iv : old_views) {
            if (iv != VK_NULL_HANDLE) vkDestroyImageView(device_, iv, nullptr);
        }
        old_views.clear();
        if (old_swapchain != VK_NULL_HANDLE) vkDestroySwapchainKHR(device_, old_swapchain, nullptr);
        old_swapchain = VK_NULL_HANDLE;
        // Timings of the old swapchain's presents are gone with it: the next interval starts afresh.
        dt_last_id_ = 0;
        dt_last_actual_ns_ = 0;
    };

    VkSurfaceCapabilitiesKHR caps{};
    const VkResult caps_res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &caps);
    if (caps_res != VK_SUCCESS) {
        CYP_LOGE(kTag, "create_swapchain: vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed: %s (%d)%s",
                 result_name(caps_res), static_cast<int>(caps_res),
                 caps_res == VK_ERROR_SURFACE_LOST_KHR ? ": the Android window behind the surface is gone" : "");
        drop_old();
        return false;
    }

    uint32_t fmt_cnt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &fmt_cnt, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmt_cnt);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &fmt_cnt, fmts.data());
    fmts.resize(fmt_cnt);
    if (fmts.empty()) {
        CYP_LOGE(kTag, "create_swapchain: surface reports no formats (surface lost?)");
        drop_old();
        return false;
    }
    VkSurfaceFormatKHR chosen = fmts[0];
    for (const auto& sf : fmts) {
        if (sf.format == VK_FORMAT_B8G8R8A8_UNORM || sf.format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen = sf;
            break;
        }
    }
    swapchain_format_ = chosen.format;

    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (forced_extent_.width != 0 && forced_extent_.height != 0) {
        // The size the Android surface was just given (recreate_swapchain(w, h)). currentExtent lags behind
        // SurfaceHolder's size change: in log 222855 a swapchain rebuilt right after "surface resized to 1280x720"
        // still came out 2560x1440, and the next resize got the size of the one before.
        if (forced_extent_.width != extent.width || forced_extent_.height != extent.height) {
            CYP_LOGI(kTag, "Swapchain: surface reports %ux%u, using the requested %ux%u", extent.width, extent.height,
                     forced_extent_.width, forced_extent_.height);
        }
        extent.width = std::clamp(forced_extent_.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(forced_extent_.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        forced_extent_ = {0, 0};
    }
    swapchain_extent_ = extent;

    // Pre-rotation. Android reports currentExtent in the CURRENT (landscape) orientation, while currentTransform is
    // the rotation from the panel's natural (portrait) orientation. With preTransform IDENTITY (up to 0.1.171) the
    // compositor turned every frame: measured with `dumpsys SurfaceFlinger` on the target phone the game layer was
    // "Comp Type CLIENT, Transform ROT_90", i.e. SurfaceFlinger composed the whole screen on the GPU every frame,
    // outside our own GPU time. With preTransform = currentTransform the images are portrait-sized and hold the
    // picture already turned (the present pass draws it so: metal_runtime_present.inl), and the display controller can
    // scan the buffer out as it is.
    VkExtent2D image_extent = extent;
    uint32_t rotation = 0;
    const VkSurfaceTransformFlagBitsKHR cur = caps.currentTransform;
    if (prerotate_ && (caps.supportedTransforms & cur) &&
        (cur == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || cur == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ||
         cur == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
        rotation = cur == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? 1 : cur == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2 : 3;
        if (rotation != 2) image_extent = {extent.height, extent.width};
        if (image_extent.width < caps.minImageExtent.width || image_extent.width > caps.maxImageExtent.width ||
            image_extent.height < caps.minImageExtent.height || image_extent.height > caps.maxImageExtent.height) {
            CYP_LOGW(kTag, "Swapchain pre-rotation off: %ux%u outside the surface's image extent range %ux%u..%ux%u",
                     image_extent.width, image_extent.height, caps.minImageExtent.width, caps.minImageExtent.height,
                     caps.maxImageExtent.width, caps.maxImageExtent.height);
            image_extent = extent;
            rotation = 0;
        }
    }
    swapchain_image_extent_ = image_extent;
    swapchain_rotation_ = rotation;
    swapchain_created_for_ = cur;
    rotation_stale_.store(false, std::memory_order_relaxed);

    // extra_swapchain_images_: frame generation presents two or three images per game frame, and each of them is
    // held from its acquire until the display took it.
    uint32_t img_cnt = std::max(caps.minImageCount, 2u) + extra_swapchain_images_;
    if (caps.maxImageCount > 0) img_cnt = std::min(img_cnt, caps.maxImageCount);

    VkSwapchainCreateInfoKHR swci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    swci.surface = surface_;
    swci.minImageCount = img_cnt;
    swci.imageFormat = chosen.format;
    swci.imageColorSpace = chosen.colorSpace;
    swci.imageExtent = image_extent;
    swci.imageArrayLayers = 1;
    swci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // TRANSFER_SRC lets the present-brightness diagnostic (metal_runtime flash_probe) read a few pixels back.
    swapchain_readable_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    if (swapchain_readable_) swci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    swci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // Without pre-rotation: IDENTITY lets the compositor do the rotation; present then returns VK_SUBOPTIMAL_KHR on
    // Android 10+, which acquire/present treat as success.
    swci.preTransform = rotation != 0 ? cur
                        : (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                            ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                            : caps.currentTransform;
    swapchain_pre_transform_ = swci.preTransform;
    // A CAMetalLayer is opaque by default: the game's alpha (its swap passes clear to (0,0,0,0)) must never let the
    // compositor show what is behind the surface. OPAQUE says so explicitly; INHERIT left it to the SurfaceView's
    // format.
    swci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                              ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                              : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    // FIFO waits for the display's refresh: with the game's FSR 3 frame generation two images per game frame then
    // cap the game at half the refresh rate (60 Hz panel -> 30 game fps, 120 Hz -> 60). Unlocked: MAILBOX / IMMEDIATE.
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    if (present_unlocked_) {
        uint32_t pm_n = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &pm_n, nullptr);
        std::vector<VkPresentModeKHR> pms(pm_n);
        if (pm_n) vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &pm_n, pms.data());
        auto has = [&](VkPresentModeKHR m) { return std::find(pms.begin(), pms.end(), m) != pms.end(); };
        if (has(VK_PRESENT_MODE_MAILBOX_KHR)) {
            present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
        } else if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
            present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
        std::string list;
        for (VkPresentModeKHR m : pms) list += (list.empty() ? "" : " ") + std::to_string(static_cast<int>(m));
        CYP_LOGI(kTag, "Swapchain present mode: refresh-rate cap unlocked -> %s (surface offers modes: %s; 0 IMMEDIATE, "
                 "1 MAILBOX, 2 FIFO, 3 FIFO_RELAXED)",
                 present_mode == VK_PRESENT_MODE_MAILBOX_KHR     ? "MAILBOX"
                 : present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE"
                                                                 : "FIFO (no other mode offered)",
                 list.c_str());
    }
    swci.presentMode = present_mode;
    present_mode_ = present_mode;
    swci.clipped = VK_TRUE;
    swci.oldSwapchain = old_swapchain;

    const VkResult sc_res = vkCreateSwapchainKHR(device_, &swci, nullptr, &swapchain_);
    drop_old();  // retired by the call whatever it returned; the new one (if any) owns the window now
    if (sc_res != VK_SUCCESS) {
        swapchain_ = VK_NULL_HANDLE;
        CYP_LOGE(kTag, "vkCreateSwapchainKHR failed: %s (%d)%s", result_name(sc_res), static_cast<int>(sc_res),
                 replacing ? ", the previous swapchain is gone too" : "");
        return false;
    }
    CYP_LOGI(kTag, "Swapchain: %ux%u VkFormat %d, %u images requested, compositeAlpha %s (supported 0x%x), "
             "readable %d%s", extent.width, extent.height, static_cast<int>(chosen.format), img_cnt,
             swci.compositeAlpha == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? "OPAQUE" : "INHERIT",
             static_cast<unsigned>(caps.supportedCompositeAlpha), swapchain_readable_ ? 1 : 0,
             replacing ? ", replaces the previous swapchain (oldSwapchain)" : "");

    // Any failure from here on leaves no swapchain (destroy_swapchain): a half-made one would hand out images
    // without views.
    uint32_t sc_cnt = 0;
    VkResult img_res = vkGetSwapchainImagesKHR(device_, swapchain_, &sc_cnt, nullptr);
    if (img_res == VK_SUCCESS) {
        swapchain_images_.resize(sc_cnt);
        img_res = vkGetSwapchainImagesKHR(device_, swapchain_, &sc_cnt, swapchain_images_.data());
        swapchain_images_.resize(sc_cnt);
    }
    if (img_res != VK_SUCCESS || sc_cnt == 0) {
        CYP_LOGE(kTag, "create_swapchain: vkGetSwapchainImagesKHR failed: %s (%d), %u images", result_name(img_res),
                 static_cast<int>(img_res), sc_cnt);
        destroy_swapchain();
        return false;
    }
    swapchain_views_.assign(sc_cnt, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < sc_cnt; ++i) {
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = swapchain_images_[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = swapchain_format_;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        const VkResult view_res = vkCreateImageView(device_, &ivci, nullptr, &swapchain_views_[i]);
        if (view_res != VK_SUCCESS) {
            swapchain_views_[i] = VK_NULL_HANDLE;
            CYP_LOGE(kTag, "create_swapchain: vkCreateImageView failed for swapchain image %u of %u: %s (%d)", i, sc_cnt,
                     result_name(view_res), static_cast<int>(view_res));
            destroy_swapchain();
            return false;
        }
    }
    CYP_LOGI(kTag, "Swapchain created: %ux%u, fmt=%d, images=%u, currentTransform=0x%x preTransform=0x%x, "
             "pre-rotation %s (images %ux%u)", extent.width, extent.height, static_cast<int>(swapchain_format_), sc_cnt,
             static_cast<unsigned>(caps.currentTransform), static_cast<unsigned>(swci.preTransform),
             rotation == 0 ? (prerotate_ ? "not needed" : "off (marker)")
                           : rotation == 1 ? "90" : rotation == 2 ? "180" : "270",
             image_extent.width, image_extent.height);
    return true;
}

void VkContext::destroy_swapchain() {
    if (device_ == VK_NULL_HANDLE) return;
    for (auto iv : swapchain_views_) {
        if (iv != VK_NULL_HANDLE) vkDestroyImageView(device_, iv, nullptr);
    }
    swapchain_views_.clear();
    swapchain_images_.clear();
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
    // Timings of the old swapchain's presents are gone with it: the next interval starts afresh.
    dt_last_id_ = 0;
    dt_last_actual_ns_ = 0;
}

bool VkContext::acquire_next_image(uint32_t& out_image_idx, VkSemaphore signal_sem, VkResult* out_result,
                                   uint64_t timeout_ns) {
    if (swapchain_ == VK_NULL_HANDLE) {
        if (out_result) *out_result = VK_ERROR_OUT_OF_DATE_KHR;
        return false;
    }
    // SUBOPTIMAL still returns a usable image (and signals the semaphore). With a finite timeout VK_TIMEOUT /
    // VK_NOT_READY mean "no image yet": nothing was acquired and the semaphore is untouched.
    // "Forever" (UINT64_MAX, the default) is waited for in slices of kAcquireForeverSliceNs: Vulkan does not allow
    // UINT64_MAX on a surface that cannot guarantee forward progress, and a swapchain that stops handing out images is
    // then logged (note_acquire_result) instead of hanging without a word. The caller still sees one call that returns
    // with an image or an error, never VK_TIMEOUT. (The Metal runtime's callers pass short timeouts and retry.)
    const bool forever = timeout_ns == UINT64_MAX;
    VkResult r = VK_TIMEOUT;
    for (;;) {
        r = vkAcquireNextImageKHR(device_, swapchain_, forever ? kAcquireForeverSliceNs : timeout_ns, signal_sem,
                                  VK_NULL_HANDLE, &out_image_idx);
        note_acquire_result(r);
        if (!forever || r != VK_TIMEOUT) break;
    }
    if (out_result) *out_result = r;
    if (r == VK_SUBOPTIMAL_KHR && prerotate_) {
        // With pre-rotation the swapchain matches the display, so SUBOPTIMAL means the orientation changed (phone
        // turned over: ROTATE_90 <-> ROTATE_270). The picture is still right (the compositor turns the rest) but
        // composed on the GPU again: ask for a rebuild. Surface capabilities are read at most twice a second.
        const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now - last_transform_check_ns_.load(std::memory_order_relaxed) > 500'000'000LL) {
            last_transform_check_ns_.store(now, std::memory_order_relaxed);
            VkSurfaceCapabilitiesKHR caps{};
            if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &caps) == VK_SUCCESS &&
                caps.currentTransform != swapchain_pre_transform_ &&
                // A swapchain built while the display already had this orientation (pre-rotation not possible for
                // it): rebuilding would give the same swapchain again.
                caps.currentTransform != swapchain_created_for_ &&
                !rotation_stale_.exchange(true, std::memory_order_acq_rel)) {
                CYP_LOGI(kTag, "Display orientation changed (currentTransform 0x%x, swapchain preTransform 0x%x): "
                         "swapchain rebuild requested", static_cast<unsigned>(caps.currentTransform),
                         static_cast<unsigned>(swapchain_pre_transform_));
            }
        }
    }
    return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
}

bool VkContext::recreate_swapchain(uint32_t width, uint32_t height) {
    if (surface_ == VK_NULL_HANDLE) return false;
    forced_extent_ = {width, height};  // (0, 0): the size the surface reports
    return create_swapchain(nullptr, swapchain_extent_.width ? swapchain_extent_.width : 1920,
                            swapchain_extent_.height ? swapchain_extent_.height : 1080);
}

bool VkContext::replace_surface(ANativeWindow* window) {
#ifdef __ANDROID__
    if (!window || instance_ == VK_NULL_HANDLE || device_ == VK_NULL_HANDLE) return false;
    destroy_swapchain();
    if (surface_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    VkAndroidSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    sci.window = window;
    if (vkCreateAndroidSurfaceKHR(instance_, &sci, nullptr, &surface_) != VK_SUCCESS) {
        CYP_LOGE(kTag, "replace_surface: vkCreateAndroidSurfaceKHR failed");
        surface_ = VK_NULL_HANDLE;
        return false;
    }
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(physical_device_, graphics_qf_, surface_, &supported);
    if (!supported) CYP_LOGW(kTag, "replace_surface: queue family %u reports no present support", graphics_qf_);
    return create_swapchain(window, swapchain_extent_.width ? swapchain_extent_.width : 1920,
                            swapchain_extent_.height ? swapchain_extent_.height : 1080);
#else
    (void)window;
    return false;
#endif
}

bool VkContext::present(uint32_t image_idx, VkSemaphore wait_sem, VkResult* out_result) {
    if (swapchain_ == VK_NULL_HANDLE) {
        if (out_result) *out_result = VK_ERROR_OUT_OF_DATE_KHR;
        return false;
    }
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    if (wait_sem != VK_NULL_HANDLE) {
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &wait_sem;
    }
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &image_idx;
    // Every present carries an id (no desired time: the pacer decides when to call), so its time on screen can be
    // read back afterwards.
    VkPresentTimeGOOGLE ptime{0, 0};
    VkPresentTimesInfoGOOGLE ptimes{VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
    const int64_t call_ns = steady_ns();
    if (has_display_timing_) {
        ptime.presentID = ++dt_present_id_;
        if (ptime.presentID == 0) ptime.presentID = ++dt_present_id_;  // 0 after a wrap-around: not a valid id here
        ptimes.swapchainCount = 1;
        ptimes.pTimes = &ptime;
        pi.pNext = &ptimes;
        dt_calls_[ptime.presentID % kDtCalls] = {ptime.presentID, call_ns};
    }
    const VkResult r = vkQueuePresentKHR(graphics_queue_, &pi);  // caller holds queue_mtx_
    gpu_turbo_note_present();  // GPU Turbo MAX CLOCK holds the clock only while frames are shown
    if (out_result) *out_result = r;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) log_swapchain_error("present", r);
    if (has_display_timing_ && (ptime.presentID % 8) == 0) collect_display_timing_locked(call_ns);
    return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
}

// Acquire results, for the log: a run of VK_TIMEOUT / VK_NOT_READY with no image in between (the callers retry
// short timeouts back to back while they wait) is reported once it lasts kAcquireStallLogNs, then at every doubling,
// and its end once it had been reported. A pause of more than kAcquireStallGapNs between two attempts (nobody was
// waiting) starts a new run. The fields are atomics: acquires come from the presenting and the pacer thread.
void VkContext::note_acquire_result(VkResult r) {
    const int64_t now = steady_ns();
    const int64_t last = acquire_last_try_ns_.exchange(now, std::memory_order_relaxed);
    if (r == VK_TIMEOUT || r == VK_NOT_READY) {
        int64_t since = acquire_wait_since_ns_.load(std::memory_order_relaxed);
        if (since == 0 || now - last > kAcquireStallGapNs) {
            acquire_wait_since_ns_.store(now, std::memory_order_relaxed);
            acquire_wait_next_log_ns_.store(kAcquireStallLogNs, std::memory_order_relaxed);
            return;
        }
        const int64_t waited = now - since;
        const int64_t next = acquire_wait_next_log_ns_.load(std::memory_order_relaxed);
        if (waited >= next) {
            acquire_wait_next_log_ns_.store(next * 2, std::memory_order_relaxed);
            CYP_LOGW(kTag, "Swapchain: no image acquired for %.1f s (every attempt %s): still trying",
                     static_cast<double>(waited) / 1e9, result_name(r));
        }
        return;
    }
    const int64_t since = acquire_wait_since_ns_.exchange(0, std::memory_order_relaxed);
    if (since != 0 && acquire_wait_next_log_ns_.load(std::memory_order_relaxed) > kAcquireStallLogNs) {
        CYP_LOGI(kTag, "Swapchain: the wait for an image ended after %.1f s: %s (%d)",
                 static_cast<double>(now - since) / 1e9, result_name(r), static_cast<int>(r));
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) log_swapchain_error("acquire", r);
}

// VK_ERROR_OUT_OF_DATE_KHR / VK_ERROR_SURFACE_LOST_KHR from an acquire or a present: what it means, the first three
// times of each and then at every power of two (the callers meet it every frame until they rebuild or the surface
// is replaced).
void VkContext::log_swapchain_error(const char* op, VkResult r) {
    const bool out_of_date = r == VK_ERROR_OUT_OF_DATE_KHR;
    std::atomic<uint64_t>& count = out_of_date ? swapchain_out_of_date_ : swapchain_surface_lost_;
    const uint64_t n = count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n > 3 && (n & (n - 1)) != 0) return;
    if (out_of_date) {
        CYP_LOGW(kTag, "Swapchain %s: VK_ERROR_OUT_OF_DATE_KHR (x%llu): the surface no longer matches the swapchain "
                 "(size or orientation); it must be rebuilt (recreate_swapchain)", op, static_cast<unsigned long long>(n));
    } else {
        CYP_LOGW(kTag, "Swapchain %s: VK_ERROR_SURFACE_LOST_KHR (x%llu): the Android window behind the surface is gone; "
                 "nothing can be presented until a new window replaces it (replace_surface)", op,
                 static_cast<unsigned long long>(n));
    }
}

// Reads back when the last presents reached the screen (VK_GOOGLE_display_timing; on Android the times are
// CLOCK_MONOTONIC, the clock of steady_ns) and logs a summary every 10 s: the interval between consecutive frames on
// screen in refreshes of the swapchain's own refresh cycle, how long a present took from its call to the screen,
// and how many frames were shown later than the compositor could have shown them. Caller holds queue_mtx_.
void VkContext::collect_display_timing_locked(int64_t now) {
    if (swapchain_ == VK_NULL_HANDLE) return;
    if (dt_win_start_ns_ == 0 || now - dt_refresh_checked_ns_ > 2'000'000'000LL) {
        dt_refresh_checked_ns_ = now;
        VkRefreshCycleDurationGOOGLE rc{};
        if (get_refresh_cycle_(device_, swapchain_, &rc) == VK_SUCCESS && rc.refreshDuration > 0) {
            const int64_t prev = refresh_cycle_ns_.exchange(static_cast<int64_t>(rc.refreshDuration),
                                                            std::memory_order_relaxed);
            const int64_t d = static_cast<int64_t>(rc.refreshDuration) - prev;
            if (prev == 0 || d > 100'000 || d < -100'000) {
                CYP_LOGI(kTag, "Display timing: swapchain refresh cycle %.3f -> %.3f ms (%.1f Hz)",
                         static_cast<double>(prev) / 1e6, static_cast<double>(rc.refreshDuration) / 1e6,
                         1e9 / static_cast<double>(rc.refreshDuration));
            }
        }
    }
    VkPastPresentationTimingGOOGLE t[kDtCalls];
    uint32_t n = kDtCalls;
    const VkResult r = get_past_timing_(device_, swapchain_, &n, t);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return;
    const int64_t cycle = refresh_cycle_ns_.load(std::memory_order_relaxed);
    if (dt_win_start_ns_ == 0) dt_win_start_ns_ = now;
    for (uint32_t i = 0; i < n; ++i) {
        const VkPastPresentationTimingGOOGLE& p = t[i];
        if (p.actualPresentTime == 0) continue;
        const int64_t actual = static_cast<int64_t>(p.actualPresentTime);
        ++dt_frames_;
        const DtCall& c = dt_calls_[p.presentID % kDtCalls];
        if (c.id == p.presentID && actual > c.call_ns) {
            const double ms = static_cast<double>(actual - c.call_ns) / 1e6;
            dt_lat_sum_ms_ += ms;
            dt_lat_max_ms_ = std::max(dt_lat_max_ms_, ms);
            ++dt_lat_n_;
        }
        // Later than possible: the frame was ready for an earlier refresh than the one it was shown at.
        if (cycle > 0 && p.earliestPresentTime > 0 &&
            actual - static_cast<int64_t>(p.earliestPresentTime) > cycle / 2) {
            ++dt_late_;
        }
        if (dt_last_id_ != 0 && p.presentID == dt_last_id_ + 1 && actual > dt_last_actual_ns_) {
            const int64_t iv = actual - dt_last_actual_ns_;
            const double ms = static_cast<double>(iv) / 1e6;
            dt_iv_sum_ms_ += ms;
            dt_iv_min_ms_ = dt_iv_n_ ? std::min(dt_iv_min_ms_, ms) : ms;
            dt_iv_max_ms_ = std::max(dt_iv_max_ms_, ms);
            ++dt_iv_n_;
            if (cycle > 0) {
                const int64_t k = (iv + cycle / 2) / cycle;
                ++dt_refreshes_[k <= 0 ? 0 : k >= 4 ? 4 : k];
            }
        }
        dt_last_id_ = p.presentID;
        dt_last_actual_ns_ = actual;
    }
    if (now - dt_win_start_ns_ < 10'000'000'000LL) return;
    CYP_LOGI(kTag, "Display timing %.1fs: %llu frames on screen, refresh cycle %.2f ms | between frames on screen avg "
             "%.1f min %.1f max %.1f ms; refreshes 1: %llu, 2: %llu, 3: %llu, 4+: %llu (0: %llu) | present call to screen "
             "avg %.1f max %.1f ms | shown a refresh or more after it could have been %llu",
             static_cast<double>(now - dt_win_start_ns_) / 1e9, static_cast<unsigned long long>(dt_frames_),
             static_cast<double>(cycle) / 1e6, dt_iv_n_ ? dt_iv_sum_ms_ / static_cast<double>(dt_iv_n_) : 0.0,
             dt_iv_min_ms_, dt_iv_max_ms_, static_cast<unsigned long long>(dt_refreshes_[1]),
             static_cast<unsigned long long>(dt_refreshes_[2]), static_cast<unsigned long long>(dt_refreshes_[3]),
             static_cast<unsigned long long>(dt_refreshes_[4]), static_cast<unsigned long long>(dt_refreshes_[0]),
             dt_lat_n_ ? dt_lat_sum_ms_ / static_cast<double>(dt_lat_n_) : 0.0, dt_lat_max_ms_,
             static_cast<unsigned long long>(dt_late_));
    dt_win_start_ns_ = now;
    dt_frames_ = dt_late_ = dt_iv_n_ = dt_lat_n_ = 0;
    for (auto& k : dt_refreshes_) k = 0;
    dt_iv_sum_ms_ = dt_iv_min_ms_ = dt_iv_max_ms_ = dt_lat_sum_ms_ = dt_lat_max_ms_ = 0.0;
}

}  // namespace cyport::gfx::vk
