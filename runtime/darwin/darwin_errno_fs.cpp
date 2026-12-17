#include "darwin_abi.hpp"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "../core/logger.hpp"

namespace cyport::darwin {
namespace {

constexpr const char* kTag = "CYP_FS";

thread_local int g_darwin_errno = 0;

std::mutex g_path_mutex;
std::string g_app_bundle_dir;
std::string g_user_data_dir;

// set_game_file_override: game path suffix -> host file in the runtime's data folder.
struct GameFileOverride {
    std::string suffix;
    std::string host_path;
    bool logged = false;
};
std::vector<GameFileOverride> g_file_overrides;

int open_flags_darwin_to_linux(int dflags) {
    int lflags = 0;
    int acc = dflags & kDarwinOAccmode;
    if (acc == kDarwinORdonly) lflags |= O_RDONLY;
    else if (acc == kDarwinOWronly) lflags |= O_WRONLY;
    else if (acc == kDarwinORdwr) lflags |= O_RDWR;

    if (dflags & kDarwinONonblock) lflags |= O_NONBLOCK;
    if (dflags & kDarwinOAppend) lflags |= O_APPEND;
    if (dflags & kDarwinOCreat) lflags |= O_CREAT;
    if (dflags & kDarwinOTrunc) lflags |= O_TRUNC;
    if (dflags & kDarwinOExcl) lflags |= O_EXCL;
    if (dflags & kDarwinONofollow) lflags |= O_NOFOLLOW;
    if (dflags & kDarwinODirectory) lflags |= O_DIRECTORY;
    if (dflags & kDarwinOCloexec) lflags |= O_CLOEXEC;
    return lflags;
}

void convert_stat(const struct stat& st, DarwinStat* out) {
    std::memset(out, 0, sizeof(*out));
    out->st_dev = static_cast<int32_t>(st.st_dev);
    out->st_mode = static_cast<uint16_t>(st.st_mode);
    out->st_nlink = static_cast<uint16_t>(st.st_nlink);
    out->st_ino = st.st_ino;
    out->st_uid = st.st_uid;
    out->st_gid = st.st_gid;
    out->st_rdev = static_cast<int32_t>(st.st_rdev);
    out->st_atimespec = {static_cast<int64_t>(st.st_atim.tv_sec), static_cast<int64_t>(st.st_atim.tv_nsec)};
    out->st_mtimespec = {static_cast<int64_t>(st.st_mtim.tv_sec), static_cast<int64_t>(st.st_mtim.tv_nsec)};
    out->st_ctimespec = {static_cast<int64_t>(st.st_ctim.tv_sec), static_cast<int64_t>(st.st_ctim.tv_nsec)};
    out->st_birthtimespec = out->st_ctimespec;
    out->st_size = st.st_size;
    out->st_blocks = st.st_blocks;
    out->st_blksize = static_cast<int32_t>(st.st_blksize);
}

// Folder whose .ini files the engine loads by listing it; the launcher's engine config override is listed in it as
// user.ini (see remap_darwin_path).
constexpr char kPlatformConfigDir[] = "/engine/config/platform/mac";
constexpr char kPlatformUserIni[] = "/engine/config/platform/mac/user.ini";
// A user.ini on /sdcard wins over the launcher's <data>/config_overrides/user.ini (the app's private files cannot
// be edited over adb). "" = neither exists.
std::string engine_user_ini_override(const std::string& user_dir, struct stat* st) {
    static const char kSdcardUserIni[] = "/sdcard/cyport-android/user.ini";
    if (::stat(kSdcardUserIni, st) == 0 && S_ISREG(st->st_mode)) return kSdcardUserIni;
    if (user_dir.empty()) return {};
    std::string ov = user_dir + "/config_overrides/user.ini";
    if (::stat(ov.c_str(), st) == 0 && S_ISREG(st->st_mode)) return ov;
    return {};
}

struct DarwinDirWrapper {
    DIR* host_dir = nullptr;
    DarwinDirent current{};
    // Virtual entry listed after the host entries (engine config override, see kPlatformUserIni).
    std::string extra_name;
    bool saw_extra = false;
    // Listing evidence for the game's archive folders (log_dir_listing): the folder and the names handed out.
    std::string path;
    bool record = false;
    bool read_error = false;
    std::vector<std::string> names;
};

// One line per archive folder listing the game reads, again only when the names change. The game finds its .archive
// files by listing archive/<platform>/content and ep1; a phone where it opened only some of them while the launcher's
// check (stat by name) found them all (nubia NX741J, log cyport_20261203_162116) needs to show what the listing held.
bool is_archive_listing(const std::string& dir) {
    std::string low(dir);
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low.find("/archive") != std::string::npos;
}

void log_dir_listing(const DarwinDirWrapper& w) {
    static std::mutex s_mutex;
    static std::vector<std::pair<std::string, std::string>> s_seen;  // folder -> joined names last logged
    std::vector<std::string> sorted = w.names;
    std::sort(sorted.begin(), sorted.end());
    std::string joined;
    size_t archives = 0;
    for (const auto& n : sorted) {
        if (n == "." || n == "..") continue;
        if (!joined.empty()) joined += ' ';
        joined += n;
        if (n.size() > 8 && strcasecmp(n.c_str() + n.size() - 8, ".archive") == 0) ++archives;
    }
    {
        std::lock_guard lock(s_mutex);
        auto it = std::find_if(s_seen.begin(), s_seen.end(), [&](const auto& s) { return s.first == w.path; });
        if (it != s_seen.end()) {
            if (it->second == joined) return;
            it->second = joined;
        } else {
            if (s_seen.size() >= 32) return;
            s_seen.emplace_back(w.path, joined);
        }
    }
    const size_t entries = sorted.size() - static_cast<size_t>(std::count(sorted.begin(), sorted.end(), ".")) -
                           static_cast<size_t>(std::count(sorted.begin(), sorted.end(), ".."));
    CYP_LOGI(kTag, "Listing read by the game: '%s': %zu entries (%zu .archive)%s: %s", w.path.c_str(), entries,
             archives, w.read_error ? " - ENDED BY A READ ERROR" : "", joined.c_str());
}

// Host (bionic / Linux) errno <-> Darwin errno, matched by name. 1..34 share their numbers except 11 (Linux EAGAIN,
// Darwin EDEADLK). Linux has one value for EOPNOTSUPP and ENOTSUP (95); it maps to Darwin ENOTSUP (45), the value
// Apple's file and thread APIs return; Darwin EOPNOTSUPP (102, sockets) maps back to it in build_darwin_to_host().
struct ErrnoPair {
    int host;
    int darwin;
};

constexpr ErrnoPair kErrnoPairs[] = {
    {EPERM, kDarwinEPERM},
    {ENOENT, kDarwinENOENT},
    {ESRCH, kDarwinESRCH},
    {EINTR, kDarwinEINTR},
    {EIO, kDarwinEIO},
    {ENXIO, kDarwinENXIO},
    {E2BIG, kDarwinE2BIG},
    {ENOEXEC, kDarwinENOEXEC},
    {EBADF, kDarwinEBADF},
    {ECHILD, kDarwinECHILD},
    {EAGAIN, kDarwinEAGAIN},
    {ENOMEM, kDarwinENOMEM},
    {EACCES, kDarwinEACCES},
    {EFAULT, kDarwinEFAULT},
    {ENOTBLK, kDarwinENOTBLK},
    {EBUSY, kDarwinEBUSY},
    {EEXIST, kDarwinEEXIST},
    {EXDEV, kDarwinEXDEV},
    {ENODEV, kDarwinENODEV},
    {ENOTDIR, kDarwinENOTDIR},
    {EISDIR, kDarwinEISDIR},
    {EINVAL, kDarwinEINVAL},
    {ENFILE, kDarwinENFILE},
    {EMFILE, kDarwinEMFILE},
    {ENOTTY, kDarwinENOTTY},
    {ETXTBSY, kDarwinETXTBSY},
    {EFBIG, kDarwinEFBIG},
    {ENOSPC, kDarwinENOSPC},
    {ESPIPE, kDarwinESPIPE},
    {EROFS, kDarwinEROFS},
    {EMLINK, kDarwinEMLINK},
    {EPIPE, kDarwinEPIPE},
    {EDOM, kDarwinEDOM},
    {ERANGE, kDarwinERANGE},
    {EDEADLK, kDarwinEDEADLK},
    {ENAMETOOLONG, kDarwinENAMETOOLONG},
    {ENOLCK, kDarwinENOLCK},
    {ENOSYS, kDarwinENOSYS},
    {ENOTEMPTY, kDarwinENOTEMPTY},
    {ELOOP, kDarwinELOOP},
    {ENOMSG, kDarwinENOMSG},
    {EIDRM, kDarwinEIDRM},
    {ENOSTR, kDarwinENOSTR},
    {ENODATA, kDarwinENODATA},
    {ETIME, kDarwinETIME},
    {ENOSR, kDarwinENOSR},
    {EREMOTE, kDarwinEREMOTE},
    {ENOLINK, kDarwinENOLINK},
    {EPROTO, kDarwinEPROTO},
    {EMULTIHOP, kDarwinEMULTIHOP},
    {EBADMSG, kDarwinEBADMSG},
    {EOVERFLOW, kDarwinEOVERFLOW},
    {EILSEQ, kDarwinEILSEQ},
    {EUSERS, kDarwinEUSERS},
    {ENOTSOCK, kDarwinENOTSOCK},
    {EDESTADDRREQ, kDarwinEDESTADDRREQ},
    {EMSGSIZE, kDarwinEMSGSIZE},
    {EPROTOTYPE, kDarwinEPROTOTYPE},
    {ENOPROTOOPT, kDarwinENOPROTOOPT},
    {EPROTONOSUPPORT, kDarwinEPROTONOSUPPORT},
    {ESOCKTNOSUPPORT, kDarwinESOCKTNOSUPPORT},
    {EOPNOTSUPP, kDarwinENOTSUP},
    {EPFNOSUPPORT, kDarwinEPFNOSUPPORT},
    {EAFNOSUPPORT, kDarwinEAFNOSUPPORT},
    {EADDRINUSE, kDarwinEADDRINUSE},
    {EADDRNOTAVAIL, kDarwinEADDRNOTAVAIL},
    {ENETDOWN, kDarwinENETDOWN},
    {ENETUNREACH, kDarwinENETUNREACH},
    {ENETRESET, kDarwinENETRESET},
    {ECONNABORTED, kDarwinECONNABORTED},
    {ECONNRESET, kDarwinECONNRESET},
    {ENOBUFS, kDarwinENOBUFS},
    {EISCONN, kDarwinEISCONN},
    {ENOTCONN, kDarwinENOTCONN},
    {ESHUTDOWN, kDarwinESHUTDOWN},
    {ETOOMANYREFS, kDarwinETOOMANYREFS},
    {ETIMEDOUT, kDarwinETIMEDOUT},
    {ECONNREFUSED, kDarwinECONNREFUSED},
    {EHOSTDOWN, kDarwinEHOSTDOWN},
    {EHOSTUNREACH, kDarwinEHOSTUNREACH},
    {EALREADY, kDarwinEALREADY},
    {EINPROGRESS, kDarwinEINPROGRESS},
    {ESTALE, kDarwinESTALE},
    {EDQUOT, kDarwinEDQUOT},
    {ECANCELED, kDarwinECANCELED},
    {EOWNERDEAD, kDarwinEOWNERDEAD},
    {ENOTRECOVERABLE, kDarwinENOTRECOVERABLE},
};

constexpr int kHostErrnoLimit = 134;  // Linux errno values are 1..133 (EHWPOISON)

constexpr bool errno_pairs_valid() {
    for (size_t i = 0; i < std::size(kErrnoPairs); ++i) {
        const ErrnoPair& a = kErrnoPairs[i];
        if (a.host <= 0 || a.host >= kHostErrnoLimit || a.darwin <= 0 || a.darwin > kDarwinELAST) return false;
        for (size_t j = i + 1; j < std::size(kErrnoPairs); ++j) {
            if (a.host == kErrnoPairs[j].host || a.darwin == kErrnoPairs[j].darwin) return false;
        }
    }
    return true;
}
static_assert(errno_pairs_valid(), "errno table: value out of range or listed twice");

constexpr std::array<int16_t, kHostErrnoLimit> build_host_to_darwin() {
    std::array<int16_t, kHostErrnoLimit> t{};
    for (const ErrnoPair& p : kErrnoPairs) t[p.host] = static_cast<int16_t>(p.darwin);
    return t;
}

constexpr std::array<int16_t, kDarwinELAST + 1> build_darwin_to_host() {
    std::array<int16_t, kDarwinELAST + 1> t{};
    for (const ErrnoPair& p : kErrnoPairs) t[p.darwin] = static_cast<int16_t>(p.host);
    t[kDarwinEOPNOTSUPP] = EOPNOTSUPP;  // Linux has one value for both
    t[kDarwinENOATTR] = ENODATA;        // Linux xattr calls report a missing attribute as ENODATA
    return t;
}

constexpr auto kHostToDarwin = build_host_to_darwin();
constexpr auto kDarwinToHost = build_darwin_to_host();

// Darwin codes without a Linux counterpart: strerror() text as Apple's libc prints it.
const char* darwin_only_errno_message(int darwin_err) {
    switch (darwin_err) {
        case kDarwinEPROCLIM: return "Too many processes";
        case kDarwinEBADRPC: return "RPC struct is bad";
        case kDarwinERPCMISMATCH: return "RPC version wrong";
        case kDarwinEPROGUNAVAIL: return "RPC prog. not avail";
        case kDarwinEPROGMISMATCH: return "Program version wrong";
        case kDarwinEPROCUNAVAIL: return "Bad procedure for program";
        case kDarwinEFTYPE: return "Inappropriate file type or format";
        case kDarwinEAUTH: return "Authentication error";
        case kDarwinENEEDAUTH: return "Need authenticator";
        case kDarwinEPWROFF: return "Device power is off";
        case kDarwinEDEVERR: return "Device error";
        case kDarwinEBADEXEC: return "Bad executable (or shared library)";
        case kDarwinEBADARCH: return "Bad CPU type in executable";
        case kDarwinESHLIBVERS: return "Shared library version mismatch";
        case kDarwinEBADMACHO: return "Malformed Mach-o file";
        case kDarwinENOATTR: return "Attribute not found";
        case kDarwinEOPNOTSUPP: return "Operation not supported on socket";
        case kDarwinENOPOLICY: return "Policy not found";
        case kDarwinEQFULL: return "Interface output queue is full";
        default: return nullptr;
    }
}

// One bit per errno value and direction (values >= 191 share the last bit), so each unmapped value is logged once.
std::atomic<uint64_t> g_unmapped_errno_logged[2][3];

void log_unmapped_errno_once(int direction, int value) {
    const unsigned idx = (value >= 0 && value < 191) ? static_cast<unsigned>(value) : 191u;
    const uint64_t bit = 1ull << (idx & 63u);
    if (g_unmapped_errno_logged[direction][idx >> 6].fetch_or(bit, std::memory_order_relaxed) & bit) return;
    const int saved = errno;
    if (direction == 0) {
        CYP_LOGW(kTag, "errno: host errno %d (%s) has no Darwin equivalent; the game sees EINVAL (logged once)",
                 value, ::strerror(value));
    } else {
        CYP_LOGW(kTag, "errno: Darwin errno %d has no host equivalent; using EINVAL (logged once)", value);
    }
    errno = saved;
}

}  // namespace

int linux_errno_to_darwin(int linux_err) {
    if (linux_err == 0) return 0;
    if (linux_err > 0 && linux_err < kHostErrnoLimit && kHostToDarwin[linux_err] != 0) {
        return kHostToDarwin[linux_err];
    }
    log_unmapped_errno_once(0, linux_err);
    return kDarwinEINVAL;
}

int darwin_errno_to_linux(int darwin_err) {
    if (darwin_err == 0) return 0;
    if (darwin_err > 0 && darwin_err <= kDarwinELAST && kDarwinToHost[darwin_err] != 0) {
        return kDarwinToHost[darwin_err];
    }
    log_unmapped_errno_once(1, darwin_err);
    return EINVAL;
}

int* darwin_errno_ptr() {
    return &g_darwin_errno;
}

void sync_darwin_errno_from_host() {
    g_darwin_errno = linux_errno_to_darwin(errno);
}

// path mappings, archive tree, remap, rendering.ini: darwin_errno_fs_paths.inl
#include "darwin_errno_fs_paths.inl"

// exported Darwin C ABI fd/dir wrappers, fcntl, strerror: darwin_errno_fs_wrappers.inl
#include "darwin_errno_fs_wrappers.inl"

}  // namespace cyport::darwin
