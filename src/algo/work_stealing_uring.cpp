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
    bool idle = false;  // protected by pool->mutex
    bool prefer_pinned = true;
    scheduler::ready_queue_type pinned, ready;
    std::shared_ptr< group > pool;
    std::size_t id = 0;

    explicit state( bool sleep) : wake_fd( ::eventfd( 0, EFD_NONBLOCK | EFD_CLOEXEC)), suspend( sleep) {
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

    void complete() noexcept {
        ::io_uring_cqe * cqe;
        while ( io_uring_peek_cqe( &ring, &cqe) == 0) {
            auto * op = static_cast< request * >( io_uring_cqe_get_data( cqe));
            int result = cqe->res;
            io_uring_cqe_seen( &ring, cqe);
            if ( op) {
                op->result = result;
                context::active()->schedule( op->waiter);
                // A thief may already have resumed the waiter and destroyed op.
            }
        }
    }
};

work_stealing_uring::work_stealing_uring( std::uint32_t count, bool suspend) {
    if ( count == 0) throw std::invalid_argument( "work_stealing_uring requires a worker");
    state_.reset( new state( suspend));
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
    if ( active->is_context( type::dispatcher_context)) s.complete();
    if ( s.prefer_pinned && !s.pinned.empty()) {
        s.prefer_pinned = false;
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
    return ctx;
}

bool work_stealing_uring::has_ready_fibers() const noexcept {
    std::lock_guard< std::mutex > lock( state_->pool->mutex);
    return !state_->pinned.empty() || !state_->ready.empty();
}

void work_stealing_uring::suspend_until( std::chrono::steady_clock::time_point const& until) noexcept {
    if ( !state_->suspend) return;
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
    pollfd fds[] = {{state_->ring.ring_fd, POLLIN, 0}, {state_->wake_fd, POLLIN, 0}};
    if ( ::ppoll( fds, 2, limit, nullptr) > 0 && (fds[1].revents & POLLIN)) {
        eventfd_t value;
        while ( ::eventfd_read( state_->wake_fd, &value) < 0 && errno == EINTR) {}
    }
    std::lock_guard< std::mutex > lock( state_->pool->mutex);
    state_->idle = false;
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
    auto * ring = &algo->state_->ring;
    auto * sqe = io_uring_get_sqe( ring);
    if ( !sqe) {
        // A series of failed submissions may have left only NOPs in the SQ.
        int rc = io_uring_submit( ring);
        if ( rc < 0) return fail( -rc);
        sqe = io_uring_get_sqe( ring);
        if ( !sqe) return fail( EAGAIN);
    }
    request op{ctx, 0};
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
    ctx->suspend();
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
