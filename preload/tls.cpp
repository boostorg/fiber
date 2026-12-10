// Distributed under the Boost Software License, Version 1.0.
#include "internal.hpp"
#include <asm/prctl.h>
#include <asm/hwcap2.h>
#include <sys/auxv.h>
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
// The donor publishes the address of its slot before parking. The worker
// updates that slot before activating the donor's thread pointer. Native
// worker TLS always has a null slot, including during nested runtime calls.
thread_local application_tls *application_scope __attribute__((tls_model("initial-exec"))) = nullptr;
bool fast_fs = false;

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
    if (fast_fs) {
        asm volatile("rdfsbase %0" : "=r"(base) :: "memory");
    } else {
        arch_fs(ARCH_GET_FS, reinterpret_cast<unsigned long>(&base));
    }
    return base;
}

void set_fs_base(unsigned long base) noexcept {
    if (fast_fs) {
        asm volatile("wrfsbase %0" :: "r"(base) : "memory");
    } else {
        arch_fs(ARCH_SET_FS, base);
    }
}
}

void initialize_donor_tls() noexcept {
    fast_fs = (getauxval(AT_HWCAP2) & HWCAP2_FSGSBASE) != 0;
}

application_tls::application_tls(tls_donor *donor) noexcept : donor_(donor) {
    if (!donor_) return;
    worker_ = fs_base();
    previous_ = *donor_->slot_;
    *donor_->slot_ = this;
    set_fs_base(donor_->base());
}

application_tls::~application_tls() {
    if (!donor_) return;
    set_fs_base(worker_);
    *donor_->slot_ = previous_;
}

runtime_tls::runtime_tls() noexcept : scope_(application_scope) {
    if (scope_) set_fs_base(scope_->worker_);
}

runtime_tls::~runtime_tls() {
    if (!scope_) return;
    scope_->worker_ = fs_base(); // the fiber can resume on a different worker
    set_fs_base(scope_->donor_->base());
}

tls_donor *runtime_tls::donor() const noexcept {
    return scope_ ? scope_->donor_ : nullptr;
}

void *tls_donor::park(void *arg) {
    auto &donor = *static_cast<tls_donor *>(arg);
    donor.slot_ = &application_scope;
    donor.base_.store(fs_base());
    while (!donor.stop_.load())
        futex(donor.stop_, FUTEX_WAIT_PRIVATE, 0);
    return nullptr;
}

int tls_donor::start() {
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
