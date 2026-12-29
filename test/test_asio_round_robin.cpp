
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/chrono/duration.hpp>
#include <boost/chrono/thread_clock.hpp>
#include <boost/system/error_code.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>
#include <boost/fiber/asio/algo/round_robin.hpp>
#include <boost/fiber/asio/use_fiber.hpp>
#include <boost/fiber/detail/one_shot_event.hpp>

namespace asio = boost::asio;

using asio::ip::tcp;
using boost::fibers::asio::use_fiber;
using boost::system::error_code;

typedef boost::fibers::asio::algo::round_robin  round_robin;
typedef std::shared_ptr< asio::io_context >     io_context_ptr;
typedef std::chrono::milliseconds               ms;

// executes fn in a new thread, that means the thread has no scheduler yet
template< typename Fn >
void run( Fn fn) {
    io_context_ptr io_ctx = std::make_shared< asio::io_context >();
    std::thread([&io_ctx,&fn](){
        boost::fibers::use_scheduling_algorithm< round_robin >( io_ctx);
        fn( * io_ctx);
    }).join();
}

// CPU time consumed by the calling thread
boost::chrono::nanoseconds cpu_time() {
#if defined(BOOST_CHRONO_HAS_THREAD_CLOCK)
    return boost::chrono::thread_clock::now().time_since_epoch();
#else
    return boost::chrono::nanoseconds{ 0 };
#endif
}

std::thread::id thread_id() {
    return std::this_thread::get_id();
}

// the compiler must not assume that a fiber is always executed by the same thread
std::thread::id (* volatile current_thread_id)() = & thread_id;

bool is_busy( boost::fibers::fiber_error const& ex) {
    return std::errc::device_or_resource_busy == ex.code();
}

void test_echo() {
    static const int clients = 20;
    static const int messages = 50;
    int replies = 0;
    run([&replies]( asio::io_context & io_ctx){
        tcp::acceptor acceptor{ io_ctx, tcp::endpoint{ asio::ip::address_v4::loopback(), 0 } };
        const tcp::endpoint ep = acceptor.local_endpoint();
        boost::fibers::fiber server(
            boost::fibers::launch::post,
            [&acceptor](){
                std::vector< boost::fibers::fiber > sessions;
                for ( int i = 0; i < clients; ++i) {
                    tcp::socket s = acceptor.async_accept( use_fiber);
                    sessions.emplace_back(
                        boost::fibers::launch::post,
                        []( tcp::socket s){
                            char data[64];
                            for (;;) {
                                error_code ec;
                                const std::size_t n = s.async_read_some(
                                        asio::buffer( data), asio::redirect_error( use_fiber, ec) );
                                if ( ec) {
                                    // connection closed by client
                                    break;
                                }
                                asio::async_write( s, asio::buffer( data, n), use_fiber);
                            }
                        },
                        std::move( s) );
                }
                for ( boost::fibers::fiber & f : sessions) {
                    f.join();
                }
            });
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < clients; ++i) {
            fibers.emplace_back(
                boost::fibers::launch::post,
                [&io_ctx,ep,i,&replies](){
                    tcp::socket s{ io_ctx };
                    s.async_connect( ep, use_fiber);
                    for ( int j = 0; j < messages; ++j) {
                        const std::string msg = std::to_string( i) + "/" + std::to_string( j);
                        asio::async_write( s, asio::buffer( msg), use_fiber);
                        std::string reply( msg.size(), ' ');
                        asio::async_read( s, asio::buffer( & reply[0], reply.size() ), use_fiber);
                        if ( msg == reply) {
                            ++replies;
                        }
                    }
                });
        }
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
        server.join();
    });
    BOOST_CHECK_EQUAL( clients * messages, replies);
}

void test_remote_wakeup() {
    static const int count = 1000000;
    int received = 0;
    run([&received]( asio::io_context &){
        boost::fibers::buffered_channel< int > chan{ 16 };
        std::thread t([&chan](){
            for ( int i = 0; i < count; ++i) {
                chan.push( i);
            }
            chan.close();
        });
        int value = 0;
        while ( boost::fibers::channel_op_status::success == chan.pop( value) ) {
            if ( received == value) {
                ++received;
            }
        }
        t.join();
    });
    BOOST_CHECK_EQUAL( count, received);
}

