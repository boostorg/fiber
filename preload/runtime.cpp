// Distributed under the Boost Software License, Version 1.0.
#include "internal.hpp"
#include <boost/fiber/algo/work_stealing_uring.hpp>
#include <boost/fiber/fss.hpp>
#include <boost/fiber/future.hpp>
#include <boost/fiber/operations.hpp>
#include <boost/fiber/protected_fixedsize_stack.hpp>
#include <limits>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>
#include <unistd.h>

namespace shim {
thread_local bool managed = false;
namespace {
struct key_info {
    void (*destructor)(void *);
};
struct key_value {
    std::shared_ptr<key_info> key;
    void *value;
};
struct task {
    pthread_t id;
    fb::promise<void *> result;
    std::unique_ptr<tls_donor> donor;
    std::map<pthread_key_t, key_value> values;
    explicit task(pthread_t n) : id(n) {}
};
struct task_exit { void *value; };
struct pool {
    unsigned size;
    bool eager_completion;
    bool batch_submission;
    size_t stack_size;
    std::vector<pthread_t> workers;
    std::atomic<unsigned> ready{0};
    std::atomic<int> error{0};
    fb::mutex stop_mutex;
    fb::condition_variable stop_cv;
    bool stop = false;
    guard_mutex handles_mutex;
    std::map<pthread_t, std::shared_ptr<task>> handles;
    guard_mutex keys_mutex;
    std::map<pthread_key_t, std::shared_ptr<key_info>> keys;
    pthread_t next_id = 1;
    fb::fiber_specific_ptr<task> current{nullptr};
};
pool *rt;
std::atomic<bool> exiting{false};

void *worker(void *) {
    try {
        fb::use_scheduling_algorithm<fb::algo::work_stealing_uring>(rt->size, true, rt->eager_completion, rt->batch_submission);
        managed = true;
    } catch (std::system_error const& e) { rt->error = e.code().value(); }
      catch (std::bad_alloc const&) { rt->error = ENOMEM; }
    ++rt->ready;
    if (managed) {
        std::unique_lock<fb::mutex> lock(rt->stop_mutex);
        rt->stop_cv.wait(lock, [] { return rt->stop; });
        managed = false;
    }
    return nullptr;
}

void stop_workers() {
    {
        std::lock_guard<fb::mutex> lock(rt->stop_mutex);
        rt->stop = true;
    }
    rt->stop_cv.notify_all();
    auto native_join = next<decltype(&pthread_join)>("pthread_join");
    for (auto id : rt->workers) native_join(id, nullptr);
}
}

extern "C" bool boost_fiber_preload_exiting() noexcept { return exiting.load(); }
void mark_exiting() noexcept { exiting = true; }

int run_main(int (*main_fn)(int, char **, char **), int argc, char **argv, char **env) {
    unsigned count = 4;
    if (auto setting = std::getenv("FIBER_WORKERS")) {
        char *end;
        long n = std::strtol(setting, &end, 10);
        if (!*setting || *end || n < 1 || n > 256) {
            std::fprintf(stderr, "fiber preload: FIBER_WORKERS must be 1..256\n");
            return 1;
        }
        count = static_cast<unsigned>(n);
    }
    const char *tls_mode = std::getenv("FIBER_DONOR_TLS");
    donor_tls = tls_mode && std::strcmp(tls_mode, "1") == 0;
    if (donor_tls) initialize_donor_tls();
    // Process lifetime: a detached task may still be running when main returns.
    try {
        rt = new pool;
        rt->size = count;
        const char *eager = std::getenv("FIBER_URING_EAGER_COMPLETION");
        rt->eager_completion = eager && std::strcmp(eager, "1") == 0;
        const char *batch = std::getenv("FIBER_URING_BATCH_SUBMISSION");
        rt->batch_submission = batch && std::strcmp(batch, "1") == 0;
        pthread_attr_t defaults;
        if (int err = pthread_getattr_default_np(&defaults))
            throw std::system_error(err, std::generic_category());
        pthread_attr_getstacksize(&defaults, &rt->stack_size);
        pthread_attr_destroy(&defaults);
        rt->workers.reserve(count - 1);
        fb::use_scheduling_algorithm<fb::algo::work_stealing_uring>(count, true, rt->eager_completion, rt->batch_submission);
        auto native_create = next<decltype(&pthread_create)>("pthread_create");
        for (unsigned i = 1; i < count; ++i) {
            pthread_t id;
            int err = native_create(&id, nullptr, worker, nullptr);
            if (err) { rt->error = err; break; }
            rt->workers.push_back(id);
        }
        while (rt->ready.load() != rt->workers.size()) ::usleep(100);
        if (int err = rt->error.load()) {
            stop_workers();
            throw std::system_error(err, std::generic_category());
        }
    } catch (std::exception const& e) {
        std::fprintf(stderr, "fiber preload: pool startup: %s\n", e.what());
        return 1;
    }
    managed = true;
    int result = main_fn(argc, argv, env);
    // Global destructors and atexit callbacks can still wait for virtual
    // threads. Keep the pool and interposition active until process exit.
    mark_exiting();
    return result;
}

bool virtual_id(pthread_t id) { return (id & 1u) != 0; }
pthread_t current_id() {
    if (managed) {
        if (auto t = rt->current.get()) return t->id;
    }
    static auto real = next<decltype(&pthread_self)>("pthread_self");
    return real();
}

int key_create(pthread_key_t *out, void (*destructor)(void *)) {
    static auto real = next<decltype(&pthread_key_create)>("pthread_key_create");
    auto key = std::make_shared<key_info>(key_info{destructor});
    int rc = real(out, destructor);
    if (rc) return rc;
    try {
        guard lock(rt->keys_mutex);
        rt->keys.emplace(*out, key);
    } catch (...) {
        next<decltype(&pthread_key_delete)>("pthread_key_delete")(*out);
        throw;
    }
    return 0;
}
int key_delete(pthread_key_t id) {
    guard lock(rt->keys_mutex);
    rt->keys.erase(id);
    return next<decltype(&pthread_key_delete)>("pthread_key_delete")(id);
}

std::shared_ptr<key_info> find_key(pthread_key_t id) {
    guard lock(rt->keys_mutex);
    auto it = rt->keys.find(id);
    return it == rt->keys.end() ? nullptr : it->second;
}
int set_specific(pthread_key_t id, const void *value) {
    auto t = rt->current.get();
    if (t) {
        if (auto key = find_key(id)) {
            if (value) t->values[id] = {key, const_cast<void *>(value)};
            else t->values.erase(id);
            return 0;
        }
    }
    static auto real = next<decltype(&pthread_setspecific)>("pthread_setspecific");
    return real(id, value);
}
void *get_specific(pthread_key_t id) {
    auto t = rt->current.get();
    if (t) {
        if (auto key = find_key(id)) {
            auto it = t->values.find(id);
            return it != t->values.end() && it->second.key == key ? it->second.value : nullptr;
        }
    }
    static auto real = next<decltype(&pthread_getspecific)>("pthread_getspecific");
    return real(id);
}
void cleanup_keys(task &t) {
    for (unsigned pass = 0; pass < PTHREAD_DESTRUCTOR_ITERATIONS && !t.values.empty(); ++pass) {
        // A destructor can inspect other keys, delete a key, or install a
        // new value. Clear only the key about to receive its callback.
        auto pending = t.values;
        for (auto &item : pending) {
            auto it = t.values.find(item.first);
            if (it == t.values.end() || it->second.key != item.second.key) continue;
            auto v = it->second;
            t.values.erase(it);
            if (v.key->destructor && find_key(item.first) == v.key) {
                application_tls application(t.donor.get());
                v.key->destructor(v.value);
            }
        }
    }
}

// glibc reports the base as (stack top - size). A zero top means
// pthread_attr_setstacksize was used without supplying application storage.
bool supported_attributes(const pthread_attr_t *attr, size_t &size) {
    void *base;
    size_t stack, guard_size;
    int inherit, policy, scope;
    sched_param sched{};
    cpu_set_t cpus, unrestricted;
    CPU_ZERO(&cpus);
    std::memset(&unrestricted, 0xff, sizeof(unrestricted));
    pthread_attr_getstack(attr, &base, &stack);
    pthread_attr_getstacksize(attr, &size);
    pthread_attr_getguardsize(attr, &guard_size);
    pthread_attr_getinheritsched(attr, &inherit);
    pthread_attr_getschedpolicy(attr, &policy);
    pthread_attr_getschedparam(attr, &sched);
    pthread_attr_getscope(attr, &scope);
    sigset_t mask{};
    auto page = fb::protected_fixedsize_stack::traits_type::page_size();
    return reinterpret_cast<uintptr_t>(base) + stack == 0 &&
           size <= (std::numeric_limits<size_t>::max)() - 2 * page &&
           guard_size == page && inherit == PTHREAD_INHERIT_SCHED &&
           policy == SCHED_OTHER && !sched.sched_priority && scope == PTHREAD_SCOPE_SYSTEM &&
           !pthread_attr_getaffinity_np(attr, sizeof(cpus), &cpus) &&
           CPU_EQUAL(&cpus, &unrestricted) &&
           pthread_attr_getsigmask_np(attr, &mask) == PTHREAD_ATTR_NO_SIGMASK_NP;
}

int create(pthread_t *out, const pthread_attr_t *attr, void *(*start)(void *), void *arg) {
    int mode = PTHREAD_CREATE_JOINABLE;
    size_t size = rt->stack_size;
    if (attr) {
        pthread_attr_getdetachstate(attr, &mode);
        if (!supported_attributes(attr, size)) return ENOTSUP;
    }
    std::shared_ptr<task> t;
    {
        guard lock(rt->handles_mutex);
        t = std::make_shared<task>(rt->next_id);
        rt->next_id += 2;
        if (mode == PTHREAD_CREATE_JOINABLE) rt->handles.emplace(t->id, t);
    }
    try {
        if (donor_tls) {
            t->donor.reset(new tls_donor);
            if (int err = t->donor->start()) throw std::system_error(err, std::generic_category());
        }
        fb::fiber(std::allocator_arg, fb::protected_fixedsize_stack(size), [t, start, arg] {
            rt->current.reset(t.get());
            void *result;
            {
                application_tls application(t->donor.get());
                try { result = start(arg); }
                catch (task_exit const& e) { result = e.value; }
            }
            cleanup_keys(*t);
            t->donor.reset();
            rt->current.release();
            t->result.set_value(result);
        }).detach();
    } catch (...) {
        guard lock(rt->handles_mutex);
        rt->handles.erase(t->id);
        throw;
    }
    *out = t->id;
    return 0;
}

int join(pthread_t id, void **out) {
    if (current_id() == id) return EDEADLK;
    std::shared_ptr<task> t;
    {
        guard lock(rt->handles_mutex);
        auto it = rt->handles.find(id);
        if (it == rt->handles.end()) return ESRCH;
        t = it->second;
        rt->handles.erase(it);
    }
    void *result = t->result.get_future().get();
    if (out) *out = result;
    return 0;
}

int detach(pthread_t id) {
    guard lock(rt->handles_mutex);
    return rt->handles.erase(id) ? 0 : ESRCH;
}
void exit_task(void *value) { throw task_exit{value}; }
}
