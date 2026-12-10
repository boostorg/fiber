// Distributed under the Boost Software License, Version 1.0.
#include "internal.hpp"
#include <boost/fiber/barrier.hpp>
#include <boost/fiber/recursive_timed_mutex.hpp>
#include <cstdint>
#include <climits>

namespace {
using namespace shim;
using clock_type = std::chrono::steady_clock;
using deadline = clock_type::time_point;

int convert_time(clockid_t clock, const timespec *ts, deadline &out) {
    if (ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) return EINVAL;
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC) return EINVAL;
    timespec now;
    if (clock_gettime(clock, &now)) return errno;
    auto base = clock_type::now();
    if (ts->tv_sec < now.tv_sec) { out = base; return 0; }
    auto secs = ts->tv_sec - now.tv_sec;
    if (secs >= std::chrono::duration_cast<std::chrono::seconds>(deadline::max() - base).count())
        out = deadline::max();
    else
        out = base + std::chrono::seconds(secs) + std::chrono::nanoseconds(ts->tv_nsec - now.tv_nsec);
    return 0;
}

table<fb::recursive_timed_mutex> &recursive_mutexes() {
    static auto *t = new table<fb::recursive_timed_mutex>;
    return *t;
}

struct mutex_waiters {
    guard_mutex mutex;
    fb::wait_queue queue;
    unsigned count = 0;
};

table<mutex_waiters> &mutex_wait_table(pthread_mutex_t *mutex) {
    // Separate unrelated contended mutexes. Uncontended mutexes never
    // touch this table and therefore need no entry at object destruction.
    static auto *shards = new table<mutex_waiters>[64];
    auto address = reinterpret_cast<std::uintptr_t>(mutex);
    return shards[((address >> 3) ^ (address >> 10)) % 64];
}

// glibc's x86-64 ABI reserves the list links for robust mutexes. For the
// supported private, non-robust mutex types the next link starts out zero
// in both pthread_mutex_init and the static initializers.
using owner_word = decltype(pthread_mutex_t{}.__data.__list.__next);
constexpr std::uintptr_t waiting_bit = 1;
static_assert(alignof(fb::context) >= 2, "tagged owner needs a spare bit");
static_assert(__atomic_always_lock_free(sizeof(owner_word), nullptr),
              "inline pthread mutex ownership must be lock-free");

owner_word pack_owner(fb::context *owner, bool waiting) noexcept {
    return reinterpret_cast<owner_word>(reinterpret_cast<std::uintptr_t>(owner) | waiting);
}
fb::context *owner_of(owner_word word) noexcept {
    return reinterpret_cast<fb::context *>(reinterpret_cast<std::uintptr_t>(word) & ~waiting_bit);
}
bool has_waiters(owner_word word) noexcept {
    return (reinterpret_cast<std::uintptr_t>(word) & waiting_bit) != 0;
}
owner_word &mutex_owner(pthread_mutex_t *m) noexcept {
    return m->__data.__list.__next;
}

