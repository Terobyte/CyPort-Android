// darwin_errno_fs.cpp, part: exported Darwin C ABI fd/dir wrappers, fcntl, strerror.
// Included verbatim by darwin_errno_fs.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- Exported Darwin C ABI wrappers ---

extern "C" int* darwin___error() {
    return &g_darwin_errno;
}

extern "C" int darwin_open_mode(const char* path, int oflag, int mode_arg) {
    mode_t mode = (oflag & kDarwinOCreat) ? static_cast<mode_t>(mode_arg) : 0;
    std::string mapped = remap_darwin_path(path);
    if (oflag & kDarwinOCreat) {
        ensure_user_parent_dirs(mapped);
    }
    int fd = ::open(mapped.c_str(), open_flags_darwin_to_linux(oflag), mode);
    if (fd < 0) {
        sync_darwin_errno_from_host();
        if (is_nonempty_path(path)) {
            CYP_LOGW(kTag, "open failed: '%s' -> '%s' (errno=%d)", path, mapped.c_str(), errno);
        }
    } else {
        CYP_LOGI(kTag, "open ok(%d): '%s'", fd, mapped.c_str());
        log_rendering_ini_once(mapped);
    }
    return fd;
}

extern "C" FILE* darwin_fopen(const char* path, const char* mode) {
    std::string mapped = remap_darwin_path(path);
    if (mode && (std::strchr(mode, 'w') != nullptr || std::strchr(mode, 'a') != nullptr)) {
        ensure_user_parent_dirs(mapped);
    }
    FILE* f = std::fopen(mapped.c_str(), mode);
    if (!f) {
        sync_darwin_errno_from_host();
        if (is_nonempty_path(path)) {
            CYP_LOGW(kTag, "fopen failed: '%s' -> '%s' (mode=%s, errno=%d)",
                     path, mapped.c_str(), mode ? mode : "", errno);
        }
    } else {
        CYP_LOGI(kTag, "fopen ok: '%s' (%s)", mapped.c_str(), mode ? mode : "");
    }
    return f;
}

