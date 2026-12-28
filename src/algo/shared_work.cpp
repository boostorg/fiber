
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/algo/shared_work.hpp"

#if ! defined(BOOST_FIBERS_NO_ATOMICS)

#include <mutex>

#include <boost/assert.hpp>
#include <boost/context/detail/prefetch.hpp>

#include "boost/fiber/type.hpp"

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace algo {

struct shared_work::pool {
    typedef intrusive::list<
                shared_work,
                intrusive::member_hook<
                    shared_work, intrusive::list_member_hook<>, & shared_work::idle_hook_ >,
                intrusive::constant_time_size< false >
            >                                   idle_queue_type;

    // protects all members, no other lock is acquired while it is owned
    std::mutex          mtx{};
    // ready worker fibers, they do not belong to any scheduler
    queue_type          ready{};
    std::size_t         size{ 0 };
    // count of threads that take fibers from the queue
    std::size_t         members{ 0 };
    // instances of members whose thread is suspended
    idle_queue_type     idle{};

    // Resumes one suspended thread, the caller owns mtx. Without the lock the thread might
    // resume for another reason and destroy its algorithm before it is notified.
    void wake_one() noexcept {
        if ( ! idle.empty() ) {
            shared_work & algo = idle.front();
            idle.pop_front();
            algo.cnd_.notify_one();
        }
    }
};

// Constructed by the first instance, because the constructor of another static object might already
// launch fibers. Never destroyed, because threads might still use it while the process ends.
shared_work::pool &
shared_work::get_pool_() noexcept {
    static pool & p = * new pool();
    return p;
}

// A thread that terminates, or that uses another algorithm, leaves the shared fibers to the other
// threads: it has not to wait until the queue is empty. The last thread must not leave a fiber.
bool
shared_work::can_take_() const noexcept {
    return ! pool_.ready.empty() && ( member_ || 0 == pool_.members);
}

shared_work::shared_work() :
    shared_work{ false } {
}

shared_work::shared_work( bool suspend) :
    pool_( get_pool_() ),
    suspend_{ suspend } {
}

//[awakened_ws
void
shared_work::awakened( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( ! ctx->ready_is_linked() );
    BOOST_ASSERT( ctx->is_resumable() );
    if ( ctx->is_context( type::pinned_context) ) {
        // The main fiber runs on the stack of the thread and the dispatcher fiber manages the
        // fibers of the thread. Never put them into the shared queue.
        ctx->ready_link( pinned_);
        return;
    }
    // the fiber does not belong to this thread any more
    ctx->detach();
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    ctx->ready_link( pool_.ready);
    ++pool_.size;
    pool_.wake_one();
    // As soon as the lock is released, another thread might resume the fiber. *ctx might even
    // be destroyed before this function returns.
}
//]

//[pick_next_ws
context *
shared_work::pick_next() noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( can_take_() && ( 0 < round_ || pinned_.empty() ) ) {
        context * ctx = & pool_.ready.front();
        pool_.ready.pop_front();
        --pool_.size;
        lk.unlock();
        if ( 0 < round_) {
            --round_;
        }
        boost::context::detail::prefetch_range( ctx, sizeof( context) );
        // from now on the fiber belongs to this thread
        context::active()->attach( ctx);
        return ctx;
    }
    // It is the turn of a pinned fiber. The next one has to wait for as many shared fibers as
    // are ready now, like in the queue of round_robin. The dispatcher fiber must not wait until
    // the shared queue is empty: it wakes sleeping fibers and those notified by other threads.
    round_ = pool_.size;
    if ( ! pool_.ready.empty() ) {
        // this thread was possibly woken up for a shared fiber, but does not take it
        pool_.wake_one();
    }
    lk.unlock();
    if ( pinned_.empty() ) {
        return nullptr;
    }
    context * ctx = & pinned_.front();
    pinned_.pop_front();
    return ctx;
}
//]

bool
shared_work::has_ready_fibers() const noexcept {
    // the queue contains the dispatcher-context while another context is running
    for ( context const& ctx : pinned_) {
        if ( ! ctx.is_context( type::dispatcher_context) ) {
            return true;
        }
    }
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    return can_take_();
}

void
shared_work::suspend_until( std::chrono::steady_clock::time_point const& time_point) noexcept {
    if ( ! suspend_) {
        return;
    }
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    while ( ! flag_ && ! can_take_() ) {
        // wake_one() removes this instance from the queue, but another thread might have taken
        // the fiber in the meantime
        if ( member_ && ! idle_hook_.is_linked() ) {
            pool_.idle.push_front( * this);
        }
        if ( (std::chrono::steady_clock::time_point::max)() == time_point) {
            cnd_.wait( lk);
        } else if ( std::cv_status::timeout == cnd_.wait_until( lk, time_point) ) {
            break;
        }
    }
    flag_ = false;
    if ( idle_hook_.is_linked() ) {
        pool_.idle.erase( pool_.idle.iterator_to( * this) );
    }
}

void
shared_work::notify() noexcept {
    if ( suspend_) {
        std::unique_lock< std::mutex > lk{ pool_.mtx };
        flag_ = true;
        lk.unlock();
        cnd_.notify_one();
    }
}

void
shared_work::attach_thread_() noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( ! member_) {
        member_ = true;
        ++pool_.members;
    }
}

void
shared_work::detach_thread_() noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( member_) {
        member_ = false;
        --pool_.members;
    }
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif
