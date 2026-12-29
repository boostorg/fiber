
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/algo/work_stealing.hpp"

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

// the algorithm of this thread, nullptr if the thread is not a member
thread_local work_stealing * this_member_ = nullptr;

// The functions are not inlined: a compiler might use the address of a thread_local variable again
// after a fiber has migrated.
BOOST_NOINLINE work_stealing * this_member() noexcept {
    return this_member_;
}

BOOST_NOINLINE void set_this_member( work_stealing * algo) noexcept {
    this_member_ = algo;
}

}

struct work_stealing::shard final : public stealing_algorithm::shard, public fiber_pool {
    // worker fibers that wait, they do not belong to any scheduler; protected by splk
    scheduler::worker_queue_type    waiting{};
    // those of them that wait with a deadline
    scheduler::sleep_queue          sleeping{};
    // no sleeping fiber has an earlier deadline
    detail::atomic_time_point       deadline{};

    // Returns the next deadline of the shard, max() if the fiber waits without a deadline.
    time_point add_waiting( context * ctx) noexcept {
        detail::spinlock_lock lk{ splk };
        ctx->worker_link( waiting);
        if ( ! sleeping.push( ctx) ) {
            return (time_point::max)();
        }
        const time_point tp = sleeping.next_deadline();
        deadline.lower( tp);
        return tp;
    }

    // Returns false if the last member has taken the fiber along, see detach_thread_().
    bool remove_waiting( context * ctx) noexcept {
        detail::spinlock_lock lk{ splk };
        if ( nullptr != ctx->get_scheduler() ) {
            return false;
        }
        if ( ctx->sleep_is_linked() ) {
            // notified before its deadline
            ctx->sleep_unlink();
        }
        ctx->worker_unlink();
        return true;
    }

    bool make_ready( context *) noexcept override;
};

struct work_stealing::pool final : public group {
    typedef intrusive::list<
                work_stealing,
                intrusive::member_hook<
                    work_stealing, intrusive::list_member_hook<>, & work_stealing::member_hook_ >,
                intrusive::constant_time_size< false >
            >                                   member_queue_type;

    // threads that execute the fibers of all shards, protected by mtx
    member_queue_type       members{};
    // The terminating thread that has to execute the remaining fibers, nullptr if there are
    // members. There is always a member or this thread if a shard contains a fiber.
    work_stealing       *   last{ nullptr };

    template< typename Fn >
    void for_each_shard( Fn fn) noexcept {
        for ( stealing_algorithm::shard * s = shards.load(); nullptr != s; s = s->next) {
            fn( static_cast< shard & >( * s) );
        }
    }

    // The caller owns mtx. The thread of algo has added a fiber, but it is not a member: nobody
    // else executes the fiber if all members have left.
    void added_by( work_stealing * algo) noexcept {
        if ( members.empty() && nullptr == last) {
            last = algo;
        }
    }

    // The caller owns mtx and its thread is not a member: another thread has to execute the ready
    // fiber.
    void pass( context * ctx) noexcept {
        work_stealing * algo = last;
        if ( ! idle.empty() ) {
            algo = static_cast< work_stealing * >( pop_idle() );
        } else if ( ! members.empty() ) {
            // each time another thread; if it is blocked, then others steal the fiber
            algo = & members.front();
            members.pop_front();
            members.push_back( * algo);
        }
        BOOST_ASSERT( nullptr != algo);
        algo->own_.push( ctx);
        algo->wake_();
    }
};

// Called by the thread that has notified the fiber.
bool
work_stealing::shard::make_ready( context * ctx) noexcept {
    work_stealing * algo = this_member();
    if ( nullptr != algo) {
        // As long as this thread is a member, no other thread is responsible for the remaining
        // fibers: the lock of the pool is not required.
        if ( ! remove_waiting( ctx) ) {
            return false;
        }
        algo->push_( ctx);
        return true;
    }
    pool & p = get_pool_();
    std::unique_lock< std::mutex > lk{ p.mtx };
    if ( ! remove_waiting( ctx) ) {
        return false;
    }
    p.pass( ctx);
    return true;
}

// Constructed by the first instance, because the constructor of another static object might already
// launch fibers. Never destroyed, because threads might still use it while the process ends.
work_stealing::pool &
work_stealing::get_pool_() noexcept {
    static pool & p = * new pool();
    return p;
}

work_stealing::work_stealing( bool suspend) :
    work_stealing{ get_pool_(), acquire< shard >( get_pool_() ), suspend } {
}

work_stealing::work_stealing( pool & p, shard & s, bool suspend) noexcept :
    stealing_algorithm( p, s, suspend),
    pool_( p),
    own_( s) {
}

void
work_stealing::awakened( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( ! ctx->ready_is_linked() );
    BOOST_ASSERT( ctx->is_resumable() );
    if ( ctx->is_context( type::pinned_context) ) {
        // The main fiber runs on the stack of the thread and the dispatcher fiber manages the
        // fibers of the thread.
        ctx->ready_link( pinned_);
        return;
    }
    // the fiber does not belong to this thread any more
    ctx->detach();
    if ( member_) {
        push_( ctx);
        return;
    }
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    pool_.added_by( this);
    pool_.pass( ctx);
}

context *
work_stealing::pick_next() noexcept {
    // The lock of the victim is owned while the fibers are moved.
    constexpr std::size_t max_loot = 32;
    // The ready fibers of a blocked thread must not wait until another thread is idle: a thread that
    // has resumed so many fibers from its own queue takes one from another queue.
    constexpr std::size_t max_own = 64;
    context * active_ctx = context::active();
    const bool dispatcher = is_dispatcher_( active_ctx);
    if ( dispatcher) {
        wake_sleeping_();
    }
    context * ctx = nullptr;
    if ( 0 < round_ || pinned_.empty() ) {
        if ( dispatcher && member_ && max_own <= own_count_) {
            own_count_ = 0;
            ctx = steal_next_();
        }
        if ( nullptr == ctx) {
            ctx = own_.pop();
            ++own_count_;
        }
        if ( nullptr == ctx && dispatcher && member_) {
            ctx = steal_( max_loot);
        }
        round_ = nullptr != ctx && 0 < round_ ? round_ - 1 : 0;
    }
    if ( nullptr != ctx) {
        boost::context::detail::prefetch_range( ctx, sizeof( context) );
        // from now on the fiber belongs to this thread
        active_ctx->attach( ctx);
    } else if ( ! pinned_.empty() ) {
        // The dispatcher fiber must not wait until the queue is empty: it wakes sleeping fibers
        // and those notified by other threads.
        ctx = & pinned_.front();
        pinned_.pop_front();
        round_ = next_round_();
    }
    if ( dispatcher && nullptr != ctx) {
        hand_over_();
    }
    return ctx;
}

bool
work_stealing::has_ready_fibers() const noexcept {
    // the queue contains the dispatcher-context while another context is running
    for ( context const& ctx : pinned_) {
        if ( ! is_dispatcher_( & ctx) ) {
            return true;
        }
    }
    return has_shared_fibers_();
}

void
work_stealing::suspend_until( std::chrono::steady_clock::time_point const& deadline) noexcept {
    time_point tp = deadline;
    if ( ! member_) {
        std::unique_lock< std::mutex > lk{ pool_.mtx };
        if ( this == pool_.last) {
            // the thread is not contained in the group any more, but has to wake the sleeping fibers
            tp = (std::min)( tp, pool_.alarm.load() );
        }
    }
    stealing_algorithm::suspend_until( tp);
}

void
work_stealing::wake_sleeping_() noexcept {
    if ( (time_point::max)() == pool_.alarm.load() ) {
        return;
    }
    const time_point now = std::chrono::steady_clock::now();
    if ( now < pool_.alarm.load() ) {
        return;
    }
    std::unique_lock< std::mutex > lk{ pool_.mtx, std::defer_lock };
    if ( ! member_) {
        lk.lock();
        if ( this != pool_.last) {
            // Another algorithm replaces this one, or another thread executes the remaining fibers.
            return;
        }
        // A thread that takes over must not see the alarm before it is set again below: this thread
        // terminates and does not wake anybody.
    }
    // A thread that adds a sleeping fiber writes the deadline of its shard and reads the alarm
    // after that: either it sets the alarm again or its deadline is taken into account below.
    pool_.alarm.store( (time_point::max)() );
    time_point next = (time_point::max)();
    queue_type q;
    pool_.for_each_shard( [now,&next,&q]( shard & s) noexcept {
        time_point tp = s.deadline.load();
        if ( tp <= now) {
            detail::spinlock_lock slk{ s.splk };
            while ( context * ctx = s.sleeping.pop( now) ) {
                ctx->worker_unlink();
                ctx->ready_link( q);
            }
            tp = s.sleeping.next_deadline();
            s.deadline.store( tp);
        }
        next = (std::min)( next, tp);
    });
    pool_.alarm.lower( next);
    while ( ! q.empty() ) {
        context * ctx = & q.front();
        q.pop_front();
        if ( member_) {
            push_( ctx);
        } else {
            pool_.pass( ctx);
        }
    }
}

