
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <cstddef>
#include <chrono>
#include <initializer_list>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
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

struct non_default_constructible {
    int value;

    explicit non_default_constructible( int value_) :
        value( value_) {
    }

    non_default_constructible( non_default_constructible const&) = delete;

    non_default_constructible( non_default_constructible && other) :
        value( other.value) {
    }
};

struct allocation_counts {
    std::size_t allocations{ 0 };
    std::size_t deallocations{ 0 };
};

template< typename T >
struct counting_allocator {
    using value_type = T;
    allocation_counts * counts;

    explicit counting_allocator( allocation_counts & counts_) :
        counts( & counts_) {
    }

    template< typename U >
    counting_allocator( counting_allocator< U > const& other) :
        counts( other.counts) {
    }

    template< typename U >
    struct rebind {
        using other = counting_allocator< U >;
    };

    template< typename U >
    bool operator==( counting_allocator< U > const& other) const {
        return counts == other.counts;
    }

    template< typename U >
    bool operator!=( counting_allocator< U > const& other) const {
        return ! ( *this == other);
    }

    T * allocate( std::size_t count) {
        ++counts->allocations;
        return std::allocator< T >{}.allocate( count);
    }

    void deallocate( T * ptr, std::size_t count) {
        ++counts->deallocations;
        std::allocator< T >{}.deallocate( ptr, count);
    }
};

void test_zero_wm() {
    bool thrown = false;
    try {
        boost::fibers::buffered_channel< int > c( 0);
    } catch ( boost::fibers::fiber_error const&) {
        thrown = true;
    }
    BOOST_CHECK( thrown);
}

void test_push() {
    boost::fibers::buffered_channel< int > c( 16);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 1) );
}

void test_push_closed() {
    boost::fibers::buffered_channel< int > c( 16);
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push( 1) );
}

void test_try_push() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 1) );
}

void test_try_push_closed() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.try_push( 1) );
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.try_push( 2) );
}

void test_try_push_full() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.try_push( 1) );
    BOOST_CHECK( boost::fibers::channel_op_status::full == c.try_push( 2) );
}

void test_push_wait_for() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
}

void test_push_wait_for_closed() {
    boost::fibers::buffered_channel< int > c( 2);
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
}

void test_push_wait_for_timeout() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_for( 1, std::chrono::seconds( 1) ) );
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.push_wait_for( 2, std::chrono::seconds( 1) ) );
}

void test_push_wait_until() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_until( 1,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
}

void test_push_wait_until_closed() {
    boost::fibers::buffered_channel< int > c( 2);
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.push_wait_until( 1,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
}

void test_push_wait_until_timeout() {
    boost::fibers::buffered_channel< int > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push_wait_until( 1,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.push_wait_until( 2,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
}

void test_pop() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( v2) );
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_closed() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( v2) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop( v2) );
}

void test_pop_success() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&v2](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( v2) );
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&c,v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_value_pop() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    v2 = c.value_pop();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_non_default_constructible() {
    boost::fibers::buffered_channel< non_default_constructible > c( 2);
    BOOST_CHECK( boost::fibers::channel_op_status::success ==
                 c.push( non_default_constructible( 42) ) );
    non_default_constructible value = c.value_pop();
    BOOST_CHECK_EQUAL( 42, value.value);
}

void test_custom_allocator() {
    allocation_counts counts;
    {
        boost::fibers::buffered_channel< int, counting_allocator< int > > c(
                2, counting_allocator< int >( counts));
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 42) );
        BOOST_CHECK_EQUAL( 1u, counts.allocations);
        BOOST_CHECK_EQUAL( 0u, counts.deallocations);
    }
    BOOST_CHECK_EQUAL( 1u, counts.deallocations);
}

void test_value_pop_closed() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    c.close();
    v2 = c.value_pop();
    BOOST_CHECK_EQUAL( v1, v2);
    bool thrown = false;
    try {
        c.value_pop();
    } catch ( boost::fibers::fiber_error const&) {
        thrown = true;
    }
    BOOST_CHECK( thrown);
}

