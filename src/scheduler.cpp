
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/scheduler.hpp"

#include <chrono>
#include <mutex>
#include <thread>

#include <boost/assert.hpp>

#include "boost/fiber/context.hpp"
#include "boost/fiber/exceptions.hpp"

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {

void
scheduler::release_terminated_() noexcept {
    while ( ! terminated_queue_.empty() ) {
        context * ctx = & terminated_queue_.front();
        terminated_queue_.pop_front();
        BOOST_ASSERT( ctx->is_context( type::worker_context) );
        BOOST_ASSERT( ! ctx->is_context( type::pinned_context) );
        BOOST_ASSERT( this == ctx->get_scheduler() );
        // the fiber has ended
        BOOST_ASSERT( ! ctx->is_resumable() );
        BOOST_ASSERT( ! ctx->worker_is_linked() );
        BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
        BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
        BOOST_ASSERT( ! ctx->sleep_is_linked() );
        BOOST_ASSERT( ctx->wait_queue_.empty() );
        BOOST_ASSERT( ctx->terminated_);
        // if last reference, e.g. fiber::join() or fiber::detach()
        // have been already called, this will call ~context(),
        // the context is automatically removeid from worker-queue
        intrusive_ptr_release( ctx);
    }
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
void
scheduler::remote_ready2ready_() noexcept {
    remote_ready_queue_type tmp;
    detail::spinlock_lock lk{ remote_ready_splk_ };
    remote_ready_queue_.swap( tmp);
    lk.unlock();
    // get context from remote ready-queue
    while ( ! tmp.empty() ) {
        context * ctx = & tmp.front();
        tmp.pop_front();
        // store context in local queues
        schedule( ctx);
    }
}

void
scheduler::wait_for_notifiers_() noexcept {
    // takes a short time: algorithm::notify() does not wait for this thread
#if defined(BOOST_WINDOWS)
    // At the end of a process Windows terminates the other threads before the main
    // thread destroys its scheduler, if boost_fiber is a DLL. A thread that was
    // terminated in notify() never decrements notifiers_.
    const std::chrono::steady_clock::time_point timeout =
            std::chrono::steady_clock::now() + std::chrono::seconds( 1);
#endif
    while ( 0 != notifiers_.load( std::memory_order_acquire) ) {
#if defined(BOOST_WINDOWS)
        if ( timeout < std::chrono::steady_clock::now() ) {
            break;
        }
#endif
        std::this_thread::yield();
    }
}
#endif

void
scheduler::sleep2ready_() noexcept {
    // move context which the deadline has reached
    // to ready-queue
    // sleep-queue is sorted (ascending)
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    sleep_queue_type::iterator e = sleep_queue_.end();
    for ( sleep_queue_type::iterator i = sleep_queue_.begin(); i != e;) {
        context * ctx = & ( * i);
        // dispatcher context must never be pushed to sleep-queue
        BOOST_ASSERT( ! ctx->is_context( type::dispatcher_context) );
        BOOST_ASSERT( main_ctx_ == ctx || ctx->worker_is_linked() );
        BOOST_ASSERT( ! ctx->ready_is_linked() );
        // remote_ready_hook_ can be linked in that point in case when the ctx
        // has been signaled concurrently when sleep2ready_ is called. In that
        // case sleep_waker_.wake() is just no-op, because sleep_waker_ is
        // outdated
        BOOST_ASSERT( ! ctx->terminated_is_linked() );
        // set fiber to state_ready if deadline was reached
        if ( ctx->tp_ <= now) {
            // remove context from sleep-queue
            i = sleep_queue_.erase( i);
            // reset sleep-tp
            ctx->tp_ = (std::chrono::steady_clock::time_point::max)();
            // false if the context has already been signaled
            ctx->timed_out_ = ctx->sleep_waker_.claim();
            if ( ctx->timed_out_) {
                // last access: the algorithm might pass the context to another thread
                ctx->sleep_waker_.schedule();
            }
        } else {
            break; // first context with now < deadline
        }
    }
}

void
scheduler::awakened_( context * ctx) noexcept {
    BOOST_ASSERT( ! ctx->ready_);
    ctx->ready_ = true;
    // last access: the algorithm might pass the context to another thread, which resumes and
    // destroys it before awakened() returns
    algo_->awakened( ctx);
}

context *
scheduler::pick_next_() noexcept {
    context * ctx = algo_->pick_next();
    if ( nullptr != ctx) {
        ctx->ready_ = false;
    }
    return ctx;
}

bool
scheduler::finished_() const noexcept {
    return shutdown_ && worker_queue_.empty() && ! algo_->has_ready_fibers();
}

scheduler::scheduler(algo::algorithm::ptr_t algo) noexcept :
    algo_{algo} {
    algo_->attach_thread_();
}

scheduler::~scheduler() {
    BOOST_ASSERT( nullptr != main_ctx_);
    BOOST_ASSERT( nullptr != dispatcher_ctx_.get() );
    BOOST_ASSERT( context::active() == main_ctx_);
    // the main-context ends like a worker-context, see context::terminate()
    main_ctx_->release_fss_data_();
    // signal dispatcher-context termination
    shutdown_ = true;
    algo_->detach_thread_();
    // resume pending fibers
    // by resuming dispatcher-context
    context::active()->suspend();
    // no context' in worker-queue
    BOOST_ASSERT( worker_queue_.empty() );
    BOOST_ASSERT( terminated_queue_.empty() );
    BOOST_ASSERT( sleep_queue_.empty() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    // the threads that have signaled the last context' might still use *this
    wait_for_notifiers_();
#endif
    // set active context to nullptr
    context::reset_active();
    // deallocate dispatcher-context
    BOOST_ASSERT( ! dispatcher_ctx_->ready_is_linked() );
    dispatcher_ctx_.reset();
    // set main-context to nullptr
    main_ctx_ = nullptr;
}

boost::context::fiber
scheduler::dispatch() noexcept {
    BOOST_ASSERT( context::active() == dispatcher_ctx_);
    for (;;) {
        while ( nullptr != next_algo_) {
            // a completion handler has replaced the algorithm
            set_algo( std::move( next_algo_) );
        }
        if ( finished_() ) {
            // all fibers of this thread have terminated, the dispatcher-context ends as
            // last one: its fiber-specific data were set by completion handlers
            dispatcher_ctx_->release_fss_data_();
            if ( finished_() ) {
                break;
            }
            // a cleanup function has launched a fiber
        }
        // release terminated context'
        release_terminated_();
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
        // get context' from remote ready-queue
        remote_ready2ready_();
#endif
        // get sleeping context'
        // must be called after remote_ready2ready_()
        sleep2ready_();
        // get next ready context
        algo_in_use_ = true;
        context * ctx = pick_next_();
        algo_in_use_ = false;
        if ( nullptr != ctx) {
            BOOST_ASSERT( ctx->is_resumable() );
            BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
            BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
            BOOST_ASSERT( ! ctx->sleep_is_linked() );
            BOOST_ASSERT( ! ctx->terminated_is_linked() );
            // push dispatcher-context to ready-queue
            // so that ready-queue never becomes empty
            ctx->resume( dispatcher_ctx_.get() );
            BOOST_ASSERT( context::active() == dispatcher_ctx_.get() );
        } else if ( nullptr == next_algo_ && ! ( shutdown_ && worker_queue_.empty() ) ) {
            // If another thread has taken the last fiber of a terminating thread, then nobody
            // would notify this thread any more.
            // no ready context, wait till signaled
            // set deadline to highest value
            std::chrono::steady_clock::time_point suspend_time =
                    (std::chrono::steady_clock::time_point::max)();
            // get lowest deadline from sleep-queue
            sleep_queue_type::iterator i = sleep_queue_.begin();
            if ( sleep_queue_.end() != i) {
                suspend_time = i->tp_;
            }
            // no ready context, wait till signaled
            algo_in_use_ = true;
            algo_->suspend_until( suspend_time);
            algo_in_use_ = false;
        }
    }
    // release termianted context'
    release_terminated_();
    // return to main-context
    return main_ctx_->resume_on_exit();
}

void
scheduler::schedule( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    // remove context ctx from sleep-queue
    // (might happen if blocked in timed_mutex::try_lock_until())
    if ( ctx->sleep_is_linked() ) {
        // unlink it from sleep-queue
        ctx->sleep_unlink();
    }
    // push new context to ready-queue
    awakened_( ctx);
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
void
scheduler::schedule_from_remote( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    // another thread might signal the main-context of this thread
    BOOST_ASSERT( ! ctx->is_context( type::dispatcher_context) );
    BOOST_ASSERT( this == ctx->get_scheduler() );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    // protect for concurrent access
    detail::spinlock_lock lk{ remote_ready_splk_ };
    BOOST_ASSERT( nullptr != main_ctx_);
    BOOST_ASSERT( nullptr != dispatcher_ctx_.get() );
    // as soon as the lock is released, ctx might be resumed and its thread might
    // terminate or replace the algorithm: it waits until notifiers_ is zero
    notifiers_.fetch_add( 1, std::memory_order_relaxed);
    algo::algorithm * algo = algo_.get();
    // push new context to remote ready-queue
    ctx->remote_ready_link( remote_ready_queue_);
    lk.unlock();
    // notify scheduler
    algo->notify();
    // last access: *this might be destroyed as soon as notifiers_ is zero
    notifiers_.fetch_sub( 1, std::memory_order_release);
}
#endif

boost::context::fiber
scheduler::terminate( detail::spinlock_lock & lk, context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( context::active() == ctx);
    BOOST_ASSERT( this == ctx->get_scheduler() );
    BOOST_ASSERT( ctx->is_context( type::worker_context) );
    BOOST_ASSERT( ! ctx->is_context( type::pinned_context) );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->sleep_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    BOOST_ASSERT( ctx->wait_queue_.empty() );
    // store the terminated fiber in the terminated-queue
    // the dispatcher-context will call release_terminated_()
    ctx->terminated_link( terminated_queue_);
    // remove from the worker-queue
    ctx->worker_unlink();
    // release lock
    lk.unlock();
    // this fiber ends, resume another fiber
    return pick_next_()->resume_on_exit();
}

void
scheduler::yield( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( context::active() == ctx);
    BOOST_ASSERT( ctx->is_context( type::worker_context) || ctx->is_context( type::main_context) );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->sleep_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    // resume another fiber
    pick_next_()->resume( ctx);
}

bool
scheduler::wait_until( context * ctx,
                       std::chrono::steady_clock::time_point const& sleep_tp) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( context::active() == ctx);
    BOOST_ASSERT( ctx->is_context( type::worker_context) || ctx->is_context( type::main_context) );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->sleep_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    ctx->sleep_waker_ = ctx->create_waker();
    ctx->timed_out_ = false;
    ctx->tp_ = sleep_tp;
    ctx->sleep_link( sleep_queue_);
    // resume another context
    pick_next_()->resume();
    // context has been resumed
    // the clock does not tell the reason: a context that was signaled in
    // time might be resumed after the deadline
    return ! ctx->timed_out_;
}

bool
scheduler::wait_until( context * ctx,
                       std::chrono::steady_clock::time_point const& sleep_tp,
                       detail::spinlock_lock & lk,
                       waker && w) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( context::active() == ctx);
    BOOST_ASSERT( ctx->is_context( type::worker_context) || ctx->is_context( type::main_context) );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->sleep_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    // push active context to sleep-queue
    ctx->sleep_waker_ = std::move( w);
    ctx->timed_out_ = false;
    ctx->tp_ = sleep_tp;
    ctx->sleep_link( sleep_queue_);
    // resume another context
    pick_next_()->resume( lk);
    // context has been resumed
    return ! ctx->timed_out_;
}

void
scheduler::suspend() noexcept {
    BOOST_ASSERT_MSG( ! context::active()->is_context( type::dispatcher_context),
                      "dispatcher-context must not be suspended");
    // resume another context
    pick_next_()->resume();
}

void
scheduler::suspend( detail::spinlock_lock & lk) noexcept {
    BOOST_ASSERT_MSG( ! context::active()->is_context( type::dispatcher_context),
                      "dispatcher-context must not be suspended");
    // resume another context
    pick_next_()->resume( lk);
}

bool
scheduler::has_ready_fibers() const noexcept {
    return algo_->has_ready_fibers();
}

void
scheduler::set_algo( algo::algorithm::ptr_t algo) noexcept {
    if ( algo_in_use_) {
        // Called by a completion handler, or by a fiber that a completion handler has
        // launched: algo_ must not be destroyed before the dispatcher-context has returned
        // from its function.
        next_algo_ = std::move( algo);
        return;
    }
    if ( algo_ == algo) {
        // nothing to replace, the loop below would never end
        return;
    }
    // the properties of a context must not access the replaced algorithm any more
    auto attach_to_new = [&algo]( context * ctx) noexcept {
        fiber_properties * props = ctx->get_properties();
        if ( nullptr != props) {
            props->set_algorithm( nullptr);
        }
        algo->attach_context_( ctx);
    };
    // The new algorithm is attached first. If both share the same fibers with other threads,
    // the current one leaves them to the new one, otherwise the loop would never end.
    algo->attach_thread_();
    algo_->detach_thread_();
    // move remaining context in current scheduler to new one
    // has_ready_fibers() does not report the dispatcher-context
    algo_in_use_ = true;
    for ( context * ctx = pick_next_(); nullptr != ctx; ctx = pick_next_() ) {
        // The current algorithm might compare the properties of the contexts it still
        // contains. Therefore the properties are replaced one after the other.
        attach_to_new( ctx);
        ctx->ready_ = true;
        // last access, see awakened_()
        algo->awakened( ctx);
    }
    algo_in_use_ = false;
    // running and suspended context'
    for ( context & ctx : worker_queue_) {
        attach_to_new( & ctx);
    }
    attach_to_new( main_ctx_);
    attach_to_new( dispatcher_ctx_.get() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    detail::spinlock_lock lk{ remote_ready_splk_ };
    algo_.swap( algo);
    lk.unlock();
    // other threads might still notify the replaced algorithm,
    // it is destroyed at the end of this function
    wait_for_notifiers_();
#else
    algo_ = std::move( algo);
#endif
    if ( shutdown_) {
        algo_->detach_thread_();
    }
}

void
scheduler::attach_main_context( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    // main-context represents the execution context created
    // by the system, e.g. main()- or thread-context
    // should not be in worker-queue
    main_ctx_ = ctx;
    main_ctx_->scheduler_ = this;
    algo_->attach_context_( main_ctx_);
}

void
scheduler::attach_dispatcher_context( intrusive_ptr< context > ctx) noexcept {
    BOOST_ASSERT( ctx);
    // dispatcher context has to handle
    //    - remote ready context'
    //    - sleeping context'
    //    - extern event-loops
    //    - suspending the thread if ready-queue is empty (waiting on external event)
    // should not be in worker-queue
    dispatcher_ctx_.swap( ctx);
    // add dispatcher-context to ready-queue
    // so it is the first element in the ready-queue
    // if the main context tries to suspend the first time
    // the dispatcher-context is resumed and
    // scheduler::dispatch() is executed
    dispatcher_ctx_->scheduler_ = this;
    algo_->attach_context_( dispatcher_ctx_.get() );
    awakened_( dispatcher_ctx_.get() );
}

void
scheduler::attach_worker_context( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( nullptr == ctx->get_scheduler() );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->sleep_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    BOOST_ASSERT( ! ctx->worker_is_linked() );
    ctx->worker_link( worker_queue_);
    ctx->scheduler_ = this;
    algo_->attach_context_( ctx);
    // an attached context must belong at least to worker-queue
}

void
scheduler::detach_worker_context( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( this == ctx->get_scheduler() );
    BOOST_ASSERT( ! ctx->ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! ctx->remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! ctx->sleep_is_linked() );
    BOOST_ASSERT( ! ctx->terminated_is_linked() );
    BOOST_ASSERT( ctx->worker_is_linked() );
    BOOST_ASSERT( ! ctx->is_context( type::pinned_context) );
    ctx->worker_unlink();
    ctx->scheduler_ = nullptr;
    fiber_properties * props = ctx->get_properties();
    if ( nullptr != props) {
        // the algorithm of this thread might be destroyed before the context is attached again
        props->set_algorithm( nullptr);
    }
    // a detached context must not belong to any queue
}

}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif
