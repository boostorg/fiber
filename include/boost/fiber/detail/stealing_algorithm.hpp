
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_DETAIL_STEALING_ALGORITHM_H
#define BOOST_FIBERS_DETAIL_STEALING_ALGORITHM_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>

#include <boost/config.hpp>
#include <boost/intrusive/list.hpp>

#include <boost/fiber/algo/algorithm.hpp>
#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/scheduler.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

#ifdef _MSC_VER
# pragma warning(push)
# pragma warning(disable:4251)
#endif

// without atomics all fibers have to be executed by one thread
#if ! defined(BOOST_FIBERS_NO_ATOMICS)

namespace boost {
namespace fibers {
namespace detail {

// A point of time that several threads access, initially max(). Its representation has 64 bit:
// on some 32 bit platforms std::atomic<> would require an additional library.
class atomic_time_point {
private:
    typedef std::chrono::steady_clock::time_point   time_point;

#if 2 == ATOMIC_LLONG_LOCK_FREE
    std::atomic< time_point::rep >  value_{ (time_point::max)().time_since_epoch().count() };

public:
    time_point load() const noexcept {
        return time_point{ time_point::duration{ value_.load() } };
    }

    void store( time_point const& tp) noexcept {
        value_.store( tp.time_since_epoch().count() );
    }

    // stores tp if it is earlier than the current value
    void lower( time_point const& tp) noexcept {
        const time_point::rep value = tp.time_since_epoch().count();
        time_point::rep expected = value_.load();
        while ( value < expected && ! value_.compare_exchange_weak( expected, value) );
    }
#else
    mutable spinlock    splk_{};
    time_point          value_{ (time_point::max)() };

public:
    time_point load() const noexcept {
        spinlock_lock lk{ splk_ };
        return value_;
    }

    void store( time_point const& tp) noexcept {
        spinlock_lock lk{ splk_ };
        value_ = tp;
    }

    void lower( time_point const& tp) noexcept {
        spinlock_lock lk{ splk_ };
        if ( tp < value_) {
            value_ = tp;
        }
    }
#endif
};

// Base class of the algorithms whose threads take ready fibers from each other. A thread adds
// fibers to its own queue. If it has no ready fiber, then it steals from the other queues before
// it is suspended.
class BOOST_FIBERS_DECL stealing_algorithm : public algo::algorithm {
protected:
    typedef scheduler::ready_queue_type                 queue_type;
    typedef std::chrono::steady_clock::time_point       time_point;

    // The ready fibers of a thread that other threads may take. A shard is never destroyed:
    // other threads might look at it after its thread has terminated. Then it is used again.
    struct BOOST_FIBERS_DECL shard {
        spinlock                        splk{};
        queue_type                      ready{};
        // modified by the owner of splk, but read without it
        std::atomic< std::size_t >      size{ 0 };
        // shards of a group, constant after the shard was added
        shard                       *   next{ nullptr };
        // protected by the mutex of the group
        bool                            used{ true };
        // two threads must not use the same cache line
        char                            padding[64];

        void push( context *) noexcept;

        // moves n fibers from the other queue
        void push( queue_type &, std::size_t n) noexcept;

        context * pop() noexcept;

        // moves half of the fibers to the other queue, but at most max; returns their number
        std::size_t take( queue_type &, std::size_t max) noexcept;

        std::size_t take_all( queue_type &) noexcept;
    };

    // the threads that use the same algorithm
    struct group;

    group                                           &   group_;
    shard                                           &   shard_;
    // this thread takes fibers from other threads
    bool                                                member_{ false };

    // returns a shard that is not used, its type is Shard
    template< typename Shard >
    static Shard & acquire( group &);

    stealing_algorithm( group &, shard &, bool suspend) noexcept;

    ~stealing_algorithm();

    static bool is_dispatcher_( context const* ctx) noexcept {
        return ctx->is_context( type::dispatcher_context);
    }

    // The number of fibers from the queue that a thread resumes before it is the turn of a fiber
    // that is not contained in the queue. At least one: if the queue is empty, then the
    // dispatcher fiber tries to steal, even if the main fiber is always ready.
    std::size_t next_round_() const noexcept;

