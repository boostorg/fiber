// Distributed under the Boost Software License, Version 1.0.
#pragma once
#include "tls.hpp"
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/condition_variable.hpp>
#include <dlfcn.h>
#include <pthread.h>
#include <cerrno>
#include <cstdlib>
#include <map>
#include <new>
#include <system_error>

namespace shim {
namespace fb = boost::fibers;
using guard_mutex = fb::detail::spinlock;
using guard = std::lock_guard<guard_mutex>;
#if !defined(__GLIBC__) || !__GLIBC_PREREQ(2, 34)
#error "The pthread preload requires glibc 2.34 or newer"
#endif
extern thread_local bool managed;
void mark_exiting() noexcept;
bool virtual_id(pthread_t id);
pthread_t current_id();
int create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int join(pthread_t, void **);
int detach(pthread_t);
[[noreturn]] void exit_task(void *);
int key_create(pthread_key_t *, void (*)(void *));
int key_delete(pthread_key_t);
int set_specific(pthread_key_t, const void *);
void *get_specific(pthread_key_t);
int run_main(int (*)(int, char **, char **), int, char **, char **);

template<class Fn> Fn next(const char *name) {
    auto p = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, name));
    if (!p) std::abort();
    return p;
}

template<class Fn> int checked(Fn fn) noexcept {
    try { return fn(); }
    catch (std::bad_alloc const&) { return ENOMEM; }
    catch (std::system_error const& e) { return e.code().value(); }
}

// Entries live only while a call, waiter, or lock owner holds a reference.
// This also handles std::mutex, whose destructor can omit pthread_mutex_destroy.
template<class T> class table {
    struct entry { T value; size_t refs = 0; };
    guard_mutex mutex_;
    std::map<const void *, entry> entries_;
public:
    class ref {
        table &table_;
        const void *key_;
        bool owned_ = true;
    public:
        T *value = nullptr;
        ref(table &t, const void *key, bool create = true) : table_(t), key_(key) {
            guard lock(t.mutex_);
            if (create) {
                auto &e = t.entries_[key];
                ++e.refs;
                value = &e.value;
            } else {
                auto it = t.entries_.find(key);
                if (it != t.entries_.end()) {
                    ++it->second.refs;
                    value = &it->second.value;
                }
            }
        }
        ref(ref const&) = delete;
        ~ref() { if (owned_ && value) table_.release(key_); }
        void keep() { owned_ = false; }
    };
    void release(const void *key) {
        guard lock(mutex_);
        auto it = entries_.find(key);
        if (!--it->second.refs) entries_.erase(it);
    }
    bool busy(const void *key) {
        guard lock(mutex_);
        return entries_.count(key) != 0;
    }
};
}
