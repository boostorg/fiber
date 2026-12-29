
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// If a thread makes a fiber of another thread ready, it calls notify() of the scheduling
// algorithm of this thread. The other thread might resume the fiber and terminate before
// notify() has returned. The algorithm must not be destroyed until then.
//
// The thread that makes the fiber ready does not need a scheduler of its own.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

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
    std::promise< void > started;
    std::thread other([&state,&p,&started](){
        started.set_value();
        while ( ! state.waiting) {
            std::this_thread::yield();
        }
        p.set_value();
    });
    // on Windows no thread can start while another one waits for its fibers before it terminates
    started.get_future().wait();
    std::thread t([&state,&f,fn](){
        boost::fibers::use_scheduling_algorithm< slow_notify >( state);
        fn( f);
    });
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

bool replace_by_count_suspends( std::size_t & count) {
    // returns false if the thread already has a scheduler
    return boost::fibers::initialize_thread(
            new count_suspends( count),
            boost::fibers::make_stack_allocator_wrapper< boost::fibers::default_stack >() );
}

// A terminating thread executes its remaining fibers. If one of them replaces the algorithm, then
// the scheduler of the thread has to use the new one.
void test_replace_algorithm_in_remaining_fiber() {
    bool initialized = true;
    bool resumed = false;
    std::size_t count = 0;
    std::thread t([&initialized,&resumed,&count](){
        // executed after the main fiber has ended
        boost::fibers::fiber( [&initialized,&resumed,&count](){
            initialized = replace_by_count_suspends( count);
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 10) );
            resumed = true;
        }).detach();
    });
    t.join();
    BOOST_CHECK( ! initialized);
    BOOST_CHECK( resumed);
    // the new algorithm has suspended the thread
    BOOST_CHECK_LT( std::size_t( 0), count);
}

struct replace_result {
    bool            initialized{ true };
    std::size_t     count{ 0 };
};

void replace_at_cleanup( replace_result * result) {
    result->initialized = replace_by_count_suspends( result->count);
}

// the cleanup functions of the main fiber are executed at the end of the thread too
void test_replace_algorithm_in_cleanup_function() {
    replace_result result;
    bool resumed = false;
    boost::fibers::fiber_specific_ptr< replace_result > ptr{ replace_at_cleanup };
    std::thread t([&result,&resumed,&ptr](){
        ptr.reset( & result);
        boost::fibers::fiber( [&resumed](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 10) );
            resumed = true;
        }).detach();
    });
    t.join();
    BOOST_CHECK( ! result.initialized);
    BOOST_CHECK( resumed);
    BOOST_CHECK_LT( std::size_t( 0), result.count);
}

// a thread that only signals fibers of other threads must not get a scheduler
void test_signal_without_scheduler() {
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    boost::fibers::unbuffered_channel< int > chan;
    boost::fibers::mutex mtx;
    boost::fibers::condition_variable cond;
    boost::fibers::condition_variable_any cond_any;
    std::vector< boost::fibers::fiber > fibers;
    fibers.emplace_back( boost::fibers::launch::dispatch, [&f](){ f.wait(); });
    fibers.emplace_back( boost::fibers::launch::dispatch, [&chan](){
        int value;
        BOOST_CHECK( boost::fibers::channel_op_status::closed == chan.pop( value) );
    });
    fibers.emplace_back( boost::fibers::launch::dispatch, [&mtx,&cond](){
        std::unique_lock< boost::fibers::mutex > lk( mtx);
        cond.wait( lk);
    });
    fibers.emplace_back( boost::fibers::launch::dispatch, [&mtx,&cond_any](){
        std::unique_lock< boost::fibers::mutex > lk( mtx);
        cond_any.wait( lk);
    });
    bool initialized = false;
    std::thread t([&](){
        p.set_value();
        chan.close();
        cond.notify_one();
        cond_any.notify_all();
        // returns false if the thread already has a scheduler
        initialized = boost::fibers::initialize_thread(
                new boost::fibers::algo::round_robin(),
                boost::fibers::make_stack_allocator_wrapper< boost::fibers::default_stack >() );
    });
    for ( boost::fibers::fiber & fb : fibers) {
        fb.join();
    }
    t.join();
    BOOST_CHECK( initialized);
}

// Not a member of at_thread_exit: GCC emulates thread_local variables on Windows and might release
// their memory before it calls the destructors.
std::function< void() > signal_at_thread_exit;

struct at_thread_exit {
    ~at_thread_exit() {
        signal_at_thread_exit();
    }
};

// Starts a thread that calls signal after its scheduler has been destroyed. The caller has to join
// the thread before it starts another one.
std::thread signal_after_scheduler( std::function< void() > signal) {
    signal_at_thread_exit = signal;
    return std::thread( [](){
        // constructed before the scheduler, therefore destroyed afterwards
        thread_local at_thread_exit guard;
        (void)guard;
        boost::this_fiber::yield();
    });
}

void test_signal_after_scheduler() {
    {
        boost::fibers::promise< int > p;
        boost::fibers::future< int > f = p.get_future();
        std::thread t = signal_after_scheduler( [&p](){ p.set_value( 1); });
        BOOST_CHECK_EQUAL( 1, f.get() );
        t.join();
    }
    {
        std::unique_ptr< boost::fibers::promise< int > > p{ new boost::fibers::promise< int >() };
        boost::fibers::future< int > f = p->get_future();
        std::thread t = signal_after_scheduler( [&p](){ p.reset(); });
        BOOST_CHECK_THROW( f.get(), boost::fibers::broken_promise);
        t.join();
    }
    {
        boost::fibers::buffered_channel< int > chan{ 2 };
        std::thread t = signal_after_scheduler( [&chan](){
            chan.try_push( 1);
            chan.close();
        });
        BOOST_CHECK_EQUAL( 1, chan.value_pop() );
        BOOST_CHECK_THROW( chan.value_pop(), boost::fibers::fiber_error);
        t.join();
    }
    {
        boost::fibers::mutex mtx;
        boost::fibers::condition_variable cond;
        boost::fibers::fiber f( boost::fibers::launch::dispatch, [&mtx,&cond](){
            std::unique_lock< boost::fibers::mutex > lk( mtx);
            cond.wait( lk);
        });
        std::thread t = signal_after_scheduler( [&cond](){ cond.notify_one(); });
        f.join();
        t.join();
    }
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
    test->add( BOOST_TEST_CASE( & test_replace_algorithm_in_remaining_fiber) );
    test->add( BOOST_TEST_CASE( & test_replace_algorithm_in_cleanup_function) );
    test->add( BOOST_TEST_CASE( & test_signal_without_scheduler) );
    test->add( BOOST_TEST_CASE( & test_signal_after_scheduler) );
#endif

    return test;
}