void test_value_pop_success() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&v2](){
        v2 = c.value_pop();
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&c,v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_try_pop() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.try_pop( v2) );
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_try_pop_closed() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.try_pop( v2) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.try_pop( v2) );
}

void test_try_pop_success() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&v2](){
        while ( boost::fibers::channel_op_status::success != c.try_pop( v2) ) {
            boost::this_fiber::yield();
        }
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&c,v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_for() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_for_closed() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
}

void test_pop_wait_for_success() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&v2](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_for( v2, std::chrono::seconds( 1) ) );
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&c,v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_for_timeout() {
    boost::fibers::buffered_channel< int > c( 16);
    int v = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v](){
        BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.pop_wait_for( v, std::chrono::seconds( 1) ) );
    });
    f.join();
}

void test_pop_wait_until() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_until( v2,
            std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_until_closed() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_until( v2,
            std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    BOOST_CHECK_EQUAL( v1, v2);
    BOOST_CHECK( boost::fibers::channel_op_status::closed == c.pop_wait_until( v2,
            std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
}

void test_pop_wait_until_success() {
    boost::fibers::buffered_channel< int > c( 16);
    int v1 = 2, v2 = 0;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&v2](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop_wait_until( v2,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    });
    boost::fibers::fiber f2( boost::fibers::launch::post, [&c,v1](){
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( v1) );
    });
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( v1, v2);
}

void test_pop_wait_until_timeout() {
    boost::fibers::buffered_channel< int > c( 16);
    int v = 0;
    boost::fibers::fiber f( boost::fibers::launch::post, [&c,&v](){
        BOOST_CHECK( boost::fibers::channel_op_status::timeout == c.pop_wait_until( v,
                    std::chrono::system_clock::now() + std::chrono::seconds( 1) ) );
    });
    f.join();
}

void test_wm_1() {
    boost::fibers::buffered_channel< int > c( 4);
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
    BOOST_CHECK_EQUAL( (std::size_t)12, ids.size() );
    BOOST_CHECK_EQUAL( id1, ids[0]);
    BOOST_CHECK_EQUAL( id1, ids[1]);
    BOOST_CHECK_EQUAL( id1, ids[2]);
    BOOST_CHECK_EQUAL( id1, ids[3]);
    BOOST_CHECK_EQUAL( id2, ids[4]);
    BOOST_CHECK_EQUAL( id1, ids[5]);
    BOOST_CHECK_EQUAL( id2, ids[6]);
    BOOST_CHECK_EQUAL( id2, ids[7]);
    BOOST_CHECK_EQUAL( id2, ids[8]);
    BOOST_CHECK_EQUAL( id2, ids[9]);
    BOOST_CHECK_EQUAL( id1, ids[10]);
    BOOST_CHECK_EQUAL( id2, ids[11]);
}

void test_wm_2() {
    boost::fibers::buffered_channel< int > c( 8);
    std::vector< boost::fibers::fiber::id > ids;
    boost::fibers::fiber f1( boost::fibers::launch::post, [&c,&ids](){
        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 1) );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 2) );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 3) );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 4) );

        ids.push_back( boost::this_fiber::get_id() );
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

        // let other fiber run
        boost::this_fiber::yield();

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 3, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 4, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
        BOOST_CHECK_EQUAL( 5, c.value_pop() );

        ids.push_back( boost::this_fiber::get_id() );
    });
    boost::fibers::fiber::id id1 = f1.get_id();
    boost::fibers::fiber::id id2 = f2.get_id();
    f1.join();
    f2.join();
    BOOST_CHECK_EQUAL( (std::size_t)12, ids.size() );
    BOOST_CHECK_EQUAL( id1, ids[0]);
    BOOST_CHECK_EQUAL( id1, ids[1]);
    BOOST_CHECK_EQUAL( id1, ids[2]);
    BOOST_CHECK_EQUAL( id1, ids[3]);
    BOOST_CHECK_EQUAL( id1, ids[4]);
    BOOST_CHECK_EQUAL( id1, ids[5]);
    BOOST_CHECK_EQUAL( id2, ids[6]);
    BOOST_CHECK_EQUAL( id2, ids[7]);
    BOOST_CHECK_EQUAL( id2, ids[8]);
    BOOST_CHECK_EQUAL( id2, ids[9]);
    BOOST_CHECK_EQUAL( id2, ids[10]);
    BOOST_CHECK_EQUAL( id2, ids[11]);
}

