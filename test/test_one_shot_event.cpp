
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <new>
#include <thread>

#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>
#include <boost/fiber/detail/one_shot_event.hpp>

typedef boost::fibers::detail::one_shot_event   event_type;

void test_signal_before_wait() {
    bool other = false;
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&other](){ other = true; });
    event_type ev;
    ev.signal();
    ev.wait();
    // wait() did not suspend
    BOOST_CHECK( ! other);
    f.join();
    BOOST_CHECK( other);
}

void test_signal_from_fiber() {
    event_type ev;
    bool waiting = false;
    bool resumed = false;
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&ev,&waiting,&resumed](){
            waiting = true;
            ev.wait();
            resumed = true;
        });
    for ( int i = 0; i < 10; ++i) {
        boost::this_fiber::yield();
    }
    BOOST_CHECK( waiting);
    BOOST_CHECK( ! resumed);
    ev.signal();
    // signal() makes the fiber ready, but does not switch
    BOOST_CHECK( ! resumed);
    f.join();
    BOOST_CHECK( resumed);
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
void test_signal_from_thread() {
    static const int count = 100000;
    int returned = 0;
    boost::fibers::buffered_channel< event_type * > chan{ 2 };
    std::thread t([&chan](){
        event_type * ev = nullptr;
        while ( boost::fibers::channel_op_status::success == chan.pop( ev) ) {
            ev->signal();
        }
    });
    boost::fibers::fiber(
        boost::fibers::launch::post,
        [&chan,&returned](){
            for ( int i = 0; i < count; ++i) {
                event_type ev;
                chan.push( & ev);
                ev.wait();
                ++returned;
            }
        }).join();
    chan.close();
    t.join();
    BOOST_CHECK_EQUAL( count, returned);
}

// the signaling thread remains in notify() until the resumed fiber has
// destroyed the event
class late_notify : public boost::fibers::algo::round_robin {
private:
    std::atomic< bool > &   released_;

public:
    explicit late_notify( std::atomic< bool > & released) :
        released_( released) {
    }

    void notify() noexcept override {
        boost::fibers::algo::round_robin::notify();
        while ( ! released_.load( std::memory_order_acquire) ) {
            std::this_thread::yield();
        }
    }
};

void test_lifetime() {
    std::atomic< bool > released{ false };
    std::size_t modified = 0;
    std::thread([&released,&modified](){
        boost::fibers::use_scheduling_algorithm< late_notify >( released);
        alignas( event_type) unsigned char storage[sizeof( event_type)];
        event_type * ev = ::new ( static_cast< void * >( storage) ) event_type;
        std::thread t([ev](){
            std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
            ev->signal();
        });
        ev->wait();
        ev->~event_type();
        std::memset( storage, 0xff, sizeof( storage) );
        released.store( true, std::memory_order_release);
        t.join();
        for ( unsigned char c : storage) {
            if ( 0xff != c) {
                ++modified;
            }
        }
    }).join();
    BOOST_CHECK_EQUAL( std::size_t( 0), modified);
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: one_shot_event test suite");

    test->add( BOOST_TEST_CASE( & test_signal_before_wait) );
    test->add( BOOST_TEST_CASE( & test_signal_from_fiber) );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_signal_from_thread) );
    test->add( BOOST_TEST_CASE( & test_lifetime) );
#endif

    return test;
}
