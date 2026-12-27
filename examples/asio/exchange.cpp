//          Copyright Arnaud Kapp, Oliver Kowalke 2016
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <iostream>
#include <memory>
#include <thread>

#include <boost/asio.hpp>

#include <boost/fiber/all.hpp>
#include <boost/fiber/asio/algo/round_robin.hpp>

std::shared_ptr< boost::fibers::unbuffered_channel< int > > c;

void foo( std::shared_ptr< boost::asio::io_context > io_ptr) {
    boost::fibers::use_scheduling_algorithm< boost::fibers::asio::algo::round_robin >( io_ptr);
    boost::fibers::fiber([](){
        for ( int i = 0; i < 10; ++i) {
            std::cout << "push " << i << std::endl;
            c->push( i);
        }
        c->close();
    }).join();
}

void bar( std::shared_ptr< boost::asio::io_context > io_ptr) {
    boost::fibers::use_scheduling_algorithm< boost::fibers::asio::algo::round_robin >( io_ptr);
    boost::fibers::fiber([](){
        try {
            for (;;) {
                int i = c->value_pop();
                std::cout << "pop " << i << std::endl;
            }
        } catch ( std::exception const& e) {
            std::cout << "exception: " << e.what() << std::endl;
        }
    }).join();
}

int main() {
    c = std::make_shared< boost::fibers::unbuffered_channel< int > >();
    // each thread drives its own io_context
    // the io_contexts have to outlive the threads
    auto io_ptr1 = std::make_shared< boost::asio::io_context >();
    auto io_ptr2 = std::make_shared< boost::asio::io_context >();
    std::thread t1( foo, io_ptr1);
    std::thread t2( bar, io_ptr2);
    t2.join();
    t1.join();
	std::cout << "done." << std::endl;
    return 0;
}
