
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Threads that use algo::shared_work execute the same fibers. A fiber migrates if it is resumed by
// another thread than the one that has suspended it. test_work_stealing.cpp includes this file:
// algo::work_stealing has to fulfill the same requirements.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <boost/config.hpp>
#include <boost/config/helper_macros.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

#if ! defined(BOOST_FIBERS_TEST_ALGORITHM)
# define BOOST_FIBERS_TEST_ALGORITHM    shared_work
#endif

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
typedef boost::fibers::algo::BOOST_FIBERS_TEST_ALGORITHM    pool_algorithm;
typedef std::chrono::steady_clock                           clock_type;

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
class slow_awakened : public pool_algorithm {
public:
    explicit slow_awakened( bool suspend) :
        pool_algorithm( suspend) {
    }

    void awakened( boost::fibers::context * ctx) noexcept override {
        const bool shared = ! ctx->is_context( boost::fibers::type::pinned_context);
        pool_algorithm::awakened( ctx);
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
    const clock_type::time_point end = deadline();
    boost::fibers::fiber blocker( boost::fibers::launch::dispatch, [&resumed,end](){
        while ( ! resumed && clock_type::now() < end) {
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
    run< pool_algorithm >( 2, suspend, [&](){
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
            boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

// The thread that has suspended a fiber still owns the spinlock of the wait operation, while another
// thread already wakes the fiber at its deadline.
class slow_suspended : public pool_algorithm {
public:
    explicit slow_suspended( bool suspend) :
        pool_algorithm( suspend) {
    }

    bool suspended_( boost::fibers::context * ctx) noexcept override {
        const bool shared = pool_algorithm::suspended_( ctx);
        if ( shared) {
            std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
        }
        return shared;
    }
};

// Uses the part of the stack again that was used by the function called before. Returns false if
// somebody else still writes to it.
BOOST_NOINLINE bool stack_is_intact() {
    volatile unsigned char buffer[2048];
    for ( volatile unsigned char & c : buffer) {
        c = 0xaa;
    }
    const clock_type::time_point end = clock_type::now() + std::chrono::milliseconds( 40);
    bool intact = true;
    while ( intact && clock_type::now() < end) {
        for ( volatile unsigned char & c : buffer) {
            intact = intact && 0xaa == c;
        }
    }
    return intact;
}

// the synchronization objects are local variables of fn
template< typename Fn >
BOOST_NOINLINE bool call( Fn & fn) {
    return fn();
}

template< typename Fn >
int count_timeouts( Fn fn) {
    int timeouts = 0;
    for ( int i = 0; i < 3; ++i) {
        if ( call( fn) && stack_is_intact() ) {
            ++timeouts;
        }
    }
    return timeouts;
}

// each operation that waits with a deadline
void test_deadline_while_thread_suspends() {
    const std::chrono::milliseconds ms{ 1 };
    std::vector< int > timeouts;
    run< slow_suspended >( 2, false, [&timeouts,ms](){
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::mutex mtx;
            boost::fibers::condition_variable cond;
            std::unique_lock< boost::fibers::mutex > lk( mtx);
            return boost::fibers::cv_status::timeout == cond.wait_for( lk, ms);
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::mutex mtx;
            boost::fibers::condition_variable_any cond;
            std::unique_lock< boost::fibers::mutex > lk( mtx);
            return boost::fibers::cv_status::timeout == cond.wait_for( lk, ms);
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::timed_mutex mtx;
            mtx.lock();
            const bool timeout = ! boost::fibers::async( boost::fibers::launch::dispatch, [&mtx,ms](){
                    return mtx.try_lock_for( ms);
                }).get();
            mtx.unlock();
            return timeout;
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::buffered_channel< int > chan( 2);
            int value = 0;
            return boost::fibers::channel_op_status::timeout == chan.pop_wait_for( value, ms);
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::unbuffered_channel< int > chan;
            int value = 0;
            return boost::fibers::channel_op_status::timeout == chan.pop_wait_for( value, ms);
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::unbuffered_channel< int > chan;
            return boost::fibers::channel_op_status::timeout == chan.push_wait_for( 1, ms);
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            boost::fibers::promise< void > p;
            return boost::fibers::future_status::timeout == p.get_future().wait_for( ms);
        }) );
        timeouts.push_back( count_timeouts( [ms](){
            // the stack of the fiber is unmapped after it has slept
            boost::fibers::fiber( boost::fibers::launch::post, std::allocator_arg,
                boost::fibers::protected_fixedsize_stack(), [ms](){ boost::this_fiber::sleep_for( ms); }).join();
            return true;
        }) );
    });
    BOOST_CHECK_EQUAL( 8u, timeouts.size() );
    for ( int n : timeouts) {
        BOOST_CHECK_EQUAL( 3, n);
    }
}

// The thread that passes a ready fiber to the other threads must not use its context any more: the
// fiber might terminate, and its stack, which contains the context, is unmapped.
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
    run< pool_algorithm >( 2, true, [&what](){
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
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

// The main fiber has not to wait until each of many ready fibers had its turn.
void test_turn_of_main_fiber() {
    static const int fibers = 256;
    int resumed = 0;
    std::thread( [&resumed](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        int count = 0;
        bool stop = false;
        std::vector< boost::fibers::fiber > v;
        for ( int i = 0; i < fibers; ++i) {
            v.emplace_back( boost::fibers::launch::post, [&count,&stop](){
                while ( ! stop) {
                    ++count;
                    boost::this_fiber::yield();
                }
            });
        }
        boost::this_fiber::yield();
        resumed = count;
        stop = true;
        for ( boost::fibers::fiber & f : v) {
            f.join();
        }
    }).join();
    BOOST_CHECK( 0 < resumed);
    BOOST_CHECK( fibers > resumed);
}

// counts how often a thread has no ready fiber
class counting : public pool_algorithm {
private:
    std::atomic< int >  &   count_;

public:
    explicit counting( std::atomic< int > & count) :
        count_( count) {
    }

    void suspend_until( clock_type::time_point const& time_point) noexcept override {
        ++count_;
        pool_algorithm::suspend_until( time_point);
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

// A terminating thread waits for its own fiber. It must not poll although a fiber of the pool has
// reached its deadline and the other threads are blocked.
void test_terminating_thread_does_not_poll() {
    std::atomic< int > count{ 0 };
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::promise< void > launched;
    std::promise< void > stop;
    std::thread other( [&launched,&stop](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::fiber( boost::fibers::launch::dispatch, [](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 50) );
        }).detach();
        launched.set_value();
        // blocks the thread
        stop.get_future().wait();
    });
    launched.get_future().wait();
    std::thread t( [&count,&f](){
        // already waits when the algorithm is installed: belongs to this thread
        boost::fibers::fiber( boost::fibers::launch::dispatch, [&f](){ f.wait(); }).detach();
        boost::fibers::use_scheduling_algorithm< counting >( std::ref( count) );
    });
    std::this_thread::sleep_for( std::chrono::milliseconds( 150) );
    const int n = count;
    p.set_value();
    t.join();
    stop.set_value();
    other.join();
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

// Each of two ready fibers needs a thread, but the thread that has launched them is blocked: the
// other threads must not remain suspended.
void test_suspended_threads_are_resumed() {
    int result = 0;
    run< pool_algorithm >( 3, true, [&result](){
        // the other threads run out of ready fibers
        std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
        result = blocking_fibers();
    });
    BOOST_CHECK_EQUAL( 2, result);
}

// needs more time until the thread is suspended, although it did not find a ready fiber
class slow_idle : public pool_algorithm {
public:
    explicit slow_idle( bool suspend) :
        pool_algorithm( suspend) {
    }

    void suspend_until( clock_type::time_point const& time_point) noexcept override {
        std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
        pool_algorithm::suspend_until( time_point);
    }
};

// One of the suspended threads was woken up in vain. Now it is suspended again, but it still finds one
// of the fibers: another thread has to resume the second one.
void test_suspended_threads_are_resumed_after_futile_search() {
    boost::fibers::promise< void > p;
    boost::fibers::shared_future< void > f = p.get_future().share();
    std::thread t1( [f](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

// The same for fibers that reach their deadline at the same time.
void test_suspended_threads_are_resumed_at_deadline() {
    static const int count = 4;
    int result = 0;
    run< pool_algorithm >( count, true, [&result](){
        std::atomic< int > running{ 0 };
        const clock_type::time_point end = deadline();
        const clock_type::time_point tp = clock_type::now() + std::chrono::milliseconds( 50);
        std::vector< boost::fibers::fiber > v;
        for ( int i = 0; i < count; ++i) {
            v.emplace_back( [&running,end,tp](){
                boost::this_fiber::sleep_until( tp);
                ++running;
                while ( count > running && clock_type::now() < end) {
                    std::this_thread::yield();
                }
            });
        }
        for ( boost::fibers::fiber & f : v) {
            f.join();
        }
        result = clock_type::now() < end ? running.load() : 0;
    });
    BOOST_CHECK_EQUAL( count, result);
}

// nobody else would execute the ready fibers
void test_end_of_last_thread() {
    std::atomic< int > count{ 0 };
    std::thread( [&count](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

// Executes a function in a new thread. The function must not refer to variables of the caller unless
// they outlive the thread.
//
// On Windows no other thread can start or end while a terminating thread waits for its fibers. If
// another thread is required in the meantime, then it must have been started before.
class observed_thread {
private:
    std::future< void >     ended_{};
    std::thread             t_{};

public:
    template< typename Fn >
    explicit observed_thread( Fn fn) {
        std::promise< void > ended;
        ended_ = ended.get_future();
        t_ = std::thread( [fn]( std::promise< void > p){
                std::thread( fn).join();
                p.set_value();
            },
            std::move( ended) );
    }

    // Returns false if the thread does not terminate in time, then it is detached.
    bool join() {
        const bool result = std::future_status::ready == ended_.wait_until( deadline() );
        if ( result) {
            t_.join();
        } else {
            t_.detach();
        }
        return result;
    }
};

template< typename Fn >
bool terminates( Fn fn) {
    return observed_thread( fn).join();
}

// The last fiber of a terminating thread is notified, but another thread takes it: the terminating
// thread must not wait for it. The fiber was suspended before the thread has used the algorithm,
// otherwise it would not belong to the terminating thread.
void test_end_of_thread_without_its_fiber() {
    boost::fibers::promise< void > stop;
    boost::fibers::future< void > stopped = stop.get_future();
    std::promise< void > joined;
    std::thread other( [&stopped,&joined](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( false);
        joined.set_value();
        stopped.wait();
    });
    joined.get_future().wait();
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::promise< void > waiting;
    std::atomic< bool > done{ false };
    observed_thread t( [&f,&waiting,&done](){
        boost::fibers::fiber( boost::fibers::launch::dispatch, [&f,&waiting,&done](){
            waiting.set_value();
            f.wait();
            done = true;
        }).detach();
        boost::fibers::use_scheduling_algorithm< slow_awakened >( true);
    });
    waiting.get_future().wait();
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
    p.set_value();
    BOOST_CHECK( t.join() );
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
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

std::atomic< int >  installed_twice{ 0 };

// the old and the new instance use the same queue
void test_installed_twice() {
    BOOST_CHECK( terminates( [](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 3; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [](){ ++installed_twice; });
        }
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
    }) );
    BOOST_CHECK_EQUAL( 3, installed_twice);
}

// A thread can leave the other threads although there are always ready fibers.
void test_end_of_thread_while_others_are_busy() {
    bool terminated = false;
    run< pool_algorithm >( 2, true, [&terminated](){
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
                boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

// A thread that uses another algorithm takes its main fiber along, but not the fibers that it
// shares with the other threads.
void test_leave_shared_fibers() {
    std::atomic< int > moved{ 0 };
    run< pool_algorithm >( 2, true, [&moved](){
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
            boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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
struct quiet_notify : pool_algorithm {
    explicit quiet_notify( bool suspend) :
        pool_algorithm( suspend) {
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
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        ++started;
        f2.wait();
    });
    while ( 1 != started) std::this_thread::yield();
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );

    // T1 enters the idle queue second (front). Its main fiber blocks the thread until S was executed.
    const clock_type::time_point end = deadline();
    std::thread t1( [&,end](){
        boost::fibers::use_scheduling_algorithm< quiet_notify >( true);
        ++started;
        // nobody might wake the thread if T2 was suspended later
        f1.wait_until( end);
        while ( ! ran && clock_type::now() < end) {
            std::this_thread::yield();
        }
    });
    while ( 2 != started) std::this_thread::yield();
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );

    std::promise< void > release;
    std::future< void > release_f = release.get_future();
    std::thread t0( [&](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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

// A thread terminates while its fiber A waits for fiber B. B is ready, but the only member that is
// left is blocked till the thread has terminated: the thread must not wait for A.
void test_end_of_thread_with_waiting_fiber( bool started) {
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    bool terminated = false;
    std::thread( [&terminated,count,started](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        terminated = terminates( [count,started](){
            boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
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
            if ( started) {
                boost::this_fiber::yield();
            }
        });
    }).join();
    BOOST_CHECK( terminated);
    // the last member has executed both fibers
    BOOST_CHECK_EQUAL( 2, * count);
}

void test_end_of_thread_with_waiting_fiber_started() {
    test_end_of_thread_with_waiting_fiber( true);
}

void test_end_of_thread_with_waiting_fiber_not_started() {
    test_end_of_thread_with_waiting_fiber( false);
}

// The fibers of another thread are ready while a thread terminates. After that they wait till the
// thread has terminated: the thread must not wait for them, even if one of its own fibers waits.
void test_end_of_thread_while_others_wait( bool own_fiber) {
    // the terminating thread outlives this function if the test fails
    struct state {
        std::atomic< int >                      running{ 0 };
        std::atomic< bool >                     leaving{ false };
        std::atomic< int >                      count{ 0 };
        boost::fibers::promise< void >          own{};
        boost::fibers::shared_future< void >    own_notified{ own.get_future().share() };
        boost::fibers::promise< void >          end{};
        boost::fibers::shared_future< void >    ended{ end.get_future().share() };
    };
    static const int fibers = 64;
    std::shared_ptr< state > s = std::make_shared< state >();
    std::thread other( [s](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        std::vector< boost::fibers::fiber > v;
        for ( int i = 0; i < fibers; ++i) {
            v.emplace_back( boost::fibers::launch::post, [s](){
                ++s->running;
                while ( ! s->leaving) {
                    boost::this_fiber::yield();
                }
                s->ended.wait();
            });
        }
        for ( boost::fibers::fiber & f : v) {
            f.join();
        }
        // the fiber of the terminating thread
        s->own_notified.wait();
    });
    while ( fibers != s->running) {
        std::this_thread::yield();
    }
    observed_thread t( [s,own_fiber](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        if ( own_fiber) {
            boost::fibers::fiber( boost::fibers::launch::dispatch, [s](){
                s->own_notified.wait();
                ++s->count;
            }).detach();
        }
        boost::this_fiber::sleep_for( std::chrono::milliseconds( 20) );
        s->leaving = true;
    });
    while ( ! s->leaving) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
    s->own.set_value();
    const bool terminated = t.join();
    s->end.set_value();
    other.join();
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( own_fiber ? 1 : 0, s->count);
}

void test_end_of_thread_while_others_wait_no_own_fiber() {
    test_end_of_thread_while_others_wait( false);
}

void test_end_of_thread_while_others_wait_own_fiber() {
    test_end_of_thread_while_others_wait( true);
}

// The thread that has executed a fiber at last is busy when the fiber is notified: another thread
// has to resume the fiber.
void test_notified_while_thread_is_busy() {
    std::atomic< bool > resumed{ false };
    bool in_time = false;
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::promise< void > waiting;
    boost::fibers::barrier b{ 2 };
    std::thread idle( [&b](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        b.wait();
    });
    std::thread busy( [&](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::fiber waits( boost::fibers::launch::dispatch, [&](){
            waiting.set_value();
            f.wait();
            resumed = true;
        });
        const clock_type::time_point end = deadline();
        while ( ! resumed && clock_type::now() < end) {
            std::this_thread::yield();
        }
        in_time = resumed;
        waits.join();
        b.wait();
    });
    waiting.get_future().wait();
    std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
    // this thread does not belong to the pool
    p.set_value();
    busy.join();
    idle.join();
    BOOST_CHECK( in_time);
}

// A thread is blocked until its ready fiber was executed. The other thread always has ready fibers,
// nevertheless it has to resume the fiber.
void test_blocked_thread_while_others_are_busy() {
    std::atomic< bool > resumed{ false };
    bool in_time = false;
    std::promise< void > busy;
    std::thread other( [&resumed,&busy](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        const clock_type::time_point end = deadline();
        std::vector< boost::fibers::fiber > v;
        for ( int i = 0; i < 4; ++i) {
            v.emplace_back( boost::fibers::launch::dispatch, [&resumed,end](){
                while ( ! resumed && clock_type::now() < end) {
                    boost::this_fiber::yield();
                }
            });
        }
        busy.set_value();
        for ( boost::fibers::fiber & f : v) {
            f.join();
        }
    });
    busy.get_future().wait();
    std::thread blocked( [&resumed,&in_time](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        const clock_type::time_point end = deadline() - std::chrono::seconds( 5);
        boost::fibers::fiber f( boost::fibers::launch::post, [&resumed](){ resumed = true; });
        while ( ! resumed && clock_type::now() < end) {
            std::this_thread::yield();
        }
        in_time = resumed;
        f.join();
    });
    blocked.join();
    other.join();
    BOOST_CHECK( in_time);
}

// A sleeping fiber reaches its deadline while its thread is busy. The other thread is already suspended when the
// fiber starts to wait. It might wait for a later deadline of another fiber.
void test_deadline_while_thread_is_busy( bool later_deadline) {
    std::atomic< bool > resumed{ false };
    bool in_time = false;
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    boost::fibers::barrier b{ 2 };
    std::thread idle( [&b](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        b.wait();
    });
    std::thread busy( [&,later_deadline](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
        const clock_type::time_point end = deadline();
        boost::fibers::fiber later( boost::fibers::launch::dispatch, [&f,later_deadline,end](){
            if ( later_deadline) {
                f.wait_until( end + std::chrono::seconds( 60) );
            }
        });
        std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
        boost::fibers::fiber sleeps( boost::fibers::launch::dispatch, [&resumed](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 10) );
            resumed = true;
        });
        while ( ! resumed && clock_type::now() < end) {
            std::this_thread::yield();
        }
        in_time = resumed;
        p.set_value();
        later.join();
        sleeps.join();
        b.wait();
    });
    busy.join();
    idle.join();
    BOOST_CHECK( in_time);
}

void test_deadline_while_thread_is_busy_no_other_deadline() {
    test_deadline_while_thread_is_busy( false);
}

void test_deadline_while_thread_is_busy_later_deadline() {
    test_deadline_while_thread_is_busy( true);
}

// Another thread leaves the pool while its fibers wait with a deadline: it neither waits for them
// nor takes them along, the remaining member has to wake them.
void test_leave_fibers_with_deadline( bool terminates_thread) {
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    std::shared_ptr< boost::fibers::promise< void > > p =
        std::make_shared< boost::fibers::promise< void > >();
    boost::fibers::shared_future< void > f = p->get_future().share();
    boost::fibers::promise< void > stop;
    boost::fibers::future< void > stopped = stop.get_future();
    std::promise< void > joined;
    std::thread other( [&stopped,&joined](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        joined.set_value();
        stopped.wait();
    });
    joined.get_future().wait();
    // the other thread is suspended
    std::this_thread::sleep_for( std::chrono::milliseconds( 50) );
    auto finished = [count](){
        const clock_type::time_point end = deadline();
        while ( 2 > * count && clock_type::now() < end) {
            std::this_thread::yield();
        }
        return 2 == * count;
    };
    std::atomic< bool > result{ false };
    const bool terminated = terminates( [f,p,count,finished,terminates_thread,&result](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::fiber( boost::fibers::launch::dispatch, [f,count](){
            f.wait_until( deadline() + std::chrono::seconds( 60) );
            ++*count;
        }).detach();
        boost::fibers::fiber( boost::fibers::launch::dispatch, [count](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 20) );
            ++*count;
        }).detach();
        if ( ! terminates_thread) {
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
            p->set_value();
            result = finished();
        }
    });
    BOOST_CHECK( terminated);
    if ( terminates_thread) {
        p->set_value();
        result = finished();
    }
    stop.set_value();
    other.join();
    BOOST_CHECK( result);
}

void test_end_of_thread_leaves_fibers_with_deadline() {
    test_leave_fibers_with_deadline( true);
}

void test_replaced_algorithm_leaves_fibers_with_deadline() {
    test_leave_fibers_with_deadline( false);
}

// The last member has to execute the fibers that other threads have left, also if they still wait
// when it terminates.
void test_end_of_last_thread_with_waiting_fibers() {
    static const int fibers = 8;
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    std::shared_ptr< boost::fibers::promise< void > > p =
        std::make_shared< boost::fibers::promise< void > >();
    boost::fibers::shared_future< void > f = p->get_future().share();
    std::promise< void > joined;
    std::promise< void > left;
    std::thread last( [&joined,&left](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        joined.set_value();
        // blocks the thread
        left.get_future().wait();
    });
    joined.get_future().wait();
    const bool terminated = terminates( [f,count](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        for ( int i = 0; i < fibers; ++i) {
            boost::fibers::fiber( boost::fibers::launch::dispatch, [f,count](){
                f.wait();
                ++*count;
            }).detach();
        }
    });
    left.set_value();
    std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
    p->set_value();
    last.join();
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( fibers, * count);
}

// The last member waits for a fiber, but it can terminate as soon as another thread has joined.
void test_last_thread_is_relieved() {
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    std::shared_ptr< boost::fibers::promise< void > > p =
        std::make_shared< boost::fibers::promise< void > >();
    boost::fibers::shared_future< void > f = p->get_future().share();
    std::shared_ptr< std::promise< void > > waiting = std::make_shared< std::promise< void > >();
    std::promise< void > started;
    std::promise< void > stop;
    std::thread other( [waiting,&started,&stop](){
        started.set_value();
        waiting->get_future().wait();
        std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        // blocks the thread
        stop.get_future().wait();
    });
    started.get_future().wait();
    const bool terminated = terminates( [f,count,waiting](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::fiber( boost::fibers::launch::dispatch, [f,count,waiting](){
            waiting->set_value();
            f.wait();
            ++*count;
        }).detach();
    });
    stop.set_value();
    p->set_value();
    other.join();
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( 1, * count);
}

// replaced by another algorithm as soon as the thread resumes, like by a completion handler
class replaced_after_suspend : public pool_algorithm {
private:
    bool    replaced_{ false };

public:
    replaced_after_suspend() :
        pool_algorithm( true) {
    }

    void suspend_until( clock_type::time_point const& time_point) noexcept override {
        pool_algorithm::suspend_until( time_point);
        if ( ! replaced_) {
            replaced_ = true;
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
        }
    }
};

// The last member uses another algorithm after a deadline was reached. The replaced one must not
// become responsible for the pool: a terminating thread has to execute the fiber that it adds.
void test_end_of_thread_after_last_member_was_replaced() {
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    std::shared_ptr< std::promise< void > > left = std::make_shared< std::promise< void > >();
    std::shared_ptr< std::promise< void > > replaced = std::make_shared< std::promise< void > >();
    std::promise< void > started;
    std::thread last( [left,replaced,&started](){
        started.set_value();
        left->get_future().wait();
        boost::fibers::use_scheduling_algorithm< replaced_after_suspend >();
        boost::fibers::fiber( boost::fibers::launch::dispatch, [](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 10) );
        }).join();
        replaced->set_value();
    });
    started.get_future().wait();
    const bool terminated = terminates( [count,left,replaced](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::fiber( boost::fibers::launch::post, [count,left,replaced](){
            // the main fiber has ended: this thread is not a member any more
            left->set_value();
            // blocks the thread
            replaced->get_future().wait();
            boost::fibers::fiber( boost::fibers::launch::post, [count](){ ++*count; }).detach();
        }).detach();
    });
    last.join();
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( 1, * count);
}

// A terminating thread wakes its sleeping fiber after all other threads have left: it has to
// execute the fiber itself. The fiber belongs to the thread, because it was suspended before the
// thread has used the algorithm.
void test_end_of_thread_with_sleeping_fiber() {
    std::atomic< int > count{ 0 };
    std::promise< void > joined;
    std::promise< void > left;
    std::thread other( [&joined,&left](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        joined.set_value();
        // blocks the thread
        left.get_future().wait();
        std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
    });
    joined.get_future().wait();
    std::thread t( [&count,&left](){
        boost::fibers::fiber( boost::fibers::launch::dispatch, [&count](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 100) );
            boost::this_fiber::yield();
            ++count;
        }).detach();
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        left.set_value();
    });
    other.join();
    t.join();
    BOOST_CHECK_EQUAL( 1, count);
}

// Allocates the stack of the dispatcher fiber. It is released after the thread has executed its
// last fiber, but the scheduler and its algorithm still exist.
class slow_stack {
private:
    boost::fibers::default_stack    stack_{};
    std::atomic< int >          &   count_;

public:
    explicit slow_stack( std::atomic< int > & count) :
        count_( count) {
    }

    boost::context::stack_context allocate() {
        return stack_.allocate();
    }

    void deallocate( boost::context::stack_context & sctx) noexcept {
        const clock_type::time_point end = deadline();
        while ( 0 == count_ && clock_type::now() < end) {
            std::this_thread::yield();
        }
        stack_.deallocate( sctx);
    }
};

// The same, but the last one of the other threads is still about to terminate.
void test_end_of_thread_with_sleeping_fiber_while_last_thread_ends() {
    std::atomic< int > count{ 0 };
    std::promise< void > joined;
    std::promise< void > left;
    std::thread other( [&count,&joined,&left](){
        boost::fibers::initialize_thread(
            new pool_algorithm( true),
            boost::fibers::make_stack_allocator_wrapper< slow_stack >( std::ref( count) ) );
        joined.set_value();
        // blocks the thread
        left.get_future().wait();
        std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
    });
    joined.get_future().wait();
    std::thread t( [&count,&left](){
        boost::fibers::fiber( boost::fibers::launch::dispatch, [&count](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 100) );
            ++count;
        }).detach();
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        left.set_value();
    });
    t.join();
    other.join();
    BOOST_CHECK_EQUAL( 1, count);
}

// The last member executes a fiber while another thread joins and leaves again. After that nobody
// else is left who could execute the fiber if it waits.
void test_wait_after_last_thread_was_relieved( bool terminates_thread) {
    std::atomic< int > count{ 0 };
    std::atomic< bool > go{ false };
    std::promise< void > ready;
    std::promise< void > started;
    std::promise< void > left;
    std::thread other( [&,terminates_thread](){
        ready.set_value();
        started.get_future().wait();
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::this_fiber::yield();
        if ( ! terminates_thread) {
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
            left.set_value();
        }
    });
    ready.get_future().wait();
    boost::fibers::promise< void > p;
    boost::fibers::future< void > f = p.get_future();
    std::thread t( [&](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::fiber( boost::fibers::launch::post, [&](){
            started.set_value();
            while ( ! go) {
                std::this_thread::yield();
            }
            f.wait();
            ++count;
        }).detach();
    });
    if ( terminates_thread) {
        other.join();
    } else {
        left.get_future().wait();
    }
    go = true;
    std::this_thread::sleep_for( std::chrono::milliseconds( 20) );
    p.set_value();
    t.join();
    if ( ! terminates_thread) {
        other.join();
    }
    BOOST_CHECK_EQUAL( 1, count);
}

void test_wait_after_last_thread_was_relieved_by_terminating_thread() {
    test_wait_after_last_thread_was_relieved( true);
}

void test_wait_after_last_thread_was_relieved_by_replaced_algorithm() {
    test_wait_after_last_thread_was_relieved( false);
}

// The only member uses another algorithm: it has to wake its fibers at their deadline.
void test_replaced_algorithm_with_deadlines() {
    std::atomic< int > slept{ 0 };
    std::atomic< int > timeouts{ 0 };
    std::atomic< int > notified{ 0 };
    std::thread( [&](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        boost::fibers::promise< void > p;
        boost::fibers::shared_future< void > f = p.get_future().share();
        boost::fibers::fiber f1( boost::fibers::launch::dispatch, [&slept](){
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 20) );
            ++slept;
        });
        auto wait_for = [&,f]( std::chrono::milliseconds timeout){
            if ( boost::fibers::future_status::timeout == f.wait_for( timeout) ) {
                ++timeouts;
            } else {
                ++notified;
            }
        };
        boost::fibers::fiber f2( boost::fibers::launch::dispatch, wait_for, std::chrono::milliseconds( 20) );
        boost::fibers::fiber f3( boost::fibers::launch::dispatch, wait_for, std::chrono::milliseconds( 60000) );
        boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
        f1.join();
        f2.join();
        p.set_value();
        f3.join();
    }).join();
    BOOST_CHECK_EQUAL( 1, slept);
    BOOST_CHECK_EQUAL( 1, timeouts);
    BOOST_CHECK_EQUAL( 1, notified);
}

// The only member uses another algorithm while another thread notifies its fibers: no fiber must
// get lost.
void test_replaced_algorithm_while_notified() {
    static const int max_rounds = 200;
    static const int fibers = 16;
    struct state {
        std::atomic< int >  rounds{ 0 };
        std::atomic< int >  count{ 0 };
    };
    std::shared_ptr< state > s = std::make_shared< state >();
    const bool terminated = terminates( [s](){
        // Each round starts a thread. If other processes use all CPUs, then a round might take a
        // second (Windows Server): the test must not depend on the number of rounds.
        const clock_type::time_point end = clock_type::now() + std::chrono::seconds( 3);
        do {
            boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
            std::vector< boost::fibers::promise< void > > promises( fibers);
            std::vector< boost::fibers::fiber > v;
            for ( boost::fibers::promise< void > & p : promises) {
                boost::fibers::shared_future< void > f = p.get_future().share();
                v.emplace_back( boost::fibers::launch::dispatch, [f,s](){
                    f.wait();
                    ++s->count;
                });
            }
            std::atomic< bool > go{ false };
            std::thread notifier( [&promises,&go](){
                while ( ! go);
                for ( boost::fibers::promise< void > & p : promises) {
                    p.set_value();
                }
            });
            go = true;
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
            for ( boost::fibers::fiber & f : v) {
                f.join();
            }
            notifier.join();
        } while ( max_rounds > ++s->rounds && clock_type::now() < end);
    });
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( s->rounds * fibers, s->count);
}

// The last member terminates and one of the remaining fibers replaces the algorithm: the thread
// still has to execute the waiting fiber of the pool.
void test_replaced_algorithm_at_end_of_last_thread() {
    std::shared_ptr< std::atomic< int > > count = std::make_shared< std::atomic< int > >( 0);
    const bool terminated = terminates( [count](){
        boost::fibers::use_scheduling_algorithm< pool_algorithm >( true);
        std::shared_ptr< boost::fibers::promise< void > > p =
            std::make_shared< boost::fibers::promise< void > >();
        boost::fibers::shared_future< void > f = p->get_future().share();
        boost::fibers::fiber( boost::fibers::launch::dispatch, [f,count](){
            f.wait();
            ++*count;
        }).detach();
        boost::fibers::fiber( boost::fibers::launch::post, [p,count](){
            // the main fiber has ended
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
            p->set_value();
            ++*count;
        }).detach();
    });
    BOOST_CHECK( terminated);
    BOOST_CHECK_EQUAL( 2, * count);
}

// all kinds of waiting operations
void test_stress() {
    constexpr int fibers = 32;
    constexpr int iterations = 200;
    int locked = 0;
    std::atomic< int > sum{ 0 };
    std::atomic< int > finished{ 0 };
    run< pool_algorithm >( 4, true, [&](){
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
        BOOST_TEST_SUITE("Boost.Fiber: " BOOST_STRINGIZE( BOOST_FIBERS_TEST_ALGORITHM) " test suite");

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_migrate_polling) );
    test->add( BOOST_TEST_CASE( & test_migrate_suspending) );
    test->add( BOOST_TEST_CASE( & test_main_fiber_is_pinned) );
    test->add( BOOST_TEST_CASE( & test_deadline_while_thread_suspends) );
    test->add( BOOST_TEST_CASE( & test_terminated_while_awakened) );
#if defined(BOOST_CONTEXT_MANAGE_EXCEPTION_STATE)
    test->add( BOOST_TEST_CASE( & test_exception) );
#endif
    test->add( BOOST_TEST_CASE( & test_no_starvation) );
    test->add( BOOST_TEST_CASE( & test_turn_of_main_fiber) );
    test->add( BOOST_TEST_CASE( & test_idle_thread_is_suspended) );
    test->add( BOOST_TEST_CASE( & test_terminating_thread_does_not_poll) );
    test->add( BOOST_TEST_CASE( & test_suspended_threads_are_resumed) );
    test->add( BOOST_TEST_CASE( & test_suspended_threads_are_resumed_after_futile_search) );
    test->add( BOOST_TEST_CASE( & test_suspended_threads_are_resumed_at_deadline) );
    test->add( BOOST_TEST_CASE( & test_end_of_last_thread) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_without_its_fiber) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm) );
    test->add( BOOST_TEST_CASE( & test_installed_twice) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_while_others_are_busy) );
    test->add( BOOST_TEST_CASE( & test_leave_shared_fibers) );
    test->add( BOOST_TEST_CASE( & test_pinned_pick_wakes_idle_member) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_with_waiting_fiber_started) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_with_waiting_fiber_not_started) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_while_others_wait_no_own_fiber) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_while_others_wait_own_fiber) );
    test->add( BOOST_TEST_CASE( & test_notified_while_thread_is_busy) );
    test->add( BOOST_TEST_CASE( & test_blocked_thread_while_others_are_busy) );
    test->add( BOOST_TEST_CASE( & test_deadline_while_thread_is_busy_no_other_deadline) );
    test->add( BOOST_TEST_CASE( & test_deadline_while_thread_is_busy_later_deadline) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_leaves_fibers_with_deadline) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm_leaves_fibers_with_deadline) );
    test->add( BOOST_TEST_CASE( & test_end_of_last_thread_with_waiting_fibers) );
    test->add( BOOST_TEST_CASE( & test_last_thread_is_relieved) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_after_last_member_was_replaced) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_with_sleeping_fiber) );
    test->add( BOOST_TEST_CASE( & test_end_of_thread_with_sleeping_fiber_while_last_thread_ends) );
#if ! defined(BOOST_WINDOWS)
    // the last member executes the fiber while it terminates: no other thread can terminate
    test->add( BOOST_TEST_CASE( & test_wait_after_last_thread_was_relieved_by_terminating_thread) );
#endif
    test->add( BOOST_TEST_CASE( & test_wait_after_last_thread_was_relieved_by_replaced_algorithm) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm_with_deadlines) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm_while_notified) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm_at_end_of_last_thread) );
    test->add( BOOST_TEST_CASE( & test_stress) );
#endif

    return test;
}
