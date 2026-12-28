
//          Copyright Oliver Kowalke 2017.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_HIP_WAITFOR_H
#define BOOST_FIBERS_HIP_WAITFOR_H

#include <initializer_list>
#include <set>
#include <tuple>
#include <vector>

#include <hip/hip_runtime.h>

#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/is_all_same.hpp>
#include <boost/fiber/detail/one_shot_event.hpp>
#include <boost/fiber/detail/spinlock.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace hip {
namespace detail {

// hipLaunchHostFunc is a newer alternative to hipStreamAddCallback and has
// been available since HIP 5.2.0. Unlike the stream callback, the host
// function callback receives neither the originating stream nor a status
// code, so the two code paths need slightly different plumbing.
#if HIP_VERSION >= 50200000
#   define BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC 1
#endif

#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
template< typename Rendezvous >
static void trampoline( void * vp) {
    Rendezvous * data = static_cast< Rendezvous * >( vp);
    data->notify();
}
#else
template< typename Rendezvous >
static void trampoline( hipStream_t st, hipError_t status, void * vp) {
    Rendezvous * data = static_cast< Rendezvous * >( vp);
    data->notify( st, status);
}
#endif

// A rendezvous lives on the stack of the waiting fiber. The fiber destroys it as soon as the
// event has been signaled, therefore this has to be the last access of the callback.
class single_stream_rendezvous {
public:
    single_stream_rendezvous( hipStream_t st) :
        st_{ st } {
#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
        hipError_t status = ::hipLaunchHostFunc( st_, trampoline< single_stream_rendezvous >, this);
#else
        unsigned int flags = 0;
        hipError_t status = ::hipStreamAddCallback( st_, trampoline< single_stream_rendezvous >, this, flags);
#endif
        if ( hipSuccess != status) {
            // the callback will not be executed
            notify( st_, status);
        }
    }

#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
    void notify() noexcept {
        notify( st_, hipSuccess);
    }
#endif

    void notify( hipStream_t, hipError_t status) noexcept {
        status_ = status;
        event_.signal();
    }

    std::tuple< hipStream_t, hipError_t > wait() {
        event_.wait();
        return std::make_tuple( st_, status_);
    }

private:
    boost::fibers::detail::one_shot_event   event_{};
    hipStream_t                             st_{};
    hipError_t                              status_{ hipErrorUnknown };
};

class many_streams_rendezvous {
public:
    many_streams_rendezvous( std::initializer_list< hipStream_t > l) :
            stx_{ l } {
        // callbacks remove their stream from stx_ while this loop launches the others
        const std::vector< hipStream_t > stx( stx_.begin(), stx_.end() );
        results_.reserve( stx.size() );
#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
        hostfunc_ctx_.reserve( stx.size() );
#endif
        for ( hipStream_t st : stx) {
#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
            hostfunc_ctx_.push_back( hostfunc_context{ this, st } );
            hipError_t status = ::hipLaunchHostFunc( st, trampoline< hostfunc_context >, & hostfunc_ctx_.back() );
#else
            unsigned int flags = 0;
            hipError_t status = ::hipStreamAddCallback( st, trampoline< many_streams_rendezvous >, this, flags);
#endif
            if ( hipSuccess != status) {
                // the callback will not be executed
                notify( st, status);
            }
        }
    }

    void notify( hipStream_t st, hipError_t status) noexcept {
        // not a fibers::mutex: it would create a scheduler for the thread of the HIP runtime
        boost::fibers::detail::spinlock_lock lk{ splk_ };
        stx_.erase( st);
        results_.push_back( std::make_tuple( st, status) );
        const bool last = stx_.empty();
        lk.unlock();
        if ( last) {
            event_.signal();
        }
    }

    std::vector< std::tuple< hipStream_t, hipError_t > > wait() {
        event_.wait();
        return results_;
    }

private:
#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
    struct hostfunc_context {
        many_streams_rendezvous *  rendezvous;
        hipStream_t                st;

        void notify() noexcept {
            rendezvous->notify( st, hipSuccess);
        }
    };
#endif
    boost::fibers::detail::one_shot_event                   event_{};
    boost::fibers::detail::spinlock                         splk_{};
    std::set< hipStream_t >                                 stx_;
    std::vector< std::tuple< hipStream_t, hipError_t > >    results_;
#ifdef BOOST_FIBER_HIP_USE_LAUNCHHOSTFUNC
    std::vector< hostfunc_context >                         hostfunc_ctx_;
#endif
};

}

void waitfor_all();

inline
std::tuple< hipStream_t, hipError_t > waitfor_all( hipStream_t st) {
    detail::single_stream_rendezvous rendezvous( st);
    return rendezvous.wait();
}

template< typename ... STP >
std::vector< std::tuple< hipStream_t, hipError_t > > waitfor_all( hipStream_t st0, STP ... stx) {
    static_assert( boost::fibers::detail::is_all_same< hipStream_t, STP ...>::value, "all arguments must be of type `CUstream*`.");
    detail::many_streams_rendezvous rendezvous{ st0, stx ... };
    return rendezvous.wait();
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_HIP_WAITFOR_H
