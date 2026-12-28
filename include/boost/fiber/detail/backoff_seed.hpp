
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_DETAIL_BACKOFF_SEED_H
#define BOOST_FIBERS_DETAIL_BACKOFF_SEED_H

#include <functional>
#include <random>
#include <thread>

#include <boost/config.hpp>

#include <boost/fiber/detail/config.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace detail {

// Seed for the random delays of the spinlocks. The threads need different values, but no
// entropy. std::random_device is not suitable: it might throw, but lock() is noexcept.
inline
std::minstd_rand::result_type backoff_seed() noexcept {
    return static_cast< std::minstd_rand::result_type >(
            std::hash< std::thread::id >{}( std::this_thread::get_id() ) );
}

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_DETAIL_BACKOFF_SEED_H
