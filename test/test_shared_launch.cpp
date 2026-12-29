
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Threads that use algo::shared_launch share a fiber until it is started. The thread that has started
// the fiber executes it till its end.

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
typedef boost::fibers::algo::shared_launch  shared_launch;
typedef std::chrono::steady_clock           clock_type;

// a failing test must not wait forever
clock_type::time_point deadline() {
    return clock_type::now() + std::chrono::seconds( 10);
}

// identifies the executing thread, see test_shared_work.cpp
BOOST_NOINLINE int thread_number() {
    static std::atomic< int > count{ 0 };
    thread_local const int number = ++count;
    return number;
}

// Executes fn in a fiber that one of several threads starts. The main fibers of the threads wait
// until fn has returned.
template< typename Fn >
void run( std::size_t count, bool suspend, Fn fn) {
    boost::fibers::barrier b{ count + 1 };
    std::vector< std::thread > threads;
    for ( std::size_t i = 0; i < count; ++i) {
        threads.emplace_back( [&b,&fn,i,suspend](){
            boost::fibers::use_scheduling_algorithm< shared_launch >( suspend);
            if ( 0 == i) {
                boost::fibers::fiber( [&b,&fn](){
                    fn();
                    b.wait();
                }).detach();
            }
            b.wait();
        });
    }
    for ( std::thread & t : threads) {
        t.join();
    }
}

// informs another thread after the scheduler of this thread has been destroyed
struct at_thread_exit {
    std::promise< void >    p{};

    ~at_thread_exit() {
        p.set_value();
    }
};

// Executes fn in a new thread. Returns false if the thread does not terminate in time, then it is
// detached. fn must not refer to variables of the caller unless they outlive the thread.
template< typename Fn >
bool terminates( Fn fn) {
    std::promise< std::future< void > > ended;
    std::thread t( [&ended,fn](){
        // constructed before the scheduler, therefore destroyed afterwards
        thread_local at_thread_exit guard;
        ended.set_value( guard.p.get_future() );
        fn();
    });
    std::future< void > end = ended.get_future().get();
    const bool result = std::future_status::ready == end.wait_until( deadline() );
    if ( result) {
        t.join();
    } else {
        t.detach();
    }
    return result;
}

// Each of the launched fibers needs a thread. The threads have no ready fiber before.
void test_launched_fibers_are_shared( bool suspend) {
    static const int count = 4;
    int result = 0;
    run( count, suspend, [&result](){
        std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
        std::atomic< int > running{ 0 };
        const clock_type::time_point end = deadline();
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < count; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [&running,end](){
                ++running;
                while ( count > running && clock_type::now() < end) {
                    std::this_thread::yield();
                }
            });
        }
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
        result = clock_type::now() < end ? running.load() : 0;
    });
    BOOST_CHECK_EQUAL( count, result);
}

void test_launched_fibers_are_shared_polling() {
    test_launched_fibers_are_shared( false);
}

void test_launched_fibers_are_shared_suspending() {
    test_launched_fibers_are_shared( true);
}

// The thread that has launched the fiber is blocked until the fiber has finished.
void test_launching_thread_is_blocked() {
    bool finished = false;
    run( 2, true, [&finished](){
        std::atomic< bool > done{ false };
        const clock_type::time_point end = deadline();
        boost::fibers::fiber f( boost::fibers::launch::post, [&done](){ done = true; });
        while ( ! done && clock_type::now() < end) {
            std::this_thread::yield();
        }
        finished = done;
        f.join();
    });
    BOOST_CHECK( finished);
}

// a fiber that is launched with launch::dispatch is started immediately
void test_dispatched_fiber_is_not_shared() {
    std::atomic< int > moved{ 0 };
    run( 4, true, [&moved](){
        const int number = thread_number();
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 100; ++i) {
            fibers.emplace_back( boost::fibers::launch::dispatch, [&moved,number](){
                for ( int j = 0; j < 3; ++j) {
                    if ( number != thread_number() ) {
                        ++moved;
                    }
                    boost::this_fiber::yield();
                }
            });
        }
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
    });
    BOOST_CHECK_EQUAL( 0, moved);
}

// Started fibers that are always ready must neither delay other fibers for ever, launched or
// sleeping or notified by another thread, nor the main fiber.
void test_no_starvation() {
    std::atomic< int > resumed{ 0 };
    std::promise< void > ready;
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::thread t( [&resumed,&ready,&f](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        const clock_type::time_point end = deadline();
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 2; ++i) {
            fibers.emplace_back( boost::fibers::launch::dispatch, [&resumed,end](){
                while ( 4 > resumed && clock_type::now() < end) {
                    boost::this_fiber::yield();
                }
            });
        }
        fibers.emplace_back( boost::fibers::launch::post, [&resumed,end](){
            if ( clock_type::now() < end) {
                ++resumed;
            }
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
            if ( clock_type::now() < end) {
                ++resumed;
            }
        });
        fibers.emplace_back( boost::fibers::launch::post, [&resumed,&ready,&f,end](){
            ready.set_value();
            f.wait();
            if ( clock_type::now() < end) {
                ++resumed;
            }
        });
        boost::this_fiber::yield();
        if ( clock_type::now() < end) {
            ++resumed;
        }
        for ( boost::fibers::fiber & fb : fibers) {
            fb.join();
        }
    });
    ready.get_future().wait();
    std::this_thread::sleep_for( std::chrono::milliseconds( 10) );
    p.set_value();
    t.join();
    BOOST_CHECK_EQUAL( 4, resumed);
}

// The main fiber has not to wait until each of many launched fibers was started.
void test_turn_of_main_fiber() {
    static const int count = 1000;
    int started = 0;
    std::thread( [&started](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        int n = 0;
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < count; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [&n](){ ++n; });
        }
        boost::this_fiber::yield();
        started = n;
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
    }).join();
    BOOST_CHECK( 0 < started);
    BOOST_CHECK( count > started);
}

// counts how often a thread has no ready fiber
class counting : public shared_launch {
private:
    std::atomic< int >  &   count_;

public:
    explicit counting( std::atomic< int > & count) :
        count_( count) {
    }

    void suspend_until( clock_type::time_point const& time_point) noexcept override {
        ++count_;
        shared_launch::suspend_until( time_point);
    }
};

// by default a thread without ready fibers does not poll
void test_idle_thread_is_suspended() {
    std::atomic< int > count{ 0 };
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::thread t( [&count,&f](){
        boost::fibers::use_scheduling_algorithm< counting >( std::ref( count) );
        f.wait();
    });
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
    const int n = count;
    p.set_value();
    t.join();
    BOOST_CHECK( 100 > n);
}

// Launches two fibers that block their threads until both are running, and blocks this thread too.
// Returns the number of fibers that were executed in time.
int blocking_fibers() {
    std::atomic< int > running{ 0 };
    const clock_type::time_point end = deadline();
    auto fn = [&running,end](){
        ++running;
        while ( 2 > running && clock_type::now() < end) {
            std::this_thread::yield();
        }
    };
    boost::fibers::fiber f1( boost::fibers::launch::post, fn);
    boost::fibers::fiber f2( boost::fibers::launch::post, fn);
    while ( 2 > running && clock_type::now() < end) {
        std::this_thread::yield();
    }
    const int result = clock_type::now() < end ? running.load() : 0;
    f1.join();
    f2.join();
    return result;
}

// needs more time until the thread is suspended, although it did not find a ready fiber
class slow_idle : public shared_launch {
public:
    explicit slow_idle( bool suspend) :
        shared_launch( suspend) {
    }

    void suspend_until( clock_type::time_point const& time_point) noexcept override {
        std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
        shared_launch::suspend_until( time_point);
    }
};

// One of the suspended threads was woken up in vain. Now it is suspended again, but it still finds one
// of the fibers: another thread has to resume the second one.
void test_suspended_threads_are_resumed_after_futile_search() {
    boost::fibers::promise< void > p;
    boost::fibers::shared_future< void > f = p.get_future().share();
    std::thread t1( [f](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        f.wait();
    });
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
    // this thread is suspended later, therefore it is woken up first
    std::thread t2( [f](){
        boost::fibers::use_scheduling_algorithm< slow_idle >( true);
        f.wait();
    });
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
    int result = 0;
    std::thread( [&result](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        // wakes t2, but this thread resumes the fiber itself
        boost::fibers::fiber( boost::fibers::launch::post, [](){}).join();
        std::this_thread::sleep_for( std::chrono::milliseconds( 5) );
        result = blocking_fibers();
    }).join();
    p.set_value();
    t1.join();
    t2.join();
    BOOST_CHECK_EQUAL( 2, result);
}

// The terminating thread executes its fibers: launched ones, ready ones and those that wait.
void test_end_of_only_thread() {
    std::atomic< int > count{ 0 };
    std::thread( [&count](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        for ( int i = 0; i < 100; ++i) {
            boost::fibers::fiber( [&count](){
                boost::this_fiber::yield();
                boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
                boost::fibers::fiber( [&count](){ ++count; }).detach();
                ++count;
            }).detach();
        }
    }).join();
    BOOST_CHECK_EQUAL( 200, count);
}

// A thread terminates while its fiber A waits for fiber B, which is not started yet. The other
// member is blocked till the thread has terminated: the thread has to start B itself.
void test_end_of_thread_starts_its_fibers() {
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    bool terminated = false;
    std::thread( [&terminated,count](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        terminated = terminates( [count](){
            boost::fibers::use_scheduling_algorithm< shared_launch >( true);
            std::shared_ptr< boost::fibers::promise< void > > p =
                std::make_shared< boost::fibers::promise< void > >();
            boost::fibers::shared_future< void > f = p->get_future().share();
            // A
            boost::fibers::fiber( boost::fibers::launch::dispatch, [f,count](){
                f.wait();
                ++*count;
            }).detach();
            // B
            boost::fibers::fiber( boost::fibers::launch::post, [p,count](){
                boost::this_fiber::yield();
                p->set_value();
                ++*count;
            }).detach();
        });
    }).join();
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( 2, * count);
}

// Another thread has launched fibers that wait for the end of a terminating thread. The terminating
// thread has to wait for its own fiber, but it must not start one of the others in the meantime.
void test_end_of_thread_does_not_start_other_fibers() {
    static const int fibers = 8;
    struct state {
        std::atomic< int >                      count{ 0 };
        boost::fibers::promise< void >          own{};
        boost::fibers::shared_future< void >    own_notified{ own.get_future().share() };
        boost::fibers::promise< void >          end{};
        boost::fibers::shared_future< void >    ended{ end.get_future().share() };
        std::promise< void >                    launched{};
        std::promise< void >                    go{};
    };
    std::shared_ptr< state > s = std::make_shared< state >();
    std::thread other( [s](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        std::vector< boost::fibers::fiber > v;
        for ( int i = 0; i < fibers; ++i) {
            v.emplace_back( boost::fibers::launch::post, [s](){
                s->ended.wait();
                ++s->count;
            });
        }
        s->launched.set_value();
        // blocks the thread: it can not start its fibers
        s->go.get_future().wait();
        for ( boost::fibers::fiber & f : v) {
            f.join();
        }
    });
    s->launched.get_future().wait();
    std::thread notifier( [s](){
        std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
        s->own.set_value();
    });
    const bool terminated = terminates( [s](){
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        boost::fibers::fiber( boost::fibers::launch::dispatch, [s](){
            s->own_notified.wait();
            ++s->count;
        }).detach();
    });
    s->end.set_value();
    s->go.set_value();
    notifier.join();
    other.join();
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( fibers + 1, s->count);
}

// the algorithm is installed while fibers wait and other fibers are ready
void test_replaced_algorithm() {
    std::atomic< int > count{ 0 };
    std::thread( [&count](){
        boost::fibers::barrier b{ 4 };
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 2; ++i) {
            fibers.emplace_back( boost::fibers::launch::dispatch, [&](){ b.wait(); ++count; });
        }
        fibers.emplace_back( boost::fibers::launch::post, [&](){ b.wait(); ++count; });
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        boost::this_fiber::yield();
        fibers.emplace_back( boost::fibers::launch::post, [&](){ ++count; });
        boost::fibers::use_scheduling_algorithm< shared_launch >( true);
        fibers.emplace_back( boost::fibers::launch::post, [&](){ ++count; });
        boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
        b.wait();
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
    }).join();
    BOOST_CHECK_EQUAL( 5, count);
}

// All kinds of waiting operations: a fiber does not migrate, although fibers of other threads
// notify it. Therefore it can use thread_local variables.
void test_started_fiber_does_not_migrate() {
    constexpr int fibers = 32;
    constexpr int iterations = 200;
    std::atomic< int > migrated{ 0 };
    std::atomic< int > sum{ 0 };
    int locked = 0;
    run( 4, true, [&](){
        boost::fibers::mutex mtx;
        boost::fibers::condition_variable cond;
        boost::fibers::buffered_channel< int > buffered{ 8 };
        boost::fibers::unbuffered_channel< int > unbuffered;
        std::vector< boost::fibers::fiber > producers;
        std::vector< boost::fibers::fiber > consumers;
        for ( int i = 0; i < fibers; ++i) {
            producers.emplace_back( boost::fibers::launch::post, [&,i](){
                const int number = thread_number();
                for ( int j = 0; j < iterations; ++j) {
                    if ( 0 == j % 2) {
                        buffered.push( 1);
                    } else {
                        unbuffered.push( 1);
                    }
                    {
                        std::unique_lock< boost::fibers::mutex > lk( mtx);
                        ++locked;
                        if ( 0 == ( i + j) % 8) {
                            cond.wait_for( lk, std::chrono::microseconds( 100) );
                        }
                    }
                    cond.notify_one();
                    boost::fibers::async( [&sum](){ ++sum; }).get();
                    if ( 0 == j % 16) {
                        boost::this_fiber::sleep_for( std::chrono::microseconds( 50) );
                    } else {
                        boost::this_fiber::yield();
                    }
                    if ( number != thread_number() ) {
                        ++migrated;
                    }
                }
            });
            consumers.emplace_back( boost::fibers::launch::post, [&,i](){
                const int number = thread_number();
                int value = 0;
                if ( 0 == i % 2) {
                    while ( boost::fibers::channel_op_status::success == buffered.pop( value) ) {
                        sum += value;
                    }
                } else {
                    while ( boost::fibers::channel_op_status::success == unbuffered.pop( value) ) {
                        sum += value;
                    }
                }
                if ( number != thread_number() ) {
                    ++migrated;
                }
            });
        }
        for ( boost::fibers::fiber & f : producers) {
            f.join();
        }
        buffered.close();
        unbuffered.close();
        for ( boost::fibers::fiber & f : consumers) {
            f.join();
        }
    });
    BOOST_CHECK_EQUAL( 0, migrated);
    BOOST_CHECK_EQUAL( fibers * iterations, locked);
    BOOST_CHECK_EQUAL( 2 * fibers * iterations, sum);
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: shared_launch test suite");

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_launched_fibers_are_shared_polling) );
    test->add( BOOST_TEST_CASE( & test_launched_fibers_are_shared_suspending) );
    test->add( BOOST_TEST_CASE( & test_launching_thread_is_blocked) );
    test->add( BOOST_TEST_CASE( & test_dispatched_fiber_is_not_shared) );
    test->add( BOOST_TEST_CASE( & test_no_starvation) );
    test->add( BOOST_TEST_CASE( & test_turn_of_main_fiber) );
    test->add( BOOST_TEST_CASE( & test_idle_thread_is_suspended) );
    test->add( BOOST_TEST_CASE( & test_suspended_threads_are_resumed_after_futile_search) );
    test->add( BOOST_TEST_CASE( & test_end_of_only_thread) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_starts_its_fibers) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_does_not_start_other_fibers) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm) );
    test->add( BOOST_TEST_CASE( & test_started_fiber_does_not_migrate) );
#endif

    return test;
}
