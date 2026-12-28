
//          Copyright Oliver Kowalke 2016.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_UNBUFFERED_CHANNEL_H
#define BOOST_FIBERS_UNBUFFERED_CHANNEL_H

#include <chrono>
#include <memory>
#include <type_traits>
#include <utility>

#include <boost/config.hpp>

#include <boost/fiber/channel_op_status.hpp>
#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/channel_iterator.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/convert.hpp>
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/exceptions.hpp>
#include <boost/fiber/waker.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {

template< typename T >
class unbuffered_channel {
public:
    using value_type = typename std::remove_reference<T>::type;

private:
    // Lives on the stack of a producer. A consumer accesses it after it has claimed the
    // producer: then neither a timeout nor close() can resume the producer.
    struct slot {
        value_type  *   value;
        waker           w{};
        bool            consumed{ false };

        explicit slot( value_type & value_) noexcept :
            value{ std::addressof( value_) } {
        }
    };

    // resumes a claimed producer, even if the move operation of the value has thrown
    struct resume_producer {
        slot    *   s;

        ~resume_producer() {
            s->consumed = true;
            // last access: the resumed producer destroys the slot
            s->w.schedule();
        }
    };

    // protects the other members, it is not owned while a value is moved
    mutable detail::spinlock    splk_{};
    wait_queue                  waiting_producers_{};
    wait_queue                  waiting_consumers_{};
    // the producer that waits for a consumer
    slot                    *   slot_{ nullptr };
    bool                        closed_{ false };

    // a producer that waits for the slot can continue
    void clear_slot_() noexcept {
        slot_ = nullptr;
        waiting_producers_.notify_one();
    }

    // the value is not modified unless it has been consumed
    channel_op_status push_impl_(
            value_type & value,
            std::chrono::steady_clock::time_point const* timeout_time = nullptr) {
        context * active_ctx = context::active();
        slot s{ value };
        detail::spinlock_lock lk{ splk_ };
        while ( nullptr != slot_ && ! closed_) {
            if ( nullptr == timeout_time) {
                waiting_producers_.suspend_and_wait( lk, active_ctx);
            } else if ( ! waiting_producers_.suspend_and_wait_until(
                               lk, active_ctx, * timeout_time) ) {
                return channel_op_status::timeout;
            }
            // resumed, slot maybe free
            lk.lock();
        }
        if ( BOOST_UNLIKELY( closed_) ) {
            return channel_op_status::closed;
        }
        slot_ = & s;
        s.w = active_ctx->create_waker();
        waiting_consumers_.notify_one();
        // suspend till value has been consumed, lk is released after the context switch
        if ( nullptr == timeout_time) {
            active_ctx->suspend( lk);
        } else if ( ! active_ctx->wait_until( * timeout_time, lk, waker( s.w) ) ) {
            // not claimed by a consumer, but a consumer or close() might have
            // removed the slot
            lk.lock();
            if ( & s == slot_) {
                clear_slot_();
            }
            return channel_op_status::timeout;
        }
        // resumed by a consumer or by close()
        return s.consumed
            ? channel_op_status::success
            : channel_op_status::closed;
    }

    // waits for a producer and claims it
    channel_op_status claim_producer_(
            slot * & s,
            std::chrono::steady_clock::time_point const* timeout_time = nullptr) {
        context * active_ctx = context::active();
        detail::spinlock_lock lk{ splk_ };
        for (;;) {
            if ( nullptr != slot_) {
                s = slot_;
                // fails if the producer has timed out, but did not remove its slot yet
                const bool claimed = s->w.claim();
                clear_slot_();
                if ( claimed) {
                    return channel_op_status::success;
                }
            }
            if ( BOOST_UNLIKELY( closed_) ) {
                return channel_op_status::closed;
            }
            if ( nullptr == timeout_time) {
                waiting_consumers_.suspend_and_wait( lk, active_ctx);
            } else if ( ! waiting_consumers_.suspend_and_wait_until(
                               lk, active_ctx, * timeout_time) ) {
                return channel_op_status::timeout;
            }
            // resumed, slot maybe set
            lk.lock();
        }
    }

    channel_op_status pop_impl_(
            value_type & value,
            std::chrono::steady_clock::time_point const* timeout_time = nullptr) {
        slot * s = nullptr;
        const channel_op_status status = claim_producer_( s, timeout_time);
        if ( channel_op_status::success == status) {
            resume_producer guard{ s };
            value = std::move( * s->value);
        }
        return status;
    }

public:
    unbuffered_channel() = default;

    ~unbuffered_channel() {
        close();
    }

    unbuffered_channel( unbuffered_channel const&) = delete;
    unbuffered_channel & operator=( unbuffered_channel const&) = delete;

    bool is_closed() const noexcept {
        detail::spinlock_lock lk{ splk_ };
        return closed_;
    }

    void close() noexcept {
        detail::spinlock_lock lk{ splk_ };
        if ( ! closed_) {
            closed_ = true;
            if ( nullptr != slot_) {
                // the slot is destroyed as soon as its producer is resumed
                slot * s = slot_;
                slot_ = nullptr;
                s->w.wake();
            }
            waiting_producers_.notify_all();
            waiting_consumers_.notify_all();
        }
    }

    channel_op_status push( value_type const& value) {
        value_type copy( value);
        return push_impl_( copy);
    }

    channel_op_status push( value_type && value) {
        return push_impl_( value);
    }

    template< typename Rep, typename Period >
    channel_op_status push_wait_for( value_type const& value,
                                     std::chrono::duration< Rep, Period > const& timeout_duration) {
        return push_wait_until( value, detail::convert( timeout_duration) );
    }

    template< typename Rep, typename Period >
    channel_op_status push_wait_for( value_type && value,
                                     std::chrono::duration< Rep, Period > const& timeout_duration) {
        return push_wait_until( std::move( value), detail::convert( timeout_duration) );
    }

    template< typename Clock, typename Duration >
    channel_op_status push_wait_until( value_type const& value,
                                       std::chrono::time_point< Clock, Duration > const& timeout_time_) {
        std::chrono::steady_clock::time_point timeout_time = detail::convert( timeout_time_);
        value_type copy( value);
        return push_impl_( copy, & timeout_time);
    }

    template< typename Clock, typename Duration >
    channel_op_status push_wait_until( value_type && value,
                                       std::chrono::time_point< Clock, Duration > const& timeout_time_) {
        std::chrono::steady_clock::time_point timeout_time = detail::convert( timeout_time_);
        return push_impl_( value, & timeout_time);
    }

    channel_op_status pop( value_type & value) {
        return pop_impl_( value);
    }

    value_type value_pop() {
        slot * s = nullptr;
        if ( BOOST_UNLIKELY( channel_op_status::success != claim_producer_( s) ) ) {
            throw fiber_error{
                    std::make_error_code( std::errc::operation_not_permitted),
                    "boost fiber: channel is closed" };
        }
        resume_producer guard{ s };
        return std::move( * s->value);
    }

    template< typename Rep, typename Period >
    channel_op_status pop_wait_for( value_type & value,
                                    std::chrono::duration< Rep, Period > const& timeout_duration) {
        return pop_wait_until( value, detail::convert( timeout_duration) );
    }

    template< typename Clock, typename Duration >
    channel_op_status pop_wait_until( value_type & value,
                                      std::chrono::time_point< Clock, Duration > const& timeout_time_) {
        std::chrono::steady_clock::time_point timeout_time = detail::convert( timeout_time_);
        return pop_impl_( value, & timeout_time);
    }

    using iterator = detail::channel_iterator< unbuffered_channel >;
};

template< typename T >
typename unbuffered_channel< T >::iterator
begin( unbuffered_channel< T > & chan) {
    return typename unbuffered_channel< T >::iterator( & chan);
}

template< typename T >
typename unbuffered_channel< T >::iterator
end( unbuffered_channel< T > &) {
    return typename unbuffered_channel< T >::iterator();
}

}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_UNBUFFERED_CHANNEL_H
