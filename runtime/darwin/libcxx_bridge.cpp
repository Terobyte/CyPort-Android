#include "libcxx_bridge.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <locale>
#include <mutex>
#include <new>
#include <random>
#include <regex>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>

#include "../core/logger.hpp"
#include "../objc/objc_runtime.hpp"
#include "darwin_abi.hpp"

// Direct declarations of NDK libc++abi / libc++ symbols that have identical C++ ABI
extern "C" {
void* __cxa_allocate_exception(size_t thrown_size);
void __cxa_free_exception(void* thrown_exception);
void __cxa_throw(void* thrown_exception, void* tinfo, void (*dest)(void*));
void* __cxa_begin_catch(void* exceptionObject);
void __cxa_end_catch();
void __cxa_rethrow();
void __cxa_bad_typeid();
void __cxa_pure_virtual();
int __cxa_atexit(void (*func)(void*), void* arg, void* dso_handle);
int __cxa_guard_acquire(uint64_t* guard);
void __cxa_guard_release(uint64_t* guard);
void __cxa_guard_abort(uint64_t* guard);
void* __dynamic_cast(const void* sub, const void* src, const void* dst, ptrdiff_t src2dst_offset);
int __gxx_personality_v0(int, int, uint64_t, void*, void*);
void _Unwind_Resume(void*);
}

namespace cyport::darwin {
namespace {

constexpr const char* kTag = "CYP_CXX";

using NewFn = void* (*)(size_t);
using DeleteFn = void (*)(void*);

loader::SymbolResolver* g_resolver = nullptr;

// The guest's operator new / delete (whatever "__Znwm" / "__ZdlPv" bind to, the host's unless an image overrides
// them), so that strings the bridge grows can be freed by the game and vice versa. Resolved once, on first use: by
// then every image is mapped and bound (only guest code calls the bridge). Until the runtime audit of 2026-11-30
// every allocation looked the symbols up again (two std::string temporaries and the resolver's maps per call).
std::atomic<NewFn> g_guest_new{nullptr};
std::atomic<DeleteFn> g_guest_delete{nullptr};
std::mutex g_guest_alloc_mtx;  // first resolution only

NewFn guest_new_fn() {
    if (NewFn fn = g_guest_new.load(std::memory_order_acquire)) return fn;
    if (!g_resolver) return static_cast<NewFn>(&::operator new);  // before register_libcxx_symbols: not cached
    std::lock_guard lock(g_guest_alloc_mtx);
    NewFn fn = g_guest_new.load(std::memory_order_relaxed);
    if (!fn) {
        void* p = g_resolver->resolve("<WEAK_LOOKUP>", "__Znwm", true);
        fn = p ? reinterpret_cast<NewFn>(p) : static_cast<NewFn>(&::operator new);
        g_guest_new.store(fn, std::memory_order_release);
    }
    return fn;
}

DeleteFn guest_delete_fn() {
    if (DeleteFn fn = g_guest_delete.load(std::memory_order_acquire)) return fn;
    if (!g_resolver) return static_cast<DeleteFn>(&::operator delete);
    std::lock_guard lock(g_guest_alloc_mtx);
    DeleteFn fn = g_guest_delete.load(std::memory_order_relaxed);
    if (!fn) {
        void* p = g_resolver->resolve("<WEAK_LOOKUP>", "__ZdlPv", true);
        fn = p ? reinterpret_cast<DeleteFn>(p) : static_cast<DeleteFn>(&::operator delete);
        g_guest_delete.store(fn, std::memory_order_release);
    }
    return fn;
}

void* guest_alloc(size_t sz) { return guest_new_fn()(sz); }

void guest_free(void* p) {
    if (p) guest_delete_fn()(p);
}

// DarwinString / path / mutex / shared-mutex / TLS shims: libcxx_bridge_string.inl
#include "libcxx_bridge_string.inl"

// NDK asm aliases, GOG services, thunks, locale, wstring: libcxx_bridge_abi.inl
#include "libcxx_bridge_abi.inl"

void register_libcxx_symbols(loader::SymbolResolver& resolver) {
    g_resolver = &resolver;

    auto reg = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("libc++.1.dylib", name, reinterpret_cast<void*>(ptr));
    };

    // C++ ABI / Exceptions / Unwind
    reg("___cxa_allocate_exception", &__cxa_allocate_exception);
    reg("___cxa_free_exception", &__cxa_free_exception);
    // One line per thrown type at its 1st, 2nd, 4th, 8th ... throw (it was one line per throw), with the type's name
    // from the type_info (Apple arm64 marks non-unique RTTI names with bit 63 of the name pointer).
    reg("___cxa_throw", +[](void* thrown, void* tinfo, void (*dest)(void*)) {
        static std::mutex s_mtx;
        static std::unordered_map<const void*, uint64_t> s_by_type;
        uint64_t n = 0;
        {
            std::lock_guard lock(s_mtx);
            n = ++s_by_type[tinfo];
        }
        if ((n & (n - 1)) == 0) {
            const char* name = "?";
            if (tinfo) {
                const auto raw = reinterpret_cast<uintptr_t>(static_cast<const char* const*>(tinfo)[1]);
                if (const auto masked = raw & ~(uintptr_t{1} << 63)) name = reinterpret_cast<const char*>(masked);
            }
            CYP_LOGW("CYP_CXX", "__cxa_throw(obj=%p, type %s, tinfo=%p): throw #%llu of this type", thrown, name, tinfo,
                     static_cast<unsigned long long>(n));
        }
        __cxa_throw(thrown, tinfo, dest);
    });
    reg("___cxa_begin_catch", &__cxa_begin_catch);
    reg("___cxa_end_catch", &__cxa_end_catch);
    reg("___cxa_rethrow", &__cxa_rethrow);
    reg("___cxa_bad_typeid", &__cxa_bad_typeid);
    reg("___cxa_pure_virtual", &__cxa_pure_virtual);
    reg("___cxa_atexit", &__cxa_atexit);
    reg("___cxa_guard_acquire", &__cxa_guard_acquire);
    reg("___cxa_guard_release", &__cxa_guard_release);
    reg("___cxa_guard_abort", &__cxa_guard_abort);
    reg("___dynamic_cast", &__dynamic_cast);
    reg("___gxx_personality_v0", &__gxx_personality_v0);
    reg("__Unwind_Resume", &_Unwind_Resume);
    reg("__ZSt9terminatev", &std::terminate);

