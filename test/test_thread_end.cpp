
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// If a thread makes a fiber of another thread ready, it calls notify() of the scheduling
// algorithm of this thread. The other thread might resume the fiber and terminate before
// notify() has returned. The algorithm must not be destroyed until then.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <thread>

#include <boost/config.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
struct algorithm_state {
    // the owning thread waits for a notification
    std::atomic< bool >     waiting{ false };
    // another thread executes notify()
    std::atomic< bool >     notifying{ false };
    std::atomic< bool >     notified{ false };
    std::atomic< bool >     destroyed{ false };
    std::atomic< bool >     destroyed_while_notifying{ false };
};

class slow_notify : public boost::fibers::algo::round_robin {
private:
    algorithm_state     &   state_;
    std::thread::id         owner_{ std::this_thread::get_id() };

public:
    explicit slow_notify( algorithm_state & state) :
        state_( state) {
    }

    // not inlined: gcc emits false array-bounds warnings if algo::round_robin
    // is used by the same translation unit
    BOOST_NOINLINE ~slow_notify() {
        state_.destroyed_while_notifying = state_.notifying.load();
        state_.destroyed = true;
    }

    void suspend_until( std::chrono::steady_clock::time_point const& time_point) noexcept override {
        state_.waiting = true;
        boost::fibers::algo::round_robin::suspend_until( time_point);
    }

    void notify() noexcept override {
        if ( std::this_thread::get_id() == owner_) {
            boost::fibers::algo::round_robin::notify();
            return;
        }
        // a failing test must not access *this after the owning thread was notified
        algorithm_state & state = state_;
        state.notifying = true;
        boost::fibers::algo::round_robin::notify();
        // time for the owning thread to terminate
        std::this_thread::sleep_for( std::chrono::milliseconds( 100) );
        state.notifying = false;
        state.notified = true;
    }
};

// fn waits for the future, another thread makes the future ready
void test_notify( void ( * fn)( boost::fibers::future< void > &) ) {
    algorithm_state state;
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::thread t([&state,&f,fn](){
        boost::fibers::use_scheduling_algorithm< slow_notify >( state);
        fn( f);
    });
    while ( ! state.waiting) {
        std::this_thread::yield();
    }
    std::thread other([&p](){ p.set_value(); });
    t.join();
    BOOST_CHECK( state.destroyed);
    BOOST_CHECK( ! state.destroyed_while_notifying);
    other.join();
    BOOST_CHECK( state.notified);
}

void wait_in_main_fiber( boost::fibers::future< void > & f) {
    f.wait();
}

void test_end_of_thread() {
    test_notify( wait_in_main_fiber);
}

void wait_in_detached_fiber( boost::fibers::future< void > & f) {
    boost::fibers::fiber( [&f](){ f.wait(); }).detach();
}

void test_end_of_thread_with_detached_fiber() {
    test_notify( wait_in_detached_fiber);
}

void replace_algorithm( boost::fibers::future< void > & f) {
    f.wait();
    boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
}

void test_replace_algorithm() {
    test_notify( replace_algorithm);
}

class count_suspends : public boost::fibers::algo::round_robin {
private:
    std::size_t         &   count_;

public:
    explicit count_suspends( std::size_t & count) :
        count_( count) {
    }

    void suspend_until( std::chrono::steady_clock::time_point const& time_point) noexcept override {
        ++count_;
        boost::fibers::algo::round_robin::suspend_until( time_point);
    }
};

// a thread that has to wait for a detached fiber before it terminates, must block
void test_no_busy_waiting() {
    std::size_t count = 0;
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::thread t([&count,&f](){
        boost::fibers::use_scheduling_algorithm< count_suspends >( count);
        wait_in_detached_fiber( f);
    });
    std::this_thread::sleep_for( std::chrono::milliseconds( 100) );
    p.set_value();
    t.join();
    BOOST_CHECK_GT( std::size_t( 10), count);
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: end of thread test suite");

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_end_of_thread) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_with_detached_fiber) );
    test->add( BOOST_TEST_CASE( & test_replace_algorithm) );
    test->add( BOOST_TEST_CASE( & test_no_busy_waiting) );
#endif

    return test;
}
