struct VerifiedInsnPatch {
    const char* name;
    uint64_t vm_off;
    uint32_t expected;
    uint32_t replacement;
};

// Writes one group of verified instruction words, whole or not at all: every word is compared first, then every
// page the group touches is made writable before the first word changes, so a refused mprotect leaves the code as
// it was instead of half-patched (the FSR 3 group spans four pages). Every mprotect failure is logged.
bool apply_patch_group(uintptr_t base, const VerifiedInsnPatch* patches, size_t count, const char* group) {
    for (size_t i = 0; i < count; ++i) {
        const uint32_t found = *reinterpret_cast<const uint32_t*>(base + patches[i].vm_off);
        if (found != patches[i].expected) {
            CYP_LOGW(kTag, "Skipped patch %s (found 0x%08x != expected 0x%08x)%s%s", patches[i].name, found,
                     patches[i].expected, count > 1 ? "; nothing of group " : "", count > 1 ? group : "");
            return false;
        }
    }
    const uintptr_t page_sz = static_cast<uintptr_t>(getpagesize());
    std::vector<uintptr_t> pages;
    for (size_t i = 0; i < count; ++i) {
        const uintptr_t pg = (base + patches[i].vm_off) & ~(page_sz - 1);
        if (std::find(pages.begin(), pages.end(), pg) == pages.end()) pages.push_back(pg);
    }
    size_t opened = 0;
    for (; opened < pages.size(); ++opened) {
        if (mprotect(reinterpret_cast<void*>(pages[opened]), page_sz, PROT_READ | PROT_WRITE) != 0) {
            CYP_LOGE(kTag, "Patch %s: mprotect(0x%llx, RW) failed (errno %d); none of its %zu words written", group,
                     static_cast<unsigned long long>(pages[opened]), errno, count);
            break;
        }
    }
    const bool writable = opened == pages.size();
    if (writable) {
        for (size_t i = 0; i < count; ++i) {
            auto* insn_ptr = reinterpret_cast<uint32_t*>(base + patches[i].vm_off);
            *insn_ptr = patches[i].replacement;
            __builtin___clear_cache(reinterpret_cast<char*>(insn_ptr), reinterpret_cast<char*>(insn_ptr + 1));
        }
    }
    for (size_t i = 0; i < opened; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_sz, PROT_READ | PROT_EXEC) != 0) {
            CYP_LOGE(kTag, "Patch %s: restoring r-x on page 0x%llx failed (errno %d); running code there will fault",
                     group, static_cast<unsigned long long>(pages[i]), errno);
        }
    }
    if (writable) {
        for (size_t i = 0; i < count; ++i) {
            CYP_LOGI(kTag, "Applied verified patch: %s @ 0x%llx", patches[i].name,
                     static_cast<unsigned long long>(base + patches[i].vm_off));
        }
    }
    return writable;
}

// CPUs without FEAT_SHA3 (no HWCAP_SHA3; the game is built for Apple M1, which has it): the main binary uses EOR3
// (three-way vector XOR, 91 sites, e.g. the hash loop at 0x101027eb8) unconditionally, so such a phone dies with
// SIGILL ILL_ILLOPC the first time one runs (2026-12-04 crash report, thread redDispatcher5). Each EOR3 becomes a
// branch to a stub of two plain EORs (or one ORR) that branches back to the next instruction: same result, same
// registers, no flags touched. The stubs live in one page allocated within branch range (+-128 MiB) of every site,
// just below the image (the game's __text is ~83 MiB). Sites are found by encoding in the image's instruction
// sections; the group is written whole or not at all (apply_patch_group compares every word first).
// CPUs without FEAT_FRINTTS (no HWCAP2_FRINT, ARMv8.2 cores such as Snapdragon 865 / 870 / 888): the main binary has 31
// vector FRINT32X (0x100fbc6bc.., 0x103f24aec..), each directly followed by FCVTZS to int32 (clang's lrintf). FRINT32X
// becomes FRINTX in place (same rounding mode and inexact flag, ARMv8.0): for values that fit in int32 the FCVTZS result
// is identical; outside int32 (undefined behaviour in the source) FCVTZS saturates instead of giving INT_MIN, and NaN
// gives 0 instead of INT_MIN. FRINT64X becomes FRINTX the same way. One word each, verified, no stubs.
void patch_frint_without_frintts(loader::LoadedImage* img) {
#if defined(__aarch64__)
#ifndef HWCAP2_FRINT
#define HWCAP2_FRINT (1 << 8)
#endif
    if ((getauxval(AT_HWCAP2) & HWCAP2_FRINT) != 0) return;
    const auto base = static_cast<uintptr_t>(img->base);
    std::vector<VerifiedInsnPatch> patches;
    for (const auto& seg : img->parsed.segments) {
        for (const auto& sec : seg.sections) {
            if ((sec.flags & 0x80000400u) == 0 || sec.size < 4) continue;
            auto* host = static_cast<const uint32_t*>(img->vm_to_host(sec.addr));
            if (!host) continue;
            const size_t n = static_cast<size_t>(sec.size / 4);
            for (size_t i = 0; i < n; ++i) {
                // FRINT32X / FRINT64X (vector, 2S / 4S / 2D): 0 Q 1 01110 0 sz 1 00001 1111o 10 Rn Rd
                if ((host[i] & 0xBFBFEC00u) == 0x2E21E800u) {
                    const auto addr = reinterpret_cast<uintptr_t>(host + i);
                    patches.push_back({"frint32x_to_frintx", addr - base, host[i], (host[i] & ~0xF000u) | 0x9000u});
                }
            }
        }
    }
    if (patches.empty()) return;
    const bool ok = apply_patch_group(base, patches.data(), patches.size(), "frint_without_frintts");
    CYP_LOGI(kTag, "CPU without FRINTTS: %zu FRINT32X/FRINT64X instructions of the game %s", patches.size(),
             ok ? "now run as FRINTX" : "NOT patched (the game will stop with SIGILL when it runs one)");
#else
    (void)img;
#endif
}

void patch_eor3_without_sha3(loader::LoadedImage* img) {
#if defined(__aarch64__)
#ifndef HWCAP_SHA3
#define HWCAP_SHA3 (1 << 17)
#endif
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
    if ((getauxval(AT_HWCAP) & HWCAP_SHA3) != 0) return;
    const auto base = static_cast<uintptr_t>(img->base);
    struct Site {
        uintptr_t addr;
        uint32_t word;
    };
    std::vector<Site> sites;
    for (const auto& seg : img->parsed.segments) {
        for (const auto& sec : seg.sections) {
            if ((sec.flags & 0x80000400u) == 0 || sec.size < 4) continue;  // S_ATTR_(PURE|SOME)_INSTRUCTIONS
            auto* host = static_cast<const uint32_t*>(img->vm_to_host(sec.addr));
            if (!host) continue;
            const size_t n = static_cast<size_t>(sec.size / 4);
            for (size_t i = 0; i < n; ++i) {
                if ((host[i] & 0xFFE08000u) == 0xCE000000u) {  // EOR3 Vd.16B, Vn.16B, Vm.16B, Va.16B
                    sites.push_back({reinterpret_cast<uintptr_t>(host + i), host[i]});
                }
            }
        }
    }
    if (sites.empty()) {
        CYP_LOGI(kTag, "CPU without SHA3: the game binary has no EOR3; nothing to patch");
        return;
    }
    uintptr_t lo = sites.front().addr, hi = sites.front().addr;
    for (const Site& s : sites) {
        lo = std::min(lo, s.addr);
        hi = std::max(hi, s.addr);
    }
    const uintptr_t page_sz = static_cast<uintptr_t>(getpagesize());
    const size_t bytes = ((sites.size() * 3 * 4) + page_sz - 1) & ~(page_sz - 1);
    constexpr intptr_t kRange = (128ll << 20) - (1 << 20);  // B reach, with a margin
    auto in_range = [&](uintptr_t p) {
        return static_cast<intptr_t>(hi - p) < kRange && static_cast<intptr_t>(p + bytes - lo) < kRange;
    };
    uint32_t* pool = nullptr;
    for (int k = 1; k <= 96 && !pool; ++k) {
        const uintptr_t want = (img->span_start - static_cast<uintptr_t>(k) * (1u << 20) - bytes) & ~(page_sz - 1);
        if (!in_range(want)) break;
        void* p = mmap(reinterpret_cast<void*>(want), bytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == MAP_FAILED) continue;
        if (reinterpret_cast<uintptr_t>(p) == want || in_range(reinterpret_cast<uintptr_t>(p))) {
            pool = static_cast<uint32_t*>(p);
        } else {
            munmap(p, bytes);  // an old kernel took the address as a hint and put it elsewhere
        }
    }
    if (!pool) {
        CYP_LOGE(kTag, "CPU without SHA3: no free memory within branch range of the game's %zu EOR3 instructions; "
                 "the game will stop with SIGILL when it runs one", sites.size());
        return;
    }
    auto vec_eor = [](uint32_t d, uint32_t n, uint32_t m) { return 0x6E201C00u | (m << 16) | (n << 5) | d; };
    auto branch = [](uintptr_t from, uintptr_t to) {
        return 0x14000000u | (static_cast<uint32_t>((static_cast<intptr_t>(to) - static_cast<intptr_t>(from)) >> 2) &
                              0x03FFFFFFu);
    };
    std::vector<VerifiedInsnPatch> patches;
    patches.reserve(sites.size());
    uint32_t* w = pool;
    for (const Site& s : sites) {
        const uint32_t d = s.word & 31u, n = (s.word >> 5) & 31u, a = (s.word >> 10) & 31u, m = (s.word >> 16) & 31u;
        uint32_t* stub = w;
        if (d != a) {  // d = n ^ m (d may be n or m), then d ^= a (a untouched)
            *w++ = vec_eor(d, n, m);
            *w++ = vec_eor(d, d, a);
        } else if (d != m) {  // d is a: d ^= n, then d ^= m (m untouched)
            *w++ = vec_eor(d, d, n);
            *w++ = vec_eor(d, d, m);
        } else {  // d = a = m: n ^ a ^ a = n
            *w++ = 0x4EA01C00u | (n << 16) | (n << 5) | d;  // ORR Vd.16B, Vn.16B, Vn.16B (MOV)
        }
        *w = branch(reinterpret_cast<uintptr_t>(w), s.addr + 4);
        ++w;
        patches.push_back({"eor3_to_stub", s.addr - base, s.word, branch(s.addr, reinterpret_cast<uintptr_t>(stub))});
    }
    __builtin___clear_cache(reinterpret_cast<char*>(pool), reinterpret_cast<char*>(w));
    if (mprotect(pool, bytes, PROT_READ | PROT_EXEC) != 0) {
        CYP_LOGE(kTag, "CPU without SHA3: making the EOR3 stubs executable failed (errno %d); not patched", errno);
        munmap(pool, bytes);
        return;
    }
#if defined(PR_SET_VMA) && defined(PR_SET_VMA_ANON_NAME)
    prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, reinterpret_cast<uintptr_t>(pool), bytes,
          reinterpret_cast<uintptr_t>("cyport eor3 stubs"));
#endif
    const bool ok = apply_patch_group(base, patches.data(), patches.size(), "eor3_without_sha3");
    CYP_LOGI(kTag, "CPU without SHA3: %zu EOR3 instructions of the game %s (stubs at %p, %zu bytes)", sites.size(),
             ok ? "now run as two EORs" : "NOT patched (the game will stop with SIGILL when it runs one)",
             static_cast<void*>(pool), bytes);
#else
    (void)img;
#endif
}

// Set by prepare_fsr3_upscaler_option when the served options.json lists FSR 3 in Resolution Scaling.
std::atomic<bool> g_fsr3_upscaler_listed{false};
// The served options.json has the FSR 3 quality list Auto / NativeAA / Quality / Balanced / Performance / Dynamic
// (the first-run default "Quality" is position 2 of it).
std::atomic<bool> g_fsr3_quality_list_known{false};
constexpr char kMacOptionsSuffix[] = "/r6/config/settings/platform/mac/options.json";

// The quoted strings of the JSON array whose '[' is at `open` (the names in it have no escapes); *close = its ']'.
bool json_string_array(const std::string& s, size_t open, size_t* close, std::vector<std::string>* out) {
    out->clear();
    for (size_t i = open + 1; i < s.size();) {
        const char c = s[i];
        if (c == ']') {
            *close = i;
            return true;
        }
        if (c == '"') {
            const size_t e = s.find('"', i + 1);
            if (e == std::string::npos) return false;
            out->push_back(s.substr(i + 1, e - i - 1));
            i = e + 1;
        } else if (c == ',' || std::isspace(static_cast<unsigned char>(c))) {
            ++i;
        } else {
            return false;
        }
    }
    return false;
}

// AMD FSR 3 in Resolution Scaling (0.1.240 behind the launcher's FSR 3 test switch, always since 0.1.241 and the
// first-run default): this macOS build defines the Resolution Scaling setting in the game's
// r6/config/settings/platform/mac/options.json as "Off", "FSR2", "MetalFX" (is_dynamic false), so the menu never offers
// FSR 3, although the game has the FSR 3 upscaler (UpscalingType 3, the FSR manager's Upscale 0x104395adc) and the
// same file carries its sub-settings ("FSR3" quality with NativeAA, "FSR3_Sharpness"). The FSR 3 frame generator gets
// its render sizes only from that upscaler (0.1.239, log 232849: with the MetalFX upscaler one of its passes asks
// 67108864 x 67108864 groups every frame). A copy of the file with "FSR3" inserted before "MetalFX" (the order of the
// game's own GetAvailableResolutionScalingTechniques 0x1047bacf0) is written to <data>/config_overrides/ and served in
// its place; the game folder stays read-only. Both arrays are compared with the expected lists first; anything else
// leaves the game's file in use. apply_cp2077_patches then makes the position -> type formulas count FSR 3. Ran in
// 0.1.240 (logs 235115, 235340): upscaler set up, Performance 640x360 -> 1280x720, NativeAA at full size.
void prepare_fsr3_upscaler_option(const RunnerConfig& cfg) {
    const std::string src = darwin::remap_darwin_path((cfg.game_root + kMacOptionsSuffix).c_str());
    auto fail = [&](const char* why) {
        CYP_LOGW(kTag, "Resolution Scaling: AMD FSR 3 not added (%s, '%s'); the menu keeps Off / FSR 2 / MetalFX and the "
                 "first run keeps the game's defaults", why, src.c_str());
    };
    std::string text;
    if (FILE* f = std::fopen(src.c_str(), "rb")) {
        char buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    if (text.empty()) return fail("file not read");
    const size_t name = text.find("\"name\": \"ResolutionScaling\"");
    if (name == std::string::npos) return fail("no ResolutionScaling setting");
    size_t block_end = text.find("\"name\"", name + 8);
    if (block_end == std::string::npos) block_end = text.size();
    const size_t values = text.find("\"values\"", name);
    const size_t display = text.find("\"display_values\"", name);
    if (values == std::string::npos || display == std::string::npos || values > block_end || display > block_end) {
        return fail("values not found in the setting");
    }
    const size_t v_open = text.find('[', values), d_open = text.find('[', display);
    size_t v_close = 0, d_close = 0;
    std::vector<std::string> v, d;
    if (v_open > block_end || d_open > block_end || !json_string_array(text, v_open, &v_close, &v) ||
        !json_string_array(text, d_open, &d_close, &d)) {
        return fail("values not readable");
    }
    const std::vector<std::string> want_v = {"Off", "FSR2", "MetalFX"};
    const std::vector<std::string> want_d = {"UI-Settings-Video-QualitySetting-Off", "UI-Settings-Video-Advanced-FSR2",
                                             "UI-Settings-Video-Advanced-MFX"};
    if (v != want_v || d != want_d) return fail("values are not Off / FSR2 / MetalFX");
    // The FSR 3 quality list, for the first-run default "Quality" (position 2; apply_cp2077_patches). Read before the
    // insertions below move the text.
    {
        const size_t q = text.find("\"name\": \"FSR3\"");
        size_t q_end = q == std::string::npos ? std::string::npos : text.find("\"name\"", q + 8);
        if (q_end == std::string::npos) q_end = text.size();
        const size_t q_values = q == std::string::npos ? std::string::npos : text.find("\"values\"", q);
        const size_t q_open = q_values == std::string::npos ? std::string::npos : text.find('[', q_values);
        size_t q_close = 0;
        std::vector<std::string> qv;
        const std::vector<std::string> want_q = {"Auto", "NativeAA", "Quality", "Balanced", "Performance", "Dynamic"};
        if (q_open != std::string::npos && q_open < q_end && json_string_array(text, q_open, &q_close, &qv) &&
            qv == want_q) {
            g_fsr3_quality_list_known.store(true, std::memory_order_relaxed);
        } else {
            CYP_LOGW(kTag, "Resolution Scaling: the FSR 3 quality list is not Auto / NativeAA / Quality / Balanced / "
                     "Performance / Dynamic; the first run keeps the game's FSR 3 quality");
        }
    }
    // display_values follow values in the file: insert there first so the earlier offset stays valid.
    const size_t d_mfx = text.find("\"UI-Settings-Video-Advanced-MFX\"", d_open);
    const size_t v_mfx = text.find("\"MetalFX\"", v_open);
    if (d_mfx > d_close || v_mfx > v_close || v_close > d_open) return fail("unexpected layout");
    text.insert(d_mfx, "\"UI-Settings-Video-Advanced-FSR3\", ");
    text.insert(v_mfx, "\"FSR3\", ");
    const std::string dir = cfg.data_dir + "/config_overrides";
    ensure_dir(dir);
    const std::string out = dir + "/mac_options_fsr3.json";
    FILE* f = std::fopen(out.c_str(), "wb");
    if (!f) return fail("copy not writable");
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok) return fail("copy not written");
    darwin::set_game_file_override(kMacOptionsSuffix, out);
    g_fsr3_upscaler_listed.store(true, std::memory_order_relaxed);
    // The game's first run (InGameConfig::IsFirstRun) picks its own graphics defaults; without a saved settings file
    // this start is one. Only for the log: the first-run defaults are a code patch (apply_cp2077_patches).
    const std::string user_settings =
        cfg.data_dir + "/home/Library/Application Support/CD Projekt Red/Cyberpunk 2077/UserSettings.json";
    const bool first_run = ::access(user_settings.c_str(), F_OK) != 0;
    CYP_LOGI(kTag, "Resolution Scaling lists Off / FSR2 / FSR3 / MetalFX (options.json served from '%s', %zu bytes); "
             "saved settings %s", out.c_str(), text.size(),
             first_run ? "absent: the game's first run, defaults AMD FSR 3 Quality without frame generation"
                       : "present: the game keeps the player's choice");
}

// ray_tracing: the Vulkan device has ray queries (docs/raytracing.md). MetalFX Frame Interpolation is always reported
// as supported (docs/metalfx_frame_interpolation.md; the off marker of 0.1.182-0.1.197 is gone).
// Settings bridge: the game keeps UserSettings.json in the app's private folder, which adb cannot reach on a release
// build. At start, <cyport>/settings/apply.json (if present) replaces it and is renamed to applied.json; then the
// file in use is copied to <cyport>/settings/live.json. tools/bd_gfx.sh drives both.
static bool copy_whole_file(const std::string& from, const std::string& to) {
    FILE* in = std::fopen(from.c_str(), "rb");
    if (!in) return false;
    std::string data;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) data.append(buf, n);
    std::fclose(in);
    if (data.empty()) return false;
    FILE* out = std::fopen(to.c_str(), "wb");
    if (!out) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), out) == data.size();
    return std::fclose(out) == 0 && ok;
}

void sync_user_settings_bridge(const RunnerConfig& cfg) {
    const size_t slash = cfg.game_root.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return;
    const std::string bridge = cfg.game_root.substr(0, slash) + "/settings";
    const std::string dir = cfg.data_dir + "/home/Library/Application Support/CD Projekt Red/Cyberpunk 2077";
    const std::string user = dir + "/UserSettings.json";
    ensure_dir(bridge);
    const std::string apply = bridge + "/apply.json";
    if (::access(apply.c_str(), F_OK) == 0) {
        ensure_dir(dir);
        const bool ok = copy_whole_file(apply, user);
        std::rename(apply.c_str(), (bridge + (ok ? "/applied.json" : "/apply_failed.json")).c_str());
        CYP_LOGI(kTag, "settings bridge: %s -> UserSettings.json %s", apply.c_str(), ok ? "applied" : "FAILED");
    }
    const bool live = copy_whole_file(user, bridge + "/live.json");
    CYP_LOGI(kTag, "settings bridge: live.json %s", live ? "written" : "not written (no saved settings yet)");
}

void apply_cp2077_patches(loader::LoadedImage* main_img, bool ray_tracing) {
    patch_eor3_without_sha3(main_img);
    patch_frint_without_frintts(main_img);
    std::vector<VerifiedInsnPatch> patches = {
        {"pool_16gb_to_4gb", 0x0000ee28ULL, 0xd2c00088u, 0xd2c00028u},
        {"pool_64gb_to_4gb", 0x0000ee68ULL, 0xd2c00209u, 0xd2c00029u},
        {"pool_32gb_to_4gb", 0x0000eeacULL, 0xd2c00109u, 0xd2c00029u},
        {"watchdog_skip",    0x03c567ecULL, 0xf001cc61u, 0x14000018u},
    };
    if (ray_tracing) {
        // The game's device capability function (0x103a71c04..0x103a71d5c) allows ray tracing only when
        // recommendedMaxWorkingSetSize is above 0x1800FFFFF (about 6 GiB): `cmp x9, x25 ; ccmp w8, #0, #4, hi`. The
        // runtime reports 3 GiB on purpose (the same value sizes the game's heaps, and it marks the device as low
        // on memory below that threshold), so that one comparison becomes `cmp x9, #0`: any non-zero working set
        // passes, and the other conditions (supportsRaytracing, device name, OS version) stay.
        patches.push_back({"rt_working_set_gate", 0x03a71d20ULL, 0xeb19013fu, 0xf100013fu});
    }
    const auto base = static_cast<uintptr_t>(main_img->base);
    std::vector<VerifiedInsnPatch> fsr3_upscaler_group;  // FSR 3 in Resolution Scaling, one group after the single patches
    {
        // The same device capability function stores "MetalFX Frame Interpolation supported" (device data + 0x10,
        // read by GetHardwareMFXFrameInterpolationSupport 0x1045ff5e8) as (operatingSystemVersion.major > 26):
        // `cmp x8, #0x1a ; cset w8, gt ; ... ; strb w8, [x24, #0x10]` at 0x103a71dac..0x103a71db8. The runtime
        // reports macOS 15.5, so the game never offers MetalFX in its Frame Generation setting. Only the cset
        // becomes `mov w8, #1`; the denoiser flag next to it (+0xf, from the same version) stays 0, and the
        // reported OS version does not change (other paths depend on it). The neighbouring instructions are
        // compared first, so another build of the game is left alone.
        const auto* w = reinterpret_cast<const uint32_t*>(base + 0x03a71dacULL);
        if (w[0] == 0xf100691fu && w[3] == 0x39004308u) {
            patches.push_back({"metalfx_frame_interpolation_supported", 0x03a71db0ULL, 0x1a9fd7e8u, 0x52800028u});
        } else {
            CYP_LOGW(kTag, "MetalFX frame generation: the capability code at 0x103a71dac is not the expected one "
                     "(0x%08x, 0x%08x); not patched", w[0], w[3]);
        }
    }
    {
        // FSR 3 frame generation is always offered (0.1.243, the player's wish; 0.1.238-0.1.242 behind a launcher test
        // switch, 0.1.182-0.1.237 hidden from the list by the 32-word group hide_fsr3, see docs/workarounds.md item 43).
        // GetAvailableFrameGenerationTechniques (0x1047bc3ac) lists "Off" and "FSR3" unconditionally and "MetalFX" when
        // supported (patch above). The renderer (0x10458c888..0x10458c89c, the only caller of the FSR 3 manager's Reset)
        // turns FSR 3 FG on only when the mode at start AND the requested type are both 2. The requested type is a
        // FrameGenerationType (FSR3 = 2), but the mode at start is the setting's POSITION in
        // GetAllFrameGenerationTechniques, which this macOS build fills with "Off", "FSR3", "MetalFX": FSR 3 is position
        // 1, so the two never match. It is also fixed at start-up: a player who starts with MetalFX (position 2) and
        // picks FSR 3 in the menu gets nothing (0.1.238, log 231713). The accessor FrameGenerationModeOnStart
        // (0x104606c68) has two callers, both here (== 2 and == 3); the stored byte (renderer + 0x7d74, written at
        // 0x1045fcf1c) is otherwise only copied into a settings snapshot. So the start-mode condition is dropped: the
        // `b.ne` after `bl 0x104606c68 ; cmp w0, #2` becomes a nop, and FSR 3 FG follows the requested type alone
        // (`cmp w21, #2`), like the MetalFX path does. MetalFX (5) and Off (0) still fail that check. The frame
        // generator gets its render sizes only from the FSR 3 upscaler (UpscalingType 3 runs the manager's Upscale).
        constexpr uint32_t kNop = 0xd503201fu;
        if (*reinterpret_cast<const uint32_t*>(base + 0x0458c88cULL) == 0x9401e8f7u &&
            *reinterpret_cast<const uint32_t*>(base + 0x0458c890ULL) == 0x7100081fu &&
            *reinterpret_cast<const uint32_t*>(base + 0x0458c898ULL) == 0x71000abfu) {
            patches.push_back({"fsr3_fg_ignore_mode_at_start", 0x0458c894ULL, 0x54000221u, kNop});
            CYP_LOGI(kTag, "FSR 3 frame generation: offered in the Frame Generation list and follows the menu without "
                     "the start-up mode; it needs Graphics -> Resolution Scaling = AMD FSR 3");
        } else {
            CYP_LOGW(kTag, "FSR 3 frame generation: the renderer's check at 0x10458c88c..0x10458c898 is not the "
                     "expected code; not patched (the game will not switch FSR 3 FG on)");
        }
    }
    // FSR 3 in Resolution Scaling (prepare_fsr3_upscaler_option served options.json with Off / FSR2 / FSR3 / MetalFX).
    // Two copies of the list position -> UpscalingType formula, in GetUpscalingType (0x1047bd45c) and
    // OnResolutionScalingChanged (0x1047c03dc): `csinc w8, wzr, wP, eq ; cmp w8, #2 ; cinc wT, w8, hi ; ...` count Off 0
    // and FSR2 2, then skip type 3 (FSR 3) and, without FSR 4, types 4..6, so position 2 is MetalFX (7). The `cinc` that
    // skips type 3 becomes `mov wT, w8`: position 2 -> 3 (FSR 3), position 3 -> 7 (MetalFX). The way back
    // (SetResolutionScaling 0x1047ba980) already gives 3 -> 2 and clamps MetalFX to the last position. The graphics
    // presets (SetResolutionScalingBasedOnPreset 0x1047ba3d8) set position 1 for a preset with FSR 2 and
    // SetResolutionScaling(7) - the last position - for one with MetalFX (no longer called with the FSR 3 upscaler
    // listed: presets_keep_upscaler below). FSR 4 (renderer vtable +0x60) is never
    // supported here (the runtime reports macOS 15); with it, position 3 would be FSR 4. The `cmp w8, #2` before each
    // word is compared as well; on any mismatch the game's options.json is served again, so the menu and the formula
    // never disagree.
    std::vector<VerifiedInsnPatch> first_run_group;  // first-run defaults, only together with the upscaler group
    std::vector<VerifiedInsnPatch> preset_group;     // quick presets leave the upscaler alone, same condition
    if (g_fsr3_upscaler_listed.load(std::memory_order_relaxed)) {
        if (*reinterpret_cast<const uint32_t*>(base + 0x047bd4d0ULL) == 0x7100091fu &&
            *reinterpret_cast<const uint32_t*>(base + 0x047c03e4ULL) == 0x7100091fu) {
            fsr3_upscaler_group = {
                {"upscaler_pos_to_type_fsr3_1", 0x047bd4d4ULL, 0x1a889513u, 0x2a0803f3u},
                {"upscaler_pos_to_type_fsr3_2", 0x047c03e8ULL, 0x1a889515u, 0x2a0803f5u},
            };
        } else {
            darwin::set_game_file_override(kMacOptionsSuffix, "");
            CYP_LOGW(kTag, "Resolution Scaling: the formulas at 0x1047bd4d0 / 0x1047c03e4 are not the expected code; "
                     "AMD FSR 3 not added (the game's options.json is used)");
        }
        // First-run defaults (the player's wish, 2026-12-02): AMD FSR 3, quality "Quality", no frame generation.
        // SelectQualityLevel (0x1047d487c) calls OnDetectCapabilitiesOnFreshStart_GraphicsTab (0x1047c2a2c) only when
        // InGameConfig::IsFirstRun; that function sets list settings to their LAST position (`ldr w8, [xV, #0x9c]`
        // = the value count ; `cmp w8, #1 ; csinc w8, w8, wzr, lt ; sub w8, w8, #1`): the FSR 2 and FSR 3 quality
        // lists (CNames from the globals 0x109665420 "FSR2" / 0x109665428 "FSR3", filled at 0x1047c7cdc / 0x1047c7d54)
        // to "Dynamic", Resolution Scaling to MetalFX, Frame Generation to MetalFX. The three `sub` become a fixed
        // position: FSR 3 quality 2 ("Quality" of Auto / NativeAA / Quality / ..., checked in options.json), Resolution
        // Scaling 2 (FSR 3 in the served list), Frame Generation 0 ("Off" heads the list in every variant). The
        // instruction that names each variable is compared too (ldr x1, [x22, #0x218] for FSR3; the top movk of the
        // ResolutionScaling / FrameGeneration CName).
        // The same start then applies the detected quick preset, and its preset-change listener (0x104609e80 ->
        // OnPresetChanged 0x1047bf7b0, the Apple Silicon preset: GetRenderSettings_AppleSilicon, upscaler type 7 at
        // +0x19c) writes Resolution Scaling TWICE, so MetalFX replaced the first-run FSR 3:
        //  1. MapRenderingSettingsToInGameSettings (0x1047d61f4, called only from OnPresetChanged at 0x1047bf864) ends
        //     with `ResolutionScaling = min(settings +0x19c, count - 1)` - the TYPE used as a list position, so 7 is
        //     clamped to the last position, MetalFX - through the list setter 0x1012d35dc (`bl` at 0x1047d7410), then
        //     the FSR 2 / MetalFX quality lists from +0x184 / +0x198;
        //  2. SetResolutionScalingBasedOnPreset (0x1047ba3d8; its only caller is the `bl` at 0x1047bf874) sets the
        //     upscaler again from the same +0x19c (2 -> FSR 2, 7 -> MetalFX, else Off).
        // Log 005937 (0.1.241): all three first_run_* patches applied, MetalFX temporal scaler 12 s later. 0.1.242 NOPed
        // only call 2 and log 081603 (0.1.243, first run) still had MetalFX from call 1 - which therefore is the LAST
        // write of the first run. 0.1.244 NOPed call 1 as well and log 082628 (first run) had NO upscaler (type 0,
        // "Off" in the menu) until the player picked FSR 3: something between the first-run function and the preset
        // leaves Off, and on the Mac only the preset's write covered it (the FSR 3 quality from first_run_fsr3_quality
        // did survive: "quality 1" = 1280x720 from 1080p). So call 1 now sets FSR 3 instead of the preset's type:
        // `ldrb w8, [x19, #0x19c]` -> `mov w8, #2` (presets_upscaler_fsr3; the following `min(w8, count - 1)`, the
        // empty-list -1 and the setter are kept), and call 2 stays a NOP (presets_keep_upscaler). A quick preset - on the
        // first run, on "restore defaults" or picked in the menu - selects AMD FSR 3 as the game's presets selected
        // MetalFX before. Normal launches do not apply a preset (logs 002942 / 003651 / 080326 / 080738 with saved
        // settings: FSR 3 from the start on 0.1.241-0.1.242). The words around each site are compared too: the
        // ResolutionScaling CName (movz/movk), the list lookup, the argument move and the setter call after the load;
        // the MapRenderingSettingsToInGameSettings call, argument moves and the notification around call 2.
        const auto word = [base](uint64_t off) { return *reinterpret_cast<const uint32_t*>(base + off); };
        if (!fsr3_upscaler_group.empty()) {
            const bool map_site = word(0x047d73d4ULL) == 0xd28b1308u && word(0x047d73e0ULL) == 0xf2f32248u &&
                                  word(0x047d73e8ULL) == 0xaa1503e0u && word(0x047d73ecULL) == 0x972bb6f4u &&
                                  word(0x047d73f4ULL) == 0xb9409c09u && word(0x047d740cULL) == 0xaa1403e2u &&
                                  word(0x047d7410ULL) == 0x972bf073u && word(0x047d7414ULL) == 0x3940a2e8u;
            const bool by_preset_site = word(0x047bf864ULL) == 0x94005a64u && word(0x047bf868ULL) == 0x910843e0u &&
                                        word(0x047bf86cULL) == 0xaa1403e1u && word(0x047bf870ULL) == 0xaa1303e2u &&
                                        word(0x047bf878ULL) == 0xaa1503e0u && word(0x047bf87cULL) == 0x528000c1u;
            if (map_site && by_preset_site) {
                preset_group = {
                    {"presets_upscaler_fsr3", 0x047d73f0ULL, 0x39467268u, 0x52800048u},
                    {"presets_keep_upscaler", 0x047bf874ULL, 0x97ffead9u, 0xd503201fu},
                };
            } else {
                CYP_LOGW(kTag, "Quick presets: %s is not the expected code; presets keep setting the upscaler (MetalFX)",
                         map_site ? "OnPresetChanged at 0x1047bf864..0x1047bf87c"
                                  : "MapRenderingSettingsToInGameSettings at 0x1047d73d4..0x1047d7414");
            }
        }
        const bool rs_site = word(0x047c2be0ULL) == 0xf2f32248u && word(0x047c2c08ULL) == 0xb9409e88u &&
                             word(0x047c2c0cULL) == 0x7100051fu && word(0x047c2c10ULL) == 0x1a9fb508u;
        const bool fg_site = word(0x047c2c6cULL) == 0xf2e359c8u && word(0x047c2c8cULL) == 0xb9409e88u &&
                             word(0x047c2c90ULL) == 0x7100051fu && word(0x047c2c94ULL) == 0x1a9fb508u;
        const bool q_site = word(0x047c2b48ULL) == 0xf9410ec1u && word(0x047c2b68ULL) == 0xf2e92828u &&
                            word(0x047c2b7cULL) == 0xb9409ea8u && word(0x047c2b80ULL) == 0x7100051fu &&
                            word(0x047c2b84ULL) == 0x1a9fb508u;
        if (!fsr3_upscaler_group.empty() && rs_site && fg_site) {
            first_run_group = {
                {"first_run_upscaler_fsr3", 0x047c2c14ULL, 0x51000508u, 0x52800048u},
                {"first_run_frame_generation_off", 0x047c2c98ULL, 0x51000508u, 0x52800008u},
            };
            if (q_site && g_fsr3_quality_list_known.load(std::memory_order_relaxed)) {
                first_run_group.push_back({"first_run_fsr3_quality", 0x047c2b88ULL, 0x51000508u, 0x52800048u});
            } else {
                CYP_LOGW(kTag, "First-run defaults: the FSR 3 quality site at 0x1047c2b48..0x1047c2b88 or the quality "
                         "list is not the expected one; the first run keeps the game's FSR 3 quality");
            }
        } else if (!fsr3_upscaler_group.empty()) {
            CYP_LOGW(kTag, "First-run defaults: OnDetectCapabilitiesOnFreshStart_GraphicsTab at 0x1047c2be0..0x1047c2c98 "
                     "is not the expected code; the first run keeps the game's defaults (MetalFX)");
        }
    }
    for (const auto& p : patches) {
        apply_patch_group(base, &p, 1, p.name);
    }
    bool fsr3_upscaler_ok = false;
    if (!fsr3_upscaler_group.empty()) {
        fsr3_upscaler_ok = apply_patch_group(base, fsr3_upscaler_group.data(), fsr3_upscaler_group.size(), "fsr3_upscaler");
        if (fsr3_upscaler_ok) {
            CYP_LOGI(kTag, "Resolution Scaling: AMD FSR 3 added (position 2 -> UpscalingType 3, MetalFX position 3 -> 7)");
        } else {
            darwin::set_game_file_override(kMacOptionsSuffix, "");
            CYP_LOGW(kTag, "Resolution Scaling: AMD FSR 3 not added (patch refused, see above); the game's options.json "
                     "is used");
        }
    }
    if (fsr3_upscaler_ok && !first_run_group.empty()) {
        if (apply_patch_group(base, first_run_group.data(), first_run_group.size(), "first_run_defaults")) {
            CYP_LOGI(kTag, "First-run defaults: Resolution Scaling = AMD FSR 3, %s, Frame Generation = Off (they apply "
                     "only when the game has no saved settings)",
                     first_run_group.size() == 3 ? "FSR 3 quality = Quality" : "FSR 3 quality = the game's");
        } else {
            CYP_LOGW(kTag, "First-run defaults: patch refused (see above); the first run keeps the game's defaults");
        }
    }
    if (fsr3_upscaler_ok && !preset_group.empty()) {
        if (apply_patch_group(base, preset_group.data(), preset_group.size(), "presets_keep_upscaler")) {
            CYP_LOGI(kTag, "Quick presets: Resolution Scaling from a preset is AMD FSR 3 (the Apple Silicon preset used to "
                     "set MetalFX twice, in MapRenderingSettingsToInGameSettings and SetResolutionScalingBasedOnPreset; "
                     "the first run applies a preset after its defaults)");
        } else {
            CYP_LOGW(kTag, "Quick presets: patch refused (see above); presets keep setting the upscaler (MetalFX)");
        }
    }
}

