// Distributed under the Boost Software License, Version 1.0.
// Ordinary Linux C++ application. Build without Boost or the preload library.
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <sys/syscall.h>
#include <unistd.h>

int main() {
    constexpr unsigned count = 32;
    std::mutex mutex;
    std::condition_variable ready, go;
    unsigned arrived = 0, finished = 0;
    bool released = false;
    std::set<long> tids;
    std::vector<std::thread::id> identities(count);
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < count; ++i) {
        threads.emplace_back([&, i] {
            std::unique_lock<std::mutex> lock(mutex);
            identities[i] = std::this_thread::get_id();
            tids.insert(syscall(SYS_gettid));
            ++arrived;
            ready.notify_one();
            go.wait(lock, [&] { return released; });
            ++finished;
        });
    }

    bool ok;
    {
        std::unique_lock<std::mutex> lock(mutex);
        ok = ready.wait_for(lock, std::chrono::seconds(10), [&] { return arrived == count; });
        std::ifstream status("/proc/self/status");
        std::string line;
        while (std::getline(status, line))
            if (line.compare(0, 8, "Threads:") == 0) std::cout << line << '\n';
        std::cout << "At gate: " << arrived << ", distinct kernel TIDs seen: " << tids.size() << '\n';
        for (unsigned i = 0; i < count; ++i)
            ok = ok && identities[i] == threads[i].get_id();
        released = true;
    }
    go.notify_all();
    for (auto &t : threads) t.join();
    std::cout << "Joined: " << finished << '\n';
    return !(ok && finished == count);
}
