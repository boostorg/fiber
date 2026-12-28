
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/condition_variable.hpp"

#include "boost/fiber/context.hpp"

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {

void
condition_variable_any::enqueue_( waiter & w) noexcept {
    detail::spinlock_lock lk{ splk_ };
    waiters_.push_back( w);
}

bool
condition_variable_any::dequeue_( waiter & w) noexcept {
    detail::spinlock_lock lk{ splk_ };
    if ( ! w.is_linked() ) {
        return false;
    }
    waiters_.erase( waiters_.iterator_to( w) );
    return true;
}

// Both functions own splk_ while they signal the event: a fiber that has reached its deadline
// calls dequeue_() and must not destroy its event before.

void
condition_variable_any::notify_one() noexcept {
    detail::spinlock_lock lk{ splk_ };
    if ( ! waiters_.empty() ) {
        waiter & w = waiters_.front();
        waiters_.pop_front();
        w.event.signal();
    }
}

void
condition_variable_any::notify_all() noexcept {
    detail::spinlock_lock lk{ splk_ };
    while ( ! waiters_.empty() ) {
        waiter & w = waiters_.front();
        waiters_.pop_front();
        w.event.signal();
    }
}

// In contrast to condition_variable_any the spinlock is owned until the fiber is suspended:
// mutex::unlock() does not suspend the fiber.

void
condition_variable::wait_( std::unique_lock< mutex > & lt) {
    context * active_ctx = context::active();
    // atomically call lt.unlock() and block on *this
    // store this fiber in waiting-queue
    detail::spinlock_lock lk{ wait_queue_splk_ };
    lt.unlock();
    wait_queue_.suspend_and_wait( lk, active_ctx);
    detail::relock( lt);
}

cv_status
condition_variable::wait_until_( std::unique_lock< mutex > & lt,
                                 std::chrono::steady_clock::time_point const& timeout_time) {
    context * active_ctx = context::active();
    // atomically call lt.unlock() and block on *this
    // store this fiber in waiting-queue
    detail::spinlock_lock lk{ wait_queue_splk_ };
    lt.unlock();
    const cv_status status = wait_queue_.suspend_and_wait_until( lk, active_ctx, timeout_time)
        ? cv_status::no_timeout
        : cv_status::timeout;
    detail::relock( lt);
    return status;
}

void
condition_variable::notify_one() noexcept {
    detail::spinlock_lock lk{ wait_queue_splk_ };
    wait_queue_.notify_one();
}

void
condition_variable::notify_all() noexcept {
    detail::spinlock_lock lk{ wait_queue_splk_ };
    wait_queue_.notify_all();
}

}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif
