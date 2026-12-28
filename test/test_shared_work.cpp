
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Threads that use algo::shared_work take ready fibers from a common queue. A fiber migrates if
// it is resumed by another thread than the one that has suspended it.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <boost/config.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
typedef boost::fibers::algo::shared_work    shared_work;
typedef std::chrono::steady_clock           clock_type;

// a failing test must not wait forever
clock_type::time_point deadline() {
    return clock_type::now() + std::chrono::seconds( 10);
}

// Identifies the executing thread. The function is not inlined and returns a value, not an
// address. A compiler may use the result of std::this_thread::get_id() again after a fiber has
// migrated, even if the call is hidden in a function that is not inlined.
BOOST_NOINLINE int thread_number() {
    static std::atomic< int > count{ 0 };
    thread_local const int number = ++count;
    return number;
}

// awakened() returns after another thread had the time to resume, and to destroy, the fiber
class slow_awakened : public shared_work {
public:
    explicit slow_awakened( bool suspend) :
        shared_work( suspend) {
    }

    void awakened( boost::fibers::context * ctx) noexcept override {
        const bool shared = ! ctx->is_context( boost::fibers::type::pinned_context);
        shared_work::awakened( ctx);
        if ( shared) {
            std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
        }
    }
};

// Executes fn in a fiber that is shared by several threads. The main fibers of the threads wait
// until fn has returned.
template< typename Algo, typename Fn >
void run( std::size_t count, bool suspend, Fn fn) {
    boost::fibers::barrier b{ count + 1 };
    std::vector< std::thread > threads;
    for ( std::size_t i = 0; i < count; ++i) {
        threads.emplace_back( [&b,&fn,i,suspend](){
            boost::fibers::use_scheduling_algorithm< Algo >( suspend);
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

// The calling fiber is resumed by another thread, because its own thread is blocked until then.
// Returns the number of the other thread.
int migrate() {
    std::atomic< bool > resumed{ false };
    boost::fibers::fiber blocker( boost::fibers::launch::dispatch, [&resumed](){
        while ( ! resumed) {
            std::this_thread::yield();
        }
    });
    const int number = thread_number();
    resumed = true;
    blocker.join();
    return number;
}

void test_migrate( bool suspend) {
    bool migrated = true;
    bool same_id = true;
    int value = 0;
    run< shared_work >( 2, suspend, [&](){
        boost::fibers::fiber_specific_ptr< int > ptr;
        ptr.reset( new int( 7) );
        const boost::fibers::fiber::id id = boost::this_fiber::get_id();
        for ( int i = 0; i < 100; ++i) {
            const int number = thread_number();
            migrated = migrated && number != migrate();
            same_id = same_id && id == boost::this_fiber::get_id();
        }
        value = * ptr;
    });
    BOOST_CHECK( migrated);
    BOOST_CHECK( same_id);
    BOOST_CHECK_EQUAL( 7, value);
}

void test_migrate_polling() {
    test_migrate( false);
}

void test_migrate_suspending() {
    test_migrate( true);
}

// the main fiber runs on the stack of its thread
void test_main_fiber_is_pinned() {
    std::vector< std::thread > threads;
    std::atomic< int > migrated{ 0 };
    for ( int i = 0; i < 4; ++i) {
        threads.emplace_back( [&migrated](){
            boost::fibers::use_scheduling_algorithm< shared_work >( true);
            const int number = thread_number();
            for ( int j = 0; j < 100; ++j) {
                boost::fibers::fiber( [](){ boost::this_fiber::yield(); }).join();
                if ( number != thread_number() ) {
                    ++migrated;
                }
            }
        });
    }
    for ( std::thread & t : threads) {
        t.join();
    }
    BOOST_CHECK_EQUAL( 0, migrated);
}

// The thread that wakes a fiber after its deadline must not use the context any more after it
// has passed the fiber to another thread.
void test_timeout() {
    int timeouts = 0;
    run< slow_awakened >( 2, false, [&timeouts](){
        boost::fibers::mutex mtx;
        boost::fibers::condition_variable cond;
        for ( int i = 0; i < 5; ++i) {
            std::unique_lock< boost::fibers::mutex > lk( mtx);
            if ( boost::fibers::cv_status::timeout == cond.wait_for( lk, std::chrono::milliseconds( 1) ) ) {
                ++timeouts;
            }
        }
    });
    BOOST_CHECK_EQUAL( 5, timeouts);
}

// The same for a fiber that terminates: its stack, which contains the context, is unmapped.
void test_terminated_while_awakened() {
    std::atomic< int > count{ 0 };
    run< slow_awakened >( 2, false, [&count](){
        boost::fibers::fiber(
            boost::fibers::launch::post,
            std::allocator_arg, boost::fibers::protected_fixedsize_stack(),
            [&count](){
                for ( int i = 0; i < 5; ++i) {
                    boost::this_fiber::yield();
                }
                ++count;
            }).detach();
        const clock_type::time_point end = deadline();
        while ( 0 == count && clock_type::now() < end) {
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
        }
    });
    BOOST_CHECK_EQUAL( 1, count);
}

#if defined(BOOST_CONTEXT_MANAGE_EXCEPTION_STATE)
// the exception that a fiber handles migrates together with the fiber
void test_exception() {
    std::string what;
    run< shared_work >( 2, true, [&what](){
        try {
            try {
                throw std::runtime_error("abc");
            } catch ( std::exception const&) {
                migrate();
                throw;
            }
        } catch ( std::runtime_error const& ex) {
            what = ex.what();
        }
    });
    BOOST_CHECK_EQUAL( "abc", what);
}
#endif

// Ready fibers must neither delay sleeping fibers for ever, nor fibers notified by another
// thread, nor the main fiber: the dispatcher fiber has to be resumed regularly.
void test_no_starvation() {
    std::atomic< int > resumed{ 0 };
    std::promise< void > ready;
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::thread t( [&resumed,&ready,&f](){
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        const clock_type::time_point end = deadline();
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 2; ++i) {
            fibers.emplace_back( [&resumed,end](){
                while ( 3 > resumed && clock_type::now() < end) {
                    boost::this_fiber::yield();
                }
            });
        }
        fibers.emplace_back( [&resumed,end](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
            if ( clock_type::now() < end) {
                ++resumed;
            }
        });
        fibers.emplace_back( [&resumed,&ready,&f,end](){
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
    BOOST_CHECK_EQUAL( 3, resumed);
}

// Each of two ready fibers needs a thread, but the thread that has launched them is blocked: the
// other threads must not remain suspended.
void test_suspended_threads_are_resumed() {
    int result = 0;
    run< shared_work >( 3, true, [&result](){
        // the other threads run out of ready fibers
        std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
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
        result = clock_type::now() < end ? running.load() : 0;
        f1.join();
        f2.join();
    });
    BOOST_CHECK_EQUAL( 2, result);
}

// nobody else would execute the ready fibers
void test_end_of_last_thread() {
    std::atomic< int > count{ 0 };
    std::thread( [&count](){
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        for ( int i = 0; i < 100; ++i) {
            boost::fibers::fiber( [&count](){
                for ( int j = 0; j < 3; ++j) {
                    boost::this_fiber::yield();
                }
                ++count;
            }).detach();
        }
    }).join();
    BOOST_CHECK_EQUAL( 100, count);
}

// informs another thread after the scheduler of this thread has been destroyed
struct at_thread_exit {
    std::promise< void >    p{};

    ~at_thread_exit() {
        p.set_value();
    }
};

// The last fiber of a terminating thread is notified, but another thread takes it from the
// shared queue: the terminating thread must not wait for it.
void test_end_of_thread_without_its_fiber() {
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::promise< void > waiting;
    std::promise< std::future< void > > ended;
    std::atomic< bool > done{ false };
    std::thread t( [&f,&waiting,&ended,&done](){
        // constructed before the scheduler, therefore destroyed afterwards
        thread_local at_thread_exit guard;
        ended.set_value( guard.p.get_future() );
        boost::fibers::use_scheduling_algorithm< slow_awakened >( true);
        boost::fibers::fiber( [&f,&waiting,&done](){
            waiting.set_value();
            f.wait();
            done = true;
        }).detach();
    });
    waiting.get_future().wait();
    // the other thread
    boost::fibers::promise< void > stop;
    boost::fibers::future< void > stopped = stop.get_future();
    std::thread other( [&stopped](){
        boost::fibers::use_scheduling_algorithm< shared_work >( false);
        stopped.wait();
    });
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
    p.set_value();
    std::future< void > end = ended.get_future().get();
    const bool terminated = std::future_status::ready == end.wait_until( deadline() );
    BOOST_CHECK( terminated);
    if ( terminated) {
        t.join();
    } else {
        t.detach();
    }
    stop.set_value();
    other.join();
    BOOST_CHECK( done);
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
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        boost::this_fiber::yield();
        fibers.emplace_back( boost::fibers::launch::post, [&](){ ++count; });
        boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
        b.wait();
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
    }).join();
    BOOST_CHECK_EQUAL( 4, count);
}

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

std::atomic< int >  installed_twice{ 0 };

// the old and the new instance use the same queue
void test_installed_twice() {
    BOOST_CHECK( terminates( [](){
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 3; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [](){ ++installed_twice; });
        }
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
    }) );
    BOOST_CHECK_EQUAL( 3, installed_twice);
}

// A thread can leave the other threads although there are always ready fibers.
void test_end_of_thread_while_others_are_busy() {
    bool terminated = false;
    run< shared_work >( 2, true, [&terminated](){
        std::atomic< bool > stop{ false };
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 8; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [&stop](){
                while ( ! stop) {
                    boost::this_fiber::yield();
                }
            });
        }
        boost::fibers::promise< bool > p;
        std::thread observer( [&p](){
            p.set_value( terminates( [](){
                boost::fibers::use_scheduling_algorithm< shared_work >( true);
                boost::this_fiber::sleep_for( std::chrono::milliseconds( 20) );
            }) );
        });
        terminated = p.get_future().get();
        stop = true;
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
        observer.join();
    });
    BOOST_CHECK( terminated);
}

// A thread that uses another algorithm takes its main fiber and the fibers that wait in this
// thread along, but not the ready fibers of the other threads.
void test_leave_shared_fibers() {
    std::atomic< int > moved{ 0 };
    run< shared_work >( 2, true, [&moved](){
        std::atomic< bool > stop{ false };
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 8; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [&stop](){
                while ( ! stop) {
                    boost::this_fiber::yield();
                }
            });
        }
        boost::fibers::promise< void > p;
        std::thread t( [&moved,&p](){
            boost::fibers::use_scheduling_algorithm< shared_work >( true);
            boost::this_fiber::yield();
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
            // only counts the fibers of this thread
            if ( boost::fibers::has_ready_fibers() ) {
                ++moved;
            }
            p.set_value();
        });
        p.get_future().wait();
        stop = true;
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
        t.join();
    });
    BOOST_CHECK_EQUAL( 0, moved);
}

// A member whose thread is not woken by notify(): it stays suspended until the
// shared queue wakes it.
struct quiet_notify : shared_work {
    explicit quiet_notify( bool suspend) :
        shared_work( suspend) {
    }

    void notify() noexcept override {
    }
};

// T0 pushes S into the shared queue while T1 and T2 are suspended. The push wakes
// T1 (front of the idle queue) and leaves T2 asleep. T1 has its main fiber ready,
// picks this pinned context although S is in the shared queue and must wake T2,
// which takes S. Without that wake-up T2 sleeps forever.
void test_pinned_pick_wakes_idle_member() {
    boost::fibers::promise< void > p1;
    boost::fibers::future< void > f1 = p1.get_future();
    boost::fibers::promise< void > p2;
    boost::fibers::future< void > f2 = p2.get_future();
    std::atomic< int > started{ 0 };
    std::atomic< bool > ran{ false };
    std::atomic< bool > set_p2{ false };
    std::promise< void > go;
    std::future< void > go_f = go.get_future();

    // T2 enters the idle queue first and stays asleep
    std::thread t2( [&](){
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        ++started;
        f2.wait();
    });
    while ( 1 != started) std::this_thread::yield();
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );

    // T1 enters the idle queue second (front)
    std::thread t1( [&](){
        boost::fibers::use_scheduling_algorithm< quiet_notify >( true);
        ++started;
        f1.wait();
    });
    while ( 2 != started) std::this_thread::yield();
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );

    std::promise< void > release;
    std::future< void > release_f = release.get_future();
    std::thread t0( [&](){
        boost::fibers::use_scheduling_algorithm< shared_work >( true);
        go_f.wait();
        // wake T1's main fiber; quiet_notify does not wake the thread itself
        p1.set_value();
        // S is pushed into the shared queue: wakes T1 (front of the idle queue)
        // and leaves T2 asleep
        boost::fibers::fiber( boost::fibers::launch::post, [&](){
            if ( ! set_p2.exchange( true) ) {
                p2.set_value();
            }
            ran = true;
        }).detach();
        // T0 does not run its dispatcher: S stays in the shared queue
        release_f.wait();
    });

    go.set_value();
    const clock_type::time_point end = deadline();
    while ( ! ran && clock_type::now() < end) {
        std::this_thread::sleep_for( std::chrono::milliseconds( 1) );
    }
    const bool resumed = ran;
    // unblock T0 and T2 also if the test failed
    release.set_value();
    if ( ! set_p2.exchange( true) ) {
        p2.set_value();
    }
    t0.join();
    t1.join();
    t2.join();
    BOOST_CHECK( resumed);
}

// all kinds of waiting operations
void test_stress() {
    constexpr int fibers = 32;
    constexpr int iterations = 200;
    int locked = 0;
    std::atomic< int > sum{ 0 };
    std::atomic< int > finished{ 0 };
    run< shared_work >( 4, true, [&](){
        boost::fibers::mutex mtx;
        boost::fibers::condition_variable cond;
        boost::fibers::buffered_channel< int > buffered{ 8 };
        boost::fibers::unbuffered_channel< int > unbuffered;
        std::vector< boost::fibers::fiber > producers;
        std::vector< boost::fibers::fiber > consumers;
        for ( int i = 0; i < fibers; ++i) {
            producers.emplace_back( [&,i](){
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
                }
                ++finished;
            });
            consumers.emplace_back( [&,i](){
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
    BOOST_CHECK_EQUAL( fibers, finished);
    BOOST_CHECK_EQUAL( fibers * iterations, locked);
    BOOST_CHECK_EQUAL( 2 * fibers * iterations, sum);
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: shared_work test suite");

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_migrate_polling) );
    test->add( BOOST_TEST_CASE( & test_migrate_suspending) );
    test->add( BOOST_TEST_CASE( & test_main_fiber_is_pinned) );
    test->add( BOOST_TEST_CASE( & test_timeout) );
    test->add( BOOST_TEST_CASE( & test_terminated_while_awakened) );
#if defined(BOOST_CONTEXT_MANAGE_EXCEPTION_STATE)
    test->add( BOOST_TEST_CASE( & test_exception) );
#endif
    test->add( BOOST_TEST_CASE( & test_no_starvation) );
    test->add( BOOST_TEST_CASE( & test_suspended_threads_are_resumed) );
    test->add( BOOST_TEST_CASE( & test_end_of_last_thread) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_without_its_fiber) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm) );
    test->add( BOOST_TEST_CASE( & test_installed_twice) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_while_others_are_busy) );
    test->add( BOOST_TEST_CASE( & test_leave_shared_fibers) );
    test->add( BOOST_TEST_CASE( & test_pinned_pick_wakes_idle_member) );
    test->add( BOOST_TEST_CASE( & test_stress) );
#endif

    return test;
}
