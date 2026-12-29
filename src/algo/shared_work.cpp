
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/algo/shared_work.hpp"

#if ! defined(BOOST_FIBERS_NO_ATOMICS)

#include <algorithm>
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

namespace {

// Limits for the count of shared fibers that a thread resumes before it is the turn of a pinned
// one: the turn of the dispatcher fiber costs time, but sleeping fibers have to wait for it.
constexpr std::size_t min_round = 8;
constexpr std::size_t max_round = 64;

bool is_dispatcher( context const* ctx) noexcept {
    return ctx->is_context( type::dispatcher_context);
}

}

struct shared_work::pool final : public fiber_pool {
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
    // worker fibers that wait, they do not belong to any scheduler either
    scheduler::worker_queue_type    waiting{};
    // those of them that wait with a deadline
    scheduler::sleep_queue          sleeping{};
    // count of threads that take fibers from the queue
    std::size_t         members{ 0 };
    // instances of members whose thread is suspended
    idle_queue_type     idle{};
    // The terminating thread that has to execute the remaining fibers, nullptr if there are
    // members. There is always a member or this thread if ready or waiting contain a fiber.
    shared_work     *   last{ nullptr };
    // The suspended thread that wakes the sleeping fibers and the deadline for which it waits.
    // If there are sleeping fibers, then it waits for the next deadline or an earlier point of
    // time, unless no thread is suspended or a dispatcher fiber is going to call pick_next().
    shared_work     *   timer{ nullptr };
    std::chrono::steady_clock::time_point   alarm{};

    // the caller of the following functions owns mtx

    // The thread of algo has added a fiber. Nobody else executes it if all members have left.
    void added_by( shared_work * algo) noexcept {
        if ( 0 == members && nullptr == last) {
            last = algo;
        }
    }

    // Resumes one suspended thread. Without the lock the thread might resume for another
    // reason and destroy its algorithm before it is notified.
    void wake_one() noexcept {
        if ( ! idle.empty() ) {
            shared_work & algo = idle.front();
            idle.pop_front();
            algo.cnd_.notify_one();
        } else if ( nullptr != last) {
            last->cnd_.notify_one();
        }
    }

    // As soon as the lock is released, another thread might resume the fiber. *ctx might even
    // be destroyed before the caller returns.
    void push( context * ctx) noexcept {
        ctx->ready_link( ready);
        ++size;
    }

    // Called by the dispatcher fiber before it takes a fiber: it takes one of those that have
    // reached their deadline itself.
    void wake_sleeping() noexcept {
        if ( sleeping.empty() ) {
            return;
        }
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        while ( context * ctx = sleeping.pop( now) ) {
            ctx->worker_unlink();
            push( ctx);
            if ( 1 < size) {
                wake_one();
            }
        }
    }

    // Called by a suspended thread. Returns true if it has to wait for the next deadline.
    bool is_timer( shared_work * algo) noexcept {
        if ( nullptr != timer && algo != timer && alarm <= sleeping.next_deadline() ) {
            return false;
        }
        timer = algo;
        alarm = sleeping.next_deadline();
        return true;
    }

    // Called by a thread that executes a fiber next: a suspended thread has to wait for the next
    // deadline.
    void set_alarm() noexcept {
        if ( nullptr == timer) {
            if ( sleeping.empty() || idle.empty() ) {
                return;
            }
            timer = & idle.back();
        } else if ( alarm <= sleeping.next_deadline() ) {
            return;
        }
        alarm = sleeping.next_deadline();
        timer->cnd_.notify_one();
    }

