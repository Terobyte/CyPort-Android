// darwin_errno_fs.cpp, part: path mappings, archive tree, remap, rendering.ini.
// Included verbatim by darwin_errno_fs.cpp at its original position: one translation unit,
// so everything above the include is visible here.

void set_path_mappings(const std::string& app_bundle_dir, const std::string& user_data_dir) {
    std::lock_guard lock(g_path_mutex);
    g_app_bundle_dir = app_bundle_dir;
    g_user_data_dir = user_data_dir;
}

void log_game_archive_tree(const std::string& game_root) {
    auto list = [](const std::string& dir, std::vector<std::string>* names, int* err) -> bool {
        *err = 0;
        DIR* d = ::opendir(dir.c_str());
        if (!d) {
            *err = errno;
            return false;
        }
        errno = 0;
        while (struct dirent* e = ::readdir(d)) {
            if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0) names->emplace_back(e->d_name);
            errno = 0;
        }
        *err = errno;
        ::closedir(d);
        std::sort(names->begin(), names->end());
        return true;
    };
    auto join = [](const std::vector<std::string>& v) {
        std::string s;
        for (const auto& n : v) {
            if (!s.empty()) s += ' ';
            s += n;
        }
        return s;
    };
    // The archive folder in whatever case it has.
    std::vector<std::string> top;
    int err = 0;
    if (!list(game_root, &top, &err)) {
        CYP_LOGW(kTag, "Game archives: cannot list '%s' (errno=%d)", game_root.c_str(), err);
        return;
    }
    std::vector<std::string> archive_dirs;
    for (const auto& n : top) {
        if (strcasecmp(n.c_str(), "archive") == 0) archive_dirs.push_back(n);
    }
    if (archive_dirs.empty()) {
        CYP_LOGW(kTag, "Game archives: '%s' has no archive folder (entries: %s)", game_root.c_str(), join(top).c_str());
        return;
    }
    for (const auto& a : archive_dirs) {
        const std::string adir = game_root + "/" + a;
        std::vector<std::string> platforms;
        list(adir, &platforms, &err);
        CYP_LOGI(kTag, "Game archives: '%s' holds: %s%s", adir.c_str(), join(platforms).c_str(),
                 err ? " - LISTING ENDED BY A READ ERROR" : "");
        for (const auto& p : platforms) {
            const std::string pdir = adir + "/" + p;
            std::vector<std::string> subs;
            if (!list(pdir, &subs, &err)) continue;
            for (const auto& s : subs) {
                const std::string sdir = pdir + "/" + s;
                std::vector<std::string> files;
                if (!list(sdir, &files, &err)) continue;
                std::vector<std::string> archives;
                long long bytes = 0;
                for (const auto& f : files) {
                    if (f.size() <= 8 || strcasecmp(f.c_str() + f.size() - 8, ".archive") != 0) continue;
                    archives.push_back(f);
                    struct stat st {};
                    if (::stat((sdir + "/" + f).c_str(), &st) == 0) bytes += st.st_size;
                }
                CYP_LOGI(kTag, "Game archives: '%s': %zu entries, %zu .archive (%.2f GB)%s: %s", sdir.c_str(),
                         files.size(), archives.size(), static_cast<double>(bytes) / 1e9,
                         err ? " - LISTING ENDED BY A READ ERROR" : "", join(archives).c_str());
            }
        }
    }
}

void set_game_file_override(const std::string& suffix, const std::string& host_path) {
    std::lock_guard lock(g_path_mutex);
    for (auto it = g_file_overrides.begin(); it != g_file_overrides.end(); ++it) {
        if (it->suffix == suffix) {
            g_file_overrides.erase(it);
            break;
        }
    }
    if (!suffix.empty() && !host_path.empty()) g_file_overrides.push_back({suffix, host_path, false});
}

namespace {

bool ascii_ieq(const char* a, const char* b) {
    while (*a && *b) {
        unsigned char ca = static_cast<unsigned char>(*a++);
        unsigned char cb = static_cast<unsigned char>(*b++);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + ('a' - 'A'));
        if (ca != cb) return false;
    }
    return *a == *b;
}

