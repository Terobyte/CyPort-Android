// Return addresses of PAC-enabled host libraries (e.g. vulkan.adreno.so) carry the signature in the bits
// above the virtual address size. Android arm64 kernels use 39- or 48-bit user VAs; set at install time.
uintptr_t g_va_mask = ~static_cast<uintptr_t>(0);

void init_va_mask() {
    int probe = 0;
    const auto stack_addr = reinterpret_cast<uintptr_t>(&probe);
    g_va_mask = (stack_addr < (1ULL << 39)) ? ((1ULL << 39) - 1) : ((1ULL << 48) - 1);
}

void emit_crash_line(const char* line) {
    if (!line) return;
    size_t len = std::strlen(line);
    // stderr is redirected into the log file when file logging is on: write once.
    if (get_log_file_fd() >= 0) {
        write_raw_log(line, len);
    } else {
        std::fwrite(line, 1, len, stderr);
    }
}

// Host libraries (address range and file name), copied with dl_iterate_phdr when the crash handlers are installed.
// The crash handler names host addresses from this table: dladdr takes the dynamic linker's lock, and a fault while
// another thread holds it (dlopen of a Vulkan driver, of a shader compiler library) would hang the handler and lose
// both our report and debuggerd's tombstone. Libraries loaded later show as bare addresses in our report; the
// tombstone that follows it names them.
struct HostModule {
    uintptr_t start;
    uintptr_t end;
    char name[80];
};
constexpr int kMaxHostModules = 512;
HostModule g_host_modules[kMaxHostModules];
std::atomic<int> g_host_module_count{0};

int collect_host_module(dl_phdr_info* info, size_t, void* data) {
    auto* n = static_cast<int*>(data);
    if (*n >= kMaxHostModules) return 1;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr)& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD) continue;
        lo = std::min<uintptr_t>(lo, info->dlpi_addr + ph.p_vaddr);
        hi = std::max<uintptr_t>(hi, info->dlpi_addr + ph.p_vaddr + ph.p_memsz);
    }
    if (lo >= hi) return 0;
    HostModule& m = g_host_modules[*n];
    m.start = lo;
    m.end = hi;
    const char* path = (info->dlpi_name && info->dlpi_name[0]) ? info->dlpi_name : "<main program>";
    const char* slash = std::strrchr(path, '/');
    std::snprintf(m.name, sizeof(m.name), "%s", slash ? slash + 1 : path);
    ++*n;
    return 0;
}

void snapshot_host_modules() {
    g_host_module_count.store(0, std::memory_order_release);  // a crash meanwhile sees no host names, not torn ones
    int n = 0;
    dl_iterate_phdr(&collect_host_module, &n);
    g_host_module_count.store(n, std::memory_order_release);
}

// Async-signal-safe: the runtime's image table (lock-free) and the host module snapshot; no dladdr.
void describe_addr(uintptr_t addr, const char* prefix) {
    char buf[256];
    uintptr_t base = 0;
    const char* img_name = nullptr;
    if (g_dyld_for_crash && g_dyld_for_crash->find_image_for_address(addr, base, img_name)) {
        std::snprintf(buf, sizeof(buf), "  %s0x%llx (%s + 0x%llx)\n", prefix, static_cast<unsigned long long>(addr),
                      img_name ? img_name : "<macho>", static_cast<unsigned long long>(addr - base));
        emit_crash_line(buf);
        return;
    }
    const int n = g_host_module_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        const HostModule& m = g_host_modules[i];
        if (addr >= m.start && addr < m.end) {
            std::snprintf(buf, sizeof(buf), "  %s0x%llx (%s + 0x%llx)\n", prefix, static_cast<unsigned long long>(addr),
                          m.name, static_cast<unsigned long long>(addr - m.start));
            emit_crash_line(buf);
            return;
        }
    }
    std::snprintf(buf, sizeof(buf), "  %s0x%llx (<unknown>)\n",
                  prefix, static_cast<unsigned long long>(addr));
    emit_crash_line(buf);
}

// Reads 16 bytes for the crash handler's frame walk without faulting (write(2) on a pipe returns EFAULT for
// unmapped memory): a second fault inside the handler would be fatal at once, without any report or tombstone.
// Its own pipe: the stall sampler's may be in use on another thread.
int g_crash_probe_pipe[2] = {-1, -1};

