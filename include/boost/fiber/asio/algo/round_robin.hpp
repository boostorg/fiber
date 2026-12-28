//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_ASIO_ALGO_ROUND_ROBIN_H
#define BOOST_FIBERS_ASIO_ALGO_ROUND_ROBIN_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <system_error>
#include <utility>

#include <boost/asio/execution_context.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/assert.hpp>
#include <boost/config.hpp>

#include <boost/fiber/algo/round_robin.hpp>
#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/exceptions.hpp>
#include <boost/fiber/type.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace asio {
namespace detail {

// template, because C++11 has no inline variables
template< typename T >
struct service_id {
    static boost::asio::execution_context::id   id;
};

template< typename T >
boost::asio::execution_context::id service_id< T >::id;

// Owned by the io_context, therefore a queued wake handler never outlives it.
class scheduler_service : public boost::asio::execution_context::service,
                          public service_id< scheduler_service > {
private:
    void shutdown() noexcept override {
    }

public:
    // a scheduler drives the io_context
    std::atomic< bool >     attached{ false };
    // a wake handler is queued
    std::atomic< bool >     wake_pending{ false };
    // a wake handler was executed, only accessed by the thread that drives
    // the io_context
    bool                    woken{ false };

    explicit scheduler_service( boost::asio::execution_context & ctx) :
        boost::asio::execution_context::service( ctx) {
    }
};

}

namespace algo {

// Proactor pattern: the io_context is the proactor and the scheduler provides
// the thread. poll_() and suspend_until() run the event loop, which invokes
// the completion handlers.
//
// Thread Confinement pattern: only the thread that owns the scheduler drives
// the io_context. picked_, running_ and scheduler_service::woken are confined
// to this thread, therefore they need no synchronization.
class round_robin : public boost::fibers::algo::round_robin {
private:
    typedef boost::fibers::algo::round_robin            base_type;
    typedef boost::asio::executor_work_guard<
        boost::asio::io_context::executor_type >        work_type;

    // max. count of context switches between two polls and
    // max. count of completion handlers executed by one poll
    static constexpr std::size_t                        budget = 64;

    std::shared_ptr< boost::asio::io_context >          io_ctx_;
    asio::detail::scheduler_service                 &   svc_;
    work_type                                           work_;
    std::size_t                                         picked_{ 0 };
    bool                                                running_{ false };

    // io_context::stop() ends a pending wait, but must not freeze the fibers
    void restart_if_stopped_( std::size_t handlers) {
        if ( 0 == handlers && io_ctx_->stopped() ) {
            io_ctx_->restart();
        }
    }

    void poll_() {
        std::size_t n = 0;
        running_ = true;
        while ( n < budget && 0 != io_ctx_->poll_one() ) {
            ++n;
        }
        running_ = false;
        picked_ = 0;
        restart_if_stopped_( n);
    }

public:
    // notify() posts from other threads: the io_context must not be constructed
    // with BOOST_ASIO_CONCURRENCY_HINT_UNSAFE.
    // The scheduler releases the io_context at thread exit. Except for the main
    // thread, Windows holds the loader lock at this point, but ~io_context() joins
    // the thread that manages the timers: another owner has to destroy the
    // io_context.
    explicit round_robin( std::shared_ptr< boost::asio::io_context > io_ctx) :
        io_ctx_{ std::move( io_ctx) },
        svc_( boost::asio::use_service< asio::detail::scheduler_service >( * io_ctx_) ),
        work_{ boost::asio::make_work_guard( * io_ctx_) } {
        // Thread Confinement pattern: reject a second scheduler, it would drive
        // the io_context in another thread
        if ( svc_.attached.exchange( true, std::memory_order_acquire) ) {
            throw fiber_error{ std::make_error_code( std::errc::device_or_resource_busy),
                               "boost fiber: io_context is already driven by another scheduler" };
        }
    }

    round_robin( round_robin const&) = delete;
    round_robin & operator=( round_robin const&) = delete;

    // not inlined: gcc emits false array-bounds warnings if algo::round_robin
    // is used by the same translation unit
    BOOST_NOINLINE ~round_robin() {
        svc_.attached.store( false, std::memory_order_release);
    }

    context * pick_next() noexcept override {
        BOOST_ASSERT_MSG( ! running_ || ! context::active()->is_context( type::dispatcher_context),
                          "completion handler must not suspend");
        // Thread Confinement pattern, narrowed to one context of the thread:
        // only the dispatcher-context executes completion handlers. Any other
        // context might hold a spinlock while it looks for its successor.
        if ( budget <= ++picked_ &&
             context::active()->is_context( type::dispatcher_context) ) {
            poll_();
        }
        return base_type::pick_next();
    }

    void suspend_until( std::chrono::steady_clock::time_point const& time_point) noexcept override {
        // scheduler::dispatch() empties the remote ready-queue before it calls
        // pick_next(). If poll_() has consumed the wake handler, then the
        // remote ready-queue might be filled again: return without blocking.
        if ( ! svc_.woken) {
            running_ = true;
            const std::size_t n = (std::chrono::steady_clock::time_point::max)() == time_point
                ? io_ctx_->run_one()
                : io_ctx_->run_one_until( time_point);
            running_ = false;
            picked_ = 0;
            restart_if_stopped_( n);
        }
        svc_.woken = false;
    }

    // Thread Confinement pattern: called by another thread, after it has pushed
    // a fiber to the remote ready-queue of the scheduler. The posted handler
    // informs the owning thread, which is the only one that accesses woken.
    void notify() noexcept override {
        if ( ! svc_.wake_pending.exchange( true, std::memory_order_acq_rel) ) {
            asio::detail::scheduler_service * svc = & svc_;
            boost::asio::post( * io_ctx_, [svc]() noexcept {
                svc->wake_pending.store( false, std::memory_order_release);
                svc->woken = true;
            });
        }
    }
};

}}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_ASIO_ALGO_ROUND_ROBIN_H
