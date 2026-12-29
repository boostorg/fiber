
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_ALGO_SHARED_LAUNCH_H
#define BOOST_FIBERS_ALGO_SHARED_LAUNCH_H

#include <cstddef>

#include <boost/config.hpp>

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

// The threads that use this algorithm share a fiber until it is started: a thread without ready
// fibers takes a fiber that another thread has launched. The thread that calls the function of the
// fiber executes it till its end. The fiber does not migrate, therefore it can use thread_local
// variables and errno like a fiber of round_robin.
//
// A thread executes the fibers that it has launched, unless another thread takes them before.
class BOOST_FIBERS_DECL shared_launch : public detail::stealing_algorithm {
private:
    // ready fibers that this thread has started, its main- and its dispatcher-context
    queue_type          started_{};
    // count of launched fibers that this thread starts before it resumes the started ones
    std::size_t         round_{ 0 };

    static group & get_group_() noexcept;

public:
    // suspend: a thread without ready fibers blocks instead of polling the other queues
    explicit shared_launch( bool suspend = true);

    shared_launch( shared_launch const&) = delete;
    shared_launch & operator=( shared_launch const&) = delete;

    void awakened( context *) noexcept override;

    context * pick_next() noexcept override;

    bool has_ready_fibers() const noexcept override;

    void attach_thread_() noexcept override;

    void detach_thread_( bool) noexcept override;
};

}}}

#endif

#ifdef _MSC_VER
# pragma warning(pop)
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_ALGO_SHARED_LAUNCH_H
