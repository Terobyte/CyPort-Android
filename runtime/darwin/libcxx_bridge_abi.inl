// libcxx_bridge.cpp, part: NDK asm aliases, GOG services, thunks, locale, wstring.
// Included verbatim by libcxx_bridge.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// Resolve NDK std::__ndk1 symbols directly via asm symbol labels so we can bind
// identical-ABI non-string symbols (chrono, thread, locale, exceptions, etc.)
extern "C" {

void ndk_thread_join(std::thread*) __asm__("_ZNSt6__ndk16thread4joinEv");
void ndk_thread_detach(std::thread*) __asm__("_ZNSt6__ndk16thread6detachEv");
void ndk_thread_dtor(std::thread*) __asm__("_ZNSt6__ndk16threadD1Ev");

void ndk_shared_weak_dtor(void*) __asm__("_ZNSt6__ndk119__shared_weak_countD2Ev");
void ndk_shared_weak_release(void*) __asm__("_ZNSt6__ndk119__shared_weak_count14__release_weakEv");
void* ndk_shared_weak_lock(void*) __asm__("_ZNSt6__ndk119__shared_weak_count4lockEv");
const void* ndk_shared_weak_get_deleter(const void*, const std::type_info&) __asm__("_ZNKSt6__ndk119__shared_weak_count13__get_deleterERKSt9type_info");

void* ndk_get_sp_mut(const void*) __asm__("_ZNSt6__ndk112__get_sp_mutEPKv");
void ndk_sp_mut_lock(void*) __asm__("_ZNSt6__ndk18__sp_mut4lockEv");
void ndk_sp_mut_unlock(void*) __asm__("_ZNSt6__ndk18__sp_mut6unlockEv");

int64_t ndk_steady_now() __asm__("_ZNSt6__ndk16chrono12steady_clock3nowEv");
int64_t ndk_system_now() __asm__("_ZNSt6__ndk16chrono12system_clock3nowEv");
time_t ndk_system_to_time_t(const void*) __asm__("_ZNSt6__ndk16chrono12system_clock9to_time_tERKNS0_10time_pointIS1_NS0_8durationIxNS_5ratioILl1ELl1000000EEEEEEE");
int64_t ndk_system_from_time_t(time_t) __asm__("_ZNSt6__ndk16chrono12system_clock11from_time_tEl");

const void* ndk_system_category() __asm__("_ZNSt6__ndk115system_categoryEv");
const void* ndk_generic_category() __asm__("_ZNSt6__ndk116generic_categoryEv");
void ndk_throw_system_error(int, const char*) __asm__("_ZNSt6__ndk120__throw_system_errorEiPKc");

void ndk_next_prime(size_t) __asm__("_ZNSt6__ndk112__next_primeEm");
void* ndk_align(size_t, size_t, void*&, size_t&) __asm__("_ZNSt6__ndk15alignEmmRPvRm");

void ndk_throw_runtime_err(const char*) __asm__("_ZNSt6__ndk121__throw_runtime_errorEPKc");
void ndk_logic_err_c1(void*, const char*) __asm__("_ZNSt11logic_errorC1EPKc");
void ndk_logic_err_c2(void*, const char*) __asm__("_ZNSt11logic_errorC2EPKc");
void ndk_logic_err_copy(void*, const void*) __asm__("_ZNSt11logic_errorC1ERKS_");
void ndk_logic_err_d1(void*) __asm__("_ZNSt11logic_errorD1Ev");
void ndk_logic_err_d2(void*) __asm__("_ZNSt11logic_errorD2Ev");
const char* ndk_logic_err_what(const void*) __asm__("_ZNKSt11logic_error4whatEv");
void ndk_runtime_err_c1(void*, const char*) __asm__("_ZNSt13runtime_errorC1EPKc");
void ndk_runtime_err_c2(void*, const char*) __asm__("_ZNSt13runtime_errorC2EPKc");
void ndk_runtime_err_copy(void*, const void*) __asm__("_ZNSt13runtime_errorC2ERKS_");
void ndk_runtime_err_d1(void*) __asm__("_ZNSt13runtime_errorD1Ev");
void ndk_runtime_err_d2(void*) __asm__("_ZNSt13runtime_errorD2Ev");
const char* ndk_runtime_err_what(const void*) __asm__("_ZNKSt13runtime_error4whatEv");
void ndk_bad_alloc_c1(void*) __asm__("_ZNSt9bad_allocC1Ev");
void ndk_bad_alloc_d1(void*) __asm__("_ZNSt9bad_allocD1Ev");
void ndk_bad_cast_c1(void*) __asm__("_ZNSt8bad_castC1Ev");
void ndk_bad_cast_d1(void*) __asm__("_ZNSt8bad_castD1Ev");
void ndk_bad_arr_c1(void*) __asm__("_ZNSt20bad_array_new_lengthC1Ev");
void ndk_bad_arr_d1(void*) __asm__("_ZNSt20bad_array_new_lengthD1Ev");
void ndk_exc_d2(void*) __asm__("_ZNSt9exceptionD2Ev");
const char* ndk_exc_what(const void*) __asm__("_ZNKSt9exception4whatEv");
void ndk_len_err_d1(void*) __asm__("_ZNSt12length_errorD1Ev");
void ndk_oor_err_d1(void*) __asm__("_ZNSt12out_of_rangeD1Ev");
void ndk_dom_err_d1(void*) __asm__("_ZNSt12domain_errorD1Ev");
void ndk_bad_weak_d1(void*) __asm__("_ZNSt6__ndk112bad_weak_ptrD1Ev");
void ndk_bad_fn_d1(void*) __asm__("_ZNSt6__ndk117bad_function_callD1Ev");
extern void* ndk_vtv_class_ti[] __asm__("_ZTVN10__cxxabiv117__class_type_infoE");
extern void* ndk_vtv_si_ti[] __asm__("_ZTVN10__cxxabiv120__si_class_type_infoE");
extern void* ndk_vtv_vmi_ti[] __asm__("_ZTVN10__cxxabiv121__vmi_class_type_infoE");
extern void* ndk_vtv_ptr_ti[] __asm__("_ZTVN10__cxxabiv119__pointer_type_infoE");
extern void* ndk_vtv_fn_ti[] __asm__("_ZTVN10__cxxabiv120__function_type_infoE");
extern void* ndk_zti_runtime_err[] __asm__("_ZTISt13runtime_error");
extern void* ndk_zti_bad_alloc[] __asm__("_ZTISt9bad_alloc");
extern void* ndk_zti_bad_cast[] __asm__("_ZTISt8bad_cast");
extern void* ndk_zti_exc[] __asm__("_ZTISt9exception");
extern void* ndk_zti_len_err[] __asm__("_ZTISt12length_error");
extern void* ndk_zti_oor_err[] __asm__("_ZTISt12out_of_range");
extern void* ndk_zti_regex_err[] __asm__("_ZTINSt6__ndk111regex_errorE");
extern void* ndk_zti_bad_weak[] __asm__("_ZTINSt6__ndk112bad_weak_ptrE");
extern void* ndk_zti_err_cat[] __asm__("_ZTINSt6__ndk114error_categoryE");
extern void* ndk_zti_sw_cnt[] __asm__("_ZTINSt6__ndk119__shared_weak_countE");
extern void* ndk_zti_loc_facet[] __asm__("_ZTINSt6__ndk16locale5facetE");
extern void* ndk_zti_istream[] __asm__("_ZTINSt6__ndk113basic_istreamIcNS_11char_traitsIcEEEE");
extern void* ndk_zti_ostream[] __asm__("_ZTINSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEEE");
extern void* ndk_zti_iostream[] __asm__("_ZTINSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEEE");
extern void* ndk_zti_ios_fail[] __asm__("_ZTINSt6__ndk18ios_base7failureE");
extern void* ndk_ztv_istream[] __asm__("_ZTVNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEEE");
extern void* ndk_ztv_dom_err[] __asm__("_ZTVSt12domain_error");
extern void* ndk_ztv_len_err[] __asm__("_ZTVSt12length_error");
extern void* ndk_ztv_oor_err[] __asm__("_ZTVSt12out_of_range");
extern void* ndk_ztv_bad_weak[] __asm__("_ZTVNSt6__ndk112bad_weak_ptrE");
extern void* ndk_ztv_streambuf[] __asm__("_ZTVNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEEE");
extern void* ndk_ztt_sstream[] __asm__("_ZTTNSt6__ndk118basic_stringstreamIcNS_11char_traitsIcEENS_9allocatorIcEEEE");
extern void* ndk_ztv_sstream[] __asm__("_ZTVNSt6__ndk118basic_stringstreamIcNS_11char_traitsIcEENS_9allocatorIcEEEE");
extern void* ndk_cout[] __asm__("_ZNSt6__ndk14coutE");
extern void* ndk_cerr[] __asm__("_ZNSt6__ndk14cerrE");
extern void* ndk_nothrow[] __asm__("_ZSt7nothrow");

struct DarwinLocalePod {
    void* p;
};

void _ZNSt6__ndk18ios_base4initEPv(void*, void*);
void _ZNSt6__ndk18ios_base5clearEj(void*, unsigned int);
void _ZNSt6__ndk18ios_base33__set_badbit_and_consider_rethrowEv(void*);
DarwinLocalePod _ZNKSt6__ndk18ios_base6getlocEv(const void*);
void* _ZNSt6__ndk19basic_iosIcNS_11char_traitsIcEEED2Ev(void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE3putEc(void*, char);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE5flushEv(void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE5writeEPKcl(void*, const char*, long);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE6sentryC1ERS3_(void*, void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE6sentryD1Ev(void*);
void _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED0Ev(void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED1Ev(void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED2Ev(void*, void*);
void _ZTv0_n24_NSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED0Ev(void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEPNS_15basic_streambufIcS2_EE(void*, void*);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEb(void*, bool);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEd(void*, double);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEi(void*, int);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEj(void*, unsigned int);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEm(void*, unsigned long);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEt(void*, unsigned short);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEx(void*, long long);
void* _ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEy(void*, unsigned long long);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE6sentryC1ERS3_b(void*, void*, bool);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED2Ev(void*, void*);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED1Ev(void*);
void _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED0Ev(void*);
void _ZTv0_n24_NSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED0Ev(void*);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE3getEv(void*);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE4readEPcl(void*, char*, long);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE6ignoreEli(void*, long, int);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE7getlineEPclc(void*, char*, long, char);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERd(void*, double&);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERf(void*, float&);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERj(void*, unsigned int&);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERl(void*, long&);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERt(void*, unsigned short&);
void* _ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERy(void*, unsigned long long&);
void* _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEEC2Ev(void*);
void* _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEED2Ev(void*);
int _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE4syncEv(void*);
void _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE5imbueERKNS_6localeE(void*, const void*);
int _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE5uflowEv(void*);
void* _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE6setbufEPcl(void*, char*, long);
long _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE6xsgetnEPcl(void*, char*, long);
long _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE6xsputnEPKcl(void*, const char*, long);
int _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE8overflowEi(void*, int);
int _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE9pbackfailEi(void*, int);
long _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE9showmanycEv(void*);
int _ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE9underflowEv(void*);
void _ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED0Ev(void*);
void* _ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED1Ev(void*);
void* _ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED2Ev(void*, void*);
void _ZThn16_NSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED0Ev(void*);
void _ZTv0_n24_NSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED0Ev(void*);
void* _ZNSt6__ndk16localeC1Ev(void*);
void* _ZNSt6__ndk16localeC1ERKS0_(void*, const void*);
void* _ZNSt6__ndk16localeD1Ev(void*);
void* _ZNSt6__ndk16localeaSERKS0_(void*, const void*);
bool _ZNKSt6__ndk16locale9has_facetERNS0_2idE(const void*, void*);
const void* _ZNKSt6__ndk16locale9use_facetERNS0_2idE(const void*, void*);
void _ZNSt6__ndk16locale5facet16__on_zero_sharedEv(void*);
void* _ZNSt6__ndk16locale5facetD2Ev(void*);
void* _ZNSt6__ndk16locale14__install_ctorERKS0_PNS0_5facetEl(void*, const void*, void*, long);
long _ZNSt6__ndk16locale2id5__getEv(void*);
const void* _ZNSt6__ndk16locale7classicEv();
bool _ZNKSt6__ndk16localeeqERKS0_(const void*, const void*);
extern void* _ZNSt6__ndk15ctypeIcE2idE[];
extern void* _ZNSt6__ndk15ctypeIwE2idE[];
extern void* _ZNSt6__ndk17collateIcE2idE[];
extern void* _ZNSt6__ndk18numpunctIcE2idE[];
extern void* _ZNSt6__ndk18time_getIcNS_19istreambuf_iteratorIcNS_11char_traitsIcEEEEE2idE[];
void _ZNKSt6__ndk18time_getIcNS_19istreambuf_iteratorIcNS_11char_traitsIcEEEEE3getES4_S4_RNS_8ios_baseERjP2tmPKcSC_(
    const void*, void*, void*, void*, void*, unsigned int&, void*, const char*, const char*);
int _ZNSt6__ndk115__get_classnameEPKcb(const char*, bool);
int _ZNSt6__ndk120__get_collation_nameEPKc(const char*);
uint32_t _ZNKSt6__ndk123__match_any_but_newlineIcE6__execERNS_7__stateIcEE(const void*, void*);
void* _ZNSt6__ndk111regex_errorC1ENS_15regex_constants10error_typeE(void*, int);
void* _ZNSt6__ndk111regex_errorD1Ev(void*);
void* _ZNSt6__ndk112system_errorC1ENS_10error_codeE(void*, std::error_code);
void* _ZNSt6__ndk112system_errorC1ENS_10error_codeEPKc(void*, std::error_code, const char*);
void* _ZNSt6__ndk112system_errorD1Ev(void*);
void _ZNSt6__ndk114error_categoryD2Ev(void*);
struct DarwinErrCondPod {
    int val;
    const void* cat;
};
DarwinErrCondPod _ZNKSt6__ndk114error_category23default_error_conditionEi(const void*, int);
bool _ZNKSt6__ndk114error_category10equivalentEiRKNS_15error_conditionE(const void*, int, const std::error_condition&);
bool _ZNKSt6__ndk114error_category10equivalentERKNS_10error_codeEi(const void*, const std::error_code&, int);
void* _ZNSt11logic_errorC2ERKS_(void*, const void*);
void* _ZNSt6__ndk113basic_filebufIcNS_11char_traitsIcEEEC1Ev(void*);
void* _ZNSt6__ndk113basic_filebufIcNS_11char_traitsIcEEED1Ev(void*);
void* _ZNSt6__ndk113basic_filebufIcNS_11char_traitsIcEEE4openEPKcj(void*, const char*, unsigned int);
}

// Darwin __thread_struct & __thread_local_data (used by libREDGalaxy64 / std::thread)
struct DarwinThreadStruct {
    void* imp;
};
pthread_key_t g_tls_struct_key;
pthread_once_t g_tls_struct_once = PTHREAD_ONCE_INIT;
uint64_t g_tls_struct_slot = 0;

void init_tls_struct_key() {
    pthread_key_create(&g_tls_struct_key, nullptr);
    g_tls_struct_slot = static_cast<uint64_t>(static_cast<uint32_t>(g_tls_struct_key));
}

void* d_thread_local_data() {
    pthread_once(&g_tls_struct_once, init_tls_struct_key);
    return &g_tls_struct_slot;
}

DarwinThreadStruct* d_thread_struct_ctor(DarwinThreadStruct* s) {
    if (s) s->imp = nullptr;
    return s;
}

DarwinThreadStruct* d_thread_struct_dtor(DarwinThreadStruct* s) {
    if (s) s->imp = nullptr;
    return s;
}

// Promise / Future<void> (__assoc_sub_state)
struct DarwinAssocSubState {
    void* vtable_or_pad = nullptr;
    std::atomic<long> shared_count{1};
    std::mutex mtx;
    std::condition_variable cv;
    bool ready = false;
    bool has_future = false;
};

struct DarwinPromiseVoid {
    DarwinAssocSubState* state = nullptr;
};

DarwinPromiseVoid* d_promise_void_ctor(DarwinPromiseVoid* self) {
    if (self) self->state = new DarwinAssocSubState();
    return self;
}

DarwinPromiseVoid* d_promise_void_dtor(DarwinPromiseVoid* self) {
    if (self && self->state) {
        if (self->state->shared_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete self->state;
        }
        self->state = nullptr;
    }
    return self;
}

DarwinAssocSubState* d_promise_void_get_future(DarwinPromiseVoid* self) {
    if (!self || !self->state) return nullptr;
    self->state->shared_count.fetch_add(1, std::memory_order_relaxed);
    self->state->has_future = true;
    return self->state;
}

void d_promise_void_set_value(DarwinPromiseVoid* self) {
    if (!self || !self->state) return;
    {
        std::lock_guard<std::mutex> lock(self->state->mtx);
        self->state->ready = true;
    }
    self->state->cv.notify_all();
}

void d_assoc_sub_state_wait(DarwinAssocSubState* state) {
    if (!state) return;
    std::unique_lock<std::mutex> lock(state->mtx);
    state->cv.wait(lock, [state]() { return state->ready; });
}

void d_future_void_dtor(DarwinPromiseVoid* self) {
    d_promise_void_dtor(self);
}

struct DarwinStrPod {
    union {
        struct {
            char* data;
            size_t size;
            size_t cap_is_long;
        } l;
        struct {
            char data[23];
            uint8_t size_and_flag;
        } s;
    };
    bool is_long() const noexcept { return (s.size_and_flag & 0x80u) != 0; }
    size_t length() const noexcept { return is_long() ? l.size : static_cast<size_t>(s.size_and_flag & 0x7Fu); }
    const char* c_str() const noexcept { return is_long() ? (l.data ? l.data : "") : s.data; }
    char* data_mut() noexcept { return is_long() ? l.data : s.data; }
};

struct DarwinFpos {
    uint8_t st[128];
    int64_t off;
};
static_assert(sizeof(DarwinFpos) == 136, "Darwin fpos<__mbstate_t> must be 136 bytes");

DarwinFpos d_streambuf_seekoff(void*, int64_t, int, unsigned int) {
    DarwinFpos res{};
    res.off = -1;
    return res;
}
DarwinFpos d_streambuf_seekpos(void*, DarwinFpos, unsigned int) {
    DarwinFpos res{};
    res.off = -1;
    return res;
}

std::string_view dpath_root_directory(const DarwinStrPod* p) {
    if (!p) return {};
    const char* s = p->c_str();
    size_t n = p->length();
    std::filesystem::path np(std::string_view(s, n));
    std::string r = np.root_directory().native();
    if (r.empty() || r.size() > n || std::memcmp(s, r.data(), r.size()) != 0) return {};
    return std::string_view(s, r.size());
}

template <typename S>
void dstr_grow_by_impl(void (*reserve_fn)(S*, size_t), S* self, size_t old_cap, size_t delta,
                       size_t old_sz, size_t n_copy, size_t n_del, size_t n_add) {
    if (!self) return;
    auto* pod = reinterpret_cast<DarwinStrPod*>(self);
    size_t cur_sz = std::min(old_sz, pod->length());
    std::string prefix(pod->c_str(), std::min(n_copy, cur_sz));
    std::string suffix;
    if (n_copy + n_del < cur_sz) {
        suffix.assign(pod->c_str() + n_copy + n_del, cur_sz - (n_copy + n_del));
    }
    size_t need = std::max(old_cap + delta, cur_sz + delta);
    reserve_fn(self, need);
    char* d = pod->data_mut();
    if (!prefix.empty()) std::memcpy(d, prefix.data(), prefix.size());
    if (!suffix.empty()) std::memcpy(d + n_copy + n_add, suffix.data(), suffix.size());
    size_t new_sz = (cur_sz >= n_del ? cur_sz - n_del : 0) + n_add;
    if (pod->is_long()) {
        pod->l.size = new_sz;
    } else {
        pod->s.size_and_flag = static_cast<uint8_t>(new_sz & 0x7Fu);
    }
    d[new_sz] = '\0';
}

DarwinStrPod d_locale_name(const void* /*loc*/) {
    DarwinStrPod out{};
    out.s.data[0] = 'C';
    out.s.data[1] = '\0';
    out.s.size_and_flag = 1;
    return out;
}

template <typename T>
void d_sort_less(T* first, T* last, void* /*comp*/) {
    if (first && last && first < last) {
        std::sort(first, last);
    }
}

template <void* (*DtorFn)(void*)>
void* d_thunk_n16(void* self) {
    return DtorFn(static_cast<uint8_t*>(self) - 16);
}

template <void* (*DtorFn)(void*)>
void* d_vthunk_n24(void* self) {
    uint8_t* base = static_cast<uint8_t*>(self);
    void** vtbl = *reinterpret_cast<void***>(base);
    intptr_t vbase_off = reinterpret_cast<intptr_t>(vtbl[-3]);
    return DtorFn(base + vbase_off);
}

// --- What libGalaxy.dylib and libGameServicesGOG.dylib import (GOG game services) -----------------------------
// None of this was called while the game dropped its services library at start (darwin_dlerror, up to 0.1.129).
// Objects whose layout is the same in Apple's and the NDK's libc++ (facets, exception classes, exception_ptr) are
// bound straight to the NDK's symbols; everything that carries a std::string / std::wstring is written against
// Apple's layout.
extern "C" {
void ndk_codecvt_w_c2() __asm__("_ZNSt6__ndk17codecvtIwc9mbstate_tEC2Em");
void ndk_codecvt_w_d2() __asm__("_ZNSt6__ndk17codecvtIwc9mbstate_tED2Ev");
void ndk_cu8w_unshift() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE10do_unshiftER9mbstate_tPcS4_RS4_");
void ndk_cu8w_encoding() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE11do_encodingEv");
void ndk_cu8w_max_length() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE13do_max_lengthEv");
void ndk_cu8w_noconv() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE16do_always_noconvEv");
void ndk_cu8w_in() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE5do_inER9mbstate_tPKcS5_RS5_PwS7_RS7_");
void ndk_cu8w_out() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE6do_outER9mbstate_tPKwS5_RS5_PcS7_RS7_");
void ndk_cu8w_length() __asm__("_ZNKSt6__ndk114__codecvt_utf8IwE9do_lengthER9mbstate_tPKcS5_m");
void ndk_narrow_utf8_32_d1() __asm__("_ZNSt6__ndk116__narrow_to_utf8ILm32EED1Ev");
extern void* ndk_codecvt_c_id[] __asm__("_ZNSt6__ndk17codecvtIcc9mbstate_tE2idE");
extern void* ndk_codecvt_w_id[] __asm__("_ZNSt6__ndk17codecvtIwc9mbstate_tE2idE");
extern void* ndk_messages_c_id[] __asm__("_ZNSt6__ndk18messagesIcE2idE");
extern void* ndk_zti_codecvt_w[] __asm__("_ZTINSt6__ndk17codecvtIwc9mbstate_tEE");
extern void* ndk_zti_cu8w[] __asm__("_ZTINSt6__ndk114__codecvt_utf8IwEE");
extern void* ndk_ztv_narrow_utf8_32[] __asm__("_ZTVNSt6__ndk116__narrow_to_utf8ILm32EEE");
extern void* ndk_zti_streambuf_c[] __asm__("_ZTINSt6__ndk115basic_streambufIcNS_11char_traitsIcEEEE");

void ndk_range_err_d1() __asm__("_ZNSt11range_errorD1Ev");
void ndk_len_err_d2() __asm__("_ZNSt12length_errorD2Ev");
void ndk_inv_arg_d1() __asm__("_ZNSt16invalid_argumentD1Ev");
void ndk_inv_arg_d2() __asm__("_ZNSt16invalid_argumentD2Ev");
void ndk_bad_cast_c2() __asm__("_ZNSt8bad_castC2Ev");
void ndk_bad_cast_d2() __asm__("_ZNSt8bad_castD2Ev");
void ndk_bad_alloc_d2() __asm__("_ZNSt9bad_allocD2Ev");
void ndk_bad_alloc_what() __asm__("_ZNKSt9bad_alloc4whatEv");
void ndk_runtime_err_assign() __asm__("_ZNSt13runtime_erroraSERKS_");
void ndk_exc_ptr_copy() __asm__("_ZNSt13exception_ptrC1ERKS_");
void ndk_exc_ptr_dtor() __asm__("_ZNSt13exception_ptrD1Ev");
void ndk_exc_ptr_assign() __asm__("_ZNSt13exception_ptraSERKS_");
void ndk_current_exception() __asm__("_ZSt17current_exceptionv");
void ndk_rethrow_exception() __asm__("_ZSt17rethrow_exceptionSt13exception_ptr");
void ndk_cxa_call_unexpected() __asm__("__cxa_call_unexpected");
void ndk_cxa_demangle() __asm__("__cxa_demangle");
extern void* ndk_zti_logic_err[] __asm__("_ZTISt11logic_error");
extern void* ndk_zti_range_err[] __asm__("_ZTISt11range_error");
extern void* ndk_zti_dom_err[] __asm__("_ZTISt12domain_error");
extern void* ndk_zti_inv_arg[] __asm__("_ZTISt16invalid_argument");
extern void* ndk_zti_bad_variant[] __asm__("_ZTISt18bad_variant_access");
extern void* ndk_zti_bad_arr[] __asm__("_ZTISt20bad_array_new_length");
extern void* ndk_ztv_range_err[] __asm__("_ZTVSt11range_error");
extern void* ndk_ztv_inv_arg[] __asm__("_ZTVSt16invalid_argument");
extern void* ndk_ztv_bad_variant[] __asm__("_ZTVSt18bad_variant_access");
extern void* ndk_ztv_bad_alloc[] __asm__("_ZTVSt9bad_alloc");
extern void* ndk_ztv_bad_fn[] __asm__("_ZTVNSt6__ndk117bad_function_callE");
extern void* ndk_zti_char[] __asm__("_ZTIc");
extern void* ndk_zti_float[] __asm__("_ZTIf");
extern void* ndk_zti_uchar[] __asm__("_ZTIh");
extern void* ndk_zti_uint[] __asm__("_ZTIj");
extern void* ndk_zti_ushort[] __asm__("_ZTIt");
extern void* ndk_zti_void[] __asm__("_ZTIv");
extern void* ndk_zti_ullong[] __asm__("_ZTIy");
}

void d_runtime_error_ctor_dstr(std::runtime_error* self, const DarwinString* s) {
    new (self) std::runtime_error(std::string(s->data(), s->size()));
}

// std::string members beyond the ones the game itself calls.
size_t dstr_find_cstr_n(const DarwinString* self, const char* s, size_t pos, size_t n) {
    return std::string_view(self->data(), self->size()).find(std::string_view(s, n), pos);
}
int dstr_compare_pos_cstr_n(const DarwinString* self, size_t pos, size_t n1, const char* s, size_t n2) {
    const std::string_view a(self->data(), self->size());
    if (pos > a.size()) std::__throw_out_of_range("basic_string");
    return a.substr(pos, n1).compare(std::string_view(s, n2));
}
char* dstr_at(DarwinString* self, size_t i) {
    if (i >= self->size()) std::__throw_out_of_range("basic_string");
    return self->mutable_data() + i;
}
void dstr_init_n(DarwinString* self, const char* s, size_t n) {
    self->init_empty();
    self->assign_bytes(s, n);
}
DarwinString* dstr_assign_n(DarwinString* self, const char* s, size_t n) {
    self->assign_bytes(s, n);  // memmove inside the buffer, copy before the old buffer is freed: `s` may alias
    return self;
}
DarwinString* dstr_append_fill(DarwinString* self, size_t n, char c) {
    return dstr_resize_c(self, self->size() + n, c);
}
DarwinString* dstr_append_sub(DarwinString* self, const DarwinString* other, size_t pos, size_t n) {
    const size_t osz = other->size();
    if (pos > osz) std::__throw_out_of_range("basic_string");
    const std::string part(other->data() + pos, std::min(n, osz - pos));  // `other` may be `self`
    return dstr_append_n(self, part.data(), part.size());
}
DarwinString* dstr_insert_fill(DarwinString* self, size_t pos, size_t n, char c) {
    const std::string fill(n, c);
    return dstr_insert_n(self, pos, fill.data(), fill.size());
}
char* dstr_insert_iter_char(DarwinString* self, const char* where, char c) {
    const size_t idx = static_cast<size_t>(where - self->data());
    dstr_insert_n(self, idx, &c, 1);
    return self->mutable_data() + idx;
}
void dstr_ctor_copy(DarwinString* self, const DarwinString* other) {
    self->init_empty();
    self->assign_bytes(other->data(), other->size());
}
void dstr_ctor_sub(DarwinString* self, const DarwinString* other, size_t pos, size_t n, const void* /*alloc*/) {
    const size_t osz = other->size();
    if (pos > osz) std::__throw_out_of_range("basic_string");
    self->init_empty();
    self->assign_bytes(other->data() + pos, std::min(n, osz - pos));
}
DarwinString d_to_string_d(double v) { return darwin_to_string_fmt("%f", v); }
char g_placeholder_1 = 0;  // std::placeholders::_1: an empty object, only its address is used

// Apple's std::wstring: the same 24-byte alternate layout as std::string with 4-byte characters. Short form: 5
// characters (4 + terminator), 3 bytes of padding, size in byte 23; long form: pointer, size, allocated count with
// the top bit set.
struct alignas(8) DarwinWString {
    static constexpr size_t kShortCap = 4;
    static constexpr uint64_t kLongFlag64 = 1ULL << 63;
    union {
        struct {
            wchar_t data[5];
            uint8_t pad[3];
            uint8_t size;
        } s;
        struct {
            wchar_t* data;
            size_t size;
            size_t cap;
        } l;
    };
    bool is_long() const { return (s.size & 0x80u) != 0; }
    size_t size() const { return is_long() ? l.size : static_cast<size_t>(s.size); }
    size_t capacity() const { return is_long() ? (l.cap & ~kLongFlag64) - 1 : kShortCap; }
    const wchar_t* data() const { return is_long() ? l.data : s.data; }
    // Replaces the contents; `src` may point into the current buffer.
    void set(const wchar_t* src, size_t n) {
        if (n <= capacity()) {
            wchar_t* dst = is_long() ? l.data : s.data;
            if (n) std::memmove(dst, src, n * sizeof(wchar_t));
            dst[n] = L'\0';
            if (is_long()) l.size = n;
            else s.size = static_cast<uint8_t>(n);
            return;
        }
        const size_t count = (n + 1 + 3) & ~size_t{3};
        auto* buf = static_cast<wchar_t*>(guest_alloc(count * sizeof(wchar_t)));
        if (n) std::memcpy(buf, src, n * sizeof(wchar_t));
        buf[n] = L'\0';
        if (is_long() && l.data) guest_free(l.data);
        l.data = buf;
        l.size = n;
        l.cap = count | kLongFlag64;
    }
};
static_assert(sizeof(DarwinWString) == 24 && sizeof(wchar_t) == 4);

void dwstr_ctor_copy(DarwinWString* self, const DarwinWString* other) {
    std::memset(self, 0, sizeof(*self));
    self->set(other->data(), other->size());
}
DarwinWString* dwstr_append_n(DarwinWString* self, const wchar_t* s, size_t n) {
    std::wstring all(self->data(), self->size());
    all.append(s, n);
    self->set(all.data(), all.size());
    return self;
}
void dwstr_resize(DarwinWString* self, size_t n, wchar_t c) {
    std::wstring all(self->data(), self->size());
    all.resize(n, c);
    self->set(all.data(), all.size());
}
// libc++'s __grow_by: a larger buffer with the first n_copy characters kept, a gap of n_add, then the tail that
// followed the n_del removed ones. The caller writes the gap and the new size.
void dwstr_grow_by(DarwinWString* self, size_t old_cap, size_t delta_cap, size_t old_sz, size_t n_copy, size_t n_del,
                   size_t n_add) {
    const size_t want = std::max(old_cap + delta_cap, 2 * old_cap);
    const size_t count = (want + 1 + 3) & ~size_t{3};
    auto* buf = static_cast<wchar_t*>(guest_alloc(count * sizeof(wchar_t)));
    const wchar_t* old = self->data();
    if (n_copy) std::memcpy(buf, old, n_copy * sizeof(wchar_t));
    const size_t tail = old_sz - n_del - n_copy;
    if (tail) std::memcpy(buf + n_copy + n_add, old + n_copy + n_del, tail * sizeof(wchar_t));
    const size_t keep_size = self->size();
    if (self->is_long() && self->l.data) guest_free(self->l.data);
    self->l.data = buf;
    self->l.size = keep_size;
    self->l.cap = count | DarwinWString::kLongFlag64;
}

// Apple's arm64 C++ ABI (clang's AppleARM64 ABI, an ARM C++ ABI variant) makes constructors and non-deleting
// destructors (C1 / C2 / D1 / D2) return `this` in x0, and Mach-O callers use it: libGalaxy's inlined
// basic_filebuf<char>::basic_filebuf() stores its vtable through the x0 that basic_streambuf<char>'s C2 returns
// (libGalaxy+0xeac24..0xeac34). The NDK's functions follow the generic AArch64 C++ ABI and return nothing, so x0
// held garbage (SIGSEGV addr=0x10 in log 20261125_101111, GOG services on). Every constructor / destructor the
// bridge registers goes through this wrapper, which calls the native function and hands `this` back.
template <auto F>
struct ThisReturning;
template <typename R, typename Self, typename... A, R (*F)(Self, A...)>
struct ThisReturning<F> {
    static void* call(Self self, A... args) {
        F(self, args...);
        return (void*)self;  // NOLINT: Self is the object pointer, possibly const-qualified
    }
};
template <typename R, R (*F)()>
struct ThisReturning<F> {  // declared without parameters (the object pointer still arrives in x0)
    static void* call(void* self) {
        reinterpret_cast<void (*)(void*)>(F)(self);
        return self;
    }
};
