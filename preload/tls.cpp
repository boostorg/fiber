// Distributed under the Boost Software License, Version 1.0.
#include "internal.hpp"
#include <asm/prctl.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace shim {
std::atomic<bool> donor_tls{false};

// Keep the post-switch lookup separate from the caller's errno expression.
// libc declares __errno_location const, so the compiler can otherwise reuse
// the pointer obtained before the switch.
__attribute__((noinline)) int *errno_in_current_tls() noexcept { return &errno; }
namespace {
std::atomic_flag registry_lock = ATOMIC_FLAG_INIT;
application_tls *scopes = nullptr;

struct registry_guard {
    registry_guard() {
        while (registry_lock.test_and_set(std::memory_order_acquire))
            asm volatile("pause");
    }
    ~registry_guard() { registry_lock.clear(std::memory_order_release); }
};

// This code must work with either thread pointer and must never consult errno.
void arch_fs(long operation, unsigned long value) noexcept {
    long result;
    asm volatile("syscall" : "=a"(result)
                 : "0"(SYS_arch_prctl), "D"(operation), "S"(value)
                 : "rcx", "r11", "memory");
    if (result) __builtin_trap();
}

// Neither the parked pthread nor a worker running its application TLS should
// write the donor's errno on a spurious futex wakeup.
void futex(std::atomic<int> &word, int operation, int value) noexcept {
    long number = SYS_futex;
    register long timeout asm("r10") = 0;
    asm volatile("syscall" : "+a"(number)
                 : "D"(&word), "S"(operation), "d"(value), "r"(timeout)
                 : "rcx", "r11", "memory");
}

unsigned long fs_base() noexcept {
    unsigned long base;
    arch_fs(ARCH_GET_FS, reinterpret_cast<unsigned long>(&base));
    return base;
}
}

application_tls::application_tls(unsigned long base) noexcept : application_(base) {
    if (!base) return;
    worker_ = fs_base();
    {
        registry_guard lock;
        next_ = scopes;
        scopes = this;
    }
    arch_fs(ARCH_SET_FS, application_);
}

application_tls::~application_tls() {
    if (!application_) return;
    arch_fs(ARCH_SET_FS, worker_);
    registry_guard lock;
    auto **entry = &scopes;
    while (*entry != this) entry = &(*entry)->next_;
    *entry = next_;
}

runtime_tls::runtime_tls() noexcept {
    if (!donor_tls) return;
    auto base = fs_base();
    {
        registry_guard lock;
        for (auto *entry = scopes; entry; entry = entry->next_) {
            if (entry->application_ == base) {
                scope_ = entry;
                break;
            }
        }
    }
    if (scope_) arch_fs(ARCH_SET_FS, scope_->worker_);
}

runtime_tls::~runtime_tls() {
    if (!scope_) return;
    scope_->worker_ = fs_base(); // the fiber can resume on a different worker
    arch_fs(ARCH_SET_FS, scope_->application_);
}

unsigned long runtime_tls::application_base() const noexcept {
    return scope_ ? scope_->application_ : 0;
}

void *tls_donor::park(void *arg) {
    auto &donor = *static_cast<tls_donor *>(arg);
    donor.base_.store(fs_base());
    while (!donor.stop_.load())
        futex(donor.stop_, FUTEX_WAIT_PRIVATE, 0);
    return nullptr;
}

int tls_donor::start() {
    if (!donor_tls) return 0;
    auto create = next<decltype(&pthread_create)>("pthread_create");
    int rc = create(&thread_, nullptr, park, this);
    if (rc) return rc;
    while (!base()) boost::this_fiber::yield();
    return 0;
}

tls_donor::~tls_donor() {
    if (!base()) return;
    stop_.store(1);
    futex(stop_, FUTEX_WAKE_PRIVATE, 1);
    auto join = next<decltype(&pthread_join)>("pthread_join");
    join(thread_, nullptr);
}
}