void test_moveable() {
    boost::fibers::buffered_channel< moveable > c( 16);
    moveable m1( 3), m2;
    BOOST_CHECK( m1.state);
    BOOST_CHECK_EQUAL( 3, m1.value);
    BOOST_CHECK( ! m2.state);
    BOOST_CHECK_EQUAL( -1, m2.value);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( std::move( m1) ) );
    BOOST_CHECK( ! m1.state);
    BOOST_CHECK( ! m2.state);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( m2) );
    BOOST_CHECK( ! m1.state);
    BOOST_CHECK_EQUAL( -1, m1.value);
    BOOST_CHECK( m2.state);
    BOOST_CHECK_EQUAL( 3, m2.value);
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

void test_rangefor() {
    boost::fibers::buffered_channel< int > chan{ 2 };
    std::vector< int > vec;
    boost::fibers::fiber f1([&chan]{
        chan.push( 1);
        chan.push( 1);
        chan.push( 2);
        chan.push( 3);
        chan.push( 5);
        chan.push( 8);
        chan.push( 12);
        chan.close();
    });
    boost::fibers::fiber f2([&vec,&chan]{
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

void test_rangefor_non_trivial_dtor() {
    {
        boost::fibers::buffered_channel< counted_type > chan{ 2 };
        std::vector< int > vec;
        boost::fibers::fiber f1([&chan]{
            chan.push( counted_type{ 1} );
            chan.push( counted_type{ 1} );
            chan.push( counted_type{ 2} );
            chan.push( counted_type{ 3} );
            chan.push( counted_type{ 5} );
            chan.push( counted_type{ 8} );
            chan.push( counted_type{ 12} );
            chan.close();
        });
        boost::fibers::fiber f2([&vec,&chan]{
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

// A fiber that waits with a timeout is woken in time, but resumed after its deadline. It
// has to use the wake-up, because no other fiber is woken for this value.
void test_pop_notified_before_timeout() {
    boost::fibers::buffered_channel< int > c( 4);
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::timeout;
    bool waiting = false;
    int value = 0;
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds( 100);
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&c,&status,&waiting,&value,deadline](){
            waiting = true;
            status = c.pop_wait_until( value, deadline);
        });
    while ( ! waiting) {
        boost::this_fiber::yield();
    }
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 7) );
    std::this_thread::sleep_until( deadline + std::chrono::milliseconds( 1) );
    f.join();
    BOOST_CHECK( boost::fibers::channel_op_status::success == status);
    BOOST_CHECK_EQUAL( 7, value);
}

void test_push_notified_before_timeout() {
    boost::fibers::buffered_channel< int > c( 2);
    boost::fibers::channel_op_status status = boost::fibers::channel_op_status::timeout;
    bool waiting = false;
    int value = 0;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( 1) );
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds( 100);
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        [&c,&status,&waiting,deadline](){
            waiting = true;
            status = c.push_wait_until( 2, deadline);
        });
    while ( ! waiting) {
        boost::this_fiber::yield();
    }
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 1, value);
    std::this_thread::sleep_until( deadline + std::chrono::milliseconds( 1) );
    f.join();
    BOOST_CHECK( boost::fibers::channel_op_status::success == status);
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.try_pop( value) );
    BOOST_CHECK_EQUAL( 2, value);
}

