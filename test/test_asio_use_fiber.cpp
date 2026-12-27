
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <chrono>
#include <exception>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/async_result.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>
#include <boost/fiber/asio/use_fiber.hpp>

namespace asio = boost::asio;

using boost::fibers::asio::use_fiber;
using boost::fibers::asio::use_fiber_t;
using boost::system::error_code;
using boost::system::system_error;

typedef std::chrono::milliseconds   ms;

// the io_context is run by another thread
class io_thread {
private:
    asio::io_context                                                io_ctx_{};
    asio::executor_work_guard< asio::io_context::executor_type >    work_;
    std::thread                                                     thread_;

public:
    io_thread() :
        work_{ asio::make_work_guard( io_ctx_) },
        thread_{ [this](){ io_ctx_.run(); } } {
    }

    ~io_thread() {
        io_ctx_.stop();
        thread_.join();
    }

    asio::io_context & io_ctx() noexcept {
        return io_ctx_;
    }
};

// Cancellation has no effect as long as the operation was not started: the
// io_context is blocked till fn has suspended the calling fiber.
template< typename Fn >
void cancel_started( asio::io_context & io_ctx, Fn fn) {
    std::promise< void > suspended;
    std::future< void > f{ suspended.get_future() };
    asio::post( io_ctx, [&f](){ f.wait(); });
    boost::fibers::fiber other(
        boost::fibers::launch::post,
        [&suspended](){ suspended.set_value(); });
    fn();
    other.join();
}

// asynchronous operation with the completion signature Signature
template< typename Signature, typename Initiation, typename ... Args >
typename asio::async_result< use_fiber_t, Signature >::return_type
async_op( Initiation initiation, Args && ... args) {
    return asio::async_initiate< use_fiber_t const, Signature >(
            initiation, use_fiber, std::forward< Args >( args) ... );
}

struct invoke_handler {
    template< typename Handler, typename ... Args >
    void operator()( Handler && handler, Args && ... args) {
        handler( std::forward< Args >( args) ... );
    }
};

struct throw_exception {
    template< typename Handler >
    void operator()( Handler &&) {
        throw std::runtime_error{ "abc" };
    }
};

bool is_aborted( system_error const& ex) {
    return asio::error::operation_aborted == ex.code();
}

void test_result() {
    std::unique_ptr< int > p = async_op< void( error_code, std::unique_ptr< int >) >(
            invoke_handler{}, error_code{}, std::unique_ptr< int >{ new int{ 7 } });
    BOOST_REQUIRE( p);
    BOOST_CHECK_EQUAL( 7, * p);

    std::tuple< int, std::string > t = async_op< void( error_code, int, std::string) >(
            invoke_handler{}, error_code{}, 7, std::string{ "abc" });
    BOOST_CHECK_EQUAL( 7, std::get< 0 >( t) );
    BOOST_CHECK_EQUAL( "abc", std::get< 1 >( t) );

    // without disposition
    int i = async_op< void( int) >( invoke_handler{}, 7);
    BOOST_CHECK_EQUAL( 7, i);
}

void test_early_completion() {
    const int count = 100000;
    int returned = 0;
    io_thread io;
    for ( int i = 0; i < count; ++i) {
        asio::post( io.io_ctx(), use_fiber);
        ++returned;
    }
    BOOST_CHECK_EQUAL( count, returned);
}

void test_error() {
    // operation was cancelled
    {
        io_thread io;
        asio::steady_timer timer{ io.io_ctx(), std::chrono::hours( 1) };
        cancel_started( io.io_ctx(), [&timer](){
            BOOST_CHECK_EXCEPTION(
                    timer.async_wait( asio::cancel_after( ms( 5), use_fiber) ),
                    system_error, is_aborted);
        });
    }
    // handler was destroyed without having been invoked
    {
        std::unique_ptr< asio::io_context > io_ctx{ new asio::io_context };
        boost::fibers::fiber f(
            boost::fibers::launch::post,
            [&io_ctx](){ io_ctx.reset(); });
        BOOST_CHECK_EXCEPTION( asio::post( * io_ctx, use_fiber), system_error, is_aborted);
        f.join();
    }
    // disposition is an exception_ptr
    BOOST_CHECK_THROW(
            async_op< void( std::exception_ptr) >(
                invoke_handler{}, std::make_exception_ptr( std::logic_error{ "abc" }) ),
            std::logic_error);
    // initiating function has thrown
    BOOST_CHECK_THROW( async_op< void( error_code) >( throw_exception{}), std::runtime_error);
}

void test_token_adapters() {
    io_thread io;
    asio::steady_timer timer{ io.io_ctx(), std::chrono::hours( 1) };

    error_code ec;
    cancel_started( io.io_ctx(), [&timer,&ec](){
        timer.async_wait( asio::redirect_error( asio::cancel_after( ms( 5), use_fiber), ec) );
    });
    BOOST_CHECK( asio::error::operation_aborted == ec);

    std::tuple< error_code > t;
    cancel_started( io.io_ctx(), [&timer,&t](){
        t = timer.async_wait( asio::as_tuple( asio::cancel_after( ms( 5), use_fiber) ) );
    });
    BOOST_CHECK( asio::error::operation_aborted == std::get< 0 >( t) );
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: asio use_fiber test suite");

    test->add( BOOST_TEST_CASE( & test_result) );
    test->add( BOOST_TEST_CASE( & test_early_completion) );
    test->add( BOOST_TEST_CASE( & test_error) );
    test->add( BOOST_TEST_CASE( & test_token_adapters) );

    return test;
}
