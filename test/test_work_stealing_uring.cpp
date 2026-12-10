// Distributed under the Boost Software License, Version 1.0.
#include <boost/core/lightweight_test.hpp>
#include <boost/fiber/algo/work_stealing_uring.hpp>
#include <boost/fiber/all.hpp>
#include <boost/fiber/uring.hpp>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <future>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fibers = boost::fibers;
namespace uring = fibers::uring;
using algorithm = fibers::algo::work_stealing_uring;
using namespace std::chrono;

// Passing each pair to the same template checks the libc signature at compile time.
template< typename Fn >
void check_signature( Fn, Fn) {}

void single_worker() {
    fibers::use_scheduling_algorithm< algorithm >( 1, true, false, true);
    int pipefd[2];
    if ( BOOST_TEST_EQ( ::pipe( pipefd), 0)) {
        char data = 0;
        bool started = false;
        fibers::fiber reader([&] {
            started = true;
            BOOST_TEST_EQ( uring::read( pipefd[0], &data, 1), 1);
        });
        while ( !started) boost::this_fiber::yield();
        boost::this_fiber::sleep_for( milliseconds( 5));
        BOOST_TEST_EQ( uring::write( pipefd[1], "x", 1), 1);
        reader.join();
        BOOST_TEST_EQ( data, 'x');
        ::close( pipefd[1]);
        BOOST_TEST_EQ( uring::read( pipefd[0], &data, 1), 0);
        ::close( pipefd[0]);
    }

    if ( BOOST_TEST_EQ( ::pipe( pipefd), 0)) {
        // The only worker is waiting for pipe I/O. A remote notification
        // must wake it so the writer fiber can make that I/O complete.
        fibers::promise<void> release_writer;
        fibers::fiber writer([&] {
            release_writer.get_future().wait();
            BOOST_TEST_EQ( uring::write( pipefd[1], "w", 1), 1);
            ::close( pipefd[1]);
        });
        std::thread notifier([&] {
            std::this_thread::sleep_for( milliseconds( 5));
            release_writer.set_value();
        });
        char byte = 0;
        BOOST_TEST_EQ( uring::read( pipefd[0], &byte, 1), 1);
        BOOST_TEST_EQ( byte, 'w');
        notifier.join();
        writer.join();
        ::close( pipefd[0]);
    }

    char path[] = "/tmp/boost-fiber-uring-XXXXXX";
    int fd = ::mkstemp( path);
    if ( !BOOST_TEST( fd >= 0)) return;
    ::unlink( path);
    BOOST_TEST_EQ( uring::write( fd, "abc", 3), 3);
    BOOST_TEST_EQ( uring::pwrite( fd, "X", 1, 1), 1);
    BOOST_TEST_EQ( uring::fsync( fd), 0);
    BOOST_TEST_EQ( uring::fdatasync( fd), 0);
    std::vector< fibers::fiber > readers;
    for ( int i = 0; i < 600; ++i) {
        readers.emplace_back([fd] {
            char buf[4]{};
            BOOST_TEST_EQ( uring::pread( fd, buf, sizeof(buf), 0), 3);
            BOOST_TEST_CSTR_EQ( buf, "aXc");
        });
    }
    for ( auto & reader : readers) reader.join();
    BOOST_TEST_EQ( ::lseek( fd, 0, SEEK_CUR), 3);
    char byte;
    BOOST_TEST_EQ( uring::pread( fd, &byte, 1, -1), -1);
    BOOST_TEST_EQ( errno, EINVAL);
    BOOST_TEST_EQ( uring::read( -1, &byte, 1), -1);
    BOOST_TEST_EQ( errno, EBADF);
    char a = 'a', b = 'b';
    iovec vec[] = {{&a, 1}, {&b, 1}};
    BOOST_TEST_EQ( uring::writev( fd, vec, 2), 2);
    BOOST_TEST_EQ( ::lseek( fd, 3, SEEK_SET), 3);
    a = b = 0;
    BOOST_TEST_EQ( uring::readv( fd, vec, 2), 2);
    BOOST_TEST_EQ( a, 'a');
    BOOST_TEST_EQ( b, 'b');
    BOOST_TEST_EQ( uring::close( fd), 0);
}

void two_workers() {
    fibers::use_scheduling_algorithm< algorithm >( 2, true, false, true);
    fibers::promise<void> stop;
    auto stopped = stop.get_future();
    std::promise<void> listening;
    std::thread worker([&] {
        fibers::use_scheduling_algorithm< algorithm >( 2, true, false, true);
        listening.set_value();
        stopped.wait();
    });
    listening.get_future().wait();
    std::promise<std::thread::id> ran;
    auto result = ran.get_future();
    fibers::fiber job([&] { ran.set_value( std::this_thread::get_id()); });
    // Block the producing OS thread so only a thief can execute the job.
    if ( BOOST_TEST( result.wait_for( seconds( 3)) == std::future_status::ready))
        BOOST_TEST( result.get() == worker.get_id());
    job.join();

    int pipefd[2];
    if ( BOOST_TEST_EQ( ::pipe( pipefd), 0)) {
        std::atomic<int> received{0};
        std::vector< fibers::fiber > readers;
        for ( int i = 0; i < 128; ++i) {
            readers.emplace_back([&] {
                char byte;
                if ( uring::read( pipefd[0], &byte, 1) == 1 && byte == 'x') ++received;
            });
        }
        for ( int i = 0; i < 128; ++i)
            BOOST_TEST_EQ( uring::write( pipefd[1], "x", 1), 1);
        for ( auto & reader : readers) reader.join();
        BOOST_TEST_EQ( received.load(), 128);
        ::close( pipefd[0]);
        ::close( pipefd[1]);
    }
    stop.set_value();
    worker.join();
}

int main() {
    check_signature( &uring::read, &::read);
    check_signature( &uring::write, &::write);
    check_signature( &uring::pread, &::pread);
    check_signature( &uring::pwrite, &::pwrite);
    check_signature( &uring::readv, &::readv);
    check_signature( &uring::writev, &::writev);
    check_signature( &uring::fsync, &::fsync);
    check_signature( &uring::fdatasync, &::fdatasync);
    check_signature( &uring::close, &::close);

    BOOST_TEST_EQ( uring::fsync( -1), -1);
    BOOST_TEST_EQ( errno, ENOTSUP);
    single_worker();
    two_workers();
    return boost::report_errors();
}
