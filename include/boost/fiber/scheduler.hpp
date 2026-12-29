//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_FIBER_MANAGER_H
#define BOOST_FIBERS_FIBER_MANAGER_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <boost/config.hpp>
#include <boost/context/fiber.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive_ptr.hpp>
#include <boost/intrusive/set.hpp>
#include <boost/intrusive/slist.hpp>

#include <boost/fiber/algo/algorithm.hpp>
#include <boost/fiber/context.hpp>
#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/data.hpp>
#include <boost/fiber/detail/spinlock.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

#ifdef _MSC_VER
# pragma warning(push)
# pragma warning(disable:4251)
#endif

namespace boost {
namespace fibers {

class BOOST_FIBERS_DECL scheduler {
public:
    struct timepoint_less {
        bool operator()( context const& l, context const& r) const noexcept {
            return l.tp_ < r.tp_;
        }
    };

    typedef intrusive::list<
                context,
                intrusive::member_hook<
                    context, detail::ready_hook, & context::ready_hook_ >,
                intrusive::constant_time_size< false >
            >                                               ready_queue_type;
    typedef intrusive::list<
                context,
                intrusive::member_hook<
                    context, detail::worker_hook, & context::worker_hook_ >,
                intrusive::constant_time_size< false >
            >                                               worker_queue_type;

    // Context' that wait with a deadline, sorted by the deadline. An algorithm that moves waiting
    // context' to a fiber_pool uses such a queue too.
    class BOOST_FIBERS_DECL sleep_queue {
    private:
        intrusive::multiset<
                context,
                intrusive::member_hook<
                    context, detail::sleep_hook, & context::sleep_hook_ >,
                intrusive::constant_time_size< false >,
                intrusive::compare< timepoint_less >
            >                                               queue_{};

    public:
        bool empty() const noexcept {
            return queue_.empty();
        }

        // returns max() if the queue is empty
        std::chrono::steady_clock::time_point next_deadline() const noexcept {
            return queue_.empty() ? (std::chrono::steady_clock::time_point::max)()
                                  : queue_.begin()->deadline();
        }

        // returns false if the context waits without a deadline, then it is not added
        bool push( context * ctx) noexcept {
            if ( (std::chrono::steady_clock::time_point::max)() == ctx->deadline() ) {
                return false;
            }
            ctx->sleep_link( queue_);
            return true;
        }

        // Removes a context that has reached its deadline and has not been notified before.
        // The caller has to make it ready. Returns nullptr if there is no such context.
        context * pop( std::chrono::steady_clock::time_point const& now) noexcept;
    };
private:
    typedef intrusive::slist<
                context,
                intrusive::member_hook<
                    context, detail::terminated_hook, & context::terminated_hook_ >,
                intrusive::linear< true >,
                intrusive::cache_last< true >
            >                                               terminated_queue_type;

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    typedef intrusive::slist<
                context,
                intrusive::member_hook<
                    context, detail::remote_ready_hook, & context::remote_ready_hook_ >,
                intrusive::linear< true >,
                intrusive::cache_last< true >
            >                                               remote_ready_queue_type;
    // remote ready-queue contains context' signaled by schedulers
    // running in other threads
    detail::spinlock                                            remote_ready_splk_{};
    remote_ready_queue_type                                     remote_ready_queue_{};
    // count of other threads that execute schedule_from_remote(): they use
    // the algorithm even if the signaled context has already been resumed
    std::atomic< std::size_t >                                  notifiers_{ 0 };
#endif
    algo::algorithm::ptr_t             algo_;
    // replaces algo_ after the dispatcher-context has returned from algo_
    algo::algorithm::ptr_t             next_algo_{};
    // the dispatcher-context executes a function of algo_ that might execute completion
    // handlers
    bool                               algo_in_use_{ false };
    // sleep-queue contains context' which have been called
    // scheduler::wait_until()
    sleep_queue                                                 sleep_queue_{};
    // worker-queue contains all context' managed by this scheduler
    // except main-context and dispatcher-context
    // unlink happens on destruction of a context
    worker_queue_type                                           worker_queue_{};
    // terminated-queue contains context' which have been terminated
    terminated_queue_type                                       terminated_queue_{};
    intrusive_ptr< context >                                    dispatcher_ctx_{};
    context                                                 *   main_ctx_{ nullptr };
    bool                                                        shutdown_{ false };

    void release_terminated_() noexcept;

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    void remote_ready2ready_() noexcept;

    void wait_for_notifiers_() noexcept;
#endif

    void sleep2ready_() noexcept;

    // passes a ready context to the algorithm
    void awakened_( context *) noexcept;

    // returns the next context selected by the algorithm
    context * pick_next_() noexcept;

    // The thread terminates and has no fiber left. The fibers that the algorithm shares with
    // other threads are not contained in worker_queue_.
    bool finished_() noexcept;

public:
    scheduler(algo::algorithm::ptr_t algo) noexcept;

    scheduler( scheduler const&) = delete;
    scheduler & operator=( scheduler const&) = delete;

    virtual ~scheduler();

    void schedule( context *) noexcept;

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    void schedule_from_remote( context *) noexcept;
#endif

    boost::context::fiber dispatch() noexcept;

    boost::context::fiber terminate( detail::spinlock_lock &, context *) noexcept;

    void yield( context *) noexcept;

    bool wait_until( context *,
                     std::chrono::steady_clock::time_point const&) noexcept;

    bool wait_until( context *,
                     std::chrono::steady_clock::time_point const&,
                     detail::spinlock_lock &,
                     waker &&) noexcept;

    void suspend() noexcept;
    void suspend( detail::spinlock_lock &) noexcept;

    // The context was suspended by a wait operation, but it can not be notified yet. Called by
    // the context that was resumed instead.
    void suspended( context * ctx) noexcept {
        if ( ! algo_->suspended_( ctx) ) {
            // the context remains in this scheduler, which wakes it at its deadline
            sleep_queue_.push( ctx);
        }
    }

    bool has_ready_fibers() const noexcept;

    void set_algo( algo::algorithm::ptr_t) noexcept;

    void attach_main_context( context *) noexcept;

    void attach_dispatcher_context( intrusive_ptr< context >) noexcept;

    void attach_worker_context( context *) noexcept;

    void detach_worker_context( context *) noexcept;
};

}}

#ifdef _MSC_VER
# pragma warning(pop)
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_FIBER_MANAGER_H