    // Adds a ready fiber to the queue of this thread. Another thread might resume and destroy it
    // before this function returns.
    void push_( context *) noexcept;

    // returns the first of at most max fibers, the others are added to the queue of this thread
    context * steal_( std::size_t max) noexcept;

    // looks at one queue only, each time at the next one; returns nullptr if it is empty
    context * steal_next_() noexcept;

    // there are fibers that this thread takes
    bool has_shared_fibers_() const noexcept;

    // Called by the dispatcher fiber if it resumes another fiber. That fiber might run for a long
    // time, therefore suspended threads have to do the rest.
    void hand_over_() noexcept;

    // from now on this thread does not take fibers from other threads
    void retire_() noexcept;

    // resumes this thread, called by any thread
    void wake_() noexcept;

private:
    // the queue that steal_next_() has looked at
    shard                                           *   victim_;
    // linked while the thread is suspended, protected by the mutex of the group
    intrusive::list_member_hook<>                       idle_hook_{};
    // The thread was woken up in order to steal a fiber. Set by the thread that wakes it.
    bool                                                searching_{ false };
    std::mutex                                          mtx_{};
    std::condition_variable                             cnd_{};
    bool                                                flag_{ false };
    const bool                                          suspend_;

public:
    stealing_algorithm( stealing_algorithm const&) = delete;
    stealing_algorithm & operator=( stealing_algorithm const&) = delete;

    void suspend_until( std::chrono::steady_clock::time_point const&) noexcept override;

    void notify() noexcept override;
};

// Two threads must not miss each other: a thread adds a fiber and looks for a suspended thread
// after that, the other one is added to the suspended threads and looks for fibers after that.
// Therefore the atomic operations are sequentially consistent. The same applies to searching and
// to the deadlines.
struct BOOST_FIBERS_DECL stealing_algorithm::group {
    typedef intrusive::list<
                stealing_algorithm,
                intrusive::member_hook<
                    stealing_algorithm, intrusive::list_member_hook<>, & stealing_algorithm::idle_hook_ >,
                intrusive::constant_time_size< false >
            >                                   idle_queue_type;

    // Protects the members that are not atomic. It is acquired before the lock of a shard and
    // before the mutex of a thread. Threads that execute fibers do not need it.
    std::mutex                      mtx{};
    // list, only elements at the front are added
    std::atomic< shard * >          shards{ nullptr };
    // threads that are suspended
    idle_queue_type                 idle{};
    std::atomic< std::size_t >      idle_count{ 0 };
    // A thread was woken up and is looking for a fiber. Until it has found one, no other thread is
    // woken up: many threads would search in vain if fibers are ready for a short time only.
    std::atomic< bool >             searching{ false };
    // The suspended thread that waits for the next deadline of a sleeping fiber.
    stealing_algorithm          *   timer{ nullptr };
    // no fiber that belongs to the group has an earlier deadline
    atomic_time_point               alarm{};
    // the timer resumes at this point of time
    atomic_time_point               armed{};

    bool has_ready_fibers() const noexcept;

    // wakes a thread that steals a fiber
    void wake_one() noexcept;

    // Removes the first suspended thread, the caller owns mtx.
    stealing_algorithm * pop_idle() noexcept;

    // Called by a thread that executes a fiber next, or that has set the alarm: a suspended
    // thread has to wait for the next deadline.
    void check_alarm() noexcept;

    // The thread will be suspended. Returns the deadline that it has to wait for.
    time_point enter( stealing_algorithm &) noexcept;

    void leave( stealing_algorithm &) noexcept;
};

template< typename Shard >
Shard &
stealing_algorithm::acquire( group & g) {
    std::unique_lock< std::mutex > lk{ g.mtx };
    for ( shard * s = g.shards.load(); nullptr != s; s = s->next) {
        if ( ! s->used) {
            s->used = true;
            return static_cast< Shard & >( * s);
        }
    }
    Shard * s = new Shard{};
    s->next = g.shards.load();
    g.shards.store( s);
    return * s;
}

}}}

#endif

#ifdef _MSC_VER
# pragma warning(pop)
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_DETAIL_STEALING_ALGORITHM_H