// The launcher's "Memory for the game" as a floor on the game's texture mip skip (cp2077_memory_budget.hpp). The game
// keeps one global, GlobalTextureSettings at 0x109d1cda0: +0x10 the number of top mips every texture it creates leaves
// out, +0x11 "console variants" (adds the texture's own console mip offset). Both texture creation paths read it
// (0x104589ac8 and 0x10458a198: skip = +0x10 [+ console offset], 0 for texture group 0xc) and clamp it themselves
// (0x10458a8d8: at most mips - 1; block-compressed formats step back until both dimensions stay multiples of 4), so a
// larger skip only drops more top mips. Its only writer is SelectTextureQualityLevel (0x1047d4660; called at start-up
// and when Texture Quality changes in the menu, level = the menu's position + 2): Console 0x100, ConsoleSafe 0x101,
// Low 2, Medium 1, High `strh wzr`, SafeMode 5, Auto by its memory figure (< 2 GiB 5, < 4 GiB 2, < 6 GiB 1, else 0).
// Each constant below the floor becomes the floor: `mov w9, #F` (High: `adrp x9` -> `mov w9, #F` and its `strh wzr`
// -> `b 0x1047d4750`, the store the other levels share; x9 is not read after it, x8 stays the global). The shared
// store (`adrp x10 ; strh w9, [x10, #0xdb0]`), the `b` after High's store, the level compare and the Auto result's
// store are compared as well. Applies only to textures created afterwards: before the first load at start-up.
bool apply_texture_mip_floor(loader::LoadedImage* main_img, int floor) {
    if (floor <= 0) return true;
    const auto base = static_cast<uintptr_t>(main_img->base);
    const auto word = [base](uint64_t off) { return *reinterpret_cast<const uint32_t*>(base + off); };
    if (word(0x047d46bcULL) != 0x71000a7fu || word(0x047d46e4ULL) != 0x1400001du ||
        word(0x047d4750ULL) != 0x9002aa4au || word(0x047d4754ULL) != 0x791b6149u ||
        word(0x047d4794ULL) != 0x39004109u) {
        CYP_LOGW(kTag, "Texture mip floor: SelectTextureQualityLevel at 0x1047d46bc..0x1047d4794 is not the expected "
                 "code; not patched (the game's Texture Quality alone decides)");
        return false;
    }
    const auto mov_w9 = [](uint32_t imm) { return 0x52800009u | (imm << 5); };
    const uint32_t f = static_cast<uint32_t>(std::min(floor, 4));
    std::vector<VerifiedInsnPatch> group = {
        {"tex_mip_floor_high", 0x047d46dcULL, 0x9002aa49u, mov_w9(f)},
        {"tex_mip_floor_high_store", 0x047d46e0ULL, 0x791b613fu, 0x1400001cu},  // b 0x1047d4750
        {"tex_mip_floor_console", 0x047d472cULL, 0x52802009u, mov_w9(0x100 + f)},
        {"tex_mip_floor_auto_6gib", 0x047d4784ULL, 0x1a9f27e9u, mov_w9(f)},     // was cset w9, lo (0 or 1)
    };
    if (f >= 2) {
        group.push_back({"tex_mip_floor_medium", 0x047d4734ULL, 0x52800029u, mov_w9(f)});
        group.push_back({"tex_mip_floor_console_safe", 0x047d474cULL, 0x52802029u, mov_w9(0x100 + f)});
    }
    if (f >= 3) {
        group.push_back({"tex_mip_floor_low", 0x047d46fcULL, 0x52800049u, mov_w9(f)});
        group.push_back({"tex_mip_floor_auto_4gib", 0x047d4778ULL, 0x52800049u, mov_w9(f)});
    }
    if (!apply_patch_group(base, group.data(), group.size(), "texture_mip_floor")) {
        CYP_LOGW(kTag, "Texture mip floor: patch refused (see above); the game's Texture Quality alone decides");
        return false;
    }
    CYP_LOGI(kTag, "Texture mip floor: every texture the game creates skips at least %u top mip(s) (%zu words in "
             "SelectTextureQualityLevel; menu Texture Quality High / Medium / Low = %u / %u / %u)", f, group.size(), f,
             std::max(1u, f), std::max(2u, f));
    return true;
}
