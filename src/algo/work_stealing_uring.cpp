// Distributed under the Boost Software License, Version 1.0.
#include <boost/fiber/algo/work_stealing_uring.hpp>
#include <boost/fiber/scheduler.hpp>
#include <boost/fiber/uring.hpp>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <vector>

#include <liburing.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace boost {
namespace fibers {
namespace {

struct request {
    context * waiter;
    int result;
    ::io_uring_sqe const* prepared = nullptr;
    request * next = nullptr;

    explicit request( context * ctx) noexcept : waiter( ctx), result( 0) {}
};

int fail( int error) noexcept {
    errno = error;
    return -1;
}

context * pop( scheduler::ready_queue_type & queue) noexcept {
    context * ctx = &queue.front();
    queue.pop_front();
    return ctx;
}

} // namespace

namespace algo {

struct work_stealing_uring::state {
    struct group {
        explicit group( std::uint32_t count) : workers( count, nullptr) {}
        std::mutex mutex;
        std::vector< state * > workers;
        std::size_t joined = 0;
    };

    ::io_uring ring{};
    int wake_fd;
    bool suspend;
    bool eager_completion;
    bool batch_submission;
    bool idle = false;  // protected by pool->mutex
    bool prefer_pinned = true;
    unsigned immediate_completions = 0;
    bool wake_armed = false;
    bool wake_completed = false;
    bool ring_wake_supported = true;
    request * pending = nullptr;
    request ** pending_tail = &pending;
    scheduler::ready_queue_type pinned, ready;
    std::shared_ptr< group > pool;
    std::size_t id = 0;

    state( bool sleep, bool eager, bool batch) :
        wake_fd( ::eventfd( 0, EFD_NONBLOCK | EFD_CLOEXEC)),
        suspend( sleep),
        eager_completion( eager),
        batch_submission( batch && !eager) {
        if ( wake_fd < 0) throw std::system_error( errno, std::generic_category(), "eventfd");
        ::io_uring_params params{};
        int rc = io_uring_queue_init_params( 256, &ring, &params);
        if ( rc == 0 && (!(params.features & IORING_FEAT_RW_CUR_POS) ||
                          !(params.features & IORING_FEAT_NODROP))) {
            io_uring_queue_exit( &ring);
            rc = -EOPNOTSUPP;
        }
        if ( rc < 0) {
            ::close( wake_fd);
            throw std::system_error( -rc, std::generic_category(), "io_uring initialization");
        }
    }

    void join( std::uint32_t count) {
        static std::mutex registration;
        static std::weak_ptr< group > forming;
        std::lock_guard< std::mutex > lock( registration);
        auto next = forming.lock();
        if ( ! next) {
            next = std::make_shared< group >( count);
            forming = next;
        }
        if ( next->workers.size() != count)
            throw std::invalid_argument( "inconsistent work_stealing_uring thread count");
        std::lock_guard< std::mutex > members( next->mutex);
        pool = next;
        id = pool->joined++;
        pool->workers[id] = this;
        if ( pool->joined == count) forming.reset();
    }

    ~state() {
        if ( pool) {
            std::lock_guard< std::mutex > lock( pool->mutex);
            pool->workers[id] = nullptr;
        }
        io_uring_queue_exit( &ring);
        ::close( wake_fd);
    }

    void signal() noexcept {
        eventfd_t one = 1;
        while ( ::eventfd_write( wake_fd, one) < 0 && errno == EINTR) {}
    }

    void drain_wake() noexcept {
        eventfd_t value;
        while ( ::eventfd_read( wake_fd, &value) < 0 && errno == EINTR) {}
    }

    void enqueue( request & op, ::io_uring_sqe const& prepared) noexcept {
        op.prepared = &prepared;
        *pending_tail = &op;
        pending_tail = &op.next;
    }