void test_sleep() {
    std::chrono::steady_clock::duration elapsed{ 0 };
    run([&elapsed]( asio::io_context &){
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        boost::this_fiber::sleep_for( ms( 20) );
        elapsed = std::chrono::steady_clock::now() - start;
    });
    BOOST_CHECK( ms( 20) <= elapsed);
}

void test_stop() {
    int completed = 0;
    run([&completed]( asio::io_context & io_ctx){
        // stopped before the operation is started
        io_ctx.stop();
        asio::post( io_ctx, use_fiber);
        ++completed;
        // stopped while the thread is blocked
        std::thread t([&io_ctx](){
            std::this_thread::sleep_for( ms( 50) );
            io_ctx.stop();
        });
        asio::steady_timer timer{ io_ctx, ms( 100) };
        timer.async_wait( use_fiber);
        ++completed;
        t.join();
    });
    BOOST_CHECK_EQUAL( 2, completed);
}

void test_cancel() {
    error_code ec1, ec2;
    run([&ec1,&ec2]( asio::io_context & io_ctx){
        asio::steady_timer timer{ io_ctx, std::chrono::hours( 1) };
        // the handler is not executed before the fiber was suspended,
        // that means the operation is already started
        asio::post( io_ctx, [&timer](){ timer.cancel(); });
        timer.async_wait( asio::redirect_error( use_fiber, ec1) );

        asio::cancellation_signal sig;
        asio::post( io_ctx, [&sig](){ sig.emit( asio::cancellation_type::all); });
        timer.async_wait(
                asio::redirect_error( asio::bind_cancellation_slot( sig.slot(), use_fiber), ec2) );
    });
    BOOST_CHECK( asio::error::operation_aborted == ec1);
    BOOST_CHECK( asio::error::operation_aborted == ec2);
}

void test_exclusive_attach() {
    typedef boost::fibers::algo::algorithm::ptr_t   ptr_t;

    io_context_ptr io_ctx = std::make_shared< asio::io_context >();
    ptr_t algo{ new round_robin{ io_ctx } };
    BOOST_CHECK_EXCEPTION( ptr_t{ new round_robin{ io_ctx } }, boost::fibers::fiber_error, is_busy);
    algo.reset();
    BOOST_CHECK_NO_THROW( ptr_t{ new round_robin{ io_ctx } });
}

void test_reattach() {
    int completed = 0;
    io_context_ptr io_ctx = std::make_shared< asio::io_context >();
    for ( int i = 0; i < 2; ++i) {
        std::thread([io_ctx,&completed](){
            boost::fibers::use_scheduling_algorithm< round_robin >( io_ctx);
            asio::post( * io_ctx, use_fiber);
            ++completed;
        }).join();
    }
    BOOST_CHECK_EQUAL( 2, completed);
}

void test_foreign_io_context() {
    static const int count = 50000;
    io_context_ptr io_ctx[2] = {
        std::make_shared< asio::io_context >(), std::make_shared< asio::io_context >() };
    std::atomic< bool > finished[2] = { { false }, { false } };
    int resumed[2] = { 0, 0 };
    std::vector< std::thread > threads;
    for ( int i = 0; i < 2; ++i) {
        threads.emplace_back([&io_ctx,&finished,&resumed,i](){
            boost::fibers::use_scheduling_algorithm< round_robin >( io_ctx[i]);
            const std::thread::id id = current_thread_id();
            for ( int j = 0; j < count; ++j) {
                asio::post( * io_ctx[1 - i], use_fiber);
                if ( current_thread_id() == id) {
                    ++resumed[i];
                }
            }
            // The other thread still needs this io_context. Its last handler
            // that has resumed this fiber might be active too.
            finished[i] = true;
            while ( ! finished[1 - i]) {
                boost::this_fiber::sleep_for( ms( 1) );
            }
        });
    }
    for ( std::thread & t : threads) {
        t.join();
    }
    BOOST_CHECK_EQUAL( count, resumed[0]);
    BOOST_CHECK_EQUAL( count, resumed[1]);
}