// One line per folder entry whose letter case differed from the game's request (e.g. archive/mac -> archive/Mac).
void log_case_resolved_once(const std::string& dir, const std::string& asked, const std::string& found) {
    static std::mutex s_mutex;
    static std::vector<std::string> s_seen;
    const std::string key = dir + "/" + found;
    {
        std::lock_guard lock(s_mutex);
        if (std::find(s_seen.begin(), s_seen.end(), key) != s_seen.end()) return;
        if (s_seen.size() >= 64) return;
        s_seen.push_back(key);
    }
    CYP_LOGW(kTag, "Path case: '%s' found as '%s' in '%s' (this storage tells letter case apart; macOS does not, "
             "and the game relies on that)", asked.c_str(), found.c_str(), dir.c_str());
}

// macOS volumes are case-insensitive by default and the game relies on it: it opens archive/mac/... while the install
// copied from a PC or a GOG download has archive/Mac. Android shared storage is case-insensitive on most phones but not
// on all (friend's Xiaomi, Android 16, log cyport_20261202_213057: archive/Mac with all 61 files present, yet
// archive/mac/content -> ENOENT and the game stopped itself 0.8 s after start).
//
// A path that does not exist as written is resolved one component at a time. A component that exists as written is kept
// without listing its folder; only a missing one is looked up, case-insensitively, among its folder's entries. Until
// 0.1.256 every folder from "/" down was listed, and an app may not list /storage/emulated, so the walk gave up there,
// long before the game folder, and returned the path unchanged.
std::string resolve_ci_path(const std::string& path) {
    if (path.empty() || ::access(path.c_str(), F_OK) == 0) {
        return path;
    }
    std::string out;
    out.reserve(path.size());
    bool is_abs = (!path.empty() && path[0] == '/');
    if (is_abs) out = "/";
    bool still_exists = true;

    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        if (i >= path.size()) break;
        size_t j = i;
        while (j < path.size() && path[j] != '/') ++j;
        std::string tok = path.substr(i, j - i);
        i = j;

        if (!out.empty() && out.back() != '/') out.push_back('/');
        std::string matched = tok;
        if (still_exists && tok != "." && tok != "..") {
            struct stat st {};
            if (::lstat((out + tok).c_str(), &st) != 0) {
                // Not there as written: the folder's entry with the same name in another letter case, if any.
                const std::string dir_path = out.empty() ? std::string(".") : out;
                bool found = false;
                if (DIR* dir = ::opendir(dir_path.c_str())) {
                    while (struct dirent* de = ::readdir(dir)) {
                        if (ascii_ieq(de->d_name, tok.c_str())) {
                            matched = de->d_name;
                            found = true;
                            break;
                        }
                    }
                    ::closedir(dir);
                }
                if (found) {
                    std::string shown = dir_path;
                    if (shown.size() > 1 && shown.back() == '/') shown.pop_back();
                    log_case_resolved_once(shown, tok, matched);
                } else {
                    still_exists = false;
                }
            }
        }
        out += matched;
    }
    return out.empty() ? path : out;
}

bool is_nonempty_path(const char* p) {
    return p != nullptr && p[0] != '\0';
}

void ensure_user_parent_dirs(const std::string& mapped) {
    if (mapped.empty()) return;
    std::string user_dir;
    {
        std::lock_guard lock(g_path_mutex);
        user_dir = g_user_data_dir;
    }
    if (user_dir.empty() || mapped.rfind(user_dir, 0) != 0) return;
    std::error_code ec;
    const auto parent = std::filesystem::path(mapped).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
}

}  // namespace

std::string remap_darwin_path(const char* path) {
    if (!path) return "";
    std::string p(path);
    std::string bundle_dir;
    std::string user_dir;
    {
        std::lock_guard lock(g_path_mutex);
        bundle_dir = g_app_bundle_dir;
        user_dir = g_user_data_dir;
    }
    if (!user_dir.empty()) {
        if (p == "~" || p.rfind("~/", 0) == 0) {
            p = user_dir + "/home" + (p.size() > 1 ? p.substr(1) : "");
        } else if (p.rfind("/Users/", 0) == 0) {
            auto slash = p.find('/', 7);
            if (slash != std::string::npos) {
                p = user_dir + "/home" + p.substr(slash);
            }
        } else if (p.rfind("/Library/", 0) == 0) {
            p = user_dir + "/home" + p;
        } else if (p == "/tmp" || p.rfind("/tmp/", 0) == 0) {
            p = user_dir + p;
        } else if (p.rfind("/var/tmp/", 0) == 0) {
            p = user_dir + p.substr(4);
        }
    }
    if (!bundle_dir.empty() && p.rfind("/Applications/Cyberpunk 2077/", 0) == 0) {
        p = bundle_dir + "/" + p.substr(std::strlen("/Applications/Cyberpunk 2077/"));
    }
    // Engine config overrides (the launcher's old "engine graphics" page). The launcher writes <data>/config_overrides/user.ini (the
    // game folder is read-only for us) and it is served as
    //  - <game>/engine/config/platform/mac/user.ini: the engine loads every .ini of that folder, which it lists with
    //    opendir/readdir (darwin_opendir adds the virtual entry); this is the folder the PC tweak guides use
    //    (engine/config/platform/pc/user.ini). 0.1.78-0.1.80 served only the next path and the toggles had no
    //    visible effect;
    //  - <game>/r6/config/user.ini, which the game also opens (after the config folders).
    auto ends_with_ci = [&](const char* suffix) {
        const size_t n = std::strlen(suffix);
        return p.size() > n && ascii_ieq(p.c_str() + p.size() - n, suffix);
    };
    if (!user_dir.empty() && (ends_with_ci("/r6/config/user.ini") || ends_with_ci(kPlatformUserIni))) {
        const std::string ov = user_dir + "/config_overrides/user.ini";
        struct stat st {};
        if (::stat(ov.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            CYP_LOGI(kTag, "Engine config override served for '%s'", p.c_str());
            static std::atomic<bool> s_logged{false};
            if (!s_logged.exchange(true)) {
                CYP_LOGI(kTag, "Engine config override: '%s' served from '%s' (%lld bytes)", p.c_str(), ov.c_str(),
                         static_cast<long long>(st.st_size));
                if (FILE* f = std::fopen(ov.c_str(), "r")) {
                    char line[256];
                    while (std::fgets(line, sizeof(line), f)) {
                        size_t n = std::strlen(line);
                        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
                        if (n) CYP_LOGI(kTag, "  user.ini: %s", line);
                    }
                    std::fclose(f);
                }
            }
            return ov;
        }
    }
    // Game files the runtime serves changed copies of (set_game_file_override), e.g. the platform options.json of the
    // launcher's FSR 3 test.
    {
        std::lock_guard lock(g_path_mutex);
        for (auto& o : g_file_overrides) {
            if (!ends_with_ci(o.suffix.c_str())) continue;
            if (!o.logged) {
                o.logged = true;
                CYP_LOGI(kTag, "Game file override: '%s' served from '%s'", p.c_str(), o.host_path.c_str());
            }
            return o.host_path;
        }
    }
    return resolve_ci_path(p);
}

namespace {
// Evidence for the engine config overrides: once per file, the sections of the game's rendering.ini that control
// feature toggles, shadows, anti-aliasing and upscaling (exact key names and defaults for user.ini).
void log_rendering_ini_once(const std::string& mapped) {
    static const char* kFiles[] = {"engine/config/base/rendering.ini", "engine/config/platform/mac/rendering.ini"};
    static std::atomic<bool> s_done[2]{};
    for (int k = 0; k < 2; ++k) {
        const size_t n = std::strlen(kFiles[k]);
        if (mapped.size() < n || !ascii_ieq(mapped.c_str() + mapped.size() - n, kFiles[k])) continue;
        if (s_done[k].exchange(true)) return;
        FILE* f = std::fopen(mapped.c_str(), "r");
        if (!f) return;
        auto interesting = [](const std::string& sec) {
            static const char* kKeys[] = {"featuretoggles", "shadow", "antialias", "txaa", "taa", "upscal",
                                          "dynamicres", "fsr", "metalfx", "quality"};
            std::string l = sec;
            for (char& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (const char* key : kKeys) {
                if (l.find(key) != std::string::npos) return true;
            }
            return false;
        };
        std::string sec;
        bool show = false;
        int lines = 0;
        char buf[512];
        while (std::fgets(buf, sizeof(buf), f) && lines < 600) {
            std::string line(buf);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
            if (line.empty()) continue;
            if (line[0] == '[') {
                sec = line;
                show = interesting(sec);
                CYP_LOGI(kTag, "rendering.ini %s: %s", k == 0 ? "base" : "mac", line.c_str());
                ++lines;
                continue;
            }
            if (show) {
                CYP_LOGI(kTag, "rendering.ini %s:   %s", k == 0 ? "base" : "mac", line.c_str());
                ++lines;
            }
        }
        std::fclose(f);
        return;
    }
}
}  // namespace
