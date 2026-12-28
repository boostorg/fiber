//  (C) Copyright 2008-10 Anthony Williams 
//
//  Distributed under the Boost Software License, Version 1.0. (See
//  accompanying file LICENSE_1_0.txt or copy at
//  http://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <cstddef>
#include <utility>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <boost/config.hpp>
#include <boost/fiber/all.hpp>
#include <boost/test/unit_test.hpp>

int fn( int i) {
    return i;
}

void test_async() {
    for ( int i = 0; i < 10; ++i) {
        int n = 3;
        boost::fibers::packaged_task< int( int) > pt( fn);
        boost::fibers::future< int > f( pt.get_future() );
        std::thread t(
                std::bind(
                    [n](boost::fibers::packaged_task< int( int) > & pt) mutable -> void {
                        boost::fibers::fiber( boost::fibers::launch::post, std::move( pt), n).join();
                    },
                    std::move( pt) ) );
        int result = f.get();
        BOOST_CHECK_EQUAL( n, result);
        t.join();
    }
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
struct observed_state {
    // the waiting fiber has destroyed the promise and the future
    std::atomic< bool >     destroyed{ false };
    // another thread executes promise::set_value()
    std::atomic< bool >     setting{ false };
    std::atomic< bool >     deallocated_while_setting{ false };
    std::atomic< int >      deallocated{ 0 };
};

// set_value() wakes the fiber, but does not return until the fiber has destroyed the promise
class late_notify : public boost::fibers::algo::round_robin {
private:
    observed_state  &   state_;

public:
    explicit late_notify( observed_state & state) :
        state_( state) {
    }

    // not inlined: gcc emits false array-bounds warnings if algo::round_robin
    // is used by the same translation unit
    BOOST_NOINLINE ~late_notify() {
    }

    void notify() noexcept override {
        state_.setting = true;
        boost::fibers::algo::round_robin::notify();
        while ( ! state_.destroyed) {
            std::this_thread::yield();
        }
        state_.setting = false;
    }
};

template< typename T >
struct observed_allocator {
    typedef T   value_type;

    observed_state  *   state;

    explicit observed_allocator( observed_state & state_) :
        state( & state_) {
    }

    template< typename U >
    observed_allocator( observed_allocator< U > const& other) :
        state( other.state) {
    }

    T * allocate( std::size_t n) {
        return std::allocator< T >{}.allocate( n);
    }

    void deallocate( T * p, std::size_t n) {
        if ( state->setting) {
            // a failing test must not access released memory
            state->deallocated_while_setting = true;
            return;
        }
        ++state->deallocated;
        std::allocator< T >{}.deallocate( p, n);
    }
};

template< typename T, typename U >
bool operator==( observed_allocator< T > const& l, observed_allocator< U > const& r) {
    return l.state == r.state;
}

template< typename T, typename U >
bool operator!=( observed_allocator< T > const& l, observed_allocator< U > const& r) {
    return ! ( l == r);
}

// A promise on the stack of the waiting fiber: get() returns before set_value().
void test_promise_destroyed_by_waiting_fiber() {
    observed_state state;
    std::atomic< boost::fibers::promise< int > * > request{ nullptr };
    std::thread waiter([&state,&request](){
        boost::fibers::use_scheduling_algorithm< late_notify >( state);
        {
            boost::fibers::promise< int > p( std::allocator_arg, observed_allocator< int >( state) );
            boost::fibers::future< int > f = p.get_future();
            boost::fibers::fiber(
                boost::fibers::launch::post,
                [&request,&p](){ request = & p; }).detach();
            BOOST_CHECK_EQUAL( 7, f.get() );
        }
        state.destroyed = true;
    });
    std::thread setter([&request](){
        boost::fibers::promise< int > * p = nullptr;
        while ( nullptr == ( p = request) ) {
            std::this_thread::yield();
        }
        p->set_value( 7);
    });
    setter.join();
    waiter.join();
    BOOST_CHECK( ! state.deallocated_while_setting);
    BOOST_CHECK_EQUAL( 1, state.deallocated.load() );
}
#endif

void test_dummy() {}

boost::unit_test_framework::test_suite* init_unit_test_suite(int, char*[]) {
    boost::unit_test_framework::test_suite* test =
        BOOST_TEST_SUITE("Boost.Fiber: futures-mt test suite");

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add(BOOST_TEST_CASE(test_async));
    test->add(BOOST_TEST_CASE(test_promise_destroyed_by_waiting_fiber));
#else
    test->add(BOOST_TEST_CASE(test_dummy));
#endif

    return test;
}