    bool make_ready( context * ctx) noexcept override {
        std::unique_lock< std::mutex > lk{ mtx };
        if ( nullptr != ctx->get_scheduler() ) {
            // the last member has taken the fiber along, see detach_thread_()
            return false;
        }
        if ( ctx->sleep_is_linked() ) {
            // notified before its deadline
            ctx->sleep_unlink();
        }
        ctx->worker_unlink();
        push( ctx);
        wake_one();
        return true;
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
shared_work::takes_fibers_() const noexcept {
    return member_ || this == pool_.last;
}

bool
shared_work::can_take_() const noexcept {
    return ! pool_.ready.empty() && takes_fibers_();
}

shared_work::shared_work() :
    shared_work{ true } {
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
    pool_.added_by( this);
    pool_.push( ctx);
    // The dispatcher fiber calls pick_next() next. If this is the only ready fiber, then no other
    // thread is required.
    if ( 1 < pool_.size || ! takes_fibers_() || ! is_dispatcher( context::active() ) ) {
        pool_.wake_one();
    }
}
//]

//[pick_next_ws
context *
shared_work::pick_next() noexcept {
    context * active_ctx = context::active();
    context * ctx = nullptr;
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( is_dispatcher( active_ctx) && takes_fibers_() ) {
        pool_.wake_sleeping();
    }
    const bool shared = can_take_() && ( 0 < round_ || pinned_.empty() );
    if ( shared) {
        ctx = & pool_.ready.front();
        pool_.ready.pop_front();
        --pool_.size;
        if ( 0 < round_) {
            --round_;
        }
    } else if ( ! pinned_.empty() ) {
        // It is the turn of a pinned fiber. The next one has to wait for the share of this
        // thread in the ready fibers. The dispatcher fiber must not wait until the shared queue
        // is empty: it wakes sleeping fibers and those notified by other threads.
        ctx = & pinned_.front();
        pinned_.pop_front();
        const std::size_t share = pool_.size / (std::max)( pool_.members, std::size_t{ 1 });
        round_ = (std::min)( pool_.size, (std::max)( min_round, (std::min)( share, max_round) ) );
    }
    if ( nullptr != ctx && is_dispatcher( active_ctx) ) {
        // The fiber might run for a long time, other threads have to do the rest: this thread
        // was possibly woken up for a shared fiber, but does not take it.
        if ( ! shared && ! pool_.ready.empty() ) {
            pool_.wake_one();
        }
        pool_.set_alarm();
    }
    lk.unlock();
    if ( shared) {
        boost::context::detail::prefetch_range( ctx, sizeof( context) );
        // from now on the fiber belongs to this thread
        active_ctx->attach( ctx);
    }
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
        std::chrono::steady_clock::time_point deadline = time_point;
        const bool timer = takes_fibers_() && pool_.is_timer( this);
        if ( timer) {
            deadline = (std::min)( deadline, pool_.alarm);
        }
        // wake_one() removes this instance from the queue, but another thread might have taken
        // the fiber in the meantime
        if ( member_ && ! idle_hook_.is_linked() ) {
            // wake_one() prefers the others: if the timer resumes, then another thread has to
            // take its place
            if ( timer) {
                pool_.idle.push_back( * this);
            } else {
                pool_.idle.push_front( * this);
            }
        }
        if ( (std::chrono::steady_clock::time_point::max)() == deadline) {
            cnd_.wait( lk);
        } else if ( std::cv_status::timeout == cnd_.wait_until( lk, deadline) ) {
            break;
        }
    }
    flag_ = false;
    if ( idle_hook_.is_linked() ) {
        pool_.idle.erase( pool_.idle.iterator_to( * this) );
    }
    if ( this == pool_.timer) {
        // the dispatcher fiber calls pick_next() next
        pool_.timer = nullptr;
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
        if ( nullptr != pool_.last) {
            // this thread executes the remaining fibers, the other one can terminate
            pool_.last->flag_ = true;
            pool_.last->cnd_.notify_one();
            if ( pool_.last == pool_.timer) {
                pool_.timer = nullptr;
            }
            pool_.last = nullptr;
        }
    }
}

void
shared_work::detach_thread_( bool terminates) noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( member_) {
        member_ = false;
        if ( 0 == --pool_.members) {
            pool_.last = this;
        } else {
            // the dispatcher fiber does not call pick_next() next if it replaces the algorithm
            if ( ! pool_.ready.empty() ) {
                pool_.wake_one();
            }
            pool_.set_alarm();
        }
    }
    if ( terminates || this != pool_.last) {
        return;
    }
    // Another algorithm replaces this one and nobody else executes the fibers of the pool: the
    // thread takes all of them along. This must be one step, because other threads notify the
    // waiting fibers in the meantime. From now on make_ready() returns false for these fibers.
    pool_.last = nullptr;
    context * active_ctx = context::active();
    while ( ! pool_.waiting.empty() ) {
        context * ctx = & pool_.waiting.front();
        pool_.waiting.pop_front();
        active_ctx->attach( ctx);
    }
    while ( ! pool_.ready.empty() ) {
        context * ctx = & pool_.ready.front();
        pool_.ready.pop_front();
        active_ctx->attach( ctx);
        ctx->ready_link( pinned_);
    }
    pool_.size = 0;
}

bool
shared_work::finished_() noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( this != pool_.last) {
        return true;
    }
    if ( ! pool_.ready.empty() || ! pool_.waiting.empty() ) {
        return false;
    }
    // A thread that adds a fiber from now on has to execute it, see added_by().
    pool_.last = nullptr;
    return true;
}

bool
shared_work::suspended_( context * ctx) noexcept {
    if ( ctx->is_context( type::pinned_context) ) {
        // only this thread can resume its main fiber
        return false;
    }
    // The fiber does not belong to this thread any more. Otherwise it could not be resumed while
    // this thread is busy, and a terminating thread would have to wait for it.
    ctx->detach( & pool_);
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    ctx->worker_link( pool_.waiting);
    pool_.added_by( this);
    // the dispatcher fiber calls pick_next() next, it does not need another thread
    if ( pool_.sleeping.push( ctx) &&
         ( ! takes_fibers_() || ! is_dispatcher( context::active() ) ) ) {
        pool_.set_alarm();
    }
    return true;
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif
