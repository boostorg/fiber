// Distributed under the Boost Software License, Version 1.0.
#ifndef BOOST_FIBERS_URING_HPP
#define BOOST_FIBERS_URING_HPP

#include <cstddef>
#include <sys/types.h>
#include <sys/uio.h>
#include <boost/fiber/detail/config.hpp>

namespace boost {
namespace fibers {
namespace uring {

BOOST_FIBERS_DECL ssize_t read( int fd, void * buf, std::size_t count);
BOOST_FIBERS_DECL ssize_t write( int fd, void const* buf, std::size_t count);
BOOST_FIBERS_DECL ssize_t pread( int fd, void * buf, std::size_t count, off_t offset);
BOOST_FIBERS_DECL ssize_t pwrite( int fd, void const* buf, std::size_t count, off_t offset);
BOOST_FIBERS_DECL ssize_t readv( int fd, iovec const* buffers, int count);
BOOST_FIBERS_DECL ssize_t writev( int fd, iovec const* buffers, int count);
BOOST_FIBERS_DECL int close( int fd);
BOOST_FIBERS_DECL int fsync( int fd);
BOOST_FIBERS_DECL int fdatasync( int fd);

}}}

#endif