bool crash_probe_read16(uintptr_t addr, uintptr_t out[2]) {
    if (g_crash_probe_pipe[1] < 0) return false;
    const ssize_t w = ::write(g_crash_probe_pipe[1], reinterpret_cast<const void*>(addr), 16);
    if (w <= 0) return false;
    const ssize_t r = ::read(g_crash_probe_pipe[0], out, static_cast<size_t>(w));  // drains a partial write too
    return w == 16 && r == 16;
}

// The fatal signals we report on. Their previous actions (debuggerd's handler as bionic and ART's sigchain hand
// them back) are kept: after our report the signal goes on to that handler, which writes the tombstone and ends the
// process with the original signal, as without us.
constexpr int kCrashSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGTRAP, SIGSYS};
struct sigaction g_prev_actions[NSIG];
bool g_prev_saved[NSIG] = {};
std::atomic<pid_t> g_crash_tid{0};      // thread writing the report; 0 = none yet
std::atomic<bool> g_crash_report_done{false};

bool is_real_handler(const struct sigaction& sa) {
    return (sa.sa_flags & SA_SIGINFO) ? sa.sa_sigaction != nullptr
                                      : (sa.sa_handler != SIG_DFL && sa.sa_handler != SIG_IGN);
}

// Hands a fatal signal on to the action before ours. Without one, the default action is restored and the signal
// raised again for software signals (abort, kill); a hardware fault simply happens again when the handler returns.
void chain_to_previous(int sig, siginfo_t* info, void* uctx) {
    if (sig > 0 && sig < NSIG && g_prev_saved[sig] && is_real_handler(g_prev_actions[sig])) {
        const struct sigaction& prev = g_prev_actions[sig];
        if (prev.sa_flags & SA_SIGINFO) {
            prev.sa_sigaction(sig, info, uctx);
        } else {
            prev.sa_handler(sig);
        }
        return;
    }
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, nullptr);
    if (!info || info->si_code <= 0) {
        syscall(SYS_rt_tgsigqueueinfo, getpid(), gettid(), sig, info);
    }
}

void crash_handler(int sig, siginfo_t* info, void* uctx_raw) {
    const int saved_errno = errno;
    auto* uc = static_cast<ucontext_t*>(uctx_raw);
    const auto self = static_cast<pid_t>(gettid());
    // The KGSL power setting outlives the process: put it back first, whatever happens below.
    gfx::vk::restore_gpu_power_signal_safe();
    // One report at a time. A fault inside our own report (same thread) goes straight on to the previous handler;
    // another thread that faults meanwhile waits for the report (up to 2 s, so debuggerd does not stop the process
    // in the middle of it), adds one line and then goes on as well.
    pid_t expected = 0;
    if (!g_crash_tid.compare_exchange_strong(expected, self, std::memory_order_acq_rel)) {
        if (expected != self) {
            for (int i = 0; i < 200 && !g_crash_report_done.load(std::memory_order_acquire); ++i) {
                const timespec ts{0, 10'000'000};
                nanosleep(&ts, nullptr);
            }
            char line[160];
            std::snprintf(line, sizeof(line), "[CRASH SIGNAL %d on thread %d as well, during the report of thread %d] "
                          "addr=%p\n", sig, static_cast<int>(self), static_cast<int>(expected),
                          info ? info->si_addr : nullptr);
            emit_crash_line(line);
#if defined(__aarch64__)
            if (uc) describe_addr(static_cast<uintptr_t>(uc->uc_mcontext.pc) & g_va_mask, "PC: ");
#endif
        }
        errno = saved_errno;
        chain_to_previous(sig, info, uctx_raw);
        return;
    }
#if defined(__aarch64__)
    uintptr_t pc = uc ? static_cast<uintptr_t>(uc->uc_mcontext.pc) : 0;
    uintptr_t lr = uc ? static_cast<uintptr_t>(uc->uc_mcontext.regs[30]) : 0;
    uintptr_t fp = uc ? static_cast<uintptr_t>(uc->uc_mcontext.regs[29]) : 0;
    uintptr_t sp = uc ? static_cast<uintptr_t>(uc->uc_mcontext.sp) : 0;
    uintptr_t x0 = uc ? static_cast<uintptr_t>(uc->uc_mcontext.regs[0]) : 0;
    uintptr_t x1 = uc ? static_cast<uintptr_t>(uc->uc_mcontext.regs[1]) : 0;
#else
    uintptr_t pc = 0, lr = 0, fp = 0, sp = 0, x0 = 0, x1 = 0;
#endif
    flush_log_from_crash();  // queued log lines go before the crash report
    char thread_name[17] = {};
    prctl(PR_GET_NAME, thread_name, 0, 0, 0);
    char hdr[320];
    // SIGALRM is the launcher's test timer ("alarm" setting), not a fault: say so in the header.
    if (sig == SIGALRM) {
        std::snprintf(hdr, sizeof(hdr),
                      "\n[TEST TIMER EXPIRED: launcher alarm, signal %d - not a crash] addr=%p SP=0x%llx "
                      "x0=0x%llx x1=0x%llx\n",
                      sig, info ? info->si_addr : nullptr, static_cast<unsigned long long>(sp),
                      static_cast<unsigned long long>(x0), static_cast<unsigned long long>(x1));
    } else {
        // si_code tells a fault (SEGV_MAPERR 1, SEGV_ACCERR 2, BUS_ADRALN 1, TRAP_BRKPT 1, SYS_SECCOMP 1, ...) from a
        // signal sent by a thread (negative: abort, tgkill); for SIGSYS the refused system call is named.
        int n = std::snprintf(hdr, sizeof(hdr), "\n[CRASH SIGNAL %d code %d] thread %d '%s' addr=%p SP=0x%llx "
                              "x0=0x%llx x1=0x%llx", sig, info ? info->si_code : 0, static_cast<int>(self),
                              thread_name, info ? info->si_addr : nullptr, static_cast<unsigned long long>(sp),
                              static_cast<unsigned long long>(x0), static_cast<unsigned long long>(x1));
        if (sig == SIGSYS && info && n > 0 && static_cast<size_t>(n) < sizeof(hdr)) {
            n += std::snprintf(hdr + n, sizeof(hdr) - static_cast<size_t>(n), " syscall=%d (refused by seccomp)",
                               info->si_syscall);
        }
        if (n > 0 && static_cast<size_t>(n) < sizeof(hdr)) {
            std::snprintf(hdr + n, sizeof(hdr) - static_cast<size_t>(n), "\n");
        }
    }
    emit_crash_line(hdr);
#if defined(__aarch64__)
    // Every general register: a bad pointer usually sits in a callee-saved one (table base, loop cursor), and x0/x1
    // alone did not say which slot of the game's registry was garbage in the 0.1.106 benchmark crash.
    if (uc && sig != SIGALRM) {
        char regs[160];
        for (int r = 2; r <= 28; r += 4) {
            int n = 0;
            for (int k = r; k < r + 4 && k <= 28; ++k) {
                n += std::snprintf(regs + n, sizeof(regs) - static_cast<size_t>(n), "  x%d=0x%llx", k,
                                   static_cast<unsigned long long>(uc->uc_mcontext.regs[k]));
            }
            std::snprintf(regs + n, sizeof(regs) - static_cast<size_t>(n), "\n");
            emit_crash_line(regs);
        }
    }
#endif
    describe_addr(pc & g_va_mask, "PC: ");
    describe_addr(lr & g_va_mask, "LR: ");
    for (int depth = 0; depth < 24 && fp >= sp && fp < sp + 8ULL * 1024 * 1024 && (fp & 0x7) == 0; ++depth) {
        uintptr_t frame[2];
        if (!crash_probe_read16(fp, frame)) break;
        uintptr_t next_fp = frame[0];
        uintptr_t ret_lr = frame[1] & g_va_mask;
        if (ret_lr == 0) break;
        char tag[16];
        std::snprintf(tag, sizeof(tag), "#%02d ", depth);
        describe_addr(ret_lr, tag);
        if (next_fp <= fp) break;
        fp = next_fp;
    }
    // A fault inside the Vulkan driver's shader compiler: name the pipeline(s) and dump the SPIR-V.
    gfx::metal::report_pipelines_in_flight(static_cast<int>(self), g_crash_dump_dir, emit_crash_line);
    if (sig != SIGALRM) {
        emit_crash_line("  (the signal goes on to the system's crash handler: the tombstone has every thread)\n");
    }
    int fd = get_log_file_fd();
    if (fd >= 0) ::fsync(fd);
    g_crash_report_done.store(true, std::memory_order_release);
    if (sig == SIGALRM) _exit(128 + sig);  // the test timer ends the run quietly, as before
    errno = saved_errno;
    chain_to_previous(sig, info, uctx_raw);
}

