
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_ALGO_WORK_STEALING_H
#define BOOST_FIBERS_ALGO_WORK_STEALING_H

#include <chrono>
#include <cstddef>

#include <boost/config.hpp>
#include <boost/intrusive/list.hpp>

#include <boost/fiber/algo/algorithm.hpp>
#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/stealing_algorithm.hpp>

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

// Behaves like shared_work: ready worker fibers migrate between the threads that use this
// algorithm, a fiber that waits does not belong to a thread. But each thread has its own queue of
// ready fibers. A thread without ready fibers steals some from another thread. Therefore the
// threads do not compete for one lock.
//
// WARNING: a function that uses a thread_local variable (or errno) before and after a call that
// suspends the fiber might access the variable of the thread it has left. See 'Fibers and Threads'
// in the documentation.
class BOOST_FIBERS_DECL work_stealing : public detail::stealing_algorithm {
private:
    // the state that all instances share
    struct pool;
    // the fibers that this thread has made ready or suspended
    struct shard;

    // Main- and dispatcher-context of this thread, they never migrate. If another algorithm
    // replaces this one, then also the ready fibers that the last member takes along.
    queue_type                                  pinned_{};
    // count of fibers that this thread resumes before it is the turn of a pinned one
    std::size_t                                 round_{ 0 };
    // count of fibers resumed from the own queue since the thread has looked at another queue
    std::size_t                                 own_count_{ 0 };
    // linked if member_ is true, protected by the mutex of the pool
    intrusive::list_member_hook<>               member_hook_{};

    pool                                    &   pool_;
    // the same object as stealing_algorithm::shard_
    shard                                   &   own_;

    static pool & get_pool_() noexcept;

    work_stealing( pool &, shard &, bool) noexcept;

    // makes the fibers of all threads ready that have reached their deadline
    void wake_sleeping_() noexcept;

public:
    // suspend: a thread without ready fibers blocks instead of polling the other queues
    explicit work_stealing( bool suspend = true);

    work_stealing( work_stealing const&) = delete;
    work_stealing & operator=( work_stealing const&) = delete;

    void awakened( context *) noexcept override;

    context * pick_next() noexcept override;

    bool has_ready_fibers() const noexcept override;

    void suspend_until( std::chrono::steady_clock::time_point const&) noexcept override;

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

#endif // BOOST_FIBERS_ALGO_WORK_STEALING_H
