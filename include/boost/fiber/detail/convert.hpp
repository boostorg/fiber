
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_DETAIL_CONVERT_H
#define BOOST_FIBERS_DETAIL_CONVERT_H

#include <chrono>
#include <memory>

#include <boost/config.hpp>

#include <boost/fiber/detail/config.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace detail {

inline
std::chrono::steady_clock::time_point convert(
        std::chrono::steady_clock::time_point const& timeout_time) noexcept {
    return timeout_time;
}

// The deadline of an operation that blocks for timeout_duration at most. A duration that
// exceeds the range of the clock, for instance duration::max(), means no deadline.
template< typename Rep, typename Period >
std::chrono::steady_clock::time_point convert(
        std::chrono::duration< Rep, Period > const& timeout_duration) {
    // floating-point, because a conversion to the period of the clock might overflow
    const double seconds = std::chrono::duration< double >( timeout_duration).count();
    // about 100 years
    if ( 3.e9 < seconds) {
        return (std::chrono::steady_clock::time_point::max)();
    }
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    return 0. < seconds
        ? now + std::chrono::duration_cast< std::chrono::steady_clock::duration >( timeout_duration)
        : now;
}

template< typename Clock, typename Duration >
std::chrono::steady_clock::time_point convert(
        std::chrono::time_point< Clock, Duration > const& timeout_time) {
    const typename Clock::time_point now = Clock::now();
    // the difference might overflow if the time has already passed
    return timeout_time <= now
        ? std::chrono::steady_clock::now()
        : convert( timeout_time - now);
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_DETAIL_CONVERT_H
