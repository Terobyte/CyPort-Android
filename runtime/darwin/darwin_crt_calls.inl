// darwin_crt.cpp, part: malloc, va-stack vprintf, string/memory checks, assert.
// Included verbatim by darwin_crt.cpp at its original position: one translation unit,
// so everything above the include is visible here.

void* darwin_malloc(size_t size) {
    if (size < kDarwinLargeMallocBytes) return std::malloc(size);
    g_large_malloc_count.fetch_add(1, std::memory_order_relaxed);
    g_large_malloc_bytes.fetch_add(size, std::memory_order_relaxed);
    return std::calloc(1, size);
}

// Darwin RuneLocale (__runetype[256] at offset 60 / 0x3c on LP64, no padding after invalid_rune)
struct DarwinRuneLocale {
    char magic[8];
    char encoding[32];
    void* sgetrune;
    void* sputrune;
    int32_t invalid_rune;
    uint32_t runetype[256];
    int32_t maplower[256];
    int32_t mapupper[256];
    uint8_t extra[2112];
};
static_assert(offsetof(DarwinRuneLocale, runetype) == 0x3c, "Darwin __DefaultRuneLocale.__runetype offset mismatch");

DarwinRuneLocale init_rune_locale() {
    DarwinRuneLocale r{};
    std::memcpy(r.magic, "RuneMagA", 8);
    std::memcpy(r.encoding, "UTF-8", 5);
    r.invalid_rune = 0xFFFD;
    for (int c = 0; c < 256; ++c) {
        r.maplower[c] = (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
        r.mapupper[c] = (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c;
        uint32_t f = 0x40000000u;  // _CTYPE_SW1 (matches Darwin UTF-8 default locale)
        if (c < 0x80) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) f |= 0x0100u;  // ALPHA
            if (c < 0x20 || c == 0x7F) f |= 0x0200u;                             // CNTRL
            if (c >= '0' && c <= '9') f |= 0x0400u;                              // DIGIT
            if (c >= 0x21 && c <= 0x7E) f |= 0x0800u;                            // GRAPH
            if (c >= 'a' && c <= 'z') f |= 0x1000u;                              // LOWER
            if ((c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) ||
                (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E)) f |= 0x2000u;  // PUNCT
            if (c == ' ' || (c >= 0x09 && c <= 0x0D)) f |= 0x4000u;              // SPACE
            if (c >= 'A' && c <= 'Z') f |= 0x8000u;                              // UPPER
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) f |= 0x10000u;  // XDIGIT
            if (c == ' ' || c == '\t') f |= 0x20000u;                            // BLANK
            if (c >= 0x20 && c <= 0x7E) f |= 0x40000u;                           // PRINT
        }
        r.runetype[c] = f;
    }
    return r;
}

DarwinRuneLocale g_default_rune_locale = init_rune_locale();

#if defined(__aarch64__)
struct Aarch64VaList {
    void* stack;
    void* gr_top;
    void* vr_top;
    int gr_offs;
    int vr_offs;
};

static va_list make_stack_va(void* darwin_sp) {
    Aarch64VaList v{darwin_sp, nullptr, nullptr, 0, 0};
    va_list ap;
    std::memcpy(&ap, &v, sizeof(ap));
    return ap;
}

extern "C" {
int cyp_vprintf_stk(const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    char buf[1024];
    int r = std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    CYP_LOGI("CYP_STDIO", "printf: %s", buf);
    std::fputs(buf, stdout);
    return r;
}
int cyp_vfprintf_stk(FILE* fp, const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    if (fp == stdout || fp == stderr) {
        char buf[1024];
        int r = std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
        CYP_LOGI("CYP_STDIO", "fprintf(%s): %s", fp == stderr ? "stderr" : "stdout", buf);
        std::fputs(buf, fp);
        return r;
    }
    return std::vfprintf(fp, fmt, ap);
}
int cyp_vsprintf_stk(char* dst, const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    return std::vsprintf(dst, fmt, ap);
}
int cyp_vsnprintf_stk(char* dst, size_t n, const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    return std::vsnprintf(dst, n, fmt, ap);
}
int cyp_vsscanf_stk(const char* s, const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    return std::vsscanf(s, fmt, ap);
}
int cyp_vswprintf_stk(wchar_t* dst, size_t n, const wchar_t* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    return std::vswprintf(dst, n, fmt, ap);
}
int cyp_vsprintf_chk_stk(char* dst, int /*flag*/, size_t dstlen, const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    return (dstlen == static_cast<size_t>(-1)) ? std::vsprintf(dst, fmt, ap)
                                               : std::vsnprintf(dst, dstlen, fmt, ap);
}
int cyp_vsnprintf_chk_stk(char* dst, size_t n, int /*flag*/, size_t /*dstlen*/, const char* fmt, void* stk) {
    va_list ap = make_stack_va(stk);
    return std::vsnprintf(dst, n, fmt, ap);
}
void cyp_vsyslog_stk(int /*pri*/, const char* fmt, void* stk) {
    char buf[1024];
    va_list ap = make_stack_va(stk);
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    CYP_LOGI("CYP_SYSLOG", "%s", buf);
}

int cyp_darwin_printf(const char*, ...);
int cyp_darwin_fprintf(FILE*, const char*, ...);
int cyp_darwin_sprintf(char*, const char*, ...);
int cyp_darwin_snprintf(char*, size_t, const char*, ...);
int cyp_darwin_sscanf(const char*, const char*, ...);
void cyp_darwin_syslog(int, const char*, ...);
int cyp_darwin_sprintf_chk(char*, int, size_t, const char*, ...);
int cyp_darwin_snprintf_chk(char*, size_t, int, size_t, const char*, ...);
int cyp_darwin_open(const char*, int, ...);
int cyp_darwin_fcntl(int, int, ...);
}

