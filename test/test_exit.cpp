
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// If a fiber calls std::exit(), the objects with thread storage duration are destroyed by
// this fiber. The process has to end, although the main fiber can not be resumed any more.

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

#include <boost/fiber/all.hpp>

int main() {
#if defined(BOOST_USE_UCONTEXT) || defined(BOOST_USE_WINFIB)
    std::cout << "test skipped, Boost.Context does not support std::exit() in a fiber" << std::endl;
#else
    // a failing test must not block the test run
    std::thread([](){
        std::this_thread::sleep_for( std::chrono::seconds( 30) );
        std::cerr << "std::exit() has not ended the process" << std::endl;
        std::_Exit( EXIT_FAILURE);
    }).detach();
    boost::fibers::barrier never{ 2 };
    boost::fibers::fiber waiting([&never](){ never.wait(); });
    boost::fibers::fiber f([](){
        boost::this_fiber::yield();
        std::exit( EXIT_SUCCESS);
    });
    f.join();
    std::cerr << "std::exit() has returned" << std::endl;
    std::_Exit( EXIT_FAILURE);
#endif
}