struct throwing_type {
    int     value;
    // the object throws if it is copied or if another object is assigned
    bool    throws;

    explicit throwing_type( int value_ = 0, bool throws_ = false) :
        value( value_),
        throws( throws_) {
    }

    throwing_type( throwing_type const& other) :
        value( other.value),
        throws( other.throws) {
        if ( throws) {
            throw std::runtime_error("copy");
        }
    }

    throwing_type & operator=( throwing_type const& other) {
        if ( throws) {
            throw std::runtime_error("assignment");
        }
        value = other.value;
        return * this;
    }
};

// a woken fiber that throws has to pass the wake-up on to the next waiting fiber
void test_push_throws() {
    boost::fibers::buffered_channel< throwing_type > c( 2);
    int waiting = 0;
    bool thrown = false, pushed = false;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( throwing_type( 1) ) );
    boost::fibers::fiber f1(
        boost::fibers::launch::post,
        [&c,&waiting,&thrown](){
            throwing_type value( 2, true);
            ++waiting;
            try {
                c.push( value);
            } catch ( std::runtime_error const&) {
                thrown = true;
            }
        });
    boost::fibers::fiber f2(
        boost::fibers::launch::post,
        [&c,&waiting,&pushed](){
            ++waiting;
            c.push( throwing_type( 3) );
            pushed = true;
        });
    while ( 2 > waiting) {
        boost::this_fiber::yield();
    }
    throwing_type value;
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 1, value.value);
    for ( int i = 0; i < 10 && ! pushed; ++i) {
        boost::this_fiber::yield();
    }
    BOOST_CHECK( thrown);
    BOOST_CHECK( pushed);
    // wakes the other fiber if the test has failed
    c.close();
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.pop( value) );
    BOOST_CHECK_EQUAL( 3, value.value);
    f1.join();
    f2.join();
}

void test_pop_throws() {
    boost::fibers::buffered_channel< throwing_type > c( 2);
    int waiting = 0;
    bool thrown = false, popped = false;
    boost::fibers::fiber f1(
        boost::fibers::launch::post,
        [&c,&waiting,&thrown](){
            throwing_type value( 0, true);
            ++waiting;
            try {
                c.pop( value);
            } catch ( std::runtime_error const&) {
                thrown = true;
            }
        });
    boost::fibers::fiber f2(
        boost::fibers::launch::post,
        [&c,&waiting,&popped](){
            throwing_type value;
            ++waiting;
            c.pop( value);
            popped = 1 == value.value;
        });
    while ( 2 > waiting) {
        boost::this_fiber::yield();
    }
    BOOST_CHECK( boost::fibers::channel_op_status::success == c.push( throwing_type( 1) ) );
    for ( int i = 0; i < 10 && ! popped; ++i) {
        boost::this_fiber::yield();
    }
    BOOST_CHECK( thrown);
    BOOST_CHECK( popped);
    // wakes the other fiber if the test has failed
    c.close();
    f1.join();
    f2.join();
}

void test_rangefor_break() {
    {
        boost::fibers::buffered_channel< counted_type > chan{ 4 };
        chan.push( counted_type{ 1} );
        chan.push( counted_type{ 2} );
        for ( counted_type & val : chan) {
            BOOST_CHECK_EQUAL( 1, val.value);
            break;
        }
    }
    BOOST_CHECK_EQUAL( (std::size_t)0, counted_type::count);
}

void test_rangefor_custom_allocator() {
    allocation_counts counts;
    boost::fibers::buffered_channel< int, counting_allocator< int > > chan(
            4, counting_allocator< int >( counts));
    chan.push( 1);
    chan.push( 2);
    chan.close();
    std::vector< int > vec;
    for ( int value : chan) {
        vec.push_back( value);
    }
    BOOST_CHECK( ( std::vector< int >{ 1, 2 }) == vec);
}

