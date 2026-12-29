
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/detail/stealing_algorithm.hpp"

#if ! defined(BOOST_FIBERS_NO_ATOMICS)

#include <algorithm>
#include <iterator>

#include <boost/assert.hpp>

#include "boost/fiber/type.hpp"

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace detail {

void
stealing_algorithm::shard::push( context * ctx) noexcept {
    spinlock_lock lk{ splk };
    ctx->ready_link( ready);
    size.store( size.load( std::memory_order_relaxed) + 1);
}

void
stealing_algorithm::shard::push( queue_type & q, std::size_t n) noexcept {
    spinlock_lock lk{ splk };
    ready.splice( ready.end(), q);
    size.store( size.load( std::memory_order_relaxed) + n);
}

context *
stealing_algorithm::shard::pop() noexcept {
    if ( 0 == size.load( std::memory_order_relaxed) ) {
        return nullptr;
    }
    spinlock_lock lk{ splk };
    if ( ready.empty() ) {
        // another thread was faster
        return nullptr;
    }
    context * ctx = & ready.front();
    ready.pop_front();
    size.store( size.load( std::memory_order_relaxed) - 1, std::memory_order_relaxed);
    return ctx;
}

std::size_t
stealing_algorithm::shard::take( queue_type & q, std::size_t max) noexcept {
    if ( 0 == size.load( std::memory_order_relaxed) ) {
        return 0;
    }
    spinlock_lock lk{ splk };
    const std::size_t count = size.load( std::memory_order_relaxed);
    const std::size_t n = (std::min)( ( count + 1) / 2, max);
    // the first fibers are ready for the longest time
    queue_type::iterator e = ready.begin();
    std::advance( e, n);
    q.splice( q.end(), ready, ready.begin(), e);
    size.store( count - n, std::memory_order_relaxed);
    return n;
}

std::size_t
stealing_algorithm::shard::take_all( queue_type & q) noexcept {
    spinlock_lock lk{ splk };
    q.splice( q.end(), ready);
    const std::size_t n = size.load( std::memory_order_relaxed);
    size.store( 0, std::memory_order_relaxed);
    return n;
}

bool
stealing_algorithm::group::has_ready_fibers() const noexcept {
    for ( shard const* s = shards.load(); nullptr != s; s = s->next) {
        if ( 0 != s->size.load() ) {
            return true;
        }
    }
    return false;
}

stealing_algorithm *
stealing_algorithm::group::pop_idle() noexcept {
    stealing_algorithm * algo = & idle.front();
    idle.pop_front();
    idle_count.store( idle_count.load( std::memory_order_relaxed) - 1);
    return algo;
}

void
stealing_algorithm::group::wake_one() noexcept {
    if ( 0 == idle_count.load() || searching.load() ) {
        return;
    }
    std::unique_lock< std::mutex > lk{ mtx };
    if ( idle.empty() || searching.load() ) {
        return;
    }
    stealing_algorithm * algo = pop_idle();
    algo->searching_ = true;
    searching.store( true);
    // Without the lock the thread might resume for another reason and destroy its algorithm
    // before it is notified, see leave().
    algo->wake_();
}

void
stealing_algorithm::group::check_alarm() noexcept {
    if ( armed.load() <= alarm.load() || 0 == idle_count.load() ) {
        return;
    }
    std::unique_lock< std::mutex > lk{ mtx };
    if ( nullptr == timer) {
        if ( idle.empty() ) {
            return;
        }
        timer = & idle.back();
    }
    const time_point tp = alarm.load();
    if ( tp < armed.load() ) {
        // The thread resumes, does not find a ready fiber and waits for the new deadline. armed
        // prevents that it is notified several times.
        armed.store( tp);
        timer->wake_();
    }
}

stealing_algorithm::time_point
stealing_algorithm::group::enter( stealing_algorithm & algo) noexcept {
    std::unique_lock< std::mutex > lk{ mtx };
    if ( algo.searching_) {
        // did not find a fiber
        algo.searching_ = false;
        searching.store( false);
    }
    idle_count.store( idle_count.load( std::memory_order_relaxed) + 1);
    const time_point tp = alarm.load();
    if ( nullptr != timer && armed.load() <= tp) {
        idle.push_front( algo);
        return (time_point::max)();
    }
    // wake_one() prefers the other threads: if the timer resumes, then another thread has to take
    // its place
    idle.push_back( algo);
    timer = & algo;
    armed.store( tp);
    return tp;
}

void
stealing_algorithm::group::leave( stealing_algorithm & algo) noexcept {
    std::unique_lock< std::mutex > lk{ mtx };
    if ( algo.idle_hook_.is_linked() ) {
        idle.erase( idle.iterator_to( algo) );
        idle_count.store( idle_count.load( std::memory_order_relaxed) - 1);
    }
    if ( & algo == timer) {
        // the dispatcher fiber calls pick_next() next, see hand_over_()
        timer = nullptr;
        armed.store( (time_point::max)() );
    }
}

stealing_algorithm::stealing_algorithm( group & g, shard & s, bool suspend) noexcept :
    group_( g),
    shard_( s),
    victim_{ & s },
    suspend_{ suspend } {
}

stealing_algorithm::~stealing_algorithm() {
    std::unique_lock< std::mutex > lk{ group_.mtx };
    shard_.used = false;
}

std::size_t
stealing_algorithm::next_round_() const noexcept {
    constexpr std::size_t max_round = 64;
    const std::size_t size = shard_.size.load( std::memory_order_relaxed);
    return 0 == size ? 1 : max_round < size ? max_round : size;
}

void
stealing_algorithm::push_( context * ctx) noexcept {
    shard_.push( ctx);
    // The dispatcher fiber calls pick_next() next: it takes a fiber itself and wakes another thread
    // if there are more, see hand_over_().
    if ( 0 != group_.idle_count.load() && ! is_dispatcher_( context::active() ) ) {
        group_.wake_one();
    }
}

context *
stealing_algorithm::steal_( std::size_t max) noexcept {
    // starts with the successor of the own shard: each thread has another first victim
    for ( shard * s = shard_.next;; s = s->next) {
        if ( nullptr == s) {
            s = group_.shards.load();
        }
        if ( & shard_ == s) {
            return nullptr;
        }
        queue_type q;
        const std::size_t n = s->take( q, max);
        if ( 0 < n) {
            context * ctx = & q.front();
            q.pop_front();
            if ( 1 < n) {
                shard_.push( q, n - 1);
            }
            return ctx;
        }
    }
}

context *
stealing_algorithm::steal_next_() noexcept {
    victim_ = nullptr != victim_->next ? victim_->next : group_.shards.load();
    queue_type q;
    if ( & shard_ == victim_ || 0 == victim_->take( q, 1) ) {
        return nullptr;
    }
    context * ctx = & q.front();
    q.pop_front();
    return ctx;
}

bool
stealing_algorithm::has_shared_fibers_() const noexcept {
    return member_ ? group_.has_ready_fibers() : 0 != shard_.size.load();
}

void
stealing_algorithm::hand_over_() noexcept {
    if ( searching_) {
        searching_ = false;
        group_.searching.store( false);
        // threads have not woken another one because of this thread
        if ( group_.has_ready_fibers() ) {
            group_.wake_one();
        }
    } else if ( 0 != shard_.size.load( std::memory_order_relaxed) ) {
        group_.wake_one();
    }
    group_.check_alarm();
}

void
stealing_algorithm::retire_() noexcept {
    member_ = false;
    hand_over_();
}

void
stealing_algorithm::suspend_until( std::chrono::steady_clock::time_point const& deadline) noexcept {
    if ( ! suspend_) {
        return;
    }
    time_point tp = deadline;
    if ( member_) {
        tp = (std::min)( tp, group_.enter( * this) );
    }
    if ( ! has_shared_fibers_() ) {
        std::unique_lock< std::mutex > lk{ mtx_ };
        auto notified = [this]() noexcept { return flag_; };
        if ( (time_point::max)() == tp) {
            cnd_.wait( lk, notified);
        } else {
            cnd_.wait_until( lk, tp, notified);
        }
        flag_ = false;
    } else if ( member_) {
        // Other threads have not woken anybody for their fibers while this thread was searching, and
        // it might take only one of them.
        group_.wake_one();
    }
    if ( member_) {
        group_.leave( * this);
    }
}

void
stealing_algorithm::wake_() noexcept {
    std::unique_lock< std::mutex > lk{ mtx_ };
    flag_ = true;
    lk.unlock();
    cnd_.notify_one();
}

void
stealing_algorithm::notify() noexcept {
    if ( suspend_) {
        wake_();
    }
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif
