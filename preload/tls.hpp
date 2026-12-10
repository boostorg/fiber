// Distributed under the Boost Software License, Version 1.0.
#pragma once
#include <pthread.h>
#include <atomic>

namespace shim {
extern std::atomic<bool> donor_tls;
void initialize_donor_tls() noexcept;
int *errno_in_current_tls() noexcept;

class tls_donor;

class application_tls {
    friend class runtime_tls;
    tls_donor *donor_;
    unsigned long worker_ = 0;
    application_tls *previous_ = nullptr;
public:
    explicit application_tls(tls_donor *donor) noexcept;
    ~application_tls();
    application_tls(application_tls const&) = delete;
};

class runtime_tls {
    application_tls *scope_ = nullptr;
public:
    runtime_tls() noexcept;
    ~runtime_tls();
    runtime_tls(runtime_tls const&) = delete;
    tls_donor *donor() const noexcept;
};

class tls_donor {
    friend class application_tls;
    application_tls **slot_ = nullptr;
    pthread_t thread_{};
    std::atomic<unsigned long> base_{0};
    std::atomic<int> stop_{0};
    static void *park(void *);
public:
    unsigned long base() const noexcept { return base_.load(); }
    int start();
    ~tls_donor();
};
}
