
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <chrono>
#include <cstddef>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/assert.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

struct moveable {
    bool    state;
    int     value;

    moveable() :
        state( false),
        value( -1) {
    }

    moveable( int v) :
        state( true),
        value( v) {
    }

    moveable( moveable && other) :
        state( other.state),
        value( other.value) {
        other.state = false;
        other.value = -1;
    }

    moveable & operator=( moveable && other) {
        if ( this == & other) return * this;
        state = other.state;
        other.state = false;
        value = other.value;
        other.value = -1;
        return * this;
    }
};

void test_push() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 1) );
    });
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 1, value);
    f.join();
}

void test_push_closed() {
    boost::fibers::unbuffered_channel< int > c;
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push( 1) );
}


void test_push_wait_for() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
    });
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 1, value);
    f.join();
}

void test_push_wait_for_closed() {
    boost::fibers::unbuffered_channel< int > c;
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
}

void test_push_wait_for_timeout() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c](){
        int value = 0;
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
        BOOST_CHECK_EQUAL( 1, value);
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
    f.join();
}

void test_push_wait_until() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_until( 1,
                        std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    });
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 1, value);
    f.join();
}

void test_push_wait_until_closed() {
    boost::fibers::unbuffered_channel< int > c;
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push_wait_until( 1,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
}

void test_push_wait_until_timeout() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c](){
        int value = 0;
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
        BOOST_CHECK_EQUAL( 1, value);
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_until( 1,
                std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.push_wait_until( 1,
                std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    f.join();
}

void test_pop() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&v1,&c](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( v2) );
    BOOST_CHECK_EQUAL( v1, v2);
    f.join();
}

void test_pop_closed() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&v1,&c](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
        c.close();
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( v2) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop( v2) );
    f.join();
}

void test_pop_success() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v2](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( v2) );
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    f.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_value_pop() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    v2 = c.value_pop();
    f.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_value_pop_closed() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
        c.close();
    });
    int v2 = c.value_pop();
    BOOST_CHECK_EQUAL( v1, v2);
    f.join();
    bool thrown = false;
    try {
        c.value_pop();
    } catch ( boost::fibers::fiber_error const&) {
        thrown = true;
    }
    BOOST_CHECK( thrown);
}

void test_value_pop_success() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v2](){
        v2 = c.value_pop();
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    f.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_for() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    f.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_for_closed() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
        c.close();
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    f.join();
}

void test_pop_wait_for_success() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v2](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    f.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_for_timeout() {
    boost::fibers::unbuffered_channel< int > c;
    int v = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v](){
        BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.pop_wait_for( v, std::chrono::seconds( 1) ) );
    });
    f.join();
}

void test_pop_wait_until() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_until( v2,
            std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
    f.join();
}

void test_pop_wait_until_closed() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
        c.close();
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_until( v2,
            std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop_wait_until( v2,
            std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    f.join();
}

void test_pop_wait_until_success() {
    boost::fibers::unbuffered_channel< int > c;
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v2](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_until( v2,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    });
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    f.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_until_timeout() {
    boost::fibers::unbuffered_channel< int > c;
    int v = 0;
    BOOST_CHECK(
            boost::fibers::channel_op_status::timeout == c.pop_wait_until( v,
                std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
}

void test_wm_1() {
    boost::fibers::unbuffered_channel< int > c;
    std::vector< boost::fibers::fiber::id > ids;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&ids](){
        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 1) );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 2) );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 3) );

        ids.push_back( boost::this_fiber::get_id() );
        // would be blocked because channel is full
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 4) );

        ids.push_back( boost::this_fiber::get_id() );
        // would be blocked because channel is full
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 5) );

        ids.push_back( boost::this_fiber::get_id() );
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&c,&ids](){
        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 1, c.value_pop() );

        // let other fiber run
        boost::this_fiber::yield();

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 2, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 3, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 4, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
        // would block because channel is empty
        BOOST_CHECK_EQUAL( 5, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
    });
    boost::fibers::fiber::id id1 = f1.get_id();
    boost::fibers::fiber::id id2 = f2.get_id();
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( 12u, ids.size() );
    BOOST_CHECK_EQUAL( id1, ids[0]);
    BOOST_CHECK_EQUAL( id2, ids[1]);
    BOOST_CHECK_EQUAL( id1, ids[2]);
    BOOST_CHECK_EQUAL( id2, ids[3]);
    BOOST_CHECK_EQUAL( id2, ids[4]);
    BOOST_CHECK_EQUAL( id1, ids[5]);
    BOOST_CHECK_EQUAL( id2, ids[6]);
    BOOST_CHECK_EQUAL( id1, ids[7]);
    BOOST_CHECK_EQUAL( id2, ids[8]);
    BOOST_CHECK_EQUAL( id1, ids[9]);
    BOOST_CHECK_EQUAL( id2, ids[10]);
    BOOST_CHECK_EQUAL( id1, ids[11]);
}

void test_moveable() {
    boost::fibers::unbuffered_channel< moveable > c;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c]{
        moveable m1( 3);
        BOOST_CHECK( m1.state);
        BOOST_CHECK_EQUAL( 3, m1.value);
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( std::move( m1) ) );
    });
    moveable m2;
    BOOST_CHECK( ! m2.state);
    BOOST_CHECK_EQUAL( -1, m2.value);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( m2) );
    BOOST_CHECK( m2.state);
    BOOST_CHECK_EQUAL( 3, m2.value);
    f.join();
}

void test_rangefor() {
    boost::fibers::unbuffered_channel< int > chan;
    std::vector< int > vec;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&chan]{
        chan.push( 1);
        chan.push( 1);
        chan.push( 2);
        chan.push( 3);
        chan.push( 5);
        chan.push( 8);
        chan.push( 12);
        chan.close();
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&vec,&chan]{
        for ( int value : chan) {
            vec.push_back( value);
        }
    });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( 1, vec[0]);
    BOOST_CHECK_EQUAL( 1, vec[1]);
    BOOST_CHECK_EQUAL( 2, vec[2]);
    BOOST_CHECK_EQUAL( 3, vec[3]);
    BOOST_CHECK_EQUAL( 5, vec[4]);
    BOOST_CHECK_EQUAL( 8, vec[5]);
    BOOST_CHECK_EQUAL( 12, vec[6]);
}

struct counted_type {
    static std::atomic< std::size_t > count;

    int value;

    counted_type( int v = 0) noexcept :
        value( v) {
        ++count;
    }

    counted_type( counted_type const& other) noexcept :
        value( other.value) {
        ++count;
    }

    counted_type( counted_type && other) noexcept :
        value( other.value) {
        other.value = -1;
        ++count;
    }

    counted_type & operator=( counted_type const& other) noexcept {
        if ( this == & other) return * this;
        value = other.value;
        return * this;
    }

    counted_type & operator=( counted_type && other) noexcept {
        if ( this == & other) return * this;
        value = other.value;
        other.value = -1;
        return * this;
    }

    ~counted_type() {
        --count;
    }
};

std::atomic< std::size_t > counted_type::count{ 0 };

void test_rangefor_non_trivial_dtor() {
    {
        boost::fibers::unbuffered_channel< counted_type > chan;
        std::vector< int > vec;
        boost::fibers::fiber f1( boost::fibers::launch::post, [&chan]{
            chan.push( counted_type{ 1} );
            chan.push( counted_type{ 1} );
            chan.push( counted_type{ 2} );
            chan.push( counted_type{ 3} );
            chan.push( counted_type{ 5} );
            chan.push( counted_type{ 8} );
            chan.push( counted_type{ 12} );
            chan.close();
        });
        boost::fibers::fiber f2( boost::fibers::launch::post, [&vec,&chan]{
            for ( counted_type val : chan) {
                vec.push_back( val.value);
            }
        });
        f1.join();
        f2.join();
        BOOST_CHECK_EQUAL( 1, vec[0]);
        BOOST_CHECK_EQUAL( 1, vec[1]);
        BOOST_CHECK_EQUAL( 2, vec[2]);
        BOOST_CHECK_EQUAL( 3, vec[3]);
        BOOST_CHECK_EQUAL( 5, vec[4]);
        BOOST_CHECK_EQUAL( 8, vec[5]);
        BOOST_CHECK_EQUAL( 12, vec[6]);
    }
    BOOST_CHECK_EQUAL( (std::size_t)0, counted_type::count);
}

void test_issue_181() {
    boost::fibers::unbuffered_channel< int > chan;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&chan]() {
        auto state = chan.push( 1);
        BOOST_CHECK( boost::fibers::channel_op_status::closed == state);
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&chan]() {
        boost::this_fiber::sleep_for( std::chrono::milliseconds( 100) );
        chan.close();
    });
    f2.join();
    f1.join();
}

void test_issue_268() {
    boost::fibers::unbuffered_channel< int > chan;
    std::vector< int > vec;
    boost::fibers::fiber con( boost::fibers::launch::dispatch, [&]() {
        int v;
        while (chan.pop( v) == boost::fibers::channel_op_status::success) {
            boost::this_fiber::yield();
            vec.push_back( v);
        }
    });

    boost::fibers::fiber p1( boost::fibers::launch::post, [&]() {
        chan.push( 12);
    });
    chan.push( 22);
    boost::this_fiber::sleep_for( std::chrono::milliseconds( 100) );
    BOOST_CHECK_EQUAL( 2u, vec.size());
    p1.join();
    chan.close();
    con.join();
    BOOST_CHECK_EQUAL( 22, vec[0]);
    BOOST_CHECK_EQUAL( 12, vec[1]);
}

// The value is consumed in time, but the producer is resumed after its deadline.
void test_push_consumed_before_timeout() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::timeout;
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds( 100);
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&c,&status,deadline](){ status = c.push_wait_until( 7, deadline); });
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 7, value);
    std::this_thread::sleep_until( deadline + std::chrono::milliseconds( 1) );
    f.join();
    BOOST_CHECK( boost::fibers::channel_op_status::success == status);
}

void test_pop_notified_before_timeout() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::timeout;
    int value = 0;
    bool waiting = false;
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds( 100);
    boost::fibers::fiber f1(
        boost::fibers::launch::post,
        [&c,&status,&value,&waiting,deadline](){
            waiting = true;
            status = c.pop_wait_until( value, deadline);
        });
    boost::fibers::fiber f2(
        boost::fibers::launch::post,
        [&c,&waiting](){
            BOOST_REQUIRE( waiting);
            c.push( 7);
        });
    // the consumer waits, the producer wakes it
    while ( ! waiting) {
        boost::this_fiber::yield();
    }
    std::this_thread::sleep_until( deadline + std::chrono::milliseconds( 1) );
    f1.join();
    c.close();
    f2.join();
    BOOST_CHECK( boost::fibers::channel_op_status::success == status);
    BOOST_CHECK_EQUAL( 7, value);
}

// the value was consumed before the channel was closed
void test_push_consumed_before_close() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::closed;
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&c,&status](){ status = c.push( 7); });
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 7, value);
    c.close();
    f.join();
    BOOST_CHECK( boost::fibers::channel_op_status::success == status);
}

// close() has to remove the value of a waiting producer: it is destroyed with the producer
void test_pop_after_close() {
    boost::fibers::unbuffered_channel< std::string > c;
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::success;
    bool waiting = false;
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&c,&status,&waiting](){
            waiting = true;
            status = c.push( std::string( 100, 'x') );
        });
    while ( ! waiting) {
        boost::this_fiber::yield();
    }
    c.close();
    f.join();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == status);
    std::string value;
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop( value) );
    BOOST_CHECK( value.empty() );
}

// a producer that times out has to wake the next producer
void test_push_after_timeout_of_other_producer() {
    boost::fibers::unbuffered_channel< int > c;
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::success;
    boost::fibers::fiber f1(
        boost::fibers::launch::post,
        [&c,&status](){ status = c.push_wait_for( 1, std::chrono::milliseconds( 10) ); });
    boost::fibers::fiber f2(
        boost::fibers::launch::post,
        [&c](){ c.push( 2); });
    f1.join();
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == status);
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( value, std::chrono::seconds( 10) ) );
    BOOST_CHECK_EQUAL( 2, value);
    c.close();
    f2.join();
}

// the caller keeps a value that was not consumed
void test_push_timeout_keeps_value() {
    boost::fibers::unbuffered_channel< std::string > c;
    std::string value( 100, 'x');
    BOOST_CHECK( boost::fibers::channel_op_status::timeout ==
                 c.push_wait_for( std::move( value), std::chrono::milliseconds( 1) ) );
    BOOST_CHECK( std::string( 100, 'x') == value);
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push( std::move( value) ) );
    BOOST_CHECK( std::string( 100, 'x') == value);
}

struct throwing_type {
    // assignment of another object throws
    bool    throws;

    explicit throwing_type( bool throws_ = false) :
        throws( throws_) {
    }

    throwing_type( throwing_type const&) = default;

    throwing_type & operator=( throwing_type const&) {
        if ( throws) {
            throw std::runtime_error("assignment");
        }
        return * this;
    }
};

// the producer must not wait for ever if the consumer throws
void test_pop_throws() {
    boost::fibers::unbuffered_channel< throwing_type > c;
    bool returned = false;
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&c,&returned](){
            c.push( throwing_type() );
            returned = true;
        });
    throwing_type value( true);
    BOOST_CHECK_THROW( c.pop( value), std::runtime_error);
    for ( int i = 0; i < 10 && ! returned; ++i) {
        boost::this_fiber::yield();
    }
    BOOST_REQUIRE( returned);
    f.join();
}

void test_rangefor_break() {
    {
        boost::fibers::unbuffered_channel< counted_type > chan;
        boost::fibers::fiber f(
            boost::fibers::launch::post,
            [&chan](){ chan.push( counted_type{ 1} ); });
        for ( counted_type & val : chan) {
            BOOST_CHECK_EQUAL( 1, val.value);
            break;
        }
        f.join();
    }
    BOOST_CHECK_EQUAL( (std::size_t)0, counted_type::count);
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
// Producers and consumers in different threads, half of the operations have a timeout. Each
// value has to be consumed exactly once if push() returns success.
void test_threads() {
    static const int count = 1000;
    typedef boost::fibers::unbuffered_channel< std::string >    channel_t;

    channel_t chan;
    std::atomic< int > producers{ 4 };
    std::atomic< int > pushed{ 0 };
    std::atomic< int > popped{ 0 };
    std::atomic< int > damaged{ 0 };
    const std::string expected( 100, 'x');
    std::vector< std::thread > threads;
    for ( int t = 0; t < 2; ++t) {
        threads.emplace_back( [&chan,&producers,&pushed,&expected](){
            auto produce = [&chan,&producers,&pushed,&expected](){
                for ( int i = 0; i < count; ++i) {
                    const boost::fibers::channel_op_status status = 0 == i % 2
                        ? chan.push( expected)
                        : chan.push_wait_for( expected, std::chrono::microseconds( i % 30) );
                    if ( boost::fibers::channel_op_status::success == status) {
                        ++pushed;
                    }
                }
                if ( 0 == --producers) {
                    chan.close();
                }
            };
            boost::fibers::fiber f1( boost::fibers::launch::post, produce);
            boost::fibers::fiber f2( boost::fibers::launch::post, produce);
            f1.join();
            f2.join();
        });
        threads.emplace_back( [&chan,&popped,&damaged,&expected](){
            std::string value;
            boost::fibers::channel_op_status status = boost::fibers::channel_op_status::success;
            for ( int i = 0; boost::fibers::channel_op_status::closed != status; ++i) {
                value.clear();
                status = 0 == i % 2
                    ? chan.pop( value)
                    : chan.pop_wait_for( value, std::chrono::microseconds( i % 30) );
                if ( boost::fibers::channel_op_status::success == status) {
                    ++popped;
                    if ( expected != value) {
                        ++damaged;
                    }
                }
            }
        });
    }
    for ( std::thread & t : threads) {
        t.join();
    }
    BOOST_CHECK_EQUAL( pushed.load(), popped.load() );
    BOOST_CHECK_EQUAL( 0, damaged.load() );
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: unbuffered_channel test suite");

     test->add( BOOST_TEST_CASE( & test_push) );
     test->add( BOOST_TEST_CASE( & test_push_closed) );
     test->add( BOOST_TEST_CASE( & test_push_wait_for) );
     test->add( BOOST_TEST_CASE( & test_push_wait_for_closed) );
     test->add( BOOST_TEST_CASE( & test_push_wait_for_timeout) );
     test->add( BOOST_TEST_CASE( & test_push_wait_until) );
     test->add( BOOST_TEST_CASE( & test_push_wait_until_closed) );
     test->add( BOOST_TEST_CASE( & test_push_wait_until_timeout) );
     test->add( BOOST_TEST_CASE( & test_pop) );
     test->add( BOOST_TEST_CASE( & test_pop_closed) );
     test->add( BOOST_TEST_CASE( & test_pop_success) );
     test->add( BOOST_TEST_CASE( & test_value_pop) );
     test->add( BOOST_TEST_CASE( & test_value_pop_closed) );
     test->add( BOOST_TEST_CASE( & test_value_pop_success) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for_closed) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for_success) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for_timeout) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until_closed) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until_success) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until_timeout) );
     test->add( BOOST_TEST_CASE( & test_wm_1) );
     test->add( BOOST_TEST_CASE( & test_moveable) );
     test->add( BOOST_TEST_CASE( & test_rangefor) );
     test->add( BOOST_TEST_CASE( & test_rangefor_non_trivial_dtor) );
     test->add( BOOST_TEST_CASE( & test_issue_181) );
     test->add( BOOST_TEST_CASE( & test_issue_268) );
     test->add( BOOST_TEST_CASE( & test_push_consumed_before_timeout) );
     test->add( BOOST_TEST_CASE( & test_pop_notified_before_timeout) );
     test->add( BOOST_TEST_CASE( & test_push_consumed_before_close) );
     test->add( BOOST_TEST_CASE( & test_pop_after_close) );
     test->add( BOOST_TEST_CASE( & test_push_after_timeout_of_other_producer) );
     test->add( BOOST_TEST_CASE( & test_push_timeout_keeps_value) );
     test->add( BOOST_TEST_CASE( & test_pop_throws) );
     test->add( BOOST_TEST_CASE( & test_rangefor_break) );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
     test->add( BOOST_TEST_CASE( & test_threads) );
#endif

    return test;
}
