
//          Copyright Oliver Kowalke 2017.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_CUDA_WAITFOR_H
#define BOOST_FIBERS_CUDA_WAITFOR_H

#include <initializer_list>
#include <set>
#include <tuple>
#include <vector>

#include <cuda_runtime_api.h>

#include <boost/core/ignore_unused.hpp>

#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/is_all_same.hpp>
#include <boost/fiber/detail/one_shot_event.hpp>
#include <boost/fiber/detail/spinlock.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace cuda {
namespace detail {

// cudaStreamAddCallback is pending for deprecation as of CUDA 10.0; the
// replacement is cudaLaunchHostFunc. Unlike the stream callback, the host
// function callback receives neither the originating stream nor a status
// code, so the two code paths need slightly different plumbing.
// In CUDA 13.2 cudaLaunchHostFunc_v2 was introduced which allows passing
// flags to configure the behavior of the CUDA runtime managed thread
// executing the callback.
#if CUDART_VERSION >= 13020
#   define BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC 2
#elif CUDART_VERSION >= 10000
#   define BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC 1
#endif

#ifdef BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC
template< typename Rendezvous >
static void CUDART_CB trampoline( void * vp) {
    Rendezvous * data = static_cast< Rendezvous * >( vp);
    data->notify();
}
#else
template< typename Rendezvous >
static void CUDART_CB trampoline( cudaStream_t st, cudaError_t status, void * vp) {
    Rendezvous * data = static_cast< Rendezvous * >( vp);
    data->notify( st, status);
}
#endif

// A rendezvous lives on the stack of the waiting fiber. The fiber destroys it as soon as the
// event has been signaled, therefore this has to be the last access of the callback.
class single_stream_rendezvous {
public:
    single_stream_rendezvous( unsigned int sync_mode, cudaStream_t st) :
        st_{ st } {

#if BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC == 2
        cudaError_t status = ::cudaLaunchHostFunc_v2( st_, trampoline< single_stream_rendezvous >, this, sync_mode);
#elif BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC == 1
        boost::ignore_unused( sync_mode); // sync_mode is not supported with cudaLaunchHostFunc, so we ignore it
        cudaError_t status = ::cudaLaunchHostFunc( st_, trampoline< single_stream_rendezvous >, this);
#else
        boost::ignore_unused( sync_mode); // sync_mode is not supported with cudaStreamAddCallback, so we ignore it
        unsigned int flags = 0;           // flags are different than sync_mode and must be 0
        cudaError_t status = ::cudaStreamAddCallback( st_, trampoline< single_stream_rendezvous >, this, flags);
#endif
        if ( cudaSuccess != status) {
            // the callback will not be executed
            notify( st_, status);
        }
    }

#ifdef BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC
    void notify() noexcept {
        notify( st_, cudaSuccess);
    }
#endif

    void notify( cudaStream_t, cudaError_t status) noexcept {
        status_ = status;
        event_.signal();
    }

    std::tuple< cudaStream_t, cudaError_t > wait() {
        event_.wait();
        return std::make_tuple( st_, status_);
    }

private:
    boost::fibers::detail::one_shot_event   event_{};
    cudaStream_t                            st_{};
    cudaError_t                             status_{ cudaErrorUnknown };
};

class many_streams_rendezvous {
public:
    many_streams_rendezvous( unsigned int sync_mode, std::initializer_list< cudaStream_t > l) :
            stx_{ l } {
        // callbacks remove their stream from stx_ while this loop launches the others
        const std::vector< cudaStream_t > stx( stx_.begin(), stx_.end() );
        results_.reserve( stx.size() );
#ifdef BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC
        hostfunc_ctx_.reserve( stx.size() );
#endif
        for ( cudaStream_t st : stx) {
#if BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC == 2
            hostfunc_ctx_.push_back( hostfunc_context{ this, st } );
            cudaError_t status = ::cudaLaunchHostFunc_v2( st, trampoline< hostfunc_context >, & hostfunc_ctx_.back(), sync_mode);
#elif BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC == 1
            boost::ignore_unused( sync_mode); // sync_mode is not supported with cudaLaunchHostFunc, so we ignore it
            hostfunc_ctx_.push_back( hostfunc_context{ this, st } );
            cudaError_t status = ::cudaLaunchHostFunc( st, trampoline< hostfunc_context >, & hostfunc_ctx_.back() );
#else
            boost::ignore_unused( sync_mode); // sync_mode is not supported with cudaStreamAddCallback, so we ignore it
            unsigned int flags = 0;           // flags are different than sync_mode and must be 0
            cudaError_t status = ::cudaStreamAddCallback( st, trampoline< many_streams_rendezvous >, this, flags);
#endif
            if ( cudaSuccess != status) {
                // the callback will not be executed
                notify( st, status);
            }
        }
    }

    void notify( cudaStream_t st, cudaError_t status) noexcept {
        // not a fibers::mutex: it would create a scheduler for the thread of the CUDA runtime
        boost::fibers::detail::spinlock_lock lk{ splk_ };
        stx_.erase( st);
        results_.push_back( std::make_tuple( st, status) );
        const bool last = stx_.empty();
        lk.unlock();
        if ( last) {
            event_.signal();
        }
    }

    std::vector< std::tuple< cudaStream_t, cudaError_t > > wait() {
        event_.wait();
        return results_;
    }

private:
#ifdef BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC
    struct hostfunc_context {
        many_streams_rendezvous *  rendezvous;
        cudaStream_t               st;

        void notify() noexcept {
            rendezvous->notify( st, cudaSuccess);
        }
    };
#endif
    boost::fibers::detail::one_shot_event                   event_{};
    boost::fibers::detail::spinlock                         splk_{};
    std::set< cudaStream_t >                                stx_;
    std::vector< std::tuple< cudaStream_t, cudaError_t > >  results_;
#ifdef BOOST_FIBER_CUDA_USE_LAUNCHHOSTFUNC
    std::vector< hostfunc_context >                         hostfunc_ctx_;
#endif
};

}

void waitfor_all();

inline
std::tuple< cudaStream_t, cudaError_t > waitfor_all(unsigned int sync_mode, cudaStream_t st) {
    detail::single_stream_rendezvous rendezvous( sync_mode, st);
    return rendezvous.wait();
}

inline
std::tuple< cudaStream_t, cudaError_t > waitfor_all( cudaStream_t st) {
    return waitfor_all( 0u, st);
}

template< typename ... STP >
std::vector< std::tuple< cudaStream_t, cudaError_t > > waitfor_all( unsigned int sync_mode, cudaStream_t st0, STP ... stx) {
    static_assert( boost::fibers::detail::is_all_same< cudaStream_t, STP ...>::value, "all arguments must be of type `CUstream*`.");
    detail::many_streams_rendezvous rendezvous{ sync_mode, { st0, stx ... } };
    return rendezvous.wait();
}

template< typename ... STP >
std::vector< std::tuple< cudaStream_t, cudaError_t > > waitfor_all( cudaStream_t st0, STP ... stx) {
    // not 0: it could be converted to cudaStream_t too, the call would be ambiguous
    return waitfor_all( 0u, st0, stx ...);
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_CUDA_WAITFOR_H
