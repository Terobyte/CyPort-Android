// metal_shaders.cpp, part: Versioned on-disk SPIR-V cache, GPU fault denylist and file hashing.
// Included once by metal_shaders.cpp at the original location: one translation unit,
// so everything above in metal_shaders.cpp is visible here. Split without changing
// the compiled code; see docs/runtime-audit.md, phase 5.
namespace {

// --- Versioned on-disk SPIR-V cache ---------------------------------------------------------
// File layout: DiskCacheHeader, reason bytes, SPIR-V words. File name = FNV-1a(stage,name,bitcode);
// the header carries a second, differently seeded hash + bitcode size to reject collisions.
constexpr uint32_t kDiskCacheMagic = 0x4353324Du;  // "M2SC"

struct DiskCacheHeader {
    uint32_t magic;
    uint32_t version;
    uint64_t key_check;
    uint64_t spirv_hash;
    uint32_t bitcode_size;
    uint32_t flags;  // bit0 = fallback
    uint32_t reason_len;
    uint32_t spirv_words;
};

std::mutex g_disk_cache_mtx;
std::string g_disk_cache_dir;
std::atomic<uint64_t> g_disk_cache_hits{0};
std::atomic<uint64_t> g_disk_cache_stores{0};
std::atomic<uint32_t> g_disk_cache_tmp_seq{0};

// Shaders identified (GPU breadcrumbs) as the work that hit DEVICE_LOST. Kept in <dir>/gpu_faults.txt (carried across
// cache versions), one "<stage>:<12 hex hash> e<epoch> d=<driver> <context>" line per fault; a shader with
// kGpuFaultStrikes lines for this run's driver runs as a stub.
std::unordered_set<std::string> g_gpu_fault_deny;  // "<stage>:<hash12>", guarded by g_disk_cache_mtx
std::unordered_map<std::string, uint32_t> g_gpu_fault_strikes;  // faults per tag on this driver, g_disk_cache_mtx
std::unordered_set<std::string> g_gpu_fault_blamed_this_run;    // one line per shader and run, g_disk_cache_mtx
std::atomic<uint32_t> g_gpu_fault_stubs{0};
constexpr const char* kGpuFaultFile = "/gpu_faults.txt";
std::string g_gpu_fault_driver = "system";  // driver of this run, guarded by g_disk_cache_mtx

uint64_t fnv1a(uint64_t h, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

uint64_t function_key(const MetallibFunction& fn, uint64_t seed) {
    uint64_t h = seed;
    uint8_t st = static_cast<uint8_t>(fn.stage);
    h = fnv1a(h, &st, 1);
    h = fnv1a(h, fn.name.data(), fn.name.size());
    h = fnv1a(h, fn.bitcode.data(), fn.bitcode.size());
    return h;
}

std::string disk_cache_dir() {
    std::lock_guard lock(g_disk_cache_mtx);
    return g_disk_cache_dir;
}

// Device capability the translation depends on (set_subgroup_clustered_supported): the SPIR-V of a shader with SIMD-
// group reductions differs between the two settings, so the two variants have separate cache entries.
std::atomic<bool> g_subgroup_clustered{true};
std::atomic<bool> g_u64_bitcast_split{true};
std::atomic<bool> g_sg_inactive_unsafe{false};
std::atomic<bool> g_ubo_cbuffers{false};
std::atomic<bool> g_clip_emulated{false};
std::atomic<uint32_t> g_wild_addr_hi{256};  // set_wild_addr_limit_hi

// The cache variant suffix of this run ("" for Turnip without developer switches), see disk_cache_file.
std::string disk_cache_variant_suffix() {
    // "_q<mask>": 1 = no clustered subgroup operations, 2 = no u64 -> uvec2 bitcast, 8 = broadcasts never name a
    // lane that is not running (4 was a withdrawn experiment of 0.1.121), 16 = constant buffers through UBOs (0.1.272,
    // EXP bit), 32 = clip distances emulated (driver without shaderClipDistance), 64 = lower pointer guard limit (Adreno). No suffix = none of them (Turnip).
    // "_e<mask>": translator_env_switches() (developer environment switches; none in a normal run).
    const int quirks = (g_subgroup_clustered.load(std::memory_order_relaxed) ? 0 : 1) |
                       (g_u64_bitcast_split.load(std::memory_order_relaxed) ? 0 : 2) |
                       (g_sg_inactive_unsafe.load(std::memory_order_relaxed) ? 8 : 0) |
                       (g_ubo_cbuffers.load(std::memory_order_relaxed) ? 16 : 0) |
                       (g_clip_emulated.load(std::memory_order_relaxed) ? 32 : 0) |
                       (g_wild_addr_hi.load(std::memory_order_relaxed) != 256 ? 64 : 0);
    const uint32_t env = translator_env_switches();
    char suffix[24] = "";
    int n = 0;
    if (quirks != 0) n = std::snprintf(suffix, sizeof(suffix), "_q%d", quirks);
    if (env != 0) std::snprintf(suffix + n, sizeof(suffix) - static_cast<size_t>(n), "_e%u", env);
    return suffix;
}

std::string disk_cache_file(const std::string& dir, const MetallibFunction& fn) {
    char name[80];
    std::snprintf(name, sizeof(name), "/%s_%016llx%s.spv", shader_stage_tag(fn.stage),
                  static_cast<unsigned long long>(function_key(fn, 0xcbf29ce484222325ULL)),
                  disk_cache_variant_suffix().c_str());
    return dir + name;
}

bool disk_cache_load(const std::string& path, const MetallibFunction& fn,
                     std::vector<uint32_t>& out_spirv, ShaderTranslateInfo& info) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    DiskCacheHeader h{};
    bool ok = std::fread(&h, sizeof(h), 1, f) == 1 && h.magic == kDiskCacheMagic &&
              h.version == kShaderCacheVersion &&
              h.key_check == function_key(fn, 0x84222325cbf29ce4ULL) &&
              h.bitcode_size == fn.bitcode.size() && h.spirv_words >= 5 && h.spirv_words < (64u << 20) &&
              h.reason_len < 4096;
    std::string reason;
    std::vector<uint32_t> words;
    if (ok) {
        reason.resize(h.reason_len);
        words.resize(h.spirv_words);
        ok = (h.reason_len == 0 || std::fread(reason.data(), 1, h.reason_len, f) == h.reason_len) &&
             std::fread(words.data(), 4, h.spirv_words, f) == h.spirv_words &&
             words[0] == kSpirvMagic &&
             fnv1a(0xcbf29ce484222325ULL, words.data(), words.size() * 4) == h.spirv_hash;
    }
    std::fclose(f);
    if (!ok) {
        CYP_LOGW(kTag, "Shader cache entry rejected (corrupt/mismatch): %s", path.c_str());
        std::remove(path.c_str());
        return false;
    }
    out_spirv = std::move(words);
    info.fallback = (h.flags & 1u) != 0;
    info.reason = std::move(reason);
    return true;
}

bool disk_cache_store(const std::string& path, const MetallibFunction& fn,
                      const std::vector<uint32_t>& spirv, const ShaderTranslateInfo& info) {
    if (spirv.empty()) return false;
    DiskCacheHeader h{};
    h.magic = kDiskCacheMagic;
    h.version = kShaderCacheVersion;
    h.key_check = function_key(fn, 0x84222325cbf29ce4ULL);
    h.spirv_hash = fnv1a(0xcbf29ce484222325ULL, spirv.data(), spirv.size() * 4);
    h.bitcode_size = static_cast<uint32_t>(fn.bitcode.size());
    h.flags = info.fallback ? 1u : 0u;
    h.reason_len = static_cast<uint32_t>(std::min<size_t>(info.reason.size(), 4095));
    h.spirv_words = static_cast<uint32_t>(spirv.size());
    std::string tmp = path + ".tmp" + std::to_string(g_disk_cache_tmp_seq.fetch_add(1));
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(&h, sizeof(h), 1, f) == 1 &&
              (h.reason_len == 0 || std::fwrite(info.reason.data(), 1, h.reason_len, f) == h.reason_len) &&
              std::fwrite(spirv.data(), 4, spirv.size(), f) == spirv.size();
    ok = (std::fclose(f) == 0) && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, path, ec);
    if (!ok || ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    g_disk_cache_stores.fetch_add(1, std::memory_order_relaxed);
    return true;
}

}  // namespace