void test_idle() {
    boost::chrono::nanoseconds consumed{ 0 };
    run([&consumed]( asio::io_context &){
        boost::fibers::promise< void > p;
        boost::fibers::future< void > f = p.get_future();
        std::thread t([&p](){
            std::this_thread::sleep_for( ms( 500) );
            p.set_value();
        });
        const boost::chrono::nanoseconds start = cpu_time();
        // no outstanding asynchronous operation
        f.wait();
        consumed = cpu_time() - start;
        t.join();
    });
    BOOST_CHECK( boost::chrono::milliseconds( 100) > consumed);
}

void test_drain() {
    bool completed = false;
    boost::chrono::nanoseconds consumed{ 0 };
    io_context_ptr io_ctx = std::make_shared< asio::io_context >();
    std::thread([&io_ctx,&completed,&consumed](){
        boost::fibers::use_scheduling_algorithm< round_robin >( io_ctx);
        {
            // On Windows another thread manages the timers. It can not start while this thread
            // waits for its fiber before it terminates.
            asio::steady_timer timer{ * io_ctx, ms( 1) };
            timer.async_wait( use_fiber);
        }
        // the thread terminates while the fiber is suspended
        boost::fibers::fiber(
            boost::fibers::launch::dispatch,
            [&io_ctx,&completed,&consumed](){
                asio::steady_timer timer{ * io_ctx, ms( 500) };
                const boost::chrono::nanoseconds start = cpu_time();
                timer.async_wait( use_fiber);
                consumed = cpu_time() - start;
                completed = true;
            }).detach();
#if ! defined(BOOST_WINDOWS)
        // the scheduler is the only owner
        io_ctx.reset();
#endif
    }).join();
    BOOST_CHECK( completed);
    BOOST_CHECK( boost::chrono::milliseconds( 100) > consumed);
}

void test_wakeup_during_poll() {
    static const int count = 70;
    int returned = 0;
    run([&returned]( asio::io_context & io_ctx){
        for ( int k = 0; k < count; ++k) {
            // depending on the count of context switches the handler is
            // executed by pick_next() or by suspend_until()
            for ( int i = 0; i < k; ++i) {
                boost::this_fiber::yield();
            }
            boost::fibers::detail::one_shot_event ev;
            // the fiber is already contained in the remote ready-queue if the
            // handler returns
            asio::post( io_ctx, [&ev](){
                std::thread([&ev](){ ev.signal(); }).join();
            });
            ev.wait();
            ++returned;
        }
    });
    BOOST_CHECK_EQUAL( count, returned);
}

void test_busy() {
    static const int count = 10000;
    int returned = 0;
    run([&returned]( asio::io_context & io_ctx){
        bool finished = false;
        // there is always a ready fiber
        boost::fibers::fiber busy(
            boost::fibers::launch::post,
            [&finished](){
                while ( ! finished) {
                    boost::this_fiber::yield();
                }
            });
        for ( int i = 0; i < count; ++i) {
            asio::post( io_ctx, use_fiber);
            ++returned;
        }
        finished = true;
        busy.join();
    });
    BOOST_CHECK_EQUAL( count, returned);
}

struct counted {
    static int  instances;

    counted() {
        ++instances;
    }

    ~counted() {
        --instances;
    }
};

int counted::instances = 0;

// the completion handlers share the fiber-specific data of the dispatcher-context
void test_handler_fss() {
    boost::fibers::fiber_specific_ptr< counted > ptr;
    int instances = 0;
    run([&ptr,&instances]( asio::io_context & io_ctx){
        for ( int i = 0; i < 2; ++i) {
            asio::post( io_ctx, [&ptr](){
                if ( nullptr == ptr.get() ) {
                    ptr.reset( new counted() );
                }
            });
        }
        asio::post( io_ctx, use_fiber);
        instances = counted::instances;
    });
    BOOST_CHECK_EQUAL( 1, instances);
    BOOST_CHECK_EQUAL( 0, counted::instances);
}

// there is always a ready handler
struct repost {
    asio::io_context    &   io_ctx;
    bool                &   finished;
    std::size_t         &   handlers;

    void operator()() {
        ++handlers;
        if ( ! finished) {
            asio::post( io_ctx, * this);
        }
    }
};