__asm__(
    ".text\n"
    ".align 2\n"
    ".global cyp_darwin_printf\n"
    "cyp_darwin_printf:\n"
    "  mov x1, sp\n"
    "  b cyp_vprintf_stk\n"
    ".global cyp_darwin_fprintf\n"
    "cyp_darwin_fprintf:\n"
    "  mov x2, sp\n"
    "  b cyp_vfprintf_stk\n"
    ".global cyp_darwin_sprintf\n"
    "cyp_darwin_sprintf:\n"
    "  mov x2, sp\n"
    "  b cyp_vsprintf_stk\n"
    ".global cyp_darwin_snprintf\n"
    "cyp_darwin_snprintf:\n"
    "  mov x3, sp\n"
    "  b cyp_vsnprintf_stk\n"
    ".global cyp_darwin_sscanf\n"
    "cyp_darwin_sscanf:\n"
    "  mov x2, sp\n"
    "  b cyp_vsscanf_stk\n"
    ".global cyp_darwin_syslog\n"
    "cyp_darwin_syslog:\n"
    "  mov x2, sp\n"
    "  b cyp_vsyslog_stk\n"
    ".global cyp_darwin_sprintf_chk\n"
    "cyp_darwin_sprintf_chk:\n"
    "  mov x4, sp\n"
    "  b cyp_vsprintf_chk_stk\n"
    ".global cyp_darwin_snprintf_chk\n"
    "cyp_darwin_snprintf_chk:\n"
    "  mov x5, sp\n"
    "  b cyp_vsnprintf_chk_stk\n"
    ".global cyp_darwin_open\n"
    "cyp_darwin_open:\n"
    "  ldr w2, [sp]\n"
    "  b darwin_open_mode\n"
    ".global cyp_darwin_fcntl\n"
    "cyp_darwin_fcntl:\n"
    "  ldr x2, [sp]\n"
    "  b darwin_fcntl_arg\n"
);
#endif

void darwin_openlog(const char* /*ident*/, int /*logopt*/, int /*facility*/) {}
void darwin_closelog() {}
void darwin_vsyslog(int pri, const char* fmt, void* stk) {
#if defined(__aarch64__)
    cyp_vsyslog_stk(pri, fmt, stk);
#else
    (void)pri; (void)fmt; (void)stk;
#endif
}

struct SincosDouble {
    double s;
    double c;
};
struct SincosFloat {
    float s;
    float c;
};

SincosDouble darwin_sincos_stret(double x) {
    return {std::sin(x), std::cos(x)};
}

SincosFloat darwin_sincosf_stret(float x) {
    return {std::sinf(x), std::cosf(x)};
}

double darwin_exp10(double x) { return std::pow(10.0, x); }
float darwin_exp10f(float x) { return std::powf(10.0f, x); }

int darwin_maskrune(int c, unsigned long f) {
    if (c < 0 || c >= 256) return 0;
    return (g_default_rune_locale.runetype[c] & f) != 0;
}

int darwin_tolower(int c) { return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c; }
int darwin_toupper(int c) { return (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c; }

void* darwin_memcpy_chk(void* dst, const void* src, size_t n, size_t /*dstlen*/) {
    return std::memcpy(dst, src, n);
}
void* darwin_memmove_chk(void* dst, const void* src, size_t n, size_t /*dstlen*/) {
    return std::memmove(dst, src, n);
}
void* darwin_memset_chk(void* dst, int c, size_t n, size_t /*dstlen*/) {
    return std::memset(dst, c, n);
}
char* darwin_strcpy_chk(char* dst, const char* src, size_t /*dstlen*/) {
    return std::strcpy(dst, src);
}
char* darwin_strncpy_chk(char* dst, const char* src, size_t n, size_t /*dstlen*/) {
    return std::strncpy(dst, src, n);
}
char* darwin_strcat_chk(char* dst, const char* src, size_t /*dstlen*/) {
    return std::strcat(dst, src);
}
int darwin_sprintf_chk(char* str, int /*flag*/, size_t /*strlen*/, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = std::vsprintf(str, fmt, ap);
    va_end(ap);
    return r;
}

void darwin_assert_rtn(const char* func, const char* file, int line, const char* msg) {
    CYP_LOGE(kTag, "Darwin assertion failed: %s (%s:%d in %s)",
             msg ? msg : "", file ? file : "?", line, func ? func : "?");
    std::abort();
}
