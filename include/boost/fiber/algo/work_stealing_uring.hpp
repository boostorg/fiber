// Distributed under the Boost Software License, Version 1.0.
#ifndef BOOST_FIBERS_ALGO_WORK_STEALING_URING_HPP
#define BOOST_FIBERS_ALGO_WORK_STEALING_URING_HPP

#include <cstdint>
#include <memory>
#include <boost/fiber/algo/algorithm.hpp>

namespace boost {
namespace fibers {
namespace detail { struct uring_operation; }

namespace algo {

class BOOST_FIBERS_DECL work_stealing_uring final : public algorithm {
    struct state;
    std::unique_ptr< state > state_;
    friend struct detail::uring_operation;

public:
    explicit work_stealing_uring( std::uint32_t thread_count, bool suspend = true);
    work_stealing_uring( std::uint32_t thread_count, bool suspend, bool eager_completion);
    work_stealing_uring( std::uint32_t thread_count, bool suspend, bool eager_completion, bool batch_submission);
    ~work_stealing_uring() override;

    void awakened( context *) noexcept override;
    context * pick_next() noexcept override;
    bool has_ready_fibers() const noexcept override;
    void suspend_until( std::chrono::steady_clock::time_point const&) noexcept override;
    void notify() noexcept override;
};

}}}

#endif
