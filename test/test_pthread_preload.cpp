// Distributed under the Boost Software License, Version 1.0.
#include <pthread.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>

namespace {
void require(bool ok, const char *expression, int line) {
    if (!ok) {
        std::fprintf(stderr, "line %d: %s\n", line, expression);
        std::abort();
    }
}
#define REQUIRE(expr) require((expr), #expr, __LINE__)

constexpr unsigned count = 24;
pthread_barrier_t gate;
pthread_key_t key;
pthread_once_t once = PTHREAD_ONCE_INIT;
pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
pthread_mutex_t recursive;
pthread_spinlock_t spin;
int once_calls = 0, writes = 0, spin_writes = 0;
std::atomic<int> cleaned{0};

void init_once() {
    sched_yield();
    ++once_calls;
}
void cleanup(void *) { ++cleaned; }

void *run(void *arg) {
    REQUIRE(pthread_setspecific(key, arg) == 0);
    REQUIRE(pthread_once(&once, init_once) == 0);
    int rc = pthread_barrier_wait(&gate);
    REQUIRE(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    REQUIRE(pthread_mutex_lock(&recursive) == 0);
    REQUIRE(pthread_mutex_trylock(&recursive) == 0);
    REQUIRE(pthread_mutex_unlock(&recursive) == 0);
    REQUIRE(pthread_mutex_unlock(&recursive) == 0);
    REQUIRE(pthread_rwlock_wrlock(&rw) == 0);
    ++writes;
    REQUIRE(pthread_rwlock_unlock(&rw) == 0);
    REQUIRE(pthread_rwlock_rdlock(&rw) == 0);
    REQUIRE(writes > 0);
    REQUIRE(pthread_rwlock_unlock(&rw) == 0);
    REQUIRE(pthread_spin_lock(&spin) == 0);
    ++spin_writes;
    sched_yield();
    REQUIRE(pthread_spin_unlock(&spin) == 0);
    REQUIRE(pthread_getspecific(key) == arg);
    pthread_exit(arg);
}

void *nested(void *p) {
    pthread_t child;
    REQUIRE(pthread_create(&child, nullptr, [](void *v) { return v; }, p) == 0);
    void *result;
    REQUIRE(pthread_join(child, &result) == 0);
    return result;
}

void detached_at_exit() {
    // All objects accessed by the detached waiter outlive main's stack.
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    static bool waiting = false;
    pthread_attr_t attr;
    REQUIRE(pthread_attr_init(&attr) == 0);
    REQUIRE(pthread_attr_setstacksize(&attr, 1024 * 1024) == 0);
    REQUIRE(pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0);
    pthread_t thread;
    REQUIRE(pthread_mutex_lock(&mutex) == 0);
    REQUIRE(pthread_create(&thread, &attr, [](void *) -> void * {
        REQUIRE(pthread_mutex_lock(&mutex) == 0);
        waiting = true;
        REQUIRE(pthread_cond_signal(&cv) == 0);
        for (;;) REQUIRE(pthread_cond_wait(&cv, &mutex) == 0);
    }, nullptr) == 0);
    REQUIRE(pthread_attr_destroy(&attr) == 0);
    while (!waiting) REQUIRE(pthread_cond_wait(&cv, &mutex) == 0);
    REQUIRE(pthread_mutex_unlock(&mutex) == 0);
}

void join_at_exit() {
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    static pthread_t thread;
    static bool waiting = false, stop = false;

    REQUIRE(pthread_mutex_lock(&mutex) == 0);
    REQUIRE(pthread_create(&thread, nullptr, [](void *) -> void * {
        REQUIRE(pthread_mutex_lock(&mutex) == 0);
        waiting = true;
        REQUIRE(pthread_cond_signal(&cv) == 0);
        while (!stop) REQUIRE(pthread_cond_wait(&cv, &mutex) == 0);
        REQUIRE(pthread_mutex_unlock(&mutex) == 0);
        return nullptr;
    }, nullptr) == 0);
    while (!waiting) REQUIRE(pthread_cond_wait(&cv, &mutex) == 0);
    REQUIRE(pthread_mutex_unlock(&mutex) == 0);

    REQUIRE(std::atexit([] {
        REQUIRE(pthread_mutex_lock(&mutex) == 0);
        stop = true;
        REQUIRE(pthread_cond_signal(&cv) == 0);
        REQUIRE(pthread_mutex_unlock(&mutex) == 0);
        REQUIRE(pthread_join(thread, nullptr) == 0);
    }) == 0);
}

void timed_mutex_handoff() {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_t timeout, successor;
    REQUIRE(pthread_mutex_lock(&mutex) == 0);
    REQUIRE(pthread_create(&successor, nullptr, [](void *arg) -> void * {
        auto *m = static_cast<pthread_mutex_t *>(arg);
        REQUIRE(pthread_mutex_lock(m) == 0);
        REQUIRE(pthread_mutex_unlock(m) == 0);
        return nullptr;
    }, &mutex) == 0);
    REQUIRE(pthread_create(&timeout, nullptr, [](void *arg) -> void * {
        auto *m = static_cast<pthread_mutex_t *>(arg);
        timespec limit;
        REQUIRE(clock_gettime(CLOCK_REALTIME, &limit) == 0);
        limit.tv_nsec += 2000000;
        if (limit.tv_nsec >= 1000000000) {
            limit.tv_nsec -= 1000000000;
            ++limit.tv_sec;
        }
        REQUIRE(pthread_mutex_timedlock(m, &limit) == ETIMEDOUT);
        return nullptr;
    }, &mutex) == 0);
    REQUIRE(pthread_join(timeout, nullptr) == 0);
    REQUIRE(pthread_mutex_unlock(&mutex) == 0);
    REQUIRE(pthread_join(successor, nullptr) == 0);
    REQUIRE(pthread_mutex_destroy(&mutex) == 0);
    REQUIRE(pthread_mutex_init(&mutex, nullptr) == 0);
    REQUIRE(pthread_mutex_trylock(&mutex) == 0);
    REQUIRE(pthread_mutex_unlock(&mutex) == 0);
    REQUIRE(pthread_mutex_destroy(&mutex) == 0);
}

int thread_count() {
    DIR *dir = opendir("/proc/self/task");
    REQUIRE(dir != nullptr);
    int n = 0;
    while (auto entry = readdir(dir)) if (entry->d_name[0] != '.') ++n;
    closedir(dir);
    return n;
}
}

int main(int argc, char **argv) {
    REQUIRE(argc == 2);
    if (!std::strcmp(argv[1], "detach")) {
        detached_at_exit();
        return 0;
    }
    if (!std::strcmp(argv[1], "atexit")) {
        join_at_exit();
        return 0;
    }
    pthread_t parent;
    REQUIRE(pthread_create(&parent, nullptr, nested, &parent) == 0);
    void *result = nullptr;
    REQUIRE(pthread_join(parent, &result) == 0 && result == &parent);
    REQUIRE(pthread_key_create(&key, cleanup) == 0);
    REQUIRE(pthread_barrier_init(&gate, nullptr, count + 1) == 0);
    REQUIRE(pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE) == 0);
    pthread_mutexattr_t attr;
    REQUIRE(pthread_mutexattr_init(&attr) == 0);
    REQUIRE(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE) == 0);
    REQUIRE(pthread_mutex_init(&recursive, &attr) == 0);
    REQUIRE(pthread_mutexattr_destroy(&attr) == 0);
    pthread_t threads[count];
    for (unsigned i = 0; i < count; ++i)
        REQUIRE(pthread_create(&threads[i], nullptr, run, &threads[i]) == 0);
    REQUIRE(thread_count() == std::atoi(argv[1]));
    int rc = pthread_barrier_wait(&gate);
    REQUIRE(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    for (unsigned i = 0; i < count; ++i) {
        void *value = nullptr;
        REQUIRE(pthread_join(threads[i], &value) == 0);
        REQUIRE(value == &threads[i]);
    }
    REQUIRE(once_calls == 1 && writes == count && spin_writes == count && cleaned == count);
    REQUIRE(pthread_key_delete(key) == 0);
    REQUIRE(pthread_barrier_destroy(&gate) == 0);
    REQUIRE(pthread_mutex_destroy(&recursive) == 0);
    REQUIRE(pthread_rwlock_destroy(&rw) == 0);
    REQUIRE(pthread_spin_destroy(&spin) == 0);

    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    REQUIRE(pthread_mutex_lock(&mutex) == 0);
    REQUIRE(pthread_mutex_trylock(&mutex) == EBUSY);
    timespec deadline;
    REQUIRE(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    REQUIRE(pthread_cond_timedwait(&cv, &mutex, &deadline) == ETIMEDOUT);
    REQUIRE(pthread_mutex_unlock(&mutex) == 0);
    REQUIRE(pthread_mutex_destroy(&mutex) == 0);
    REQUIRE(pthread_cond_destroy(&cv) == 0);
    timed_mutex_handoff();
}
