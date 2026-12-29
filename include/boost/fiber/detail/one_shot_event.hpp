//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_DETAIL_ONE_SHOT_EVENT_H
#define BOOST_FIBERS_DETAIL_ONE_SHOT_EVENT_H

#include <chrono>

#include <boost/assert.hpp>
#include <boost/config.hpp>

#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/type.hpp>
#include <boost/fiber/waker.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace detail {

// One waiting fiber, one signal from any thread. Might live on the stack of
// the waiting fiber: signal() does not access the event after the fiber was
// allowed to return from wait().
class one_shot_event {
private:
    spinlock    splk_{};
    waker       waker_{};
    bool        waiting_{ false };
    bool        signaled_{ false };

public:
    one_shot_event() = default;

    one_shot_event( one_shot_event const&) = delete;
    one_shot_event & operator=( one_shot_event const&) = delete;

    void wait() noexcept {
        context * active_ctx = context::active();
        BOOST_ASSERT_MSG( ! active_ctx->is_context( type::dispatcher_context),
                          "dispatcher-context must not be suspended");
        spinlock_lock lk{ splk_ };
        BOOST_ASSERT( ! waiting_);
        if ( ! signaled_) {
            waker_ = active_ctx->create_waker();
            waiting_ = true;
            // unlocks lk after the switch to the next context
            active_ctx->suspend( lk);
        }
    }

    // Returns false if the deadline was reached before signal() was called. In this case the
    // caller has to ensure that nobody executes signal() before it destroys the event.
    bool wait_until( std::chrono::steady_clock::time_point const& timeout_time) noexcept {
        context * active_ctx = context::active();
        BOOST_ASSERT_MSG( ! active_ctx->is_context( type::dispatcher_context),
                          "dispatcher-context must not be suspended");
        spinlock_lock lk{ splk_ };
        BOOST_ASSERT( ! waiting_);
        if ( signaled_) {
            return true;
        }
        waker_ = active_ctx->create_waker();
        waiting_ = true;
        // unlocks lk after the switch to the next context
        if ( active_ctx->wait_until( timeout_time, lk, waker( waker_) ) ) {
            return true;
        }
        // The deadline might have been reached before the thread that has suspended this fiber has
        // unlocked lk: *this must not be destroyed before.
        lk.lock();
        return false;
    }

    void signal() noexcept {
        spinlock_lock lk{ splk_ };
        BOOST_ASSERT( ! signaled_);
        signaled_ = true;
        if ( waiting_) {
            waker w{ waker_ };
            lk.unlock();
            // the fiber might return from wait() and destroy *this
            w.wake();
        }
    }
};

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_DETAIL_ONE_SHOT_EVENT_H