extern "C" int darwin_open(const char* path, int oflag, ...) {
    int mode = 0;
    if (oflag & kDarwinOCreat) {
        va_list ap;
        va_start(ap, oflag);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    return darwin_open_mode(path, oflag, mode);
}

int close_kqueue_fd(int fd);

extern "C" int darwin_close(int fd) {
    int r = close_kqueue_fd(fd);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" ssize_t darwin_read(int fd, void* buf, size_t n) {
    ssize_t r = ::read(fd, buf, n);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" ssize_t darwin_write(int fd, const void* buf, size_t n) {
    if ((fd == 1 || fd == 2) && buf && n > 0) {
        CYP_LOGI(kTag, "write(fd=%d, len=%zu): %.*s", fd, n, static_cast<int>(n > 200 ? 200 : n), static_cast<const char*>(buf));
    }
    ssize_t r = ::write(fd, buf, n);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" ssize_t darwin_pread(int fd, void* buf, size_t n, off_t off) {
    ssize_t r = ::pread(fd, buf, n, off);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" ssize_t darwin_pwrite(int fd, const void* buf, size_t n, off_t off) {
    ssize_t r = ::pwrite(fd, buf, n, off);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" off_t darwin_lseek(int fd, off_t off, int whence) {
    off_t r = ::lseek(fd, off, whence);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_stat(const char* path, DarwinStat* out) {
    if (!out) {
        g_darwin_errno = kDarwinEFAULT;
        return -1;
    }
    struct stat st{};
    std::string mapped = remap_darwin_path(path);
    int r = ::stat(mapped.c_str(), &st);
    if (r < 0) {
        sync_darwin_errno_from_host();
        if (is_nonempty_path(path)) {
            CYP_LOGW(kTag, "stat failed: '%s' -> '%s' (errno=%d)", path, mapped.c_str(), errno);
        }
        return r;
    }
    CYP_LOGI(kTag, "stat ok: '%s'", mapped.c_str());
    convert_stat(st, out);
    return 0;
}

extern "C" int darwin_lstat(const char* path, DarwinStat* out) {
    if (!out) {
        g_darwin_errno = kDarwinEFAULT;
        return -1;
    }
    struct stat st{};
    std::string mapped = remap_darwin_path(path);
    int r = ::lstat(mapped.c_str(), &st);
    if (r < 0) {
        sync_darwin_errno_from_host();
        if (is_nonempty_path(path)) {
            CYP_LOGW(kTag, "lstat failed: '%s' -> '%s' (errno=%d)", path, mapped.c_str(), errno);
        }
        return r;
    }
    CYP_LOGI(kTag, "lstat ok: '%s'", mapped.c_str());
    convert_stat(st, out);
    return 0;
}

extern "C" int darwin_fstat(int fd, DarwinStat* out) {
    if (!out) {
        g_darwin_errno = kDarwinEFAULT;
        return -1;
    }
    struct stat st{};
    int r = ::fstat(fd, &st);
    if (r < 0) {
        sync_darwin_errno_from_host();
        return r;
    }
    convert_stat(st, out);
    return 0;
}

extern "C" int darwin_access(const char* path, int mode) {
    std::string mapped = remap_darwin_path(path);
    int r = ::access(mapped.c_str(), mode);
    if (r < 0) {
        sync_darwin_errno_from_host();
        if (is_nonempty_path(path)) {
            CYP_LOGW(kTag, "access failed: '%s' -> '%s' (errno=%d)", path, mapped.c_str(), errno);
        }
    }
    return r;
}

extern "C" int darwin_mkdir(const char* path, mode_t mode) {
    std::string mapped = remap_darwin_path(path);
    ensure_user_parent_dirs(mapped);
    int r = ::mkdir(mapped.c_str(), mode);
    if (r < 0) {
        sync_darwin_errno_from_host();
        if (errno != EEXIST && is_nonempty_path(path)) {
            CYP_LOGW(kTag, "mkdir failed: '%s' -> '%s' (errno=%d)", path, mapped.c_str(), errno);
        }
    } else {
        CYP_LOGI(kTag, "mkdir ok: '%s'", mapped.c_str());
    }
    return r;
}

extern "C" int darwin_unlink(const char* path) {
    std::string mapped = remap_darwin_path(path);
    int r = ::unlink(mapped.c_str());
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_rmdir(const char* path) {
    std::string mapped = remap_darwin_path(path);
    int r = ::rmdir(mapped.c_str());
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_rename(const char* oldp, const char* newp) {
    std::string m1 = remap_darwin_path(oldp);
    std::string m2 = remap_darwin_path(newp);
    int r = ::rename(m1.c_str(), m2.c_str());
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_chmod(const char* path, mode_t mode) {
    std::string mapped = remap_darwin_path(path);
    int r = ::chmod(mapped.c_str(), mode);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_fsync(int fd) {
    int r = ::fsync(fd);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_ftruncate(int fd, off_t length) {
    int r = ::ftruncate(fd, length);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_truncate(const char* path, off_t length) {
    std::string mapped = remap_darwin_path(path);
    int r = ::truncate(mapped.c_str(), length);
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" char* darwin_realpath(const char* path, char* resolved) {
    std::string mapped = remap_darwin_path(path);
    char* r = ::realpath(mapped.c_str(), resolved);
    if (!r) {
        sync_darwin_errno_from_host();
        CYP_LOGW(kTag, "realpath failed: '%s' -> '%s' (errno=%d)", path ? path : "", mapped.c_str(), errno);
    } else {
        CYP_LOGI(kTag, "realpath ok: '%s' -> '%s'", path ? path : "", r);
    }
    return r;
}

namespace {

// Darwin <sys/fcntl.h> commands that differ from Linux or do not exist there.
constexpr int kDarwinFRdAdvise = 44;
constexpr int kDarwinFRdAhead = 45;
constexpr int kDarwinFNoCache = 48;
constexpr int kDarwinFGetPath = 50;
constexpr int kDarwinFFullFsync = 51;
constexpr int kDarwinFDupFdCloexec = 67;
constexpr int kDarwinFBarrierFsync = 85;
constexpr size_t kDarwinMaxPathLen = 1024;  // MAXPATHLEN: F_GETPATH's buffer size

struct DarwinRadvisory {  // struct radvisory (F_RDADVISE)
    int64_t ra_offset;
    int32_t ra_count;
};

// One bit per fcntl command value (values >= 127 share the last bit): first use of a command is logged once.
std::atomic<uint64_t> g_fcntl_cmd_logged[2];

bool first_fcntl_use(int cmd) {
    const unsigned idx = (cmd >= 0 && cmd < 127) ? static_cast<unsigned>(cmd) : 127u;
    const uint64_t bit = 1ull << (idx & 63u);
    return (g_fcntl_cmd_logged[idx >> 6].fetch_or(bit, std::memory_order_relaxed) & bit) == 0;
}

std::string fd_host_path(int fd) {
    char link[32];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    char buf[4096];
    ssize_t n = ::readlink(link, buf, sizeof(buf) - 1);
    if (n < 0) return {};
    return std::string(buf, static_cast<size_t>(n));
}

std::atomic<uint64_t> g_fadvise_failure_logged;  // bit per fcntl command (all users are < 64)

// posix_fadvise() returns an error number instead of setting errno. A bad descriptor fails as on Darwin; anything
// else (a pipe, a file system without advice support) only loses the hint and is logged.
int apply_fadvise(int fd, int cmd, off_t offset, off_t len, int advice) {
    const int err = ::posix_fadvise(fd, offset, len, advice);
    if (err == 0) return 0;
    if (err == EBADF) {
        g_darwin_errno = kDarwinEBADF;
        return -1;
    }
    const uint64_t bit = 1ull << (static_cast<unsigned>(cmd) & 63u);
    if ((g_fadvise_failure_logged.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
        CYP_LOGW(kTag, "fcntl cmd=%d: posix_fadvise(advice=%d) on fd=%d failed (%s); hint ignored (logged once)", cmd,
                 advice, fd, ::strerror(err));
    }
    return 0;
}

}  // namespace

// Reached from cyp_darwin_fcntl (darwin_crt.cpp) by a tail branch, so the return address is the game's call site.
extern "C" int darwin_fcntl_arg(int fd, int cmd, intptr_t arg) {
    switch (cmd) {
        case 0: /* F_DUPFD */ {
            int r = ::fcntl(fd, F_DUPFD, static_cast<int>(arg));
            if (r < 0) sync_darwin_errno_from_host();
            return r;
        }
        case 1: /* F_GETFD */ {
            int r = ::fcntl(fd, F_GETFD);
            if (r < 0) sync_darwin_errno_from_host();
            return r;
        }
        case 2: /* F_SETFD */ {
            int r = ::fcntl(fd, F_SETFD, static_cast<int>(arg));
            if (r < 0) sync_darwin_errno_from_host();
            return r;
        }
        case 3: /* F_GETFL */ {
            int lf = ::fcntl(fd, F_GETFL);
            if (lf < 0) {
                sync_darwin_errno_from_host();
                return -1;
            }
            int df = lf & O_ACCMODE;
            if (lf & O_NONBLOCK) df |= kDarwinONonblock;
            if (lf & O_APPEND) df |= kDarwinOAppend;
            return df;
        }
        case 4: /* F_SETFL */ {
            int lf = ::fcntl(fd, F_GETFL);
            if (lf < 0) {
                sync_darwin_errno_from_host();
                return -1;
            }
            lf &= ~(O_NONBLOCK | O_APPEND);
            if (arg & kDarwinONonblock) lf |= O_NONBLOCK;
            if (arg & kDarwinOAppend) lf |= O_APPEND;
            int r = ::fcntl(fd, F_SETFL, lf);
            if (r < 0) sync_darwin_errno_from_host();
            return r;
        }
        case kDarwinFRdAdvise: {
            const auto* ra = reinterpret_cast<const DarwinRadvisory*>(arg);
            if (!ra) {
                g_darwin_errno = kDarwinEFAULT;
                return -1;
            }
            if (first_fcntl_use(cmd)) {
                CYP_LOGI(kTag, "fcntl F_RDADVISE first use: fd=%d '%s' offset=%lld count=%d (posix_fadvise WILLNEED)",
                         fd, fd_host_path(fd).c_str(), static_cast<long long>(ra->ra_offset), ra->ra_count);
            }
            return apply_fadvise(fd, cmd, static_cast<off_t>(ra->ra_offset), static_cast<off_t>(ra->ra_count),
                                 POSIX_FADV_WILLNEED);
        }
        case kDarwinFRdAhead:
            if (first_fcntl_use(cmd)) {
                CYP_LOGI(kTag, "fcntl F_RDAHEAD first use: fd=%d '%s' on=%d", fd, fd_host_path(fd).c_str(),
                         static_cast<int>(arg != 0));
            }
            return apply_fadvise(fd, cmd, 0, 0, arg != 0 ? POSIX_FADV_NORMAL : POSIX_FADV_RANDOM);
        case kDarwinFNoCache:
            // Darwin turns the unified buffer cache off for this descriptor. Linux has no per-descriptor switch
            // short of O_DIRECT (aligned I/O only), so the reads stay cached; FADV_NOREUSE marks them as
            // use-once where the kernel supports it (Linux 6.3+). See docs/workarounds.md.
            if (first_fcntl_use(cmd)) {
                CYP_LOGI(kTag, "fcntl F_NOCACHE first use: fd=%d '%s' on=%d (page cache stays on; FADV_NOREUSE)", fd,
                         fd_host_path(fd).c_str(), static_cast<int>(arg != 0));
            }
            if (arg != 0) return apply_fadvise(fd, cmd, 0, 0, POSIX_FADV_NOREUSE);
            return 0;
        case kDarwinFGetPath: {
            char* out = reinterpret_cast<char*>(arg);
            if (!out) {
                g_darwin_errno = kDarwinEFAULT;
                return -1;
            }
            char link[32];
            std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
            char buf[kDarwinMaxPathLen + 1];
            ssize_t n = ::readlink(link, buf, sizeof(buf));
            if (n < 0) {
                // A closed descriptor makes the /proc link disappear: report it as Darwin does.
                if (errno == ENOENT) errno = EBADF;
                sync_darwin_errno_from_host();
                return -1;
            }
            if (static_cast<size_t>(n) >= kDarwinMaxPathLen) {
                g_darwin_errno = kDarwinENOSPC;  // XNU build_path() runs out of the MAXPATHLEN buffer with ENOSPC
                return -1;
            }
            std::memcpy(out, buf, static_cast<size_t>(n));
            out[n] = '\0';
            if (first_fcntl_use(cmd)) CYP_LOGI(kTag, "fcntl F_GETPATH first use: fd=%d -> '%s'", fd, out);
            return 0;
        }
        case kDarwinFFullFsync:
        case kDarwinFBarrierFsync: {
            if (first_fcntl_use(cmd)) {
                CYP_LOGI(kTag, "fcntl %s first use: fd=%d '%s' (fsync)",
                         cmd == kDarwinFFullFsync ? "F_FULLFSYNC" : "F_BARRIERFSYNC", fd, fd_host_path(fd).c_str());
            }
            int r = ::fsync(fd);
            if (r < 0) sync_darwin_errno_from_host();
            return r;
        }
        case kDarwinFDupFdCloexec: {
            int r = ::fcntl(fd, F_DUPFD_CLOEXEC, static_cast<int>(arg));
            if (r < 0) sync_darwin_errno_from_host();
            return r;
        }
        default:
            // Not translated: still reported as success (the behaviour so far), but each command value is logged
            // once with its call site so the next step can be decided from the log.
            if (first_fcntl_use(cmd)) {
                CYP_LOGW(kTag, "Unhandled fcntl cmd=%d on fd=%d '%s' arg=0x%llx caller=%p: returning 0 (logged once "
                         "per cmd)", cmd, fd, fd_host_path(fd).c_str(), static_cast<unsigned long long>(arg),
                         __builtin_return_address(0));
            }
            return 0;
    }
}

extern "C" int darwin_fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    intptr_t arg = va_arg(ap, intptr_t);
    va_end(ap);
    return darwin_fcntl_arg(fd, cmd, arg);
}

extern "C" void* darwin_opendir(const char* name) {
    std::string mapped = remap_darwin_path(name);
    DIR* d = ::opendir(mapped.c_str());
    if (!d) {
        sync_darwin_errno_from_host();
        if (is_nonempty_path(name)) {
            CYP_LOGW(kTag, "opendir failed: '%s' -> '%s' (errno=%d)", name, mapped.c_str(), errno);
        }
        return nullptr;
    }
    CYP_LOGI(kTag, "opendir ok: '%s'", mapped.c_str());
    auto* wrap = new DarwinDirWrapper();
    wrap->host_dir = d;
    if (is_archive_listing(mapped)) {
        wrap->record = true;
        wrap->path = mapped;
    }
    // Engine config override: list user.ini in the platform config folder (served by remap_darwin_path).
    std::string dir = mapped;
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    const size_t n = std::strlen(kPlatformConfigDir);
    if (dir.size() > n && ascii_ieq(dir.c_str() + dir.size() - n, kPlatformConfigDir)) {
        std::string user_dir;
        {
            std::lock_guard lock(g_path_mutex);
            user_dir = g_user_data_dir;
        }
        struct stat st {};
        if (!user_dir.empty() && ::stat((user_dir + "/config_overrides/user.ini").c_str(), &st) == 0 &&
            S_ISREG(st.st_mode)) {
            wrap->extra_name = "user.ini";
            CYP_LOGI(kTag, "Engine config override listed as '%s/user.ini'", dir.c_str());
        }
    }
    return wrap;
}

extern "C" DarwinDirent* darwin_readdir(void* raw_dir) {
    auto* wrap = static_cast<DarwinDirWrapper*>(raw_dir);
    if (!wrap || !wrap->host_dir) return nullptr;
    errno = 0;
    struct dirent* e = ::readdir(wrap->host_dir);
    // A real user.ini in the folder wins over the virtual entry (it is then served the override anyway).
    if (e && !wrap->extra_name.empty() && ascii_ieq(e->d_name, wrap->extra_name.c_str())) wrap->saw_extra = true;
    if (!e) {
        if (errno != 0) {
            const int err = errno;
            CYP_LOGW(kTag, "readdir failed after %zu entries: '%s' (errno=%d): the listing the game gets is cut short",
                     wrap->names.size(), wrap->path.empty() ? "?" : wrap->path.c_str(), err);
            wrap->read_error = true;
            errno = err;
            sync_darwin_errno_from_host();
            return nullptr;
        }
        if (wrap->extra_name.empty() || wrap->saw_extra) return nullptr;
        wrap->saw_extra = true;
        std::memset(&wrap->current, 0, sizeof(wrap->current));
        wrap->current.d_ino = 0x6d326400u;  // any non-zero inode: zero marks a deleted entry
        wrap->current.d_type = DT_REG;
        const size_t len = std::min(wrap->extra_name.size(), sizeof(wrap->current.d_name) - 1);
        std::memcpy(wrap->current.d_name, wrap->extra_name.data(), len);
        wrap->current.d_namlen = static_cast<uint16_t>(len);
        wrap->current.d_reclen = static_cast<uint16_t>(sizeof(DarwinDirent));
        return &wrap->current;
    }
    if (wrap->record && wrap->names.size() < 4096) wrap->names.emplace_back(e->d_name);
    std::memset(&wrap->current, 0, sizeof(wrap->current));
    wrap->current.d_ino = e->d_ino;
    wrap->current.d_seekoff = static_cast<uint64_t>(e->d_off);
    wrap->current.d_type = e->d_type;
    size_t len = std::strlen(e->d_name);
    if (len >= sizeof(wrap->current.d_name)) len = sizeof(wrap->current.d_name) - 1;
    std::memcpy(wrap->current.d_name, e->d_name, len);
    wrap->current.d_name[len] = '\0';
    wrap->current.d_namlen = static_cast<uint16_t>(len);
    wrap->current.d_reclen = static_cast<uint16_t>(sizeof(DarwinDirent));
    return &wrap->current;
}

extern "C" int darwin_readdir_r(void* raw_dir, DarwinDirent* entry, DarwinDirent** result) {
    auto* d = darwin_readdir(raw_dir);
    if (!d) {
        *result = nullptr;
        const auto* wrap = static_cast<const DarwinDirWrapper*>(raw_dir);
        if (!wrap || !wrap->host_dir) return kDarwinEBADF;
        return errno ? linux_errno_to_darwin(errno) : 0;
    }
    std::memcpy(entry, d, sizeof(DarwinDirent));
    *result = entry;
    return 0;
}

extern "C" int darwin_closedir(void* raw_dir) {
    auto* wrap = static_cast<DarwinDirWrapper*>(raw_dir);
    if (!wrap) return -1;
    if (wrap->record) log_dir_listing(*wrap);
    int r = ::closedir(wrap->host_dir);
    delete wrap;
    if (r < 0) sync_darwin_errno_from_host();
    return r;
}

extern "C" int darwin_statvfs(const char* path, DarwinStatvfs* out) {
    if (!out) {
        g_darwin_errno = kDarwinEFAULT;
        return -1;
    }
    struct statvfs sv{};
    std::string mapped = remap_darwin_path(path);
    int r = ::statvfs(mapped.c_str(), &sv);
    if (r < 0) {
        sync_darwin_errno_from_host();
        return r;
    }
    out->f_bsize = sv.f_bsize;
    out->f_frsize = sv.f_frsize;
    out->f_blocks = static_cast<uint32_t>(sv.f_blocks);
    out->f_bfree = static_cast<uint32_t>(sv.f_bfree);
    out->f_bavail = static_cast<uint32_t>(sv.f_bavail);
    out->f_files = static_cast<uint32_t>(sv.f_files);
    out->f_ffree = static_cast<uint32_t>(sv.f_ffree);
    out->f_favail = static_cast<uint32_t>(sv.f_favail);
    out->f_fsid = sv.f_fsid;
    out->f_flag = sv.f_flag;
    out->f_namemax = sv.f_namemax;
    return 0;
}

namespace {

// Message for a Darwin errno value, or nullptr when the value is not a Darwin errno (Apple then prints
// "Unknown error: N"; 0 is "Undefined error: 0").
const char* darwin_errno_message(int darwin_err) {
    if (const char* msg = darwin_only_errno_message(darwin_err)) return msg;
    if (darwin_err > 0 && darwin_err <= kDarwinELAST && kDarwinToHost[darwin_err] != 0) {
        return ::strerror(kDarwinToHost[darwin_err]);
    }
    return nullptr;
}

thread_local char g_strerror_buf[64];

}  // namespace

extern "C" const char* darwin_strerror(int darwin_err) {
    if (const char* msg = darwin_errno_message(darwin_err)) return msg;
    std::snprintf(g_strerror_buf, sizeof(g_strerror_buf), "%s error: %d", darwin_err == 0 ? "Undefined" : "Unknown",
                  darwin_err);
    return g_strerror_buf;
}

// Apple: EINVAL for an unknown value (the "Unknown error: N" text is still written), ERANGE when truncated.
extern "C" int darwin_strerror_r(int darwin_err, char* buf, size_t len) {
    if (!buf || len == 0) return kDarwinERANGE;
    const char* msg = darwin_errno_message(darwin_err);
    int n = msg ? std::snprintf(buf, len, "%s", msg)
                : std::snprintf(buf, len, "%s error: %d", darwin_err == 0 ? "Undefined" : "Unknown", darwin_err);
    if (n < 0 || static_cast<size_t>(n) >= len) return kDarwinERANGE;
    return (msg || darwin_err == 0) ? 0 : kDarwinEINVAL;
}
