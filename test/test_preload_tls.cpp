// Distributed under the Boost Software License, Version 1.0.
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <sys/syscall.h>
#include <vector>

namespace {
#define REQUIRE(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::abort(); } } while (false)
std::atomic<unsigned> destroyed{0};
struct payload {
    unsigned value = 0;
    ~payload() { if (value) ++destroyed; }
};
thread_local payload local;

[[gnu::noinline]] payload *current_payload() {
    // Force independent TLS lookups across context switches.
    asm volatile("" ::: "memory");
    return &local;
}
}

int main() {
    const unsigned count = 12;
    std::mutex mutex;
    std::condition_variable gate;
    unsigned arrived = 0;
    std::vector<std::thread> threads;
    std::vector<std::uintptr_t> addresses(count);
    std::atomic<unsigned> migrations{0};
    for (unsigned index = 0; index < count; ++index) {
        threads.emplace_back([&, index] {
            auto *address = current_payload();
            long previous_tid = syscall(SYS_gettid);
            REQUIRE(address->value == 0);
            address->value = index + 1;
            {
                std::unique_lock<std::mutex> lock(mutex);
                addresses[index] = reinterpret_cast<std::uintptr_t>(address);
                if (++arrived == count) gate.notify_all();
                else gate.wait(lock, [&] { return arrived == count; });
            }
            for (int repeat = 0; repeat < 32; ++repeat) {
                std::this_thread::yield();
                char byte;
                REQUIRE(::read(-1, &byte, 1) == -1);
                REQUIRE(errno == EBADF);
                auto *resumed = current_payload();
                REQUIRE(resumed == address);
                REQUIRE(resumed->value == index + 1);
                long tid = syscall(SYS_gettid);
                if (tid != previous_tid) ++migrations;
                previous_tid = tid;
            }
        });
    }
    for (auto &thread : threads) thread.join();
    for (unsigned i = 0; i < count; ++i)
        for (unsigned j = 0; j < i; ++j)
            REQUIRE(addresses[i] != addresses[j]);
    REQUIRE(destroyed.load() == count);
    std::printf("TLS destructors: %u, observed worker migrations: %u\n", destroyed.load(), migrations.load());
}
