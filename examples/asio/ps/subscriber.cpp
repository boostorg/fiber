//
// blocking_tcp_echo_client.cpp
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~
//
// Copyright (c) 2003-2013 Christopher M. Kohlhoff (chris at kohlhoff dot com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#include <boost/asio.hpp>

using boost::asio::ip::tcp;

enum {
    max_length = 1024
};

int main( int argc, char* argv[]) {
    try {
        if ( 3 != argc) {
            std::cerr << "Usage: subscriber <host> <queue>\n";
            return EXIT_FAILURE;
        }
        boost::asio::io_context io_context;
        tcp::resolver resolver( io_context);
        tcp::resolver::results_type results = resolver.resolve( tcp::v4(), argv[1], "9998");
        tcp::socket s( io_context);
        boost::asio::connect( s, results);
        char msg[max_length];
        std::string queue( argv[2]);
        std::memset( msg, '\0', max_length);
        queue.copy( msg, max_length - 1);
        boost::asio::write( s, boost::asio::buffer( msg, max_length) );
        for (;;) {
            // fixed size message, a single read_some() might return a part of a message or
            // more than one message
            char reply[max_length];
            boost::system::error_code ec;
            boost::asio::read( s, boost::asio::buffer( reply, max_length), ec);
            if ( ec == boost::asio::error::eof) {
                break; // the publisher has closed the queue
            } else if ( ec) {
                throw boost::system::system_error( ec);
            }
            std::cout << "published: ";
            std::cout.write( reply, std::find( reply, reply + max_length, '\0') - reply);
            std::cout << std::endl;
        }
        return EXIT_SUCCESS;
    } catch ( std::exception const& e) {
        std::cerr << "Exception: " << e.what() << "\n";
    }

    return EXIT_FAILURE;
}