void test_iterator_copy() {
    typedef boost::fibers::buffered_channel< std::string >  channel_t;
    const std::string first( 100, 'a'), second( 100, 'b');
    channel_t chan{ 4 };
    chan.push( first);
    chan.push( second);
    chan.close();
    channel_t::iterator i = begin( chan);
    channel_t::iterator j = i;
    BOOST_CHECK( first == * i);
    BOOST_CHECK( first == * j);
    ++j;
    BOOST_CHECK( first == * i);
    BOOST_CHECK( second == * j);
    i = j;
    BOOST_CHECK( second == * i);
    ++j;
    BOOST_CHECK( end( chan) == j);
    i = j;
    BOOST_CHECK( end( chan) == i);
}

void test_iterator_traits() {
    boost::fibers::buffered_channel< int > chan{ 4 };
    chan.push( 1);
    chan.push( 2);
    chan.close();
    const std::vector< int > vec( begin( chan), end( chan) );
    BOOST_CHECK( ( std::vector< int >{ 1, 2 }) == vec);
}

// nestable{ n } does not copy n
struct nestable {
    int     depth;

    explicit nestable( int depth_ = 0) :
        depth( depth_) {
    }

    nestable( std::initializer_list< nestable > l) :
        depth( l.begin()->depth + 1) {
    }
};

void test_rangefor_initializer_list() {
    boost::fibers::buffered_channel< nestable > chan{ 2 };
    chan.push( nestable( 0) );
    chan.close();
    for ( nestable & value : chan) {
        BOOST_CHECK_EQUAL( 0, value.depth);
    }
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: buffered_channel test suite");

     test->add( BOOST_TEST_CASE( & test_zero_wm) );
     test->add( BOOST_TEST_CASE( & test_push) );
     test->add( BOOST_TEST_CASE( & test_push_closed) );
     test->add( BOOST_TEST_CASE( & test_try_push) );
     test->add( BOOST_TEST_CASE( & test_try_push_closed) );
     test->add( BOOST_TEST_CASE( & test_try_push_full) );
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
     test->add( BOOST_TEST_CASE( & test_non_default_constructible) );
     test->add( BOOST_TEST_CASE( & test_custom_allocator) );
     test->add( BOOST_TEST_CASE( & test_value_pop_closed) );
     test->add( BOOST_TEST_CASE( & test_value_pop_success) );
     test->add( BOOST_TEST_CASE( & test_try_pop) );
     test->add( BOOST_TEST_CASE( & test_try_pop_closed) );
     test->add( BOOST_TEST_CASE( & test_try_pop_success) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for_closed) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for_success) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_for_timeout) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until_closed) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until_success) );
     test->add( BOOST_TEST_CASE( & test_pop_wait_until_timeout) );
     test->add( BOOST_TEST_CASE( & test_wm_1) );
     test->add( BOOST_TEST_CASE( & test_wm_2) );
     test->add( BOOST_TEST_CASE( & test_moveable) );
     test->add( BOOST_TEST_CASE( & test_rangefor) );
     test->add( BOOST_TEST_CASE( & test_rangefor_non_trivial_dtor) );
     test->add( BOOST_TEST_CASE( & test_pop_notified_before_timeout) );
     test->add( BOOST_TEST_CASE( & test_push_notified_before_timeout) );
     test->add( BOOST_TEST_CASE( & test_push_throws) );
     test->add( BOOST_TEST_CASE( & test_pop_throws) );
     test->add( BOOST_TEST_CASE( & test_rangefor_break) );
     test->add( BOOST_TEST_CASE( & test_rangefor_custom_allocator) );
     test->add( BOOST_TEST_CASE( & test_rangefor_initializer_list) );
     test->add( BOOST_TEST_CASE( & test_iterator_copy) );
     test->add( BOOST_TEST_CASE( & test_iterator_traits) );

    return test;
}
