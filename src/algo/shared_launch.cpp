
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/algo/shared_launch.hpp"

#if ! defined(BOOST_FIBERS_NO_ATOMICS)

#include <boost/assert.hpp>
#include <boost/context/detail/prefetch.hpp>

#include "boost/fiber/type.hpp"

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace algo {

// Constructed by the first instance, because the constructor of another static object might already
// launch fibers. Never destroyed, because threads might still use it while the process ends.
shared_launch::group &
shared_launch::get_group_() noexcept {
    static group & g = * new group();
    return g;
}

shared_launch::shared_launch( bool suspend) :
    stealing_algorithm( get_group_(), acquire< shard >( get_group_() ), suspend) {
}

void
shared_launch::awakened( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( ! ctx->ready_is_linked() );
    BOOST_ASSERT( ctx->is_resumable() );
    if ( ctx->is_started() ) {
        ctx->ready_link( started_);
        return;
    }
    // the fiber belongs to the thread that starts it
    ctx->detach();
    push_( ctx);
}

context *
shared_launch::pick_next() noexcept {
    context * active_ctx = context::active();
    const bool dispatcher = is_dispatcher_( active_ctx);
    context * ctx = nullptr;
    if ( 0 < round_ || started_.empty() ) {
        ctx = shard_.pop();
        if ( nullptr == ctx && dispatcher && member_ && started_.empty() ) {
            // Only one: this thread starts it immediately. If it terminates, then it has not to
            // execute further fibers of the other thread.
            ctx = steal_( 1);
        }
        round_ = nullptr != ctx && 0 < round_ ? round_ - 1 : 0;
    }
    if ( nullptr != ctx) {
        boost::context::detail::prefetch_range( ctx, sizeof( context) );
        // from now on the fiber belongs to this thread
        active_ctx->attach( ctx);
    } else if ( ! started_.empty() ) {
        ctx = & started_.front();
        started_.pop_front();
        if ( is_dispatcher_( ctx) ) {
            // each started fiber had its turn, now it is the turn of the launched ones
            round_ = next_round_();
        }
    }
    if ( dispatcher && nullptr != ctx) {
        hand_over_();
    }
    return ctx;
}

bool
shared_launch::has_ready_fibers() const noexcept {
    // the queue contains the dispatcher-context while another context is running
    for ( context const& ctx : started_) {
        if ( ! is_dispatcher_( & ctx) ) {
            return true;
        }
    }
    return has_shared_fibers_();
}

void
shared_launch::attach_thread_() noexcept {
    member_ = true;
}

// This thread still has to execute its own fibers: another member might be blocked till this thread
// has terminated. It does not start fibers of other threads any more, because one of them might wait
// for the end of this thread.
void
shared_launch::detach_thread_( bool) noexcept {
    retire_();
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif
