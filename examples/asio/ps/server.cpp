//          Copyright Oliver Kowalke 2015.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <iostream>
#include <string>
#include <utility>

#include <boost/asio.hpp>
#include <boost/utility.hpp>

#include <boost/fiber/all.hpp>
#include <boost/fiber/asio/algo/round_robin.hpp>
#include <boost/fiber/asio/use_fiber.hpp>

using boost::asio::ip::tcp;
using boost::fibers::asio::use_fiber;

// each message has a fixed size, shorter messages are padded with zeros
const std::size_t max_length = 1024;

std::string to_string( char const (& data)[max_length]) {
    return std::string( data, std::find( data, data + max_length, '\0') );
}

class subscriber_session;
typedef std::shared_ptr< subscriber_session > subscriber_session_ptr;

// a queue has n subscribers (subscriptions)
// this class holds a list of subscribers for one queue
class subscriptions {
public:
    ~subscriptions();

    // subscribe to this queue
    void subscribe( subscriber_session_ptr const& s) {
        subscribers_.insert( s);
    }

    // unsubscribe from this queue
    void unsubscribe( subscriber_session_ptr const& s) {
        subscribers_.erase(s);
    }

    // publish a message, e.g. push this message to all subscribers
    void publish( std::string const& msg);

private:
    // list of subscribers
    std::set< subscriber_session_ptr >  subscribers_;
};

// a class to register queues and to subscribe clients to this queues
class registry : private boost::noncopyable {
private:
    typedef std::map< std::string, std::shared_ptr< subscriptions > > queues_cont;
    typedef queues_cont::iterator queues_iter;

    boost::fibers::mutex    mtx_;
    queues_cont           queues_;

    void register_queue_( std::string const& queue) {
        if ( queues_.end() != queues_.find( queue) ) {
            throw std::runtime_error("queue already exists");
        }
        queues_[queue] = std::make_shared< subscriptions >();
        std::cout << "new queue '" << queue << "' registered" << std::endl;
    }

    void unregister_queue_( std::string const& queue) {
        queues_.erase( queue);
        std::cout << "queue '" << queue << "' unregistered" << std::endl;
    }

    void subscribe_( std::string const& queue, subscriber_session_ptr s) {
        queues_iter iter = queues_.find( queue);
        if ( queues_.end() == iter ) {
            throw std::runtime_error("queue does not exist");
        }
        iter->second->subscribe( s);
        std::cout << "new subscription to queue '" << queue << "'" << std::endl;
    }

    void unsubscribe_( std::string const& queue, subscriber_session_ptr s) {
        queues_iter iter = queues_.find( queue);
        if ( queues_.end() != iter ) {
            iter->second->unsubscribe( s);
        }
    }

    void publish_( std::string const& queue, std::string const& msg) {
        queues_iter iter = queues_.find( queue);
        if ( queues_.end() == iter ) {
            throw std::runtime_error("queue does not exist");
        }
        iter->second->publish( msg);
        std::cout << "message '" << msg << "' to publish on queue '" << queue << "'" << std::endl;
    }

public:
    // add a queue to registry
    void register_queue( std::string const& queue) {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        register_queue_( queue);
    }

    // remove a queue from registry
    void unregister_queue( std::string const& queue) {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        unregister_queue_( queue);
    }

    // subscribe to a queue
    void subscribe( std::string const& queue, subscriber_session_ptr s) {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        subscribe_( queue, s);
    }

    // unsubscribe from a queue
    void unsubscribe( std::string const& queue, subscriber_session_ptr s) {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        unsubscribe_( queue, s);
    }

    // publish a message to all subscribers registered to the queue
    void publish( std::string const& queue, std::string const& msg) {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        publish_( queue, msg);
    }
};

// a subscriber subscribes to a given queue in order to receive messages published on this queue
class subscriber_session : public std::enable_shared_from_this< subscriber_session > {
public:
    explicit subscriber_session( std::shared_ptr< boost::asio::io_context > const& io_context, registry & reg) :
        socket_( * io_context),
        reg_( reg) {
    }

    tcp::socket& socket() {
        return socket_;
    }

    // this function is executed inside the fiber
    void run() {
        std::string queue;
        try {
            boost::system::error_code ec;
            // fixed size message
            char data[max_length];
            // read first message == queue name
            // async_ready() returns if the the complete message is read
            // until this the fiber is suspended until the complete message
            // is read int the given buffer 'data'
            boost::asio::async_read(
                    socket_,
                    boost::asio::buffer( data),
                    boost::asio::redirect_error( use_fiber, ec) );
            if ( ec) {
                throw std::runtime_error("no queue from subscriber");
            }
            // first message is equal to the queue name the publisher
            // publishes to
            queue = to_string( data);
            // subscribe to new queue
            reg_.subscribe( queue, shared_from_this() );
            // read published messages
            for (;;) {
                // wait for a condition-variable for new messages
                // the fiber will be suspended until the condition
                // becomes true and the fiber is resumed
                // the predicate is required: messages might have been published
                // while this fiber was writing the previous one
                std::unique_lock< boost::fibers::mutex > lk( mtx_);
                cond_.wait( lk, [this](){ return ! messages_.empty(); });
                std::string data( std::move( messages_.front() ) );
                messages_.pop_front();
                lk.unlock();
                // message '<fini>' terminates subscription
                if ( "<fini>" == data) {
                    break;
                }
                std::string buffer( data);
                buffer.resize( max_length);
                // async. write message to socket connected with
                // subscriber
                // async_write() returns if the complete message was written
                // the fiber is suspended in the meanwhile
                boost::asio::async_write(
                        socket_,
                        boost::asio::buffer( buffer),
                        boost::asio::redirect_error( use_fiber, ec) );
                if ( ec == boost::asio::error::eof) {
                    break; //connection closed cleanly by peer
                } else if ( ec) {
                    throw boost::system::system_error( ec); //some other error
                }
                std::cout << "subscriber::run(): '" << data << "' written" << std::endl;
            }
        } catch ( std::exception const& e) {
            std::cerr << "subscriber [" << queue << "] failed: " << e.what() << std::endl;
        }
        // close socket
        socket_.close();
        // unregister queue
        reg_.unsubscribe( queue, shared_from_this() );
    }

    // called from publisher_session (running in other fiber)
    void publish( std::string const& msg) {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        messages_.push_back( msg);
        cond_.notify_one();
    }

private:
    tcp::socket                         socket_;
    registry                        &   reg_;
    boost::fibers::mutex                mtx_;
    boost::fibers::condition_variable   cond_;
    // messages that have not been sent yet
    std::deque< std::string >           messages_;
};


subscriptions::~subscriptions() {
    for ( subscriber_session_ptr s : subscribers_) {
        s->publish("<fini>");
    } 
}

void
subscriptions::publish( std::string const& msg) {
    for ( subscriber_session_ptr s : subscribers_) {
        s->publish( msg);
    }
}

// a publisher publishes messages on its queue
// subscriber might register to this queue to get the published messages
class publisher_session : public std::enable_shared_from_this< publisher_session > {
public:
    explicit publisher_session( std::shared_ptr< boost::asio::io_context > const& io_context, registry & reg) :
        socket_( * io_context),
        reg_( reg) {
    }

    tcp::socket& socket() {
        return socket_;
    }

    // this function is executed inside the fiber
    void run() {
        std::string queue;
        bool registered = false;
        try {
            boost::system::error_code ec;
            // fixed size message
            char data[max_length];
            // read first message == queue name
            // async_ready() returns if the the complete message is read
            // until this the fiber is suspended until the complete message
            // is read int the given buffer 'data'
            boost::asio::async_read(
                    socket_,
                    boost::asio::buffer( data),
                    boost::asio::redirect_error( use_fiber, ec) );
            if ( ec) {
                throw std::runtime_error("no queue from publisher");
            }
            // first message is equal to the queue name the publisher
            // publishes to
            queue = to_string( data);
            // register the new queue
            reg_.register_queue( queue);
            registered = true;
            // start publishing messages
            for (;;) {
                // read message from publisher asynchronous
                // async_read() suspends this fiber until the complete message is read
                // and stored in the given buffer 'data'
                boost::asio::async_read(
                        socket_,
                        boost::asio::buffer( data),
                        boost::asio::redirect_error( use_fiber, ec) );
                if ( ec == boost::asio::error::eof) {
                    break; //connection closed cleanly by peer
                } else if ( ec) {
                    throw boost::system::system_error( ec); //some other error
                }
                // publish message to all subscribers
                reg_.publish( queue, to_string( data) );
            }
        } catch ( std::exception const& e) {
            std::cerr << "publisher [" << queue << "] failed: " << e.what() << std::endl;
        }
        // close socket
        socket_.close();
        // unregister queue, unless it belongs to another publisher
        if ( registered) {
            reg_.unregister_queue( queue);
        }
    }

private:
    tcp::socket         socket_;
    registry        &   reg_;
};

typedef std::shared_ptr< publisher_session > publisher_session_ptr;

// function accepts connections requests from clients acting as a publisher
void accept_publisher( std::shared_ptr< boost::asio::io_context > const& io_context,
                       unsigned short port,
                       registry & reg) {
    // create TCP-acceptor
    tcp::acceptor acceptor( * io_context, tcp::endpoint( tcp::v4(), port) );
    // loop for accepting connection requests
    for (;;) {
        boost::system::error_code ec;
        // create new publisher-session
        // this instance will be associated with one publisher
        publisher_session_ptr new_publisher_session = 
            std::make_shared< publisher_session >( io_context, std::ref( reg) );
        // async. accept of new connection request
        // this function will suspend this execution context (fiber) until a
        // connection was established, after returning from this function a new client (publisher)
        // is connected
        acceptor.async_accept(
                new_publisher_session->socket(),
                boost::asio::redirect_error( use_fiber, ec) );
        if ( ! ec) {
            // run the new publisher in its own fiber (one fiber for one client)
            boost::fibers::fiber(
                std::bind( & publisher_session::run, new_publisher_session) ).detach();
        }
    }
}

// function accepts connections requests from clients acting as a subscriber
void accept_subscriber( std::shared_ptr< boost::asio::io_context > const& io_context,
                        unsigned short port,
                        registry & reg) {
    // create TCP-acceptor
    tcp::acceptor acceptor( * io_context, tcp::endpoint( tcp::v4(), port) );
    // loop for accepting connection requests
    for (;;) {
        boost::system::error_code ec;
        // create new subscriber-session
        // this instance will be associated with one subscriber
        subscriber_session_ptr new_subscriber_session = 
            std::make_shared< subscriber_session >( io_context, std::ref( reg) );
        // async. accept of new connection request
        // this function will suspend this execution context (fiber) until a
        // connection was established, after returning from this function a new client (subscriber)
        // is connected
        acceptor.async_accept(
                new_subscriber_session->socket(),
                boost::asio::redirect_error( use_fiber, ec) );
        if ( ! ec) {
            // run the new subscriber in its own fiber (one fiber for one client)
            boost::fibers::fiber(
                std::bind( & subscriber_session::run, new_subscriber_session) ).detach();
        }
    }
}


int main( int argc, char* argv[]) {
    try {
        // create io_context for async. I/O
        std::shared_ptr< boost::asio::io_context > io_context = std::make_shared< boost::asio::io_context >();
        // register asio scheduler
        // this thread executes the fibers and the completion handlers of io_context
        boost::fibers::use_scheduling_algorithm< boost::fibers::asio::algo::round_robin >( io_context);
        // registry for queues and its subscription
        registry reg;
        // create an acceptor for publishers, run it as fiber
        boost::fibers::fiber publishers(
            accept_publisher, std::ref( io_context), 9997, std::ref( reg) );
        // create an acceptor for subscribers, run it as fiber
        boost::fibers::fiber subscribers(
            accept_subscriber, std::ref( io_context), 9998, std::ref( reg) );
        // the scheduler drives io_context while the main fiber waits,
        // the application must not call io_context::run()
        publishers.join();
        subscribers.join();
        return EXIT_SUCCESS;
    } catch ( std::exception const& e) {
        std::cerr << "Exception: " << e.what() << "\n";
    }

    return EXIT_FAILURE;
}
