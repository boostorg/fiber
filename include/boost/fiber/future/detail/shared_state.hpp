
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_DETAIL_SHARED_STATE_H
#define BOOST_FIBERS_DETAIL_SHARED_STATE_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <memory>
#include <type_traits>
#include <utility>

#include <boost/assert.hpp>
#include <boost/config.hpp>
#include <boost/core/launder.hpp>
#include <boost/intrusive_ptr.hpp>

#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/convert.hpp>
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/exceptions.hpp>
#include <boost/fiber/future/future_status.hpp>
#include <boost/fiber/waker.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace detail {

// The functions that store a result do not suspend the calling fiber. Therefore they can be
// called by a completion handler too, which is executed by the dispatcher-context.
class shared_state_base {
private:
    std::atomic< std::size_t >  use_count_{ 0 };
    // somebody stores or has stored the result
    std::atomic< bool >         reserved_{ false };
    // protects waiters_ and ready_, never owned while a value is copied or moved
    mutable spinlock            splk_{};
    mutable wait_queue          waiters_{};

    future_status wait_until_( std::chrono::steady_clock::time_point const& timeout_time) const {
        context * active_ctx = context::active();
        spinlock_lock lk{ splk_ };
        if ( ! ready_ && ! waiters_.suspend_and_wait_until( lk, active_ctx, timeout_time) ) {
            // the result might have been stored after the deadline
            lk.lock();
            if ( ! ready_) {
                return future_status::timeout;
            }
        }
        return future_status::ready;
    }

protected:
    bool                ready_{ false };
    std::exception_ptr  except_{};

    // First step of storing a result. The caller stores it without a lock, because copying
    // or moving a value might suspend the fiber.
    void reserve_() {
        if ( BOOST_UNLIKELY( reserved_.exchange( true, std::memory_order_acquire) ) ) {
            throw promise_already_satisfied{};
        }
    }

    // storing the result has failed
    void cancel_reservation_() noexcept {
        reserved_.store( false, std::memory_order_release);
    }

    // last step of storing a result
    void mark_ready_and_notify_() noexcept {
        // As soon as a waiting fiber is resumed, it can return and destroy the future and
        // the promise, but splk_ and waiters_ are still in use.
        intrusive_ptr< shared_state_base > guard{ this };
        spinlock_lock lk{ splk_ };
        ready_ = true;
        waiters_.notify_all();
    }

    virtual void deallocate_future() noexcept = 0;

public:
    shared_state_base() = default;

    virtual ~shared_state_base() = default;

    shared_state_base( shared_state_base const&) = delete;
    shared_state_base & operator=( shared_state_base const&) = delete;

    void owner_destroyed() {
        if ( ! reserved_.exchange( true, std::memory_order_acquire) ) {
            except_ = std::make_exception_ptr( broken_promise() );
            mark_ready_and_notify_();
        }
    }

    void set_exception( std::exception_ptr except) {
        reserve_();
        except_ = std::move( except);
        mark_ready_and_notify_();
    }

    std::exception_ptr get_exception_ptr() {
        wait();
        return except_;
    }

    void wait() const {
        context * active_ctx = context::active();
        spinlock_lock lk{ splk_ };
        if ( ! ready_) {
            // only resumed by mark_ready_and_notify_()
            waiters_.suspend_and_wait( lk, active_ctx);
        }
    }

    template< typename Rep, typename Period >
    future_status wait_for( std::chrono::duration< Rep, Period > const& timeout_duration) const {
        return wait_until_( detail::convert( timeout_duration) );
    }

    template< typename Clock, typename Duration >
    future_status wait_until( std::chrono::time_point< Clock, Duration > const& timeout_time) const {
        return wait_until_( detail::convert( timeout_time) );
    }

    friend inline
    void intrusive_ptr_add_ref( shared_state_base * p) noexcept {
        p->use_count_.fetch_add( 1, std::memory_order_relaxed);
    }

    friend inline
    void intrusive_ptr_release( shared_state_base * p) noexcept {
        if ( 1 == p->use_count_.fetch_sub( 1, std::memory_order_release) ) {
            std::atomic_thread_fence( std::memory_order_acquire);
            p->deallocate_future();
        }
    }
};

template< typename R >
class shared_state : public shared_state_base {
private:
    alignas(alignof( R)) unsigned char storage_[sizeof( R)]{};

    // Launder the pointer to the object placement-constructed in storage.
    R * get_value_ptr_() noexcept {
        return boost::core::launder(
                reinterpret_cast< R * >( std::addressof( storage_) ) );
    }

    template< typename U >
    void set_value_( U && value) {
        this->reserve_();
        try {
            ::new ( static_cast< void * >( std::addressof( storage_) ) ) R( std::forward< U >( value) );
        } catch (...) {
            this->cancel_reservation_();
            throw;
        }
        this->mark_ready_and_notify_();
    }

public:
    typedef intrusive_ptr< shared_state >    ptr_type;

    shared_state() = default;

    virtual ~shared_state() {
        if ( ready_ && ! except_) {
            get_value_ptr_()->~R();
        }
    }

    shared_state( shared_state const&) = delete;
    shared_state & operator=( shared_state const&) = delete;

    void set_value( R const& value) {
        set_value_( value);
    }

    void set_value( R && value) {
        set_value_( std::move( value) );
    }

    R & get() {
        this->wait();
        if ( except_) {
            std::rethrow_exception( except_);
        }
        return * get_value_ptr_();
    }
};

template< typename R >
class shared_state< R & > : public shared_state_base {
private:
    R   *   value_{ nullptr };

public:
    typedef intrusive_ptr< shared_state >    ptr_type;

    shared_state() = default;

    virtual ~shared_state() = default;

    shared_state( shared_state const&) = delete;
    shared_state & operator=( shared_state const&) = delete;

    void set_value( R & value) {
        this->reserve_();
        value_ = std::addressof( value);
        this->mark_ready_and_notify_();
    }

    R & get() {
        this->wait();
        if ( except_) {
            std::rethrow_exception( except_);
        }
        return * value_;
    }
};

template<>
class shared_state< void > : public shared_state_base {
public:
    typedef intrusive_ptr< shared_state >    ptr_type;

    shared_state() = default;

    virtual ~shared_state() = default;

    shared_state( shared_state const&) = delete;
    shared_state & operator=( shared_state const&) = delete;

    inline
    void set_value() {
        this->reserve_();
        this->mark_ready_and_notify_();
    }

    inline
    void get() {
        this->wait();
        if ( except_) {
            std::rethrow_exception( except_);
        }
    }
};

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_DETAIL_SHARED_STATE_H
