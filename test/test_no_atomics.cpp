
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// The library and the application have to be compiled with the same definition of
// BOOST_FIBERS_NO_ATOMICS. Therefore this test contains the source files of the library.

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
# define BOOST_FIBERS_NO_ATOMICS
#endif
#if ! defined(BOOST_FIBERS_SOURCE)
# define BOOST_FIBERS_SOURCE
#endif

#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>

#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

#include "../src/algo/algorithm.cpp"
#include "../src/algo/round_robin.cpp"
#include "../src/barrier.cpp"
#include "../src/condition_variable.cpp"
#include "../src/context.cpp"
#include "../src/fiber.cpp"
#include "../src/future.cpp"
#include "../src/mutex.cpp"
#include "../src/properties.cpp"
#include "../src/recursive_mutex.cpp"
#include "../src/recursive_timed_mutex.cpp"
#include "../src/scheduler.cpp"
#include "../src/timed_mutex.cpp"
#include "../src/waker.cpp"

template< typename Channel >
void test_channel( Channel & chan) {
    int sum = 0;
    boost::fibers::fiber f1(
        boost::fibers::launch::post,
        [&chan](){
            for ( int i = 1; i <= 100; ++i) {
                chan.push( i);
            }
            chan.close();
        });
    boost::fibers::fiber f2(
        boost::fibers::launch::dispatch,
        [&chan,&sum](){
            for ( int value : chan) {
                sum += value;
            }
        });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( 5050, sum);
}

void test_channels() {
    boost::fibers::buffered_channel< int > buffered( 4);
    test_channel( buffered);
    boost::fibers::unbuffered_channel< int > unbuffered;
    test_channel( unbuffered);
    int value = 0;
    boost::fibers::unbuffered_channel< int > chan;
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == chan.pop_wait_for( value, std::chrono::milliseconds( 1) ) );
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == chan.push_wait_for( value, std::chrono::milliseconds( 1) ) );
}

void test_synchronization() {
    boost::fibers::timed_mutex mtx;
    boost::fibers::condition_variable_any cond;
    boost::fibers::barrier b( 3);
    int count = 0;
    auto fn = [&mtx,&cond,&b,&count](){
        b.wait();
        std::unique_lock< boost::fibers::timed_mutex > lk( mtx);
        // the other fiber has to wait for the mutex
        boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
        ++count;
        cond.notify_one();
    };
    boost::fibers::fiber f1( boost::fibers::launch::post, fn);
    boost::fibers::fiber f2( boost::fibers::launch::post, fn);
    b.wait();
    {
        std::unique_lock< boost::fibers::timed_mutex > lk( mtx);
        cond.wait( lk, [&count](){ return 2 == count; });
        BOOST_CHECK( ! cond.wait_for( lk, std::chrono::milliseconds( 1), [&count](){ return 3 == count; }) );
    }
    f1.join();
    f2.join();
}

void test_future() {
    boost::fibers::future< std::string > f = boost::fibers::async(
        []( std::string const& s){
            boost::this_fiber::yield();
            return s + s;
        },
        std::string("ab") );
    BOOST_CHECK_EQUAL( std::string("abab"), f.get() );
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: BOOST_FIBERS_NO_ATOMICS test suite");

    test->add( BOOST_TEST_CASE( & test_channels) );
    test->add( BOOST_TEST_CASE( & test_synchronization) );
    test->add( BOOST_TEST_CASE( & test_future) );

    return test;
}