    // Weak fallback for global new/delete (overridden by guest executable exports if present)
    resolver.register_macho_export("libc++.1.dylib", "__Znwm", reinterpret_cast<void*>(static_cast<void* (*)(size_t)>(&::operator new)), true);
    resolver.register_macho_export("libc++.1.dylib", "__Znam", reinterpret_cast<void*>(static_cast<void* (*)(size_t)>(&::operator new[])), true);
    resolver.register_macho_export("libc++.1.dylib", "__ZdlPv", reinterpret_cast<void*>(static_cast<void (*)(void*)>(&::operator delete)), true);
    resolver.register_macho_export("libc++.1.dylib", "__ZdaPv", reinterpret_cast<void*>(static_cast<void (*)(void*)>(&::operator delete[])), true);
    resolver.register_macho_export("libc++.1.dylib", "__ZdlPvSt11align_val_t", reinterpret_cast<void*>(static_cast<void (*)(void*, std::align_val_t)>(&::operator delete)), true);
    resolver.register_macho_export("libc++.1.dylib", "__ZnwmRKSt9nothrow_t", reinterpret_cast<void*>(static_cast<void* (*)(size_t, const std::nothrow_t&)>(&::operator new)), true);

    // Apple 24-byte DarwinString methods
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev", &ThisReturning<&dstr_dtor>::call);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKc", &dstr_assign_cstr);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEmc", &dstr_assign_nc);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEaSERKS5_", &dstr_assign_copy);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEaSEc", &dstr_assign_char);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendEPKc", &dstr_append_cstr);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendEPKcm", &dstr_append_n);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE9push_backEc", &dstr_push_back);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6resizeEmc", &dstr_resize_c);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7reserveEm", &dstr_reserve);
    using ReserveFn = decltype(&dstr_reserve);
    using DStrPtr = decltype([]<typename S>(void(*)(S*, size_t)) -> S* { return nullptr; }(ReserveFn{}));
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE9__grow_byEmmmmmm",
        +[](DStrPtr self, size_t old_cap, size_t delta, size_t old_sz, size_t n_copy, size_t n_del, size_t n_add) {
            dstr_grow_by_impl(&dstr_reserve, self, old_cap, delta, old_sz, n_copy, n_del, n_add);
        });
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5eraseEmm", &dstr_erase);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6insertEmPKc", &dstr_insert_cstr);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6insertEmPKcm", &dstr_insert_n);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7replaceEmmPKcm", &dstr_replace_n);
    reg("__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEcm", &dstr_find);
    reg("__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5rfindEcm", &dstr_rfind);
    reg("__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEPKc", &dstr_compare_cstr);
    reg("__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEmmRKS5_mm", &dstr_compare_sub);
    reg("__ZNSt3__1plIcNS_11char_traitsIcEENS_9allocatorIcEEEENS_12basic_stringIT_T0_T1_EEPKS6_RKS9_", &dstr_concat_cstr_dstr);
    reg("__ZNSt3__19to_stringEi", &d_to_string_i);
    reg("__ZNSt3__19to_stringEj", &d_to_string_u);
    reg("__ZNSt3__19to_stringEl", &d_to_string_l);
    reg("__ZNSt3__19to_stringEm", &d_to_string_ul);
    reg("__ZNSt3__19to_stringEx", &d_to_string_ll);
    reg("__ZNSt3__19to_stringEy", &d_to_string_ull);
    reg("__ZNSt3__16stoullERKNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEPmi", &d_stoull);

    // Filesystem::path (Apple 24-byte DarwinString wrapper)
    reg("__ZNKSt3__14__fs10filesystem4path10__filenameEv", &dpath_filename);
    reg("__ZNKSt3__14__fs10filesystem4path13__parent_pathEv", &dpath_parent);
    reg("__ZNKSt3__14__fs10filesystem4path6__stemEv", &dpath_stem);
    reg("__ZNKSt3__14__fs10filesystem4path16__root_directoryEv", &dpath_root_directory);
    reg("__ZNKSt3__14__fs10filesystem4path9__compareENS_17basic_string_viewIcNS_11char_traitsIcEEEE", &dpath_compare);
    reg("__ZNSt3__14__fs10filesystem8__statusERKNS1_4pathEPNS_10error_codeE", &d_fs_status);
    reg("__ZNKSt3__110error_code7messageEv", &d_error_code_message);
    reg("__ZNSt11logic_errorC1ERKNSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE", &ThisReturning<&d_logic_error_ctor_dstr>::call);

    // Synchronization / Threads / Chrono / Memory / Utilities
    reg("__ZNSt3__15mutex4lockEv", &d_mutex_lock);
    reg("__ZNSt3__15mutex8try_lockEv", &d_mutex_try_lock);
    reg("__ZNSt3__15mutex6unlockEv", &d_mutex_unlock);
    reg("__ZNSt3__15mutexD1Ev", &ThisReturning<&d_mutex_dtor>::call);
    reg("__ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE", &d_cv_wait);
    reg("__ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE",
        &d_cv_do_timed_wait);
    reg("__ZNSt3__118condition_variable10notify_oneEv", &d_cv_notify_one);
    reg("__ZNSt3__118condition_variable10notify_allEv", &d_cv_notify_all);
    reg("__ZNSt3__118condition_variableD1Ev", &ThisReturning<&d_cv_dtor>::call);
    reg("__ZNSt3__119__shared_mutex_baseC1Ev", &ThisReturning<&d_shared_mutex_ctor>::call);
    reg("__ZNSt3__119__shared_mutex_base4lockEv", &d_shared_mutex_lock);
    reg("__ZNSt3__119__shared_mutex_base8try_lockEv", &d_shared_mutex_try_lock);
    reg("__ZNSt3__119__shared_mutex_base6unlockEv", &d_shared_mutex_unlock);
    reg("__ZNSt3__119__shared_mutex_base11lock_sharedEv", &d_shared_mutex_lock_shared);
    reg("__ZNSt3__119__shared_mutex_base13unlock_sharedEv", &d_shared_mutex_unlock_shared);
    reg("__ZNSt3__16thread4joinEv", &ndk_thread_join);
    reg("__ZNSt3__16thread6detachEv", &ndk_thread_detach);
    reg("__ZNSt3__16threadD1Ev", &ThisReturning<&ndk_thread_dtor>::call);
    reg("__ZNSt3__115__thread_structC1Ev", &ThisReturning<&d_thread_struct_ctor>::call);
    reg("__ZNSt3__115__thread_structD1Ev", &ThisReturning<&d_thread_struct_dtor>::call);
    reg("__ZNSt3__119__thread_local_dataEv", &d_thread_local_data);
    reg("__ZNSt3__17promiseIvEC1Ev", &ThisReturning<&d_promise_void_ctor>::call);
    reg("__ZNSt3__17promiseIvED1Ev", &ThisReturning<&d_promise_void_dtor>::call);
    reg("__ZNSt3__17promiseIvE10get_futureEv", &d_promise_void_get_future);
    reg("__ZNSt3__17promiseIvE9set_valueEv", &d_promise_void_set_value);
    reg("__ZNSt3__117__assoc_sub_state4waitEv", &d_assoc_sub_state_wait);
    reg("__ZNSt3__16futureIvED1Ev", &ThisReturning<&d_future_void_dtor>::call);

    // Streams, locales, facets, sort, error_category
    reg("__ZNSt3__14coutE", ndk_cout);
    reg("__ZNSt3__14cerrE", ndk_cerr);
    reg("__ZSt7nothrow", ndk_nothrow);
    reg("__ZNSt3__18ios_base4initEPv", &_ZNSt6__ndk18ios_base4initEPv);
    reg("__ZNSt3__18ios_base5clearEj", &_ZNSt6__ndk18ios_base5clearEj);
    reg("__ZNSt3__18ios_base33__set_badbit_and_consider_rethrowEv", &_ZNSt6__ndk18ios_base33__set_badbit_and_consider_rethrowEv);
    reg("__ZNKSt3__18ios_base6getlocEv", &_ZNKSt6__ndk18ios_base6getlocEv);
    reg("__ZNSt3__19basic_iosIcNS_11char_traitsIcEEED2Ev", &ThisReturning<&_ZNSt6__ndk19basic_iosIcNS_11char_traitsIcEEED2Ev>::call);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE3putEc", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE3putEc);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE5flushEv", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE5flushEv);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE5writeEPKcl", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE5writeEPKcl);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE6sentryC1ERS3_", &ThisReturning<&_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE6sentryC1ERS3_>::call);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE6sentryD1Ev", &ThisReturning<&_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEE6sentryD1Ev>::call);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEED0Ev", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEED1Ev", &ThisReturning<&_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED1Ev>::call);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEED2Ev", &ThisReturning<&_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED2Ev>::call);
    reg("__ZTv0_n24_NSt3__113basic_ostreamIcNS_11char_traitsIcEEED0Ev", &_ZTv0_n24_NSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZTv0_n24_NSt3__113basic_ostreamIcNS_11char_traitsIcEEED1Ev", &d_vthunk_n24<_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEED1Ev>);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEPNS_15basic_streambufIcS2_EE", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEPNS_15basic_streambufIcS2_EE);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEb", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEb);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEd", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEd);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEi", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEi);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEj", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEj);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEm", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEm);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEt", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEt);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEx", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEx);
    reg("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEy", &_ZNSt6__ndk113basic_ostreamIcNS_11char_traitsIcEEElsEy);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE6sentryC1ERS3_b", &ThisReturning<&_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE6sentryC1ERS3_b>::call);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEED0Ev", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEED1Ev", &ThisReturning<&_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED1Ev>::call);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEED2Ev", &ThisReturning<&_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED2Ev>::call);
    reg("__ZTv0_n24_NSt3__113basic_istreamIcNS_11char_traitsIcEEED0Ev", &_ZTv0_n24_NSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZTv0_n24_NSt3__113basic_istreamIcNS_11char_traitsIcEEED1Ev", &d_vthunk_n24<_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEED1Ev>);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE3getEv", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE3getEv);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE4readEPcl", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE4readEPcl);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE6ignoreEli", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE6ignoreEli);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE7getlineEPclc", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEE7getlineEPclc);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEErsERd", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERd);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEErsERf", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERf);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEErsERj", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERj);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEErsERl", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERl);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEErsERt", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERt);
    reg("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEErsERy", &_ZNSt6__ndk113basic_istreamIcNS_11char_traitsIcEEErsERy);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEEC2Ev", &ThisReturning<&_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEEC2Ev>::call);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEED2Ev", &ThisReturning<&_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEED2Ev>::call);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE4syncEv", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE4syncEv);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE5imbueERKNS_6localeE", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE5imbueERKNS_6localeE);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE5uflowEv", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE5uflowEv);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE6setbufEPcl", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE6setbufEPcl);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE6xsgetnEPcl", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE6xsgetnEPcl);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE6xsputnEPKcl", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE6xsputnEPKcl);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE7seekoffExNS_8ios_base7seekdirEj", &d_streambuf_seekoff);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE7seekposENS_4fposI11__mbstate_tEEj", &d_streambuf_seekpos);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE8overflowEi", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE8overflowEi);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE9pbackfailEi", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE9pbackfailEi);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE9showmanycEv", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE9showmanycEv);
    reg("__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE9underflowEv", &_ZNSt6__ndk115basic_streambufIcNS_11char_traitsIcEEE9underflowEv);
    reg("__ZTVNSt3__113basic_istreamIcNS_11char_traitsIcEEEE", ndk_ztv_istream);
    reg("__ZTINSt3__113basic_istreamIcNS_11char_traitsIcEEEE", ndk_zti_istream);
    reg("__ZTINSt3__113basic_ostreamIcNS_11char_traitsIcEEEE", ndk_zti_ostream);
    reg("__ZTINSt3__114basic_iostreamIcNS_11char_traitsIcEEEE", ndk_zti_iostream);
    reg("__ZTINSt3__18ios_base7failureE", ndk_zti_ios_fail);
    reg("__ZNSt3__114basic_iostreamIcNS_11char_traitsIcEEED0Ev", &_ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZNSt3__114basic_iostreamIcNS_11char_traitsIcEEED1Ev", &ThisReturning<&_ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED1Ev>::call);
    reg("__ZNSt3__114basic_iostreamIcNS_11char_traitsIcEEED2Ev", &ThisReturning<&_ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED2Ev>::call);
    reg("__ZThn16_NSt3__114basic_iostreamIcNS_11char_traitsIcEEED0Ev", &_ZThn16_NSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZThn16_NSt3__114basic_iostreamIcNS_11char_traitsIcEEED1Ev", &d_thunk_n16<_ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED1Ev>);
    reg("__ZTv0_n24_NSt3__114basic_iostreamIcNS_11char_traitsIcEEED0Ev", &_ZTv0_n24_NSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED0Ev);
    reg("__ZTv0_n24_NSt3__114basic_iostreamIcNS_11char_traitsIcEEED1Ev", &d_vthunk_n24<_ZNSt6__ndk114basic_iostreamIcNS_11char_traitsIcEEED1Ev>);
    reg("__ZNKSt3__16locale4nameEv", &d_locale_name);
    reg("__ZNSt3__16localeC1Ev", &ThisReturning<&_ZNSt6__ndk16localeC1Ev>::call);
    reg("__ZNSt3__16localeC1ERKS0_", &ThisReturning<&_ZNSt6__ndk16localeC1ERKS0_>::call);
    reg("__ZNSt3__16localeD1Ev", &ThisReturning<&_ZNSt6__ndk16localeD1Ev>::call);
    reg("__ZNSt3__16localeaSERKS0_", &_ZNSt6__ndk16localeaSERKS0_);
    reg("__ZNKSt3__16locale9has_facetERNS0_2idE", &_ZNKSt6__ndk16locale9has_facetERNS0_2idE);
    reg("__ZNKSt3__16locale9use_facetERNS0_2idE", &_ZNKSt6__ndk16locale9use_facetERNS0_2idE);
    reg("__ZNSt3__16locale5facet16__on_zero_sharedEv", &_ZNSt6__ndk16locale5facet16__on_zero_sharedEv);
    reg("__ZNSt3__16locale5facetD2Ev", &ThisReturning<&_ZNSt6__ndk16locale5facetD2Ev>::call);
    reg("__ZNSt3__16locale14__install_ctorERKS0_PNS0_5facetEl", &_ZNSt6__ndk16locale14__install_ctorERKS0_PNS0_5facetEl);
    reg("__ZNSt3__16locale2id5__getEv", &_ZNSt6__ndk16locale2id5__getEv);
    reg("__ZNSt3__16locale7classicEv", &_ZNSt6__ndk16locale7classicEv);
    reg("__ZNKSt3__16localeeqERKS0_", &_ZNKSt6__ndk16localeeqERKS0_);
    reg("__ZNSt3__15ctypeIcE2idE", _ZNSt6__ndk15ctypeIcE2idE);
    reg("__ZNSt3__15ctypeIwE2idE", _ZNSt6__ndk15ctypeIwE2idE);
    reg("__ZNSt3__17collateIcE2idE", _ZNSt6__ndk17collateIcE2idE);
    reg("__ZNSt3__18numpunctIcE2idE", _ZNSt6__ndk18numpunctIcE2idE);
    reg("__ZNSt3__18time_getIcNS_19istreambuf_iteratorIcNS_11char_traitsIcEEEEE2idE", _ZNSt6__ndk18time_getIcNS_19istreambuf_iteratorIcNS_11char_traitsIcEEEEE2idE);
    reg("__ZNKSt3__18time_getIcNS_19istreambuf_iteratorIcNS_11char_traitsIcEEEEE3getES4_S4_RNS_8ios_baseERjP2tmPKcSC_", &_ZNKSt6__ndk18time_getIcNS_19istreambuf_iteratorIcNS_11char_traitsIcEEEEE3getES4_S4_RNS_8ios_baseERjP2tmPKcSC_);
    reg("__ZNSt3__115__get_classnameEPKcb", &_ZNSt6__ndk115__get_classnameEPKcb);
    reg("__ZNSt3__120__get_collation_nameEPKc", &_ZNSt6__ndk120__get_collation_nameEPKc);
    reg("__ZNKSt3__123__match_any_but_newlineIcE6__execERNS_7__stateIcEE", &_ZNKSt6__ndk123__match_any_but_newlineIcE6__execERNS_7__stateIcEE);
    reg("__ZNSt3__111regex_errorC1ENS_15regex_constants10error_typeE", &ThisReturning<&_ZNSt6__ndk111regex_errorC1ENS_15regex_constants10error_typeE>::call);
    reg("__ZNSt3__111regex_errorD1Ev", &ThisReturning<&_ZNSt6__ndk111regex_errorD1Ev>::call);
    reg("__ZNSt3__112system_errorC1ENS_10error_codeE", &ThisReturning<&_ZNSt6__ndk112system_errorC1ENS_10error_codeE>::call);
    reg("__ZNSt3__112system_errorC1ENS_10error_codeEPKc", &ThisReturning<&_ZNSt6__ndk112system_errorC1ENS_10error_codeEPKc>::call);
    reg("__ZNSt3__112system_errorD1Ev", &ThisReturning<&_ZNSt6__ndk112system_errorD1Ev>::call);
    reg("__ZNSt3__114error_categoryD2Ev", &ThisReturning<&_ZNSt6__ndk114error_categoryD2Ev>::call);
    reg("__ZNKSt3__114error_category23default_error_conditionEi", &_ZNKSt6__ndk114error_category23default_error_conditionEi);
    reg("__ZNKSt3__114error_category10equivalentEiRKNS_15error_conditionE", &_ZNKSt6__ndk114error_category10equivalentEiRKNS_15error_conditionE);
    reg("__ZNKSt3__114error_category10equivalentERKNS_10error_codeEi", &_ZNKSt6__ndk114error_category10equivalentERKNS_10error_codeEi);
    reg("__ZNSt11logic_errorC2ERKS_", &ThisReturning<&_ZNSt11logic_errorC2ERKS_>::call);
    reg("__ZNSt3__113basic_filebufIcNS_11char_traitsIcEEEC1Ev", &ThisReturning<&_ZNSt6__ndk113basic_filebufIcNS_11char_traitsIcEEEC1Ev>::call);
    reg("__ZNSt3__113basic_filebufIcNS_11char_traitsIcEEED1Ev", &ThisReturning<&_ZNSt6__ndk113basic_filebufIcNS_11char_traitsIcEEED1Ev>::call);
    reg("__ZNSt3__113basic_filebufIcNS_11char_traitsIcEEE4openEPKcj", &_ZNSt6__ndk113basic_filebufIcNS_11char_traitsIcEEE4openEPKcj);
    reg("__ZNSt3__16__sortIRNS_6__lessIaaEEPaEEvT0_S5_T_", &d_sort_less<signed char>);
    reg("__ZNSt3__16__sortIRNS_6__lessIddEEPdEEvT0_S5_T_", &d_sort_less<double>);
    reg("__ZNSt3__16__sortIRNS_6__lessIffEEPfEEvT0_S5_T_", &d_sort_less<float>);
    reg("__ZNSt3__16__sortIRNS_6__lessIhhEEPhEEvT0_S5_T_", &d_sort_less<unsigned char>);
    reg("__ZNSt3__16__sortIRNS_6__lessIiiEEPiEEvT0_S5_T_", &d_sort_less<int>);
    reg("__ZNSt3__16__sortIRNS_6__lessIjjEEPjEEvT0_S5_T_", &d_sort_less<unsigned int>);
    reg("__ZNSt3__16__sortIRNS_6__lessIssEEPsEEvT0_S5_T_", &d_sort_less<short>);
    reg("__ZNSt3__16__sortIRNS_6__lessIttEEPtEEvT0_S5_T_", &d_sort_less<unsigned short>);
    reg("__ZNSt3__16__sortIRNS_6__lessIxxEEPxEEvT0_S5_T_", &d_sort_less<long long>);
    reg("__ZNSt3__16__sortIRNS_6__lessIyyEEPyEEvT0_S5_T_", &d_sort_less<unsigned long long>);
    reg("__ZTINSt3__111regex_errorE", ndk_zti_regex_err);
    reg("__ZTINSt3__112bad_weak_ptrE", ndk_zti_bad_weak);
    reg("__ZTINSt3__114error_categoryE", ndk_zti_err_cat);
    reg("__ZTINSt3__119__shared_weak_countE", ndk_zti_sw_cnt);
    reg("__ZTINSt3__16locale5facetE", ndk_zti_loc_facet);
    reg("__ZTVSt12domain_error", ndk_ztv_dom_err);
    reg("__ZTVSt12length_error", ndk_ztv_len_err);
    reg("__ZTVSt12out_of_range", ndk_ztv_oor_err);
    reg("__ZTVNSt3__112bad_weak_ptrE", ndk_ztv_bad_weak);
    reg("__ZTVNSt3__115basic_streambufIcNS_11char_traitsIcEEEE", ndk_ztv_streambuf);
    reg("__ZTTNSt3__118basic_stringstreamIcNS_11char_traitsIcEENS_9allocatorIcEEEE", ndk_ztt_sstream);
    reg("__ZTVNSt3__118basic_stringstreamIcNS_11char_traitsIcEENS_9allocatorIcEEEE", ndk_ztv_sstream);
    reg("__ZNSt3__119__shared_weak_countD2Ev", &ThisReturning<&ndk_shared_weak_dtor>::call);
    reg("__ZNSt3__119__shared_weak_count14__release_weakEv", &ndk_shared_weak_release);
    reg("__ZNSt3__119__shared_weak_count4lockEv", &ndk_shared_weak_lock);
    reg("__ZNKSt3__119__shared_weak_count13__get_deleterERKSt9type_info", &ndk_shared_weak_get_deleter);
    reg("__ZNSt3__112__get_sp_mutEPKv", &ndk_get_sp_mut);
    reg("__ZNSt3__18__sp_mut4lockEv", &ndk_sp_mut_lock);
    reg("__ZNSt3__18__sp_mut6unlockEv", &ndk_sp_mut_unlock);
    reg("__ZNSt3__111__call_onceERVmPvPFvS2_E", &d_call_once);
    reg("__ZNSt3__16chrono12steady_clock3nowEv", &ndk_steady_now);
    reg("__ZNSt3__16chrono12system_clock3nowEv", &ndk_system_now);
    reg("__ZNSt3__16chrono12system_clock9to_time_tERKNS0_10time_pointIS1_NS0_8durationIxNS_5ratioILl1ELl1000000EEEEEEE", &ndk_system_to_time_t);
    reg("__ZNSt3__16chrono12system_clock11from_time_tEl", &ndk_system_from_time_t);
    reg("__ZNSt3__115system_categoryEv", &ndk_system_category);
    reg("__ZNSt3__116generic_categoryEv", &ndk_generic_category);
    reg("__ZNSt3__120__throw_system_errorEiPKc", &ndk_throw_system_error);
    reg("__ZNSt3__112__next_primeEm", &ndk_next_prime);
    reg("__ZNSt3__15alignEmmRPvRm", &ndk_align);
    reg("__ZNSt3__122__libcpp_verbose_abortEPKcz", &d_verbose_abort);
    reg("__ZNSt3__113random_deviceC1ERKNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE", &ThisReturning<&d_random_device_ctor>::call);
    reg("__ZNSt3__113random_deviceclEv", &d_random_device_call);
    reg("__ZNSt3__113random_deviceD1Ev", &ThisReturning<&d_random_device_dtor>::call);

    reg("__ZNSt3__115recursive_mutexC1Ev", &ThisReturning<&d_rmutex_ctor>::call);
    reg("__ZNSt3__115recursive_mutexD1Ev", &ThisReturning<&d_rmutex_dtor>::call);
    reg("__ZNSt3__115recursive_mutex4lockEv", &d_rmutex_lock);
    reg("__ZNSt3__115recursive_mutex6unlockEv", &d_rmutex_unlock);

    reg("__ZNSt3__118shared_timed_mutexC1Ev", &ThisReturning<&d_shared_mutex_ctor>::call);
    reg("__ZNSt3__118shared_timed_mutex4lockEv", &d_shared_mutex_lock);
    reg("__ZNSt3__118shared_timed_mutex8try_lockEv", &d_shared_mutex_try_lock);
    reg("__ZNSt3__118shared_timed_mutex6unlockEv", &d_shared_mutex_unlock);
    reg("__ZNSt3__118shared_timed_mutex11lock_sharedEv", &d_shared_mutex_lock_shared);
    reg("__ZNSt3__118shared_timed_mutex13unlock_sharedEv", &d_shared_mutex_unlock_shared);

    reg("__ZNSt3__121__throw_runtime_errorEPKc", &ndk_throw_runtime_err);
    reg("__ZNSt11logic_errorC1EPKc", &ThisReturning<&ndk_logic_err_c1>::call);
    reg("__ZNSt11logic_errorC2EPKc", &ThisReturning<&ndk_logic_err_c2>::call);
    reg("__ZNSt11logic_errorC1ERKS_", &ThisReturning<&ndk_logic_err_copy>::call);
    reg("__ZNSt11logic_errorD1Ev", &ThisReturning<&ndk_logic_err_d1>::call);
    reg("__ZNSt11logic_errorD2Ev", &ThisReturning<&ndk_logic_err_d2>::call);
    reg("__ZNKSt11logic_error4whatEv", &ndk_logic_err_what);
    reg("__ZNSt13runtime_errorC1EPKc", &ThisReturning<&ndk_runtime_err_c1>::call);
    reg("__ZNSt13runtime_errorC2EPKc", &ThisReturning<&ndk_runtime_err_c2>::call);
    reg("__ZNSt13runtime_errorC2ERKS_", &ThisReturning<&ndk_runtime_err_copy>::call);
    reg("__ZNSt13runtime_errorD1Ev", &ThisReturning<&ndk_runtime_err_d1>::call);
    reg("__ZNSt13runtime_errorD2Ev", &ThisReturning<&ndk_runtime_err_d2>::call);
    reg("__ZNKSt13runtime_error4whatEv", &ndk_runtime_err_what);
    reg("__ZNSt9bad_allocC1Ev", &ThisReturning<&ndk_bad_alloc_c1>::call);
    reg("__ZNSt9bad_allocD1Ev", &ThisReturning<&ndk_bad_alloc_d1>::call);
    reg("__ZNSt8bad_castC1Ev", &ThisReturning<&ndk_bad_cast_c1>::call);
    reg("__ZNSt8bad_castD1Ev", &ThisReturning<&ndk_bad_cast_d1>::call);
    reg("__ZNSt20bad_array_new_lengthC1Ev", &ThisReturning<&ndk_bad_arr_c1>::call);
    reg("__ZNSt20bad_array_new_lengthD1Ev", &ThisReturning<&ndk_bad_arr_d1>::call);
    reg("__ZNSt9exceptionD2Ev", &ThisReturning<&ndk_exc_d2>::call);
    reg("__ZNKSt9exception4whatEv", &ndk_exc_what);
    reg("__ZNSt12length_errorD1Ev", &ThisReturning<&ndk_len_err_d1>::call);
    reg("__ZNSt12out_of_rangeD1Ev", &ThisReturning<&ndk_oor_err_d1>::call);
    reg("__ZNSt12domain_errorD1Ev", &ThisReturning<&ndk_dom_err_d1>::call);
    reg("__ZNSt3__112bad_weak_ptrD1Ev", &ThisReturning<&ndk_bad_weak_d1>::call);
    reg("__ZNSt3__117bad_function_callD1Ev", &ThisReturning<&ndk_bad_fn_d1>::call);
    reg("__ZTVN10__cxxabiv117__class_type_infoE", ndk_vtv_class_ti);
    reg("__ZTVN10__cxxabiv120__si_class_type_infoE", ndk_vtv_si_ti);
    reg("__ZTVN10__cxxabiv121__vmi_class_type_infoE", ndk_vtv_vmi_ti);
    reg("__ZTVN10__cxxabiv119__pointer_type_infoE", ndk_vtv_ptr_ti);
    reg("__ZTVN10__cxxabiv120__function_type_infoE", ndk_vtv_fn_ti);
    reg("__ZTISt13runtime_error", ndk_zti_runtime_err);
    reg("__ZTISt9bad_alloc", ndk_zti_bad_alloc);
    reg("__ZTISt8bad_cast", ndk_zti_bad_cast);
    reg("__ZTISt9exception", ndk_zti_exc);
    reg("__ZTISt12length_error", ndk_zti_len_err);
    reg("__ZTISt12out_of_range", ndk_zti_oor_err);

    // GOG game services (libGalaxy.dylib, libGameServicesGOG.dylib): see the block above this function.
    reg("__ZNSt3__17codecvtIwc11__mbstate_tEC2Em", &ThisReturning<&ndk_codecvt_w_c2>::call);
    reg("__ZNSt3__17codecvtIwc11__mbstate_tED2Ev", &ThisReturning<&ndk_codecvt_w_d2>::call);
    reg("__ZNSt3__17codecvtIcc11__mbstate_tE2idE", ndk_codecvt_c_id);
    reg("__ZNSt3__17codecvtIwc11__mbstate_tE2idE", ndk_codecvt_w_id);
    reg("__ZNSt3__18messagesIcE2idE", ndk_messages_c_id);
    reg("__ZTINSt3__17codecvtIwc11__mbstate_tEE", ndk_zti_codecvt_w);
    reg("__ZTINSt3__114__codecvt_utf8IwEE", ndk_zti_cu8w);
    reg("__ZNKSt3__114__codecvt_utf8IwE10do_unshiftER11__mbstate_tPcS4_RS4_", &ndk_cu8w_unshift);
    reg("__ZNKSt3__114__codecvt_utf8IwE11do_encodingEv", &ndk_cu8w_encoding);
    reg("__ZNKSt3__114__codecvt_utf8IwE13do_max_lengthEv", &ndk_cu8w_max_length);
    reg("__ZNKSt3__114__codecvt_utf8IwE16do_always_noconvEv", &ndk_cu8w_noconv);
    reg("__ZNKSt3__114__codecvt_utf8IwE5do_inER11__mbstate_tPKcS5_RS5_PwS7_RS7_", &ndk_cu8w_in);
    reg("__ZNKSt3__114__codecvt_utf8IwE6do_outER11__mbstate_tPKwS5_RS5_PcS7_RS7_", &ndk_cu8w_out);
    reg("__ZNKSt3__114__codecvt_utf8IwE9do_lengthER11__mbstate_tPKcS5_m", &ndk_cu8w_length);
    reg("__ZTVNSt3__116__narrow_to_utf8ILm32EEE", ndk_ztv_narrow_utf8_32);
    reg("__ZNSt3__116__narrow_to_utf8ILm32EED1Ev", &ThisReturning<&ndk_narrow_utf8_32_d1>::call);
    reg("__ZTINSt3__115basic_streambufIcNS_11char_traitsIcEEEE", ndk_zti_streambuf_c);

    reg("__ZNSt13runtime_errorC1ERKNSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE", &ThisReturning<&d_runtime_error_ctor_dstr>::call);
    reg("__ZNSt13runtime_errorC2ERKNSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE", &ThisReturning<&d_runtime_error_ctor_dstr>::call);
    reg("__ZNSt13runtime_erroraSERKS_", &ndk_runtime_err_assign);
    reg("__ZNSt11range_errorD1Ev", &ThisReturning<&ndk_range_err_d1>::call);
    reg("__ZNSt12length_errorD2Ev", &ThisReturning<&ndk_len_err_d2>::call);
    reg("__ZNSt16invalid_argumentD1Ev", &ThisReturning<&ndk_inv_arg_d1>::call);
    reg("__ZNSt16invalid_argumentD2Ev", &ThisReturning<&ndk_inv_arg_d2>::call);
    reg("__ZNSt8bad_castC2Ev", &ThisReturning<&ndk_bad_cast_c2>::call);
    reg("__ZNSt8bad_castD2Ev", &ThisReturning<&ndk_bad_cast_d2>::call);
    reg("__ZNSt9bad_allocD2Ev", &ThisReturning<&ndk_bad_alloc_d2>::call);
    reg("__ZNKSt9bad_alloc4whatEv", &ndk_bad_alloc_what);
    reg("__ZNSt13exception_ptrC1ERKS_", &ThisReturning<&ndk_exc_ptr_copy>::call);
    reg("__ZNSt13exception_ptrD1Ev", &ThisReturning<&ndk_exc_ptr_dtor>::call);
    reg("__ZNSt13exception_ptraSERKS_", &ndk_exc_ptr_assign);
    reg("__ZSt17current_exceptionv", &ndk_current_exception);
    reg("__ZSt17rethrow_exceptionSt13exception_ptr", &ndk_rethrow_exception);
    reg("___cxa_call_unexpected", &ndk_cxa_call_unexpected);
    reg("___cxa_demangle", &ndk_cxa_demangle);
    reg("__ZnamRKSt9nothrow_t", static_cast<void* (*)(size_t, const std::nothrow_t&)>(&::operator new[]));
    reg("__ZNSt3__16threadD2Ev", &ThisReturning<&ndk_thread_dtor>::call);
    reg("__ZTISt11logic_error", ndk_zti_logic_err);
    reg("__ZTISt11range_error", ndk_zti_range_err);
    reg("__ZTISt12domain_error", ndk_zti_dom_err);
    reg("__ZTISt16invalid_argument", ndk_zti_inv_arg);
    reg("__ZTISt18bad_variant_access", ndk_zti_bad_variant);
    reg("__ZTISt20bad_array_new_length", ndk_zti_bad_arr);
    reg("__ZTVSt11range_error", ndk_ztv_range_err);
    reg("__ZTVSt16invalid_argument", ndk_ztv_inv_arg);
    reg("__ZTVSt18bad_variant_access", ndk_ztv_bad_variant);
    reg("__ZTVSt9bad_alloc", ndk_ztv_bad_alloc);
    reg("__ZTVNSt3__117bad_function_callE", ndk_ztv_bad_fn);
    reg("__ZTIc", ndk_zti_char);
    reg("__ZTIf", ndk_zti_float);
    reg("__ZTIh", ndk_zti_uchar);
    reg("__ZTIj", ndk_zti_uint);
    reg("__ZTIt", ndk_zti_ushort);
    reg("__ZTIv", ndk_zti_void);
    reg("__ZTIy", ndk_zti_ullong);

    reg("__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEPKcmm", &dstr_find_cstr_n);
    reg("__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEmmPKcm", &dstr_compare_pos_cstr_n);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE2atEm", &dstr_at);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6__initEPKcm", &dstr_init_n);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm", &dstr_assign_n);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendEmc", &dstr_append_fill);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendERKS5_mm", &dstr_append_sub);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6insertEmmc", &dstr_insert_fill);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6insertENS_11__wrap_iterIPKcEEc",
        &dstr_insert_iter_char);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_", &ThisReturning<&dstr_ctor_copy>::call);
    reg("__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_mmRKS4_", &ThisReturning<&dstr_ctor_sub>::call);
    reg("__ZNKSt3__121__basic_string_commonILb1EE20__throw_length_errorEv",
        +[](const void*) { std::__throw_length_error("basic_string"); });
    reg("__ZNKSt3__120__vector_base_commonILb1EE20__throw_length_errorEv",
        +[](const void*) { std::__throw_length_error("vector"); });
    reg("__ZNKSt3__120__vector_base_commonILb1EE20__throw_out_of_rangeEv",
        +[](const void*) { std::__throw_out_of_range("vector"); });
    reg("__ZNSt3__19to_stringEd", &d_to_string_d);
    reg("__ZNSt3__112placeholders2_1E", &g_placeholder_1);

    reg("__ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEEC1ERKS5_", &ThisReturning<&dwstr_ctor_copy>::call);
    reg("__ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEE6appendEPKwm", &dwstr_append_n);
    reg("__ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEE6resizeEmw", &dwstr_resize);
    reg("__ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEE9__grow_byEmmmmmm", &dwstr_grow_by);
}

}  // namespace cyport::darwin