int lock_contended(pthread_mutex_t *m, fb::context *active, const deadline *limit) {
    table<mutex_waiters>::ref entry(mutex_wait_table(m), m);
    auto &waiters = *entry.value;
    fb::detail::spinlock_lock lock(waiters.mutex);
    auto &owner = mutex_owner(m);
    ++waiters.count;
    int result = 0;
    for (;;) {
        owner_word current = __atomic_load_n(&owner, __ATOMIC_RELAXED);
        auto *holder = owner_of(current);
        if (!holder) {
            owner_word desired = pack_owner(active, waiters.count > 1);
            if (__atomic_compare_exchange_n(&owner, &current, desired, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                break;
            continue;
        }
        if (!has_waiters(current) &&
            !__atomic_compare_exchange_n(&owner, &current, pack_owner(holder, true), false,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            continue;

        if (limit) {
            bool notified = waiters.queue.suspend_and_wait_until(lock, active, *limit);
            lock.lock();
            if (!notified) {
                result = ETIMEDOUT;
                break;
            }
        } else {
            waiters.queue.suspend_and_wait(lock, active);
            lock.lock();
        }
    }

    if (--waiters.count == 0 && result != 0) {
        auto word = __atomic_load_n(&owner, __ATOMIC_RELAXED);
        if (has_waiters(word)) {
            // A trylock may claim an unowned word even while the shard entry
            // is locked. Preserve that new owner if it beats this operation.
            while (!__atomic_compare_exchange_n(&owner, &word, pack_owner(owner_of(word), false),
                                                false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
        }
    } else if (result != 0 && !owner_of(__atomic_load_n(&owner, __ATOMIC_RELAXED))) {
        // If a timed waiter races with a handoff, another sleeper can take it.
        waiters.queue.notify_one();
    }
    return result;
}

int lock_inline(pthread_mutex_t *m, bool attempt, clockid_t clock, const timespec *ts) {
    auto *active = fb::context::active();
    auto &owner = mutex_owner(m);
    owner_word current = nullptr;
    for (;;) {
        if (__atomic_compare_exchange_n(&owner, &current, pack_owner(active, has_waiters(current)),
                                        false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return 0;
        if (owner_of(current)) break;
    }
    if (attempt) return EBUSY;
    if (owner_of(current) == active) return EDEADLK;
    deadline limit;
    if (ts) {
        if (int err = convert_time(clock, ts, limit)) return err;
    }
    return lock_contended(m, active, ts ? &limit : nullptr);
}

int unlock_inline(pthread_mutex_t *m) {
    auto *active = fb::context::active();
    auto &owner = mutex_owner(m);
    for (;;) {
        owner_word current = pack_owner(active, false);
        if (__atomic_compare_exchange_n(&owner, &current, nullptr, false,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return 0;
        if (owner_of(current) != active) return EPERM;

        // The last timed waiter can leave between seeing the bit and looking
        // up its queue. In that case retry the CAS without allocating.
        table<mutex_waiters>::ref entry(mutex_wait_table(m), m, false);
        if (!entry.value) continue;
        auto &waiters = *entry.value;
        guard lock(waiters.mutex);
        __atomic_store_n(&owner, pack_owner(nullptr, waiters.count != 0), __ATOMIC_RELEASE);
        waiters.queue.notify_one();
        return 0;
    }
}

table<fb::condition_variable_any> &conds() {
    static auto *t = new table<fb::condition_variable_any>; return *t;
}
struct rw_state {
    fb::mutex mutex;
    fb::condition_variable cv;
    unsigned readers = 0;
    fb::context *writer = nullptr;
};
table<rw_state> &rwlocks() { static auto *t = new table<rw_state>; return *t; }

bool supported(pthread_mutex_t *m) {
    // glibc adds the no-elision flag to explicitly initialized NORMAL mutexes.
    int k = m->__data.__kind & ~512;
    return k == PTHREAD_MUTEX_NORMAL || k == PTHREAD_MUTEX_RECURSIVE || k == PTHREAD_MUTEX_ERRORCHECK || k == PTHREAD_MUTEX_ADAPTIVE_NP;
}

int acquire(pthread_mutex_t *m, bool attempt, clockid_t clock, const timespec *ts) {
    if (!supported(m)) return ENOTSUP;
    if (m->__data.__kind != PTHREAD_MUTEX_RECURSIVE) return lock_inline(m, attempt, clock, ts);

    table<fb::recursive_timed_mutex>::ref r(recursive_mutexes(), m);
    if (!attempt && !ts) r.value->lock();
    else if (!r.value->try_lock()) {
        if (!ts) return EBUSY;
        deadline limit;
        if (int err = convert_time(clock, ts, limit)) return err;
        if (!r.value->try_lock_until(limit)) return ETIMEDOUT;
    }
    r.keep(); // ownership carries one table reference through unlock
    return 0;
}
int release(pthread_mutex_t *m) {
    if (!supported(m)) return ENOTSUP;
    if (m->__data.__kind != PTHREAD_MUTEX_RECURSIVE) return unlock_inline(m);

    table<fb::recursive_timed_mutex>::ref r(recursive_mutexes(), m);
    r.value->unlock();
    recursive_mutexes().release(m);
    return 0;
}

struct condition_lock {
    pthread_mutex_t *mutex;
    void lock() { check(acquire(mutex, false, 0, nullptr)); }
    void unlock() { check(release(mutex)); }

    static void check(int error) {
        if (error) throw std::system_error(error, std::generic_category());
    }
};

int wait(pthread_cond_t *c, pthread_mutex_t *m, clockid_t clock, const timespec *ts) {
    if (!supported(m) || (c->__data.__wrefs & 1u)) return ENOTSUP;
    table<fb::condition_variable_any>::ref cr(conds(), c);
    deadline limit;
    if (ts) {
        if (int err = convert_time(clock, ts, limit)) return err;
    }
    if (m->__data.__kind == PTHREAD_MUTEX_RECURSIVE) {
        table<fb::recursive_timed_mutex>::ref r(recursive_mutexes(), m);
        if (ts) return cr.value->wait_until(*r.value, limit) == fb::cv_status::timeout ? ETIMEDOUT : 0;
        cr.value->wait(*r.value);
    } else {
        condition_lock lock{m};
        if (ts) return cr.value->wait_until(lock, limit) == fb::cv_status::timeout ? ETIMEDOUT : 0;
        cr.value->wait(lock);
    }
    return 0;
}
int notify(pthread_cond_t *c, bool all) {
    if (c->__data.__wrefs & 1u) return ENOTSUP;
    table<fb::condition_variable_any>::ref r(conds(), c);
    if (all) r.value->notify_all(); else r.value->notify_one();
    return 0;
}

int rw_acquire(pthread_rwlock_t *l, bool write, bool attempt, clockid_t clock, const timespec *ts) {
    if (l->__data.__shared || l->__data.__flags != PTHREAD_RWLOCK_DEFAULT_NP) return ENOTSUP;
    table<rw_state>::ref r(rwlocks(), l);
    auto &s = *r.value;
    std::unique_lock<fb::mutex> lock(s.mutex);
    auto available = [&] { return !s.writer && (!write || s.readers == 0); };
    if (!available()) {
        if (attempt) return EBUSY;
        if (ts) {
            deadline limit;
            if (int err = convert_time(clock, ts, limit)) return err;
            if (!s.cv.wait_until(lock, limit, available)) return ETIMEDOUT;
        } else s.cv.wait(lock, available);
    }
    if (write) s.writer = fb::context::active(); else ++s.readers;
    r.keep();
    return 0;
}
int rw_release(pthread_rwlock_t *l) {
    table<rw_state>::ref r(rwlocks(), l);
    auto &s = *r.value;
    {
        std::lock_guard<fb::mutex> lock(s.mutex);
        if (s.writer == fb::context::active()) s.writer = nullptr;
        else if (s.readers) --s.readers;
        else return EPERM;
        if (!s.readers) s.cv.notify_all();
    }
    rwlocks().release(l);
    return 0;
}

struct barrier_state { std::unique_ptr<fb::barrier> impl; };
table<barrier_state> &barriers() { static auto *t = new table<barrier_state>; return *t; }

int barrier_init(pthread_barrier_t *b, const pthread_barrierattr_t *attr, unsigned n) {
    if (!n) return EINVAL;
    int shared = PTHREAD_PROCESS_PRIVATE;
    if (attr) pthread_barrierattr_getpshared(attr, &shared);
    if (shared != PTHREAD_PROCESS_PRIVATE) return ENOTSUP;
    table<barrier_state>::ref r(barriers(), b);
    if (r.value->impl) return EBUSY;
    r.value->impl.reset(new fb::barrier(n));
    r.keep();
    return 0;
}
int barrier_wait(pthread_barrier_t *b) {
    table<barrier_state>::ref r(barriers(), b);
    if (!r.value->impl) return ENOTSUP;
    return r.value->impl->wait() ? PTHREAD_BARRIER_SERIAL_THREAD : 0;
}
int barrier_destroy(pthread_barrier_t *b) {
    table<barrier_state>::ref r(barriers(), b);
    if (!r.value->impl) return ENOTSUP;
    barriers().release(b);
    return 0;
}
} // namespace

// Internal calls in the privately linked Fiber runtime bind to the native
// mutex functions via GNU ld --wrap. These exports serve the application.
#define SYNC(name, params, args, body) \
extern "C" int name params { \
    shim::runtime_tls runtime; \
    if (!shim::managed) { static auto real = shim::next<decltype(&name)>(#name); return real args; } \
    return shim::checked([&]() -> int { return body; }); \
}

SYNC(pthread_mutex_lock, (pthread_mutex_t *m) noexcept, (m), acquire(m,false,0,nullptr))
SYNC(pthread_mutex_trylock, (pthread_mutex_t *m) noexcept, (m), acquire(m,true,0,nullptr))
SYNC(pthread_mutex_unlock, (pthread_mutex_t *m) noexcept, (m), release(m))
SYNC(pthread_mutex_timedlock, (pthread_mutex_t *m,const timespec *t) noexcept, (m,t), acquire(m,false,CLOCK_REALTIME,t))
SYNC(pthread_mutex_clocklock, (pthread_mutex_t *m,clockid_t k,const timespec *t) noexcept, (m,k,t), acquire(m,false,k,t))
SYNC(pthread_cond_wait, (pthread_cond_t *c,pthread_mutex_t *m), (c,m), wait(c,m,0,nullptr))
SYNC(pthread_cond_timedwait, (pthread_cond_t *c,pthread_mutex_t *m,const timespec *t), (c,m,t),
     wait(c,m,(c->__data.__wrefs & 2u) ? CLOCK_MONOTONIC : CLOCK_REALTIME,t))
SYNC(pthread_cond_clockwait, (pthread_cond_t *c,pthread_mutex_t *m,clockid_t k,const timespec *t), (c,m,k,t), wait(c,m,k,t))
SYNC(pthread_cond_signal, (pthread_cond_t *c) noexcept, (c), notify(c,false))
SYNC(pthread_cond_broadcast, (pthread_cond_t *c) noexcept, (c), notify(c,true))

SYNC(pthread_rwlock_rdlock,(pthread_rwlock_t *l) noexcept,(l),rw_acquire(l,false,false,0,nullptr))
SYNC(pthread_rwlock_wrlock,(pthread_rwlock_t *l) noexcept,(l),rw_acquire(l,true,false,0,nullptr))
SYNC(pthread_rwlock_tryrdlock,(pthread_rwlock_t *l) noexcept,(l),rw_acquire(l,false,true,0,nullptr))
SYNC(pthread_rwlock_trywrlock,(pthread_rwlock_t *l) noexcept,(l),rw_acquire(l,true,true,0,nullptr))
SYNC(pthread_rwlock_timedrdlock,(pthread_rwlock_t *l,const timespec *t) noexcept,(l,t),rw_acquire(l,false,false,CLOCK_REALTIME,t))
SYNC(pthread_rwlock_timedwrlock,(pthread_rwlock_t *l,const timespec *t) noexcept,(l,t),rw_acquire(l,true,false,CLOCK_REALTIME,t))
SYNC(pthread_rwlock_clockrdlock,(pthread_rwlock_t *l,clockid_t k,const timespec *t) noexcept,(l,k,t),rw_acquire(l,false,false,k,t))
SYNC(pthread_rwlock_clockwrlock,(pthread_rwlock_t *l,clockid_t k,const timespec *t) noexcept,(l,k,t),rw_acquire(l,true,false,k,t))
SYNC(pthread_rwlock_unlock,(pthread_rwlock_t *l) noexcept,(l),rw_release(l))
SYNC(pthread_barrier_init,(pthread_barrier_t *b,const pthread_barrierattr_t *a,unsigned n) noexcept,(b,a,n),barrier_init(b,a,n))
SYNC(pthread_barrier_wait,(pthread_barrier_t *b) noexcept,(b),barrier_wait(b))
SYNC(pthread_barrier_destroy,(pthread_barrier_t *b) noexcept,(b),barrier_destroy(b))

// glibc uses bit 1 for the completed state in pthread_once_t. Keeping that
// representation lets completed controls be reused across main's entry/exit.
extern "C" int pthread_once(pthread_once_t *control, void (*init)()) {
    shim::runtime_tls runtime;
    if (!shim::managed) {
        static auto real = shim::next<decltype(&pthread_once)>("pthread_once");
        return real(control, init);
    }
    if (__atomic_load_n(control, __ATOMIC_ACQUIRE) == 2) return 0;
    static auto *controls = new shim::table<shim::fb::mutex>;
    shim::table<shim::fb::mutex>::ref r(*controls, control);
    std::lock_guard<shim::fb::mutex> lock(*r.value);
    if (__atomic_load_n(control, __ATOMIC_RELAXED) != 2) {
        {
            shim::application_tls application(runtime.donor());
            init();
        }
        __atomic_store_n(control, 2, __ATOMIC_RELEASE);
    }
    return 0;
}

extern "C" int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) noexcept {
    shim::runtime_tls runtime;
    static auto real = shim::next<decltype(&pthread_mutex_init)>("pthread_mutex_init");
    if (shim::managed && a) {
        int shared, robust, protocol;
        pthread_mutexattr_getpshared(a, &shared);
        pthread_mutexattr_getrobust(a, &robust);
        pthread_mutexattr_getprotocol(a, &protocol);
        if (shared != PTHREAD_PROCESS_PRIVATE || robust != PTHREAD_MUTEX_STALLED ||
            protocol != PTHREAD_PRIO_NONE) return ENOTSUP;
    }
    return real(m, a);
}
extern "C" int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a) noexcept {
    shim::runtime_tls runtime;
    static auto real = shim::next<decltype(&pthread_cond_init)>("pthread_cond_init");
    if (shim::managed && a) {
        int shared;
        pthread_condattr_getpshared(a, &shared);
        if (shared != PTHREAD_PROCESS_PRIVATE) return ENOTSUP;
    }
    return real(c, a);
}
extern "C" int pthread_rwlock_init(pthread_rwlock_t *l, const pthread_rwlockattr_t *a) noexcept {
    shim::runtime_tls runtime;
    static auto real = shim::next<decltype(&pthread_rwlock_init)>("pthread_rwlock_init");
    if (shim::managed && a) {
        int shared, kind;
        pthread_rwlockattr_getpshared(a, &shared);
        pthread_rwlockattr_getkind_np(a, &kind);
        if (shared != PTHREAD_PROCESS_PRIVATE || kind != PTHREAD_RWLOCK_DEFAULT_NP) return ENOTSUP;
    }
    return real(l, a);
}

extern "C" int pthread_mutex_destroy(pthread_mutex_t *m) noexcept {
    shim::runtime_tls runtime;
    static auto real = shim::next<decltype(&pthread_mutex_destroy)>("pthread_mutex_destroy");
    if (shim::managed && supported(m)) {
        if (m->__data.__kind == PTHREAD_MUTEX_RECURSIVE) {
            if (recursive_mutexes().busy(m)) return EBUSY;
        } else if (__atomic_load_n(&mutex_owner(m), __ATOMIC_RELAXED)) {
            return EBUSY;
        }
    }
    return real(m);
}
extern "C" int pthread_cond_destroy(pthread_cond_t *c) noexcept {
    shim::runtime_tls runtime;
    static auto real = shim::next<decltype(&pthread_cond_destroy)>("pthread_cond_destroy");
    if (shim::managed && conds().busy(c)) return EBUSY;
    return real(c);
}
extern "C" int pthread_rwlock_destroy(pthread_rwlock_t *l) noexcept {
    shim::runtime_tls runtime;
    static auto real = shim::next<decltype(&pthread_rwlock_destroy)>("pthread_rwlock_destroy");
    if (shim::managed && rwlocks().busy(l)) return EBUSY;
    return real(l);
}