    // Only the dispatcher submits a deferred batch, after every waiter in
    // the batch has suspended. A wake poll lets GETEVENTS replace ppoll
    // when the dispatcher would otherwise enter the kernel twice.
    void submit_pending( bool wait, timespec const* limit = nullptr) noexcept {
        struct entry {
            ::io_uring_sqe * sqe;
            request * op;
        };
        entry batch[32];
        unsigned count = 0;
        bool combined = wait && ring_wake_supported &&
            (!limit || ((ring.features & IORING_FEAT_EXT_ARG) &&
                        (limit->tv_sec || limit->tv_nsec)));
        if ( combined && !wake_armed) {
            if ( auto * sqe = io_uring_get_sqe( &ring)) {
                *sqe = {};
                io_uring_prep_poll_add( sqe, wake_fd, POLLIN);
                io_uring_sqe_set_data( sqe, this);
                batch[count++] = {sqe, nullptr};
                wake_armed = true;
            } else {
                combined = false;
            }
        }
        while ( pending && count < 32) {
            auto * sqe = io_uring_get_sqe( &ring);
            if ( !sqe) break;
            auto * op = pending;
            pending = op->next;
            *sqe = *op->prepared;
            io_uring_sqe_set_data( sqe, op);
            batch[count++] = {sqe, op};
        }
        if ( !pending) pending_tail = &pending;

        int result = 0;
        if ( combined && !pending) {
            if ( limit) {
                ::__kernel_timespec ts{};
                ts.tv_sec = limit->tv_sec;
                ts.tv_nsec = limit->tv_nsec;
                ::io_uring_cqe * cqe;
                result = io_uring_submit_and_wait_timeout( &ring, &cqe, 1, &ts, nullptr);
            } else {
                result = io_uring_submit_and_wait( &ring, 1);
            }
        }
        // A wait can be interrupted or report a timeout after submitting
        // some or all SQEs. Check the real SQ head before retrying or failing.
        while ( io_uring_sq_ready( &ring)) {
            result = io_uring_submit( &ring);
            if ( result == -EINTR) continue;
            if ( result <= 0) break;
        }
        if ( unsigned remaining = io_uring_sq_ready( &ring)) {
            // Old NOPs may precede this batch. The current unconsumed SQEs
            // are always the suffix, since this ring has no SQPOLL issuer.
            unsigned first = remaining < count ? count - remaining : 0;
            int error = result < 0 ? result : -EAGAIN;
            for ( unsigned i = first; i < count; ++i) {
                *batch[i].sqe = {};
                io_uring_prep_nop( batch[i].sqe);
                if ( auto * op = batch[i].op) {
                    op->result = error;
                    context::active()->schedule( op->waiter);
                } else {
                    wake_armed = false;
                }
            }
            // If old NOPs filled the ring and no waiter fit, report the
            // submission error to one waiter so the dispatcher can progress.
            if ( count == 0 && pending) {
                auto * op = pending;
                pending = op->next;
                if ( !pending) pending_tail = &pending;
                op->result = error;
                context::active()->schedule( op->waiter);
            }
        }
    }