void
work_stealing::attach_thread_() noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( member_) {
        return;
    }
    member_ = true;
    set_this_member( this);
    pool_.members.push_back( * this);
    if ( nullptr != pool_.last) {
        // this thread executes the remaining fibers, the other one can terminate
        queue_type q;
        const std::size_t n = pool_.last->own_.take_all( q);
        own_.push( q, n);
        pool_.last->wake_();
        pool_.last = nullptr;
    }
}

void
work_stealing::detach_thread_( bool terminates) noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( member_) {
        if ( this == this_member() ) {
            set_this_member( nullptr);
        }
        pool_.members.erase( pool_.members.iterator_to( * this) );
        if ( pool_.members.empty() ) {
            pool_.last = this;
        } else {
            // The other threads execute the ready fibers. The waiting ones remain in the shard, it
            // exists as long as they do.
            queue_type q;
            own_.take_all( q);
            while ( ! q.empty() ) {
                context * ctx = & q.front();
                q.pop_front();
                pool_.pass( ctx);
            }
        }
    }
    if ( ! terminates && this == pool_.last) {
        // Another algorithm replaces this one and nobody else executes the fibers of the pool: the
        // thread takes all of them along. This must be one step, because other threads notify the
        // waiting fibers in the meantime. From now on make_ready() returns false for these fibers.
        pool_.last = nullptr;
        context * active_ctx = context::active();
        queue_type & pinned = pinned_;
        pool_.for_each_shard( [active_ctx,&pinned]( shard & s) noexcept {
            detail::spinlock_lock slk{ s.splk };
            while ( ! s.waiting.empty() ) {
                context * ctx = & s.waiting.front();
                s.waiting.pop_front();
                active_ctx->attach( ctx);
            }
            while ( ! s.ready.empty() ) {
                context * ctx = & s.ready.front();
                s.ready.pop_front();
                active_ctx->attach( ctx);
                ctx->ready_link( pinned);
            }
            s.size.store( 0);
        });
    }
    lk.unlock();
    retire_();
}

bool
work_stealing::finished_() noexcept {
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    if ( this != pool_.last) {
        return true;
    }
    bool empty = true;
    pool_.for_each_shard( [&empty]( shard & s) noexcept {
        detail::spinlock_lock slk{ s.splk };
        empty = empty && s.ready.empty() && s.waiting.empty();
    });
    if ( empty) {
        // A thread that adds a fiber from now on has to execute it, see added_by().
        pool_.last = nullptr;
    }
    return empty;
}

bool
work_stealing::suspended_( context * ctx) noexcept {
    if ( ctx->is_context( type::pinned_context) ) {
        // only this thread can resume its main fiber
        return false;
    }
    // The fiber does not belong to this thread any more. Otherwise it could not be resumed while
    // this thread is busy, and a terminating thread would have to wait for it.
    ctx->detach( & own_);
    if ( member_) {
        const time_point tp = own_.add_waiting( ctx);
        if ( (time_point::max)() != tp) {
            pool_.alarm.lower( tp);
            // the dispatcher fiber calls pick_next() next, it does not need another thread
            if ( ! is_dispatcher_( context::active() ) ) {
                pool_.check_alarm();
            }
        }
        return true;
    }
    std::unique_lock< std::mutex > lk{ pool_.mtx };
    pool_.added_by( this);
    pool_.alarm.lower( own_.add_waiting( ctx) );
    if ( nullptr != pool_.last) {
        // it has to wait for the new deadline
        pool_.last->wake_();
    }
    lk.unlock();
    pool_.check_alarm();
    return true;
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif
