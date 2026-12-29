
//          Copyright Nat Goodspeed + Oliver Kowalke 2015.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_ALGO_SHARED_WORK_H
#define BOOST_FIBERS_ALGO_SHARED_WORK_H

#include <chrono>
#include <condition_variable>
#include <cstddef>

#include <boost/config.hpp>
#include <boost/intrusive/list.hpp>

#include <boost/fiber/algo/algorithm.hpp>
#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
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
namespace algo {

// The ready worker fibers of all threads that use this algorithm are stored in one queue. A
// fiber is resumed by the thread that takes it from the queue: it migrates between threads.
// A fiber that waits does not belong to a thread.
//
// WARNING: a function that uses a thread_local variable (or errno) before and after a call that
// suspends the fiber might access the variable of the thread it has left. See 'Fibers and Threads'
// in the documentation.
class BOOST_FIBERS_DECL shared_work : public algorithm {
private:
    typedef scheduler::ready_queue_type         queue_type;

    // the state that all instances share
    struct pool;

    pool                                    &   pool_;
    // Main- and dispatcher-context of this thread, they never migrate. If another algorithm
    // replaces this one, then also the ready fibers that the last member takes along.
    queue_type                                  pinned_{};
    // count of shared fibers that this thread resumes before it is the turn of a pinned one
    std::size_t                                 round_{ 0 };
    // this thread takes shared fibers, see attach_thread_() and detach_thread_()
    bool                                        member_{ false };
    // linked while the thread is suspended, protected by the mutex of the pool
    intrusive::list_member_hook<>               idle_hook_{};
    std::condition_variable                     cnd_{};
    // notify() was called, protected by the mutex of the pool
    bool                                        flag_{ false };
    const bool                                  suspend_;

    static pool & get_pool_() noexcept;

    // The caller owns the mutex of the pool. This thread executes the fibers of the pool.
    bool takes_fibers_() const noexcept;

    // the caller owns the mutex of the pool
    bool can_take_() const noexcept;

public:
    shared_work();

    // suspend: a thread without ready fibers blocks (default) instead of polling the shared queue
    shared_work( bool suspend);

    shared_work( shared_work const&) = delete;
    shared_work & operator=( shared_work const&) = delete;

    void awakened( context *) noexcept override;

    context * pick_next() noexcept override;

    bool has_ready_fibers() const noexcept override;

    void suspend_until( std::chrono::steady_clock::time_point const&) noexcept override;

    void notify() noexcept override;

    void attach_thread_() noexcept override;

    void detach_thread_( bool) noexcept override;

    bool finished_() noexcept override;

    bool suspended_( context *) noexcept override;
};

}}}

#endif

#ifdef _MSC_VER
# pragma warning(pop)
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_ALGO_SHARED_WORK_H