void test_fairness() {
    static const std::size_t count = 100;
    std::size_t yields = 0, handlers = 0;
    bool in_time = false;
    run([&yields,&handlers,&in_time]( asio::io_context & io_ctx){
        bool finished = false;
        boost::fibers::fiber busy(
            boost::fibers::launch::post,
            [&finished,&yields](){
                while ( ! finished) {
                    ++yields;
                    boost::this_fiber::yield();
                }
            });
        asio::post( io_ctx, repost{ io_ctx, finished, handlers });
        // it depends on the machine how long this takes
        const std::chrono::steady_clock::time_point end =
            std::chrono::steady_clock::now() + std::chrono::seconds( 10);
        asio::steady_timer timer{ io_ctx };
        do {
            timer.expires_after( ms( 10) );
            timer.async_wait( use_fiber);
            in_time = std::chrono::steady_clock::now() < end;
        } while ( in_time && ( count > yields || count > handlers) );
        finished = true;
        busy.join();
        // the last handler accesses variables of this function
        asio::post( io_ctx, use_fiber);
    });
    BOOST_CHECK( in_time);
    // The scheduler polls the io_context after 64 context switches and executes up to 64 completion
    // handlers: on each machine there are about two handlers per call of yield().
    BOOST_CHECK_LT( yields, 10 * handlers);
    BOOST_CHECK_LT( handlers, 10 * yields);
}

// Completion handlers are executed by the dispatcher-context, which must not be suspended.
// They can use operations that do not wait for another fiber, even if another thread uses
// the same object at this moment.
void test_handler_channel() {
    static const int count = 100000;
    boost::fibers::buffered_channel< int > chan{ 64 };
    std::int64_t sum = 0;
    std::thread consumer([&chan,&sum](){
        int i = 0;
        while ( boost::fibers::channel_op_status::success == chan.pop( i) ) {
            sum += i;
        }
    });
    run([&chan]( asio::io_context & io_ctx){
        int i = 0;
        boost::fibers::promise< void > finished;
        std::function< void() > handler = [&](){
            while ( i < count && boost::fibers::channel_op_status::success == chan.try_push( i) ) {
                ++i;
            }
            if ( i < count) {
                asio::post( io_ctx, handler);
            } else {
                chan.close();
                finished.set_value();
            }
        };
        asio::post( io_ctx, handler);
        finished.get_future().wait();
    });
    consumer.join();
    BOOST_CHECK_EQUAL( std::int64_t{ count } * ( count - 1) / 2, sum);
}

void test_handler_promise() {
    static const int count = 100000;
    std::vector< boost::fibers::promise< int > > promises( count);
    std::vector< boost::fibers::future< int > > futures;
    for ( boost::fibers::promise< int > & p : promises) {
        futures.push_back( p.get_future() );
    }
    std::int64_t sum = 0;
    std::thread consumer([&futures,&sum](){
        for ( boost::fibers::future< int > & f : futures) {
            sum += f.get();
        }
    });
    run([&promises]( asio::io_context & io_ctx){
        int i = 0;
        boost::fibers::promise< void > finished;
        std::function< void() > handler = [&](){
            promises[i].set_value( i);
            if ( ++i < count) {
                asio::post( io_ctx, handler);
            } else {
                finished.set_value();
            }
        };
        asio::post( io_ctx, handler);
        finished.get_future().wait();
    });
    consumer.join();
    BOOST_CHECK_EQUAL( std::int64_t{ count } * ( count - 1) / 2, sum);
}

// the thread that copies the value owns the lock of the channel for 50 ms
struct slow_copy {
    std::atomic< bool > *   copying{ nullptr };

    slow_copy() = default;

    explicit slow_copy( std::atomic< bool > & copying_) :
        copying{ & copying_ } {
    }

    slow_copy( slow_copy const& other) :
        copying{ other.copying } {
        if ( nullptr != copying) {
            * copying = true;
            std::this_thread::sleep_for( ms( 50) );
        }
    }

    slow_copy & operator=( slow_copy const&) = default;
};

template< typename Fn >
void check_locked_channel( Fn fn) {
    std::atomic< bool > copying{ false };
    boost::fibers::buffered_channel< slow_copy > chan{ 4 };
    std::thread producer([&chan,&copying](){
        const slow_copy value{ copying };
        chan.push( value);
    });
    run([&chan,&copying,&fn]( asio::io_context & io_ctx){
        boost::fibers::detail::one_shot_event ev;
        asio::post( io_ctx, [&](){
            while ( ! copying) {
                std::this_thread::yield();
            }
            fn( chan);
            ev.signal();
        });
        ev.wait();
    });
    producer.join();
}

void test_handler_locked_channel() {
    typedef boost::fibers::buffered_channel< slow_copy >    channel_type;
    boost::fibers::channel_op_status pushed = boost::fibers::channel_op_status::timeout;
    check_locked_channel([&pushed]( channel_type & chan){ pushed = chan.try_push( slow_copy{}); });
    BOOST_CHECK( boost::fibers::channel_op_status::success == pushed);
    boost::fibers::channel_op_status popped = boost::fibers::channel_op_status::timeout;
    check_locked_channel([&popped]( channel_type & chan){
        slow_copy value;
        popped = chan.try_pop( value);
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == popped);
    bool closed = false;
    check_locked_channel([&closed]( channel_type & chan){
        chan.close();
        closed = chan.is_closed();
    });
    BOOST_CHECK( closed);
}

template< typename Mutex >
void check_try_lock() {
    bool locked = true;
    run([&locked]( asio::io_context & io_ctx){
        Mutex mtx;
        mtx.lock();
        boost::fibers::detail::one_shot_event ev;
        asio::post( io_ctx, [&](){
            locked = mtx.try_lock();
            ev.signal();
        });
        ev.wait();
        mtx.unlock();
    });
    BOOST_CHECK( ! locked);
}

void test_handler_try_lock() {
    check_try_lock< boost::fibers::mutex >();
    check_try_lock< boost::fibers::timed_mutex >();
    check_try_lock< boost::fibers::recursive_mutex >();
    check_try_lock< boost::fibers::recursive_timed_mutex >();
}

// A completion handler replaces the scheduler that executes it. busy: a fiber is always
// ready, then the scheduler polls the io_context instead of waiting for a completion handler.
void check_handler_replaces_scheduler( bool busy) {
    bool replaced = false;
    bool resumed = false;
    run([&,busy]( asio::io_context & io_ctx){
        boost::fibers::fiber f( boost::fibers::launch::post, [&replaced,busy](){
            while ( busy && ! replaced) {
                boost::this_fiber::yield();
            }
        });
        asio::post( io_ctx, [&replaced](){
            boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
            replaced = true;
        });
        while ( ! replaced) {
            boost::this_fiber::sleep_for( ms( 1) );
        }
        f.join();
        // the former scheduler has been destroyed, the next one can drive the same io_context
        boost::this_fiber::sleep_for( ms( 1) );
        boost::fibers::use_scheduling_algorithm< round_robin >(
                io_context_ptr( & io_ctx, []( asio::io_context *){}) );
        asio::post( io_ctx, use_fiber);
        resumed = true;
    });
    BOOST_CHECK( resumed);
}

void test_handler_replaces_scheduler() {
    check_handler_replaces_scheduler( false);
    check_handler_replaces_scheduler( true);
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: asio round_robin test suite");

    test->add( BOOST_TEST_CASE( & test_echo) );
    test->add( BOOST_TEST_CASE( & test_remote_wakeup) );
    test->add( BOOST_TEST_CASE( & test_sleep) );
    test->add( BOOST_TEST_CASE( & test_stop) );
    test->add( BOOST_TEST_CASE( & test_cancel) );
    test->add( BOOST_TEST_CASE( & test_exclusive_attach) );
    test->add( BOOST_TEST_CASE( & test_reattach) );
    test->add( BOOST_TEST_CASE( & test_drain) );
    test->add( BOOST_TEST_CASE( & test_handler_fss) );
    test->add( BOOST_TEST_CASE( & test_foreign_io_context) );
    test->add( BOOST_TEST_CASE( & test_idle) );
    test->add( BOOST_TEST_CASE( & test_wakeup_during_poll) );
    test->add( BOOST_TEST_CASE( & test_busy) );
    test->add( BOOST_TEST_CASE( & test_fairness) );
    test->add( BOOST_TEST_CASE( & test_handler_channel) );
    test->add( BOOST_TEST_CASE( & test_handler_promise) );
    test->add( BOOST_TEST_CASE( & test_handler_locked_channel) );
    test->add( BOOST_TEST_CASE( & test_handler_try_lock) );
    test->add( BOOST_TEST_CASE( & test_handler_replaces_scheduler) );

    return test;
}
