// Distributed under the Boost Software License, Version 1.0.
#include "internal.hpp"
#include <signal.h>
#include <unistd.h>

namespace {
using main_fn = int (*)(int, char **, char **);
main_fn application;
int start(int argc, char **argv, char **env) {
    return shim::run_main(application, argc, argv, env);
}
}

extern "C" int __libc_start_main(main_fn main, int argc, char **argv, void (*init)(),
                                  void (*fini)(), void (*rtld_fini)(), void *stack) {
    application = main;
    auto real = shim::next<decltype(&__libc_start_main)>("__libc_start_main");
    return real(start, argc, argv, init, fini, rtld_fini, stack);
}

extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t *m) {
    static auto real = shim::next<decltype(&pthread_mutex_lock)>("pthread_mutex_lock");
    return real(m);
}
extern "C" int __wrap_pthread_mutex_unlock(pthread_mutex_t *m) {
    static auto real = shim::next<decltype(&pthread_mutex_unlock)>("pthread_mutex_unlock");
    return real(m);
}

extern "C" int pthread_create(pthread_t *out, const pthread_attr_t *attrs,
                              void *(*fn)(void *), void *arg) noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) return shim::checked([&] { return shim::create(out, attrs, fn, arg); });
    static auto real = shim::next<decltype(&pthread_create)>("pthread_create");
    return real(out, attrs, fn, arg);
}
extern "C" int pthread_join(pthread_t id, void **out) {
    shim::runtime_tls runtime;
    if (shim::virtual_id(id)) return shim::checked([&] { return shim::join(id, out); });
    static auto real = shim::next<decltype(&pthread_join)>("pthread_join");
    return real(id, out);
}
extern "C" int pthread_detach(pthread_t id) noexcept {
    shim::runtime_tls runtime;
    if (shim::virtual_id(id)) return shim::detach(id);
    static auto real = shim::next<decltype(&pthread_detach)>("pthread_detach");
    return real(id);
}
extern "C" pthread_t pthread_self() noexcept {
    shim::runtime_tls runtime;
    return shim::current_id();
}
extern "C" void pthread_exit(void *value) {
    bool fiber;
    {
        shim::runtime_tls runtime;
        fiber = shim::virtual_id(shim::current_id());
    }
    if (fiber) shim::exit_task(value);
    static auto real = shim::next<decltype(&pthread_exit)>("pthread_exit");
    real(value);
    __builtin_unreachable();
}
extern "C" int __wrap_sched_yield() {
    static auto real = shim::next<decltype(&sched_yield)>("sched_yield");
    return real();
}
extern "C" int sched_yield() noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) { boost::this_fiber::yield(); return 0; }
    static auto real = shim::next<decltype(&sched_yield)>("sched_yield");
    return real();
}

// glibc treats native pthread_t as a pointer. Never pass a virtual ID to
// native-handle extensions that access kernel thread state.
#define NATIVE_ONLY(name, params, args) \
extern "C" int name params { \
    shim::runtime_tls runtime; \
    if (shim::virtual_id(id)) return ENOTSUP; \
    static auto real = shim::next<decltype(&name)>(#name); return real args; \
}
NATIVE_ONLY(pthread_cancel,(pthread_t id),(id))
NATIVE_ONLY(pthread_kill,(pthread_t id,int sig) noexcept,(id,sig))
NATIVE_ONLY(pthread_sigqueue,(pthread_t id,int sig,union sigval v) noexcept,(id,sig,v))
NATIVE_ONLY(pthread_getattr_np,(pthread_t id,pthread_attr_t *a) noexcept,(id,a))
NATIVE_ONLY(pthread_setname_np,(pthread_t id,const char *s) noexcept,(id,s))
NATIVE_ONLY(pthread_getname_np,(pthread_t id,char *s,size_t n) noexcept,(id,s,n))
NATIVE_ONLY(pthread_getaffinity_np,(pthread_t id,size_t n,cpu_set_t *s) noexcept,(id,n,s))
NATIVE_ONLY(pthread_setaffinity_np,(pthread_t id,size_t n,const cpu_set_t *s) noexcept,(id,n,s))
NATIVE_ONLY(pthread_getcpuclockid,(pthread_t id,clockid_t *c) noexcept,(id,c))
NATIVE_ONLY(pthread_getschedparam,(pthread_t id,int *p,sched_param *s) noexcept,(id,p,s))
NATIVE_ONLY(pthread_setschedparam,(pthread_t id,int p,const sched_param *s) noexcept,(id,p,s))
NATIVE_ONLY(pthread_setschedprio,(pthread_t id,int p) noexcept,(id,p))
NATIVE_ONLY(pthread_tryjoin_np,(pthread_t id,void **v) noexcept,(id,v))
NATIVE_ONLY(pthread_timedjoin_np,(pthread_t id,void **v,const timespec *t),(id,v,t))
NATIVE_ONLY(pthread_clockjoin_np,(pthread_t id,void **v,clockid_t c,const timespec *t),(id,v,c,t))

extern "C" int pthread_key_create(pthread_key_t *id, void (*destructor)(void *)) noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) return shim::checked([&] { return shim::key_create(id, destructor); });
    static auto real = shim::next<decltype(&pthread_key_create)>("pthread_key_create");
    return real(id, destructor);
}
extern "C" int pthread_key_delete(pthread_key_t id) noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) return shim::key_delete(id);
    static auto real = shim::next<decltype(&pthread_key_delete)>("pthread_key_delete");
    return real(id);
}
extern "C" int pthread_setspecific(pthread_key_t id, const void *value) noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) return shim::checked([&] { return shim::set_specific(id, value); });
    static auto real = shim::next<decltype(&pthread_setspecific)>("pthread_setspecific");
    return real(id, value);
}
extern "C" void *pthread_getspecific(pthread_key_t id) noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) return shim::get_specific(id);
    static auto real = shim::next<decltype(&pthread_getspecific)>("pthread_getspecific");
    return real(id);
}

extern "C" int pthread_spin_lock(pthread_spinlock_t *lock) noexcept {
    shim::runtime_tls runtime;
    if (shim::managed) {
        int rc;
        while ((rc = pthread_spin_trylock(lock)) == EBUSY)
            boost::this_fiber::yield();
        return rc;
    }
    static auto real = shim::next<decltype(&pthread_spin_lock)>("pthread_spin_lock");
    return real(lock);
}

extern "C" void exit(int status) noexcept {
    shim::runtime_tls runtime;
    shim::mark_exiting();
    static auto real = shim::next<decltype(&exit)>("exit");
    real(status);
    __builtin_unreachable();
}

extern "C" int pthread_setcancelstate(int state, int *oldstate) {
    shim::runtime_tls runtime;
    if (shim::virtual_id(shim::current_id())) return ENOTSUP;
    static auto real = shim::next<decltype(&pthread_setcancelstate)>("pthread_setcancelstate");
    return real(state, oldstate);
}
extern "C" int pthread_setcanceltype(int type, int *oldtype) {
    shim::runtime_tls runtime;
    if (shim::virtual_id(shim::current_id())) return ENOTSUP;
    static auto real = shim::next<decltype(&pthread_setcanceltype)>("pthread_setcanceltype");
    return real(type, oldtype);
}
extern "C" int pthread_sigmask(int how, const sigset_t *set, sigset_t *oldset) noexcept {
    shim::runtime_tls runtime;
    if (shim::virtual_id(shim::current_id())) return ENOTSUP;
    static auto real = shim::next<decltype(&pthread_sigmask)>("pthread_sigmask");
    return real(how, set, oldset);
}
