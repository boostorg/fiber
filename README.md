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

The dispatcher reaps completion entries in batches. The optional fourth
constructor argument enables queued submission. An idle worker can then
submit requests and wait for an I/O completion or a remote notification
in one ring call. With preload, set `FIBER_URING_BATCH_SUBMISSION=1` to
enable this mode.

The optional third constructor argument enables immediate completion when
a request's CQE is already at the head after submission. With preload, set
`FIBER_URING_EAGER_COMPLETION=1` to try this mode. It can help a stream of
cached reads and can raise tail latency when many fibers compete for the
same workers. If both options are enabled, eager completion takes precedence.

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

### Running an ordinary pthread application on fibers

The experimental preload library targets dynamically linked Linux x86-64
applications using glibc 2.34 or newer. The standalone build needs CMake,
a C++11 compiler, Boost development headers, Boost.Context and liburing.
Run these commands from the repository root:

```sh
cmake -S preload -B /tmp/boost-fiber-preload -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/boost-fiber-preload -j4
/tmp/boost-fiber-preload/preload_threads_example
FIBER_WORKERS=4 LD_PRELOAD=/tmp/boost-fiber-preload/libboost_fiber_preload.so \
    /tmp/boost-fiber-preload/preload_threads_example
ctest --test-dir /tmp/boost-fiber-preload --output-on-failure
```

[The example](examples/preload_threads.cpp) uses ordinary `std::thread`,
`std::mutex` and `std::condition_variable`. It counts Linux threads via
`/proc/self/status` after all 32 jobs reach a gate. The native run reports
33 threads and the preloaded run reports four. The number of worker TIDs
seen by the jobs depends on scheduling. Both runs print `Joined: 32`.
Replace the example executable with your application to try the same library.
A Boost superproject build can enable the target with
`BOOST_FIBER_ENABLE_URING=ON` and `BOOST_FIBER_BUILD_PRELOAD=ON`.

The main thread and three native workers install `work_stealing_uring`.
`FIBER_WORKERS` sets the total, including the main thread (default 4).
Each interposed `pthread_create` enqueues one fiber. Logical thread IDs
remain stable across steals, and joining a logical thread suspends the caller.

| Facility | Supported calls and behavior |
| --- | --- |
| Threads | Create, join with return value, detach, self, exit from a created fiber, cooperative yield |
| Mutex and condition variable | Process-private ordinary, recursive and error-checking mutexes, try/timed locks, wait, signal, broadcast and absolute deadlines with realtime or monotonic clocks |
| Other synchronization | Reader-preferred rwlocks, process-private barriers, spin locks with cooperative contention, once initialization |
| Pthread keys | Per-fiber values for keys created inside the managed runtime, including cleanup callbacks before join returns |

For supported private, non-robust mutexes on the x86-64 glibc ABI,
the interposer stores the ordinary mutex owner in the object itself.
A sharded table holds fiber wait queues only while a mutex is contended.
Recursive mutexes keep their separate state.

The runtime is active from application `main` through process teardown
and on its worker pool. Startup constructors and independently created
native threads use libc. Keep synchronization involving a given object within one
runtime. Fibers use the default pthread stack size with a guard page. Explicit stack
sizes and detached state are supported.
Process-shared synchronization, robust mutexes, cancellation, per-fiber
signals, affinity, scheduling policy and fork with a live pool are outside
this implementation's scope. Virtual thread IDs are opaque and can be passed
only to supported pthread APIs.

By default C/C++ language TLS (including `thread_local` and `errno`) belongs
to the current OS worker. During managed execution the preload routes libc's `read`, `write`,
`pread`, `pwrite` (including their 64-bit symbols), `readv`, `writev`,
`fsync`, `fdatasync` and `close` through io_uring.
Direct syscalls and hidden libc calls, including some stdio internals,
bypass ELF interposition. Semaphores, futexes and
`std::this_thread::sleep_for` can still occupy a worker. Applications
that depend on native TLS isolation or kernel-thread-specific behavior
require changes before using this mode.

#### Experimental donor TLS

Set `FIBER_DONOR_TLS=1` to give each virtual pthread a dedicated parked
native pthread. The application executable needs only the preload library
at launch. For example, with the standalone build above:

```sh
FIBER_WORKERS=4 FIBER_DONOR_TLS=1 \
    LD_PRELOAD=/tmp/boost-fiber-preload/libboost_fiber_preload.so \
    /tmp/boost-fiber-preload/test_preload_tls
```

A virtual pthread runs application code with its donor's FS base. The
interposed pthread and I/O functions restore the current worker's FS base
before entering Boost.Fiber, and restore the donor's base when returning
to application code. The interposer finds the active scope directly in a
TLS slot and uses `RDFSBASE`/`WRFSBASE` when the kernel advertises FSGSBASE
through `AT_HWCAP2`. Other kernels use `arch_prctl`. The donor stays alive
until the task returns and runs the native TLS destructors before the
logical join completes.
Every live virtual pthread therefore adds one parked OS thread to the pool
thread count.

This opt-in experiment depends on x86-64 glibc. Calls outside the interposed
API may execute with the donor's glibc thread descriptor while the kernel
sees a worker. Applications that depend on kernel thread identity, async
signals, or TLS destructor callbacks that synchronize with managed fibers
are outside this experiment's scope.
