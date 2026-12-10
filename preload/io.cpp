// Distributed under the Boost Software License, Version 1.0.
#include "internal.hpp"
#include <boost/fiber/uring.hpp>
#include <unistd.h>

namespace {
bool use_ring() noexcept {
    return shim::managed &&
           !shim::fb::context::active()->is_context(shim::fb::type::dispatcher_context);
}
}

// Calls from the interposer's own scheduler must close its descriptors
// synchronously, including while the scheduler itself is being destroyed.
extern "C" int __wrap_close(int fd) {
    static auto real = shim::next<decltype(&close)>("close");
    return real(fd);
}

#define FIBER_IO(result, symbol, operation, parameters, arguments) \
extern "C" result symbol parameters { \
    int *application_errno = &errno; \
    int saved_errno = *application_errno; \
    shim::runtime_tls runtime; \
    if (use_ring()) { \
        auto rc = shim::fb::uring::operation arguments; \
        int result_errno = rc < 0 ? *shim::errno_in_current_tls() : saved_errno; \
        if (runtime.application_base()) *application_errno = result_errno; \
        else *shim::errno_in_current_tls() = result_errno; \
        return rc; \
    } \
    static auto real = shim::next<decltype(&symbol)>(#symbol); \
    return real arguments; \
}

FIBER_IO(ssize_t, read, read, (int fd, void *buf, size_t count), (fd, buf, count))
FIBER_IO(ssize_t, write, write, (int fd, const void *buf, size_t count), (fd, buf, count))
FIBER_IO(ssize_t, pread, pread, (int fd, void *buf, size_t count, off_t off), (fd, buf, count, off))
FIBER_IO(ssize_t, pwrite, pwrite, (int fd, const void *buf, size_t count, off_t off), (fd, buf, count, off))
FIBER_IO(ssize_t, pread64, pread, (int fd, void *buf, size_t count, off64_t off), (fd, buf, count, off))
FIBER_IO(ssize_t, pwrite64, pwrite, (int fd, const void *buf, size_t count, off64_t off), (fd, buf, count, off))
FIBER_IO(ssize_t, readv, readv, (int fd, const iovec *vec, int count), (fd, vec, count))
FIBER_IO(ssize_t, writev, writev, (int fd, const iovec *vec, int count), (fd, vec, count))
FIBER_IO(int, fsync, fsync, (int fd), (fd))
FIBER_IO(int, fdatasync, fdatasync, (int fd), (fd))
FIBER_IO(int, close, close, (int fd), (fd))
