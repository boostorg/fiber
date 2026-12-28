
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_CONDITION_VARIABLE_H
#define BOOST_FIBERS_CONDITION_VARIABLE_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>

#include <boost/assert.hpp>
#include <boost/config.hpp>
#include <boost/context/detail/config.hpp>
#include <boost/intrusive/list.hpp>

#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/convert.hpp>
#include <boost/fiber/detail/one_shot_event.hpp>
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/exceptions.hpp>
#include <boost/fiber/mutex.hpp>
#include <boost/fiber/operations.hpp>
#include <boost/fiber/waker.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

#ifdef _MSC_VER
# pragma warning(push)
# pragma warning(disable:4251)
#endif

namespace boost {
namespace fibers {

enum class cv_status {
    no_timeout = 1,
    timeout
};

namespace detail {

// relocks the lock of the application before a wait operation returns
template< typename LockType >
void relock( LockType & lt) {
    try {
        lt.lock();
#if defined(BOOST_CONTEXT_HAS_CXXABI_H)
    } catch ( abi::__forced_unwind const&) {
        throw;
#endif
    } catch (...) {
        std::terminate();
    }
}

}

class BOOST_FIBERS_DECL condition_variable_any {
private:
    // lives on the stack of a waiting fiber
    struct waiter : public intrusive::list_base_hook<> {
        detail::one_shot_event  event{};
    };
    typedef intrusive::list<
        waiter,
        intrusive::constant_time_size< false >
    >                           waiter_queue_type;

    // protects waiters_, not owned while the lock of the application is unlocked
    detail::spinlock    splk_{};
    waiter_queue_type   waiters_{};

    void enqueue_( waiter &) noexcept;

    // returns false if the waiter was already notified
    bool dequeue_( waiter &) noexcept;

    // Unlocking a user-defined lock might suspend the fiber. If it is notified meanwhile, its
    // event stores the notification, thus the next wait operation of the event returns
    // immediately.
    template< typename LockType >
    void enqueue_and_unlock_( waiter & w, LockType & lt) {
        enqueue_( w);
        try {
            lt.unlock();
        } catch (...) {
            if ( ! dequeue_( w) ) {
                // this fiber does not consume the notification
                notify_one();
            }
            throw;
        }
    }

public:
    condition_variable_any() = default;

    ~condition_variable_any() {
        BOOST_ASSERT( waiters_.empty() );
    }

    condition_variable_any( condition_variable_any const&) = delete;
    condition_variable_any & operator=( condition_variable_any const&) = delete;

    void notify_one() noexcept;

    void notify_all() noexcept;

    template< typename LockType >
    void wait( LockType & lt) {
        waiter w;
        // atomically call lt.unlock() and block on *this
        enqueue_and_unlock_( w, lt);
        w.event.wait();
        detail::relock( lt);
    }

    template< typename LockType, typename Pred >
    void wait( LockType & lt, Pred pred) {
        while ( ! pred() ) {
            wait( lt);
        }
    }

    template< typename LockType, typename Clock, typename Duration >
    cv_status wait_until( LockType & lt, std::chrono::time_point< Clock, Duration > const& timeout_time_) {
        std::chrono::steady_clock::time_point timeout_time = detail::convert( timeout_time_);
        waiter w;
        // atomically call lt.unlock() and block on *this
        enqueue_and_unlock_( w, lt);
        // notify_one() might have selected this fiber after the deadline: then it is not a
        // timeout, because the notification does not reach any other fiber
        const cv_status status = ! w.event.wait_until( timeout_time) && dequeue_( w)
            ? cv_status::timeout
            : cv_status::no_timeout;
        detail::relock( lt);
        return status;
    }

    template< typename LockType, typename Clock, typename Duration, typename Pred >
    bool wait_until( LockType & lt,
                     std::chrono::time_point< Clock, Duration > const& timeout_time, Pred pred) {
        while ( ! pred() ) {
            if ( cv_status::timeout == wait_until( lt, timeout_time) ) {
                return pred();
            }
        }
        return true;
    }

    template< typename LockType, typename Rep, typename Period >
    cv_status wait_for( LockType & lt, std::chrono::duration< Rep, Period > const& timeout_duration) {
        return wait_until( lt, detail::convert( timeout_duration) );
    }

    template< typename LockType, typename Rep, typename Period, typename Pred >
    bool wait_for( LockType & lt, std::chrono::duration< Rep, Period > const& timeout_duration, Pred pred) {
        return wait_until( lt, detail::convert( timeout_duration), pred);
    }
};

class BOOST_FIBERS_DECL condition_variable {
private:
    detail::spinlock    wait_queue_splk_{};
    wait_queue          wait_queue_{};

    void wait_( std::unique_lock< mutex > &);

    cv_status wait_until_( std::unique_lock< mutex > &,
                           std::chrono::steady_clock::time_point const&);

public:
    condition_variable() = default;

    ~condition_variable() {
        BOOST_ASSERT( wait_queue_.empty() );
    }

    condition_variable( condition_variable const&) = delete;
    condition_variable & operator=( condition_variable const&) = delete;

    void notify_one() noexcept;

    void notify_all() noexcept;

    void wait( std::unique_lock< mutex > & lt) {
        // pre-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
        wait_( lt);
        // post-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
    }

    template< typename Pred >
    void wait( std::unique_lock< mutex > & lt, Pred pred) {
        // pre-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
        while ( ! pred() ) {
            wait_( lt);
        }
        // post-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
    }

    template< typename Clock, typename Duration >
    cv_status wait_until( std::unique_lock< mutex > & lt,
                          std::chrono::time_point< Clock, Duration > const& timeout_time) {
        // pre-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
        cv_status result = wait_until_( lt, detail::convert( timeout_time) );
        // post-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
        return result;
    }

    template< typename Clock, typename Duration, typename Pred >
    bool wait_until( std::unique_lock< mutex > & lt,
                     std::chrono::time_point< Clock, Duration > const& timeout_time, Pred pred) {
        // pre-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
        bool result = pred();
        while ( ! result) {
            const cv_status status = wait_until_( lt, detail::convert( timeout_time) );
            result = pred();
            if ( cv_status::timeout == status) {
                break;
            }
        }
        // post-condition
        BOOST_ASSERT( lt.owns_lock() );
        BOOST_ASSERT( context::active() == lt.mutex()->owner_);
        return result;
    }

    template< typename Rep, typename Period >
    cv_status wait_for( std::unique_lock< mutex > & lt,
                        std::chrono::duration< Rep, Period > const& timeout_duration) {
        return wait_until( lt, detail::convert( timeout_duration) );
    }

    template< typename Rep, typename Period, typename Pred >
    bool wait_for( std::unique_lock< mutex > & lt,
                   std::chrono::duration< Rep, Period > const& timeout_duration, Pred pred) {
        return wait_until( lt, detail::convert( timeout_duration), pred);
    }
};

}}

#ifdef _MSC_VER
# pragma warning(pop)
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_CONDITION_VARIABLE_H
