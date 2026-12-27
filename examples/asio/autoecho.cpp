//          Copyright 2003-2013 Christopher M. Kohlhoff
//          Copyright Oliver Kowalke, Nat Goodspeed 2015.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <chrono>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio.hpp>

#include <boost/fiber/all.hpp>
#include <boost/fiber/asio/algo/round_robin.hpp>
#include <boost/fiber/asio/use_fiber.hpp>

using boost::asio::ip::tcp;
using boost::fibers::asio::use_fiber;

const int max_length = 1024;

const char* const alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

/*****************************************************************************
*   thread names
*****************************************************************************/
class ThreadNames {
private:
    std::map<std::thread::id, std::string> names_{};
    const char* next_{ alpha };
    std::mutex mtx_{};

public:
    ThreadNames() = default;

    std::string lookup() {
        std::unique_lock<std::mutex> lk( mtx_);
        auto this_id( std::this_thread::get_id() );
        auto found = names_.find( this_id );
        if ( found != names_.end() ) {
            return found->second;
        }
        BOOST_ASSERT( *next_);
        std::string name(1, *next_++ );
        names_[ this_id ] = name;
        return name;
    }
};

ThreadNames thread_names;

/*****************************************************************************
*   fiber names
*****************************************************************************/
class FiberNames {
private:
    std::map<boost::fibers::fiber::id, std::string> names_{};
    unsigned next_{ 0 };
    boost::fibers::mutex mtx_{};

public:
    FiberNames() = default;

    std::string lookup() {
        std::unique_lock<boost::fibers::mutex> lk( mtx_);
        auto this_id( boost::this_fiber::get_id() );
        auto found = names_.find( this_id );
        if ( found != names_.end() ) {
            return found->second;
        }
        std::ostringstream out;
        // Bake into the fiber's name the thread name on which we first
        // lookup() its ID, to be able to spot when a fiber hops between
        // threads.
        out << thread_names.lookup() << next_++;
        std::string name( out.str() );
        names_[ this_id ] = name;
        return name;
    }
};

FiberNames fiber_names;

std::string tag() {
    std::ostringstream out;
    out << "Thread " << thread_names.lookup() << ": "
        << std::setw(4) << fiber_names.lookup() << std::setw(0);
    return out.str();
}

/*****************************************************************************
*   message printing
*****************************************************************************/
void print_( std::ostream& out) {
    out << '\n';
}

template < typename T, typename... Ts >
void print_( std::ostream& out, T const& arg, Ts const&... args) {
    out << arg;
    print_(out, args...);
}

template < typename... T >
void print( T const&... args ) {
    std::ostringstream buffer;
    print_( buffer, args...);
    std::cout << buffer.str() << std::flush;
}

/*****************************************************************************
*   fiber function per server connection
*****************************************************************************/
void session( tcp::socket sock) {
    try {
        for (;;) {
            char data[max_length];
            boost::system::error_code ec;
            std::size_t length = sock.async_read_some(
                    boost::asio::buffer( data),
                    boost::asio::redirect_error( use_fiber, ec) );
            if ( ec == boost::asio::error::eof) {
                break; //connection closed cleanly by peer
            } else if ( ec) {
                throw boost::system::system_error( ec); //some other error
            }
            print( tag(), ": handled: ", std::string(data, length));
            // throws system_error in the case of an error
            boost::asio::async_write(
                    sock,
                    boost::asio::buffer( data, length),
                    use_fiber);
        }
        print( tag(), ": connection closed");
    } catch ( std::exception const& ex) {
        print( tag(), ": caught exception : ", ex.what());
    }
}

/*****************************************************************************
*   listening server
*****************************************************************************/
void server( tcp::acceptor & a) {
    print( tag(), ": echo-server started");
    try {
        for (;;) {
            // throws system_error after the acceptor has been closed
            tcp::socket socket = a.async_accept( use_fiber);
            boost::fibers::fiber( session, std::move( socket) ).detach();
        }
    } catch ( std::exception const& ex) {
        print( tag(), ": caught exception : ", ex.what());
    }
    print( tag(), ": echo-server stopped");
}

/*****************************************************************************
*   fiber function per client
*****************************************************************************/
void client( boost::asio::io_context & io_ctx, tcp::acceptor & a,
             boost::fibers::barrier& barrier, unsigned iterations) {
    print( tag(), ": echo-client started");
    try {
        for (unsigned count = 0; count < iterations; ++count) {
            tcp::resolver resolver( io_ctx);
            tcp::resolver::results_type results = resolver.async_resolve(
                    tcp::v4(), "127.0.0.1", "9999", use_fiber);
            tcp::socket s( io_ctx);
            boost::asio::async_connect( s, results, use_fiber);
            for (unsigned msg = 0; msg < 1; ++msg) {
                std::ostringstream msgbuf;
                msgbuf << "from " << fiber_names.lookup() << " " << count << "." << msg;
                std::string message(msgbuf.str());
                print( tag(), ": Sending: ", message);
                boost::asio::async_write(
                        s,
                        boost::asio::buffer( message),
                        use_fiber);
                char reply[max_length];
                size_t reply_length = s.async_read_some(
                        boost::asio::buffer( reply, max_length),
                        use_fiber);
                print( tag(), ": Reply  : ", std::string( reply, reply_length));
            }
        }
    } catch ( std::exception const& ex) {
        // an exception must not leave the fiber function
        print( tag(), ": caught exception : ", ex.what());
    }
    // done with all iterations, wait for rest of client fibers
    if ( barrier.wait()) {
        // exactly one barrier.wait() call returns true
        // we're the lucky one
        a.close();
        print( tag(), ": acceptor stopped");
    }
    print( tag(), ": echo-client stopped");
}

/*****************************************************************************
*   main
*****************************************************************************/
int main( int argc, char* argv[]) {
    try {
        // this thread executes the fibers and the completion handlers of io_ctx
        std::shared_ptr< boost::asio::io_context > io_ctx = std::make_shared< boost::asio::io_context >();
        boost::fibers::use_scheduling_algorithm< boost::fibers::asio::algo::round_robin >( io_ctx);
        print( "Thread ", thread_names.lookup(), ": started");
        std::vector< boost::fibers::fiber > fibers;
        // server
        tcp::acceptor a( * io_ctx, tcp::endpoint( tcp::v4(), 9999) );
        fibers.emplace_back( server, std::ref( a) );
        // client
        const unsigned iterations = 2;
        const unsigned clients = 3;
        boost::fibers::barrier b( clients);
        for ( unsigned i = 0; i < clients; ++i) {
            fibers.emplace_back(
                    client, std::ref( * io_ctx), std::ref( a), std::ref( b), iterations);
        }
        // the scheduler drives io_ctx while the main fiber waits,
        // the application must not call io_context::run()
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
        print( "Thread ", thread_names.lookup(), ": stopping");
        std::cout << "done." << std::endl;
        // the thread terminates after the detached session fibers have terminated
        return EXIT_SUCCESS;
    } catch ( std::exception const& e) {
        print("Exception: ", e.what(), "\n");
    }
    return EXIT_FAILURE;
}