    void complete() noexcept {
        immediate_completions = 0;
        ::io_uring_cqe * completions[32];
        while ( unsigned count = io_uring_peek_batch_cqe( &ring, completions, 32)) {
            for ( unsigned i = 0; i < count; ++i) {
                auto * cqe = completions[i];
                auto * data = io_uring_cqe_get_data( cqe);
                if ( data == this) {
                    wake_armed = false;
                    if ( cqe->res < 0) ring_wake_supported = false;
                    else wake_completed = true;
                } else if ( data) {
                    auto * op = static_cast< request * >( data);
                    op->result = cqe->res;
                    context::active()->schedule( op->waiter);
                    // A thief may already have resumed the waiter and destroyed op.
                }
            }
            io_uring_cq_advance( &ring, count);
        }
    }
};

work_stealing_uring::work_stealing_uring( std::uint32_t count, bool suspend) :
    work_stealing_uring( count, suspend, false) {
}

work_stealing_uring::work_stealing_uring( std::uint32_t count, bool suspend, bool eager_completion) :
    work_stealing_uring( count, suspend, eager_completion, false) {
}

work_stealing_uring::work_stealing_uring( std::uint32_t count, bool suspend, bool eager_completion,
                                       bool batch_submission) {
    if ( count == 0) throw std::invalid_argument( "work_stealing_uring requires a worker");
    state_.reset( new state( suspend, eager_completion, batch_submission));
    state_->join( count);
}

work_stealing_uring::~work_stealing_uring() = default;

void work_stealing_uring::awakened( context * ctx) noexcept {
    if ( ctx->is_context( type::pinned_context)) {
        ctx->ready_link( state_->pinned);
        return;
    }
    ctx->detach();
    auto & pool = *state_->pool;
    std::lock_guard< std::mutex > lock( pool.mutex);
    ctx->ready_link( state_->ready);
    for ( auto * peer : pool.workers) {
        if ( peer && peer != state_.get() && peer->idle) {
            peer->idle = false;
            peer->signal();
            break;
        }
    }
}

context * work_stealing_uring::pick_next() noexcept {
    auto & s = *state_;
    auto * active = context::active();
    // suspend() calls pick_next() on the submitting fiber's stack. Only
    // publish completions after control has actually reached the dispatcher.
    bool dispatcher = active->is_context( type::dispatcher_context);
    if ( dispatcher) s.complete();
    if ( s.prefer_pinned && !s.pinned.empty()) {
        s.prefer_pinned = false;
        if ( dispatcher && s.pending) s.submit_pending( false);
        return pop( s.pinned);
    }
    context * ctx = nullptr;
    {
        std::lock_guard< std::mutex > lock( s.pool->mutex);
        auto const& workers = s.pool->workers;
        for ( std::size_t n = 0; n < workers.size(); ++n) {
            auto * peer = workers[(s.id + n) % workers.size()];
            if ( peer && !peer->ready.empty()) {
                ctx = pop( peer->ready);
                break;
            }
        }
        if ( !ctx && s.pinned.empty()) s.idle = s.suspend;
    }
    if ( ctx) {
        s.prefer_pinned = true;
        active->attach( ctx);
    } else if ( !s.pinned.empty()) {
        ctx = pop( s.pinned);
    }
    if ( ctx && dispatcher && s.pending) s.submit_pending( false);
    return ctx;
}

bool work_stealing_uring::has_ready_fibers() const noexcept {
    std::lock_guard< std::mutex > lock( state_->pool->mutex);
    return !state_->pinned.empty() || !state_->ready.empty();
}

void work_stealing_uring::suspend_until( std::chrono::steady_clock::time_point const& until) noexcept {
    auto & s = *state_;
    if ( !s.suspend) {
        if ( s.pending) s.submit_pending( false);
        return;
    }
    using namespace std::chrono;
    timespec timeout{};
    timespec * limit = nullptr;
    if ( until != (steady_clock::time_point::max)()) {
        auto remaining = until - steady_clock::now();
        if ( remaining > steady_clock::duration::zero()) {
            auto sec = duration_cast< seconds >( remaining);
            timeout.tv_sec = sec.count();
            timeout.tv_nsec = duration_cast< nanoseconds >( remaining - sec).count();
        }
        limit = &timeout;
    }
    if ( s.wake_completed) {
        // The scheduler checked its remote queue before pick_next() reaped
        // this CQE. Drain the signal here, then let it check the queue again.
        s.wake_completed = false;
        s.drain_wake();
    } else if ( s.pending) {
        s.submit_pending( true, limit);
    } else {
        pollfd fds[] = {{s.ring.ring_fd, POLLIN, 0}, {s.wake_fd, POLLIN, 0}};
        if ( ::ppoll( fds, 2, limit, nullptr) > 0 && (fds[1].revents & POLLIN)) {
            s.drain_wake();
        }
    }
    std::lock_guard< std::mutex > lock( s.pool->mutex);
    s.idle = false;
}

void work_stealing_uring::notify() noexcept {
    if ( state_->suspend) state_->signal();
}

} // namespace algo

namespace detail {
struct uring_operation {
    static int execute( ::io_uring_sqe const&);
};

int uring_operation::execute( ::io_uring_sqe const& prepared) {
    auto * ctx = context::active();
    auto * algo = dynamic_cast< algo::work_stealing_uring * >( ctx->get_scheduler()->get_algorithm());
    if ( !algo) return fail( ENOTSUP);
    auto & state = *algo->state_;
    request op{ctx};
    if ( state.batch_submission) {
        state.enqueue( op, prepared);
        ctx->suspend();
        return op.result < 0 ? fail( -op.result) : op.result;
    }
    auto * ring = &state.ring;
    auto * sqe = io_uring_get_sqe( ring);
    if ( !sqe) {
        // A series of failed submissions may have left only NOPs in the SQ.
        int rc = io_uring_submit( ring);
        if ( rc < 0) return fail( -rc);
        sqe = io_uring_get_sqe( ring);
        if ( !sqe) return fail( EAGAIN);
    }
    *sqe = prepared;
    io_uring_sqe_set_data( sqe, &op);
    // Single issuer, no SQPOLL. On a submission error the unconsumed tail
    // entry must never retain pointers into the returning fiber's stack.
    while ( io_uring_sq_ready( ring)) {
        int rc = io_uring_submit( ring);
        if ( rc == -EINTR) continue;
        if ( rc <= 0) {
            *sqe = {};
            io_uring_prep_nop( sqe);
            return fail( rc < 0 ? -rc : EAGAIN);
        }
    }
    // A cached operation can complete during submission. Consume only our
    // own CQE at the head here. The dispatcher wakes all other waiters.
    ::io_uring_cqe * cqe;
    if ( state.eager_completion && io_uring_cq_ready( ring) && io_uring_peek_cqe( ring, &cqe) == 0 &&
         io_uring_cqe_get_data( cqe) == &op) {
        op.result = cqe->res;
        io_uring_cqe_seen( ring, cqe);
        // Keep a stream of immediate completions from starving other fibers.
        if ( ++state.immediate_completions >= 4) {
            state.immediate_completions = 0;
            ctx->yield();
        }
    } else {
        ctx->suspend();
    }
    return op.result < 0 ? fail( -op.result) : op.result;
}

} // namespace detail

namespace uring {
namespace {
unsigned length( std::size_t count) {
    return static_cast< unsigned >( (std::min)( count, static_cast< std::size_t >( INT_MAX)));
}

ssize_t read_at( int fd, void * buf, std::size_t count, off_t offset) {
    ::io_uring_sqe sqe{};
    io_uring_prep_read( &sqe, fd, buf, length( count), offset);
    return detail::uring_operation::execute( sqe);
}

ssize_t write_at( int fd, void const* buf, std::size_t count, off_t offset) {
    ::io_uring_sqe sqe{};
    io_uring_prep_write( &sqe, fd, buf, length( count), offset);
    return detail::uring_operation::execute( sqe);
}

int sync( int fd, unsigned flags) {
    ::io_uring_sqe sqe{};
    io_uring_prep_fsync( &sqe, fd, flags);
    return detail::uring_operation::execute( sqe);
}
} // namespace

ssize_t read( int fd, void * buf, std::size_t count) {
    return read_at( fd, buf, count, -1);
}

ssize_t write( int fd, void const* buf, std::size_t count) {
    return write_at( fd, buf, count, -1);
}

ssize_t pread( int fd, void * buf, std::size_t count, off_t offset) {
    return offset < 0 ? fail( EINVAL) : read_at( fd, buf, count, offset);
}

ssize_t pwrite( int fd, void const* buf, std::size_t count, off_t offset) {
    return offset < 0 ? fail( EINVAL) : write_at( fd, buf, count, offset);
}

ssize_t readv( int fd, iovec const* buffers, int count) {
    if ( count < 0) return fail( EINVAL);
    ::io_uring_sqe sqe{};
    io_uring_prep_readv( &sqe, fd, buffers, count, -1);
    return detail::uring_operation::execute( sqe);
}

ssize_t writev( int fd, iovec const* buffers, int count) {
    if ( count < 0) return fail( EINVAL);
    ::io_uring_sqe sqe{};
    io_uring_prep_writev( &sqe, fd, buffers, count, -1);
    return detail::uring_operation::execute( sqe);
}

int close( int fd) {
    ::io_uring_sqe sqe{};
    io_uring_prep_close( &sqe, fd);
    return detail::uring_operation::execute( sqe);
}

int fsync( int fd) { return sync( fd, 0); }
int fdatasync( int fd) { return sync( fd, IORING_FSYNC_DATASYNC); }

} // namespace uring
}} // namespace boost::fibers
