// Distributed under the Boost Software License, Version 1.0.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <thread>
#include <sys/uio.h>
#include <unistd.h>

namespace {
void require(bool ok, const char *expression) {
    if (!ok) {
        std::fprintf(stderr, "%s failed (errno=%d)\n", expression, errno);
        std::abort();
    }
}
#define REQUIRE(expr) require((expr), #expr)
}

int main() {
    int pipefd[2];
    REQUIRE(::pipe(pipefd) == 0);
    // With one OS worker the writer can run only if read releases the worker.
    std::atomic<bool> reading{false};
    std::thread reader([&] {
        char byte = 0;
        reading = true;
        REQUIRE(::read(pipefd[0], &byte, 1) == 1 && byte == 'x');
        REQUIRE(::read(pipefd[0], &byte, 1) == 0);
    });
    while (!reading) std::this_thread::yield();
    std::thread writer([&] {
        REQUIRE(::write(pipefd[1], "x", 1) == 1);
        REQUIRE(::close(pipefd[1]) == 0);
    });
    reader.join();
    writer.join();
    REQUIRE(::close(pipefd[0]) == 0);

    char name[] = "/tmp/fiber-preload-io-XXXXXX";
    int fd = ::mkstemp(name);
    REQUIRE(fd >= 0);
    REQUIRE(::unlink(name) == 0);
    REQUIRE(::pwrite64(fd, "A", 1, 0) == 1);
    char byte = 0;
    REQUIRE(::pread64(fd, &byte, 1, 0) == 1 && byte == 'A');
    REQUIRE(::pwrite(fd, "B", 1, 0) == 1);
    REQUIRE(::pread(fd, &byte, 1, 0) == 1 && byte == 'B');
    iovec vec{&byte, 1};
    REQUIRE(::writev(fd, &vec, 1) == 1);
    REQUIRE(::lseek(fd, 0, SEEK_SET) == 0);
    REQUIRE(::readv(fd, &vec, 1) == 1 && byte == 'B');
    REQUIRE(::fsync(fd) == 0);
    REQUIRE(::fdatasync(fd) == 0);
    REQUIRE(::close(fd) == 0);
    REQUIRE(::read(-1, &byte, 1) == -1 && errno == EBADF);
}