// SIGTERM (the system or a debugger stopping the process; the low-memory killer and force-stop use SIGKILL, which
// nothing can catch): GPU power management back, the queued log lines out, then the previous action.
void term_handler(int sig, siginfo_t* info, void* uctx) {
    const int saved_errno = errno;
    gfx::vk::restore_gpu_power_signal_safe();
    flush_log_from_crash();
    emit_crash_line("\n[SIGTERM: the process is being stopped; GPU power management restored]\n");
    errno = saved_errno;
    chain_to_previous(sig, info, uctx);
}

// bionic gives the main thread and every thread it creates (pthread_create, which the game's threads also go
// through, and the Java-created runner thread) an alternate signal stack (32 KiB on 64-bit), and SA_ONSTACK runs
// the handlers on it, so a stack overflow is reported too. This checks the runner thread (the size is logged) and
// adds a stack where none is set.
void ensure_alt_signal_stack() {
    stack_t cur{};
    if (sigaltstack(nullptr, &cur) == 0 && !(cur.ss_flags & SS_DISABLE) && cur.ss_size >= 16 * 1024) {
        CYP_LOGI(kTag, "Crash handlers run on the thread's alternate signal stack (%zu KiB)", cur.ss_size / 1024);
        return;
    }
    constexpr size_t kAltStack = 64 * 1024;
    void* mem = mmap(nullptr, kAltStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        CYP_LOGW(kTag, "No alternate signal stack on this thread and mmap for one failed (errno %d)", errno);
        return;
    }
    stack_t ss{};
    ss.ss_sp = mem;
    ss.ss_size = kAltStack;
    if (sigaltstack(&ss, nullptr) != 0) {
        CYP_LOGW(kTag, "sigaltstack failed (errno %d): crash handlers run on the faulting stack", errno);
        munmap(mem, kAltStack);
        return;
    }
    CYP_LOGW(kTag, "This thread had no alternate signal stack (flags 0x%x, %zu bytes); a %zu KiB one was added",
             cur.ss_flags, cur.ss_size, kAltStack / 1024);
}

// --- Frame-stall sampler ---------------------------------------------------------------------------
// When no frame has been presented for kStallNs, every thread is interrupted once with kSampleSig and its
// frame-pointer chain is captured; threads with guest (Cyberpunk2077) or runtime frames are logged. This
// shows what the game waits on during multi-second stalls (e.g. the 5 s cadence seen in the intro).
constexpr int64_t kStallNs = 2'500'000'000LL;
constexpr int kMaxStallDumps = 3;
constexpr int kMaxSampleFrames = 24;

struct ThreadSample {
    std::atomic<int> state{0};  // 0 idle, 1 requested, 2 captured
    std::atomic<pid_t> tid{0};
    int count = 0;
    uintptr_t frames[kMaxSampleFrames]{};
};
ThreadSample g_sample;
int g_probe_pipe[2] = {-1, -1};

int sample_signal() { return SIGRTMIN + 7; }

// Reads 16 bytes at `addr` without faulting: write(2) on a pipe returns EFAULT for unmapped memory.
bool probe_read16(uintptr_t addr, uintptr_t out[2]) {
    if (g_probe_pipe[1] < 0) return false;
    if (::write(g_probe_pipe[1], reinterpret_cast<const void*>(addr), 16) != 16) return false;
    return ::read(g_probe_pipe[0], out, 16) == 16;
}

void sample_handler(int, siginfo_t*, void* uctx_raw) {
    const int saved_errno = errno;
    if (g_sample.state.load(std::memory_order_acquire) == 1 &&
        g_sample.tid.load(std::memory_order_acquire) == static_cast<pid_t>(syscall(SYS_gettid))) {
#if defined(__aarch64__)
        auto* uc = static_cast<ucontext_t*>(uctx_raw);
        int n = 0;
        g_sample.frames[n++] = static_cast<uintptr_t>(uc->uc_mcontext.pc) & g_va_mask;
        g_sample.frames[n++] = static_cast<uintptr_t>(uc->uc_mcontext.regs[30]) & g_va_mask;
        uintptr_t fp = static_cast<uintptr_t>(uc->uc_mcontext.regs[29]);
        const uintptr_t sp = static_cast<uintptr_t>(uc->uc_mcontext.sp);
        while (n < kMaxSampleFrames && fp >= sp && fp < sp + 16ULL * 1024 * 1024 && (fp & 0x7) == 0) {
            uintptr_t rec[2];
            if (!probe_read16(fp, rec)) break;
            const uintptr_t ret = rec[1] & g_va_mask;
            if (ret == 0) break;
            g_sample.frames[n++] = ret;
            if (rec[0] <= fp) break;
            fp = rec[0];
        }
        g_sample.count = n;
#else
        (void)uctx_raw;
        g_sample.count = 0;
#endif
        g_sample.state.store(2, std::memory_order_release);
    }
    errno = saved_errno;
}

// "Cyberpunk2077+0x3a89f8c" / "libcyport.so+0x1234" / "0x...". Sampler thread only (not signal safe).
std::string short_addr(uintptr_t addr, bool* is_guest, bool* is_runtime) {
    char buf[160];
    uintptr_t base = 0;
    const char* name = nullptr;
    if (g_dyld_for_crash && g_dyld_for_crash->find_image_for_address(addr, base, name)) {
        const char* slash = name ? std::strrchr(name, '/') : nullptr;
        std::snprintf(buf, sizeof(buf), "%s+0x%llx", slash ? slash + 1 : (name ? name : "macho"),
                      static_cast<unsigned long long>(addr - base));
        if (is_guest) *is_guest = true;
        return buf;
    }
    Dl_info dli{};
    if (dladdr(reinterpret_cast<const void*>(addr), &dli) && dli.dli_fname) {
        const char* slash = std::strrchr(dli.dli_fname, '/');
        const char* base_name = slash ? slash + 1 : dli.dli_fname;
        if (is_runtime && std::strstr(base_name, "cyport")) *is_runtime = true;
        std::snprintf(buf, sizeof(buf), "%s+0x%llx", base_name,
                      static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(dli.dli_fbase)));
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(addr));
    return buf;
}

std::string thread_name(pid_t tid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/comm", static_cast<int>(tid));
    char name[32] = {};
    if (FILE* f = std::fopen(path, "re")) {
        if (std::fgets(name, sizeof(name), f)) {
            name[std::strcspn(name, "\n")] = '\0';
        }
        std::fclose(f);
    }
    return name;
}

void dump_all_thread_stacks(double stall_s, uint64_t frame, bool compiling) {
    std::vector<pid_t> tids;
    if (DIR* d = opendir("/proc/self/task")) {
        while (dirent* e = readdir(d)) {
            if (e->d_name[0] >= '0' && e->d_name[0] <= '9') tids.push_back(static_cast<pid_t>(std::atoi(e->d_name)));
        }
        closedir(d);
    }
    const auto self = static_cast<pid_t>(syscall(SYS_gettid));
    CYP_LOGW(kTag, "Frame stall: no present for %.1f s after frame %llu%s -- sampling %zu threads "
             "(PC, LR, then return addresses)",
             stall_s, static_cast<unsigned long long>(frame), compiling ? " (a pipeline compile is in progress)" : "",
             tids.size());
    std::string others;
    uint32_t shown = 0, silent = 0;
    for (pid_t tid : tids) {
        if (tid == self) continue;
        // Drain stale bytes a late handler might have left in the probe pipe.
        uintptr_t junk[2];
        while (::read(g_probe_pipe[0], junk, sizeof(junk)) > 0) {}
        g_sample.count = 0;
        g_sample.tid.store(tid, std::memory_order_release);
        g_sample.state.store(1, std::memory_order_release);
        if (syscall(SYS_tgkill, getpid(), tid, sample_signal()) != 0) {
            g_sample.state.store(0, std::memory_order_release);
            continue;
        }
        bool captured = false;
        for (int i = 0; i < 100; ++i) {  // up to ~100 ms
            if (g_sample.state.load(std::memory_order_acquire) == 2) {
                captured = true;
                break;
            }
            usleep(1000);
        }
        g_sample.state.store(0, std::memory_order_release);
        const std::string name = thread_name(tid);
        if (!captured) {
            ++silent;
            others += name + "(no reply) ";
            continue;
        }
        bool guest = false, runtime = false;
        std::string line;
        for (int i = 0; i < g_sample.count; ++i) {
            if (i) line += i == 1 ? " | " : " < ";
            line += short_addr(g_sample.frames[i], &guest, &runtime);
        }
        if (guest || runtime) {
            ++shown;
            CYP_LOGW(kTag, "  [tid %d '%s'] %s", static_cast<int>(tid), name.c_str(), line.c_str());
        } else {
            others += name + " ";
        }
    }
    CYP_LOGW(kTag, "Frame stall: %u threads with game/runtime frames shown, %u silent; other threads: %s", shown,
             silent, others.c_str());
}

