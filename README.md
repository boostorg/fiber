Boost.fiber
===========


Boost.fiber provides a framework for micro-/userland-threads (fibers) scheduled cooperatively. The API contains classes and functions to manage and synchronize fibers similar to boost.thread.

A fiber is able to store the current execution state, including all registers and CPU flags, the instruction pointer, and the stack pointer and later restore this state. The idea is to have multiple execution paths running on a single thread using a sort of cooperative scheduling (threads are preemptively scheduled) - the running fiber decides explicitly when it yields to allow another fiber to run (context switching).

A context switch between threads costs usually thousands of CPU cycles on x86 compared to a fiber switch with less than 100 cycles. A fiber can only run on a single thread at any point in time.

Boost.fiber requires C++11!

### Linux io_uring scheduler

Build Boost.Fiber with liburing development headers and either the CMake option
`-DBOOST_FIBER_ENABLE_URING=ON` or the Boost.Build property `fiber-uring=on`.
The scheduler requires a kernel that permits io_uring and supports
`IORING_FEAT_RW_CUR_POS` and `IORING_FEAT_NODROP`.

```cpp
#include <boost/fiber/algo/work_stealing_uring.hpp>
#include <boost/fiber/operations.hpp>
#include <boost/fiber/uring.hpp>

namespace fibers = boost::fibers;

void worker(int fd) {
    fibers::use_scheduling_algorithm<fibers::algo::work_stealing_uring>(1);
    char buffer[4096];
    ssize_t n = fibers::uring::read(fd, buffer, sizeof(buffer));
    // n is the byte count, zero at EOF, or -1 with errno set.
}
```

Install the scheduler on each participating OS thread with the same worker
count. Consecutive registrations form a pool of that size. Each thread owns
one ring. While a fiber waits for I/O, its thread can run other fibers, and
any worker in its pool can steal a ready worker fiber. Idle threads sleep
until I/O completes, another thread wakes them, or a fiber timer expires.
Pass `false` as the second constructor argument to poll while idle.

The `boost::fibers::uring` namespace provides `read`, `write`, `pread`,
`pwrite`, `readv`, `writev`, `fsync`, `fdatasync`, and `close` with their
POSIX signatures. Each call waits for one completion and can return a short
transfer. Keep buffers and descriptors valid until the call returns. Join
outstanding I/O fibers before replacing a scheduler or shutting down its
pool. Ring initialization errors throw `std::system_error`. Calling an I/O
wrapper on a thread using another scheduler returns `-1` with `errno` set to
`ENOTSUP` for otherwise valid arguments.

[The runnable pipe example](examples/work_stealing_uring.cpp) queues a writer
fiber on the first thread. On the second thread, a reader waits for a byte.
While that read is pending, the second thread steals the writer, writes the
byte, and resumes the reader.

From this repository root on Linux, using a C++11 compiler, Boost development
headers, Boost.Context and liburing, build and run it with:

```sh
c++ -std=c++11 -O2 -pthread -Iinclude examples/work_stealing_uring.cpp \
    src/*.cpp src/algo/*.cpp -lboost_context -luring -o /tmp/work_stealing_uring_example
/tmp/work_stealing_uring_example
```
