// Distributed under the Boost Software License, Version 1.0.
#include <boost/fiber/algo/work_stealing_uring.hpp>
#include <boost/fiber/fiber.hpp>
#include <boost/fiber/operations.hpp>
#include <boost/fiber/uring.hpp>

#include <cstdio>
#include <exception>
#include <future>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace fibers = boost::fibers;
using scheduler = fibers::algo::work_stealing_uring;

int main() try {
    fibers::use_scheduling_algorithm<scheduler>(2);
    int pipefd[2];
    if (::pipe(pipefd) == -1) {
        std::perror("pipe");
        return 1;
    }

    std::cout << "Queuing writer on thread " << std::this_thread::get_id() << std::endl;
    fibers::fiber writer([&] {
        std::cout << "Writer running on thread " << std::this_thread::get_id() << std::endl;
        if (fibers::uring::write(pipefd[1], "X", 1) == -1)
            std::perror("uring::write");
        ::close(pipefd[1]);  // The reader also wakes on EOF if the write fails.
    });

    bool received = false;
    try {
        auto worker = std::async(std::launch::async, [&] {
            fibers::use_scheduling_algorithm<scheduler>(2);
            std::cout << "Reader waiting on thread " << std::this_thread::get_id() << std::endl;
            char byte;
            // This suspends the worker's main fiber, letting the worker steal
            // the writer from the first thread and run it.
            ssize_t n = fibers::uring::read(pipefd[0], &byte, 1);
            if (n < 0) std::perror("uring::read");
            writer.join();  // Keep the worker alive through write completion.
            if (n == 1) {
                std::cout << "Reader resumed with '" << byte << "'" << std::endl;
                return byte == 'X';
            }
            return false;
        });
        // Block the first OS thread so the second one must steal the writer.
        received = worker.get();
    } catch (std::exception const& e) {
        std::cerr << e.what() << std::endl;
    }
    if (writer.joinable()) writer.join();
    ::close(pipefd[0]);
    return received ? 0 : 1;
} catch (std::exception const& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