void stall_sampler_main() {
    int dumps = 0;
    bool in_stall = false;
    int64_t stall_from = 0;  // last_present_ns when the stall was detected
    while (dumps < kMaxStallDumps || in_stall) {
        usleep(250 * 1000);
        gfx::metal::MetalPerfStats ps;
        gfx::metal::get_perf_stats(ps);
        if (ps.total_frames == 0 || ps.last_present_ns == 0) continue;
        const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
        const int64_t gap = now - ps.last_present_ns;
        if (!in_stall && gap >= kStallNs && !ps.surface_lost) {
            in_stall = true;
            stall_from = ps.last_present_ns;
            ++dumps;
            dump_all_thread_stacks(static_cast<double>(gap) * 1e-9, ps.total_frames, ps.compiling_pipeline);
        } else if (in_stall && ps.last_present_ns != stall_from) {
            in_stall = false;
            CYP_LOGW(kTag, "Frame stall ended: %.2f s between frames %llu and %llu",
                     static_cast<double>(ps.last_present_ns - stall_from) * 1e-9,
                     static_cast<unsigned long long>(ps.total_frames - 1),
                     static_cast<unsigned long long>(ps.total_frames));
        }
    }
    CYP_LOGI(kTag, "Frame-stall sampler finished (%d dumps)", dumps);
}

void start_stall_sampler() {
    if (pipe2(g_probe_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        CYP_LOGW(kTag, "Frame-stall sampler disabled: pipe2 failed (errno=%d)", errno);
        return;
    }
    struct sigaction sa{};
    sa.sa_sigaction = &sample_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(sample_signal(), &sa, nullptr) != 0) {
        CYP_LOGW(kTag, "Frame-stall sampler disabled: sigaction(%d) failed (errno=%d)", sample_signal(), errno);
        return;
    }
    std::thread(stall_sampler_main).detach();
    CYP_LOGI(kTag, "Frame-stall sampler armed (signal %d, threshold %.1f s, up to %d dumps)", sample_signal(),
             static_cast<double>(kStallNs) * 1e-9, kMaxStallDumps);
}

// Called twice (before the PSO warm-up and again where the game starts, with the test timer): the actions found the
// first time are the ones chained to; the host module table is refreshed each time (the Vulkan driver is loaded in
// between).
void install_crash_handlers(uint32_t alarm_seconds) {
    init_va_mask();
    if (g_crash_probe_pipe[0] < 0 && pipe2(g_crash_probe_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        CYP_LOGW(kTag, "Crash report: pipe2 failed (errno %d), the frame walk is skipped", errno);
    }
    snapshot_host_modules();
    ensure_alt_signal_stack();
    auto install = [](int sig, void (*fn)(int, siginfo_t*, void*)) {
        struct sigaction sa{};
        sa.sa_sigaction = fn;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        struct sigaction old{};
        if (sigaction(sig, &sa, &old) != 0) {
            CYP_LOGW(kTag, "sigaction(%d) failed (errno %d): no crash report for this signal", sig, errno);
            return;
        }
        const bool ours = (old.sa_flags & SA_SIGINFO) && old.sa_sigaction == fn;
        if (!ours && !g_prev_saved[sig]) {
            g_prev_actions[sig] = old;
            g_prev_saved[sig] = true;
        }
    };
    int chained = 0;
    for (int sig : kCrashSignals) {
        install(sig, &crash_handler);
        chained += g_prev_saved[sig] && is_real_handler(g_prev_actions[sig]);
    }
    install(SIGALRM, &crash_handler);
    install(SIGTERM, &term_handler);
    CYP_LOGI(kTag, "Crash handlers: %zu fatal signals (SEGV BUS ILL ABRT FPE TRAP SYS), %d of them hand on to the "
             "system's handler afterwards (tombstone); SIGTERM restores GPU power management; %d host libraries known",
             std::size(kCrashSignals), chained, g_host_module_count.load(std::memory_order_relaxed));
    if (alarm_seconds > 0) {
        alarm(alarm_seconds);
    }
}
