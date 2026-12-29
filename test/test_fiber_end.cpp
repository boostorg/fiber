
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Only the owning thread is allowed to resume a fiber (P0876), but any thread might
// release the last reference to a fiber. Therefore a fiber has to end on its own thread
// and must not be resumed in order to release its stack.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>

#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

// the stack contains the frames of the ended fiber, AddressSanitizer must not check them
#if defined(__GNUC__)
__attribute__((no_sanitize_address))
#endif
std::size_t hash( char const * first, char const * last) {
    std::size_t result = 0;
    for ( char const volatile * p = first; p != last; ++p) {
        result = 31 * result + static_cast< unsigned char >( * p);
    }
    return result;
}

struct stack_state {
    // unused part of the stack after the fiber has ended: the context is stored above
    char                    *   first{ nullptr };
    char                    *   last{ nullptr };
    std::size_t                 hash_at_end{ 0 };
    std::size_t                 hash_at_deallocation{ 0 };
    int                         allocated{ 0 };
    std::atomic< int >          deallocated{ 0 };
};

class observed_stack {
private:
    boost::fibers::default_stack    salloc_{};
    stack_state                 *   state_;

public:
    explicit observed_stack( stack_state & state) :
        state_( & state) {
    }

    boost::context::stack_context allocate() {
        boost::context::stack_context sctx = salloc_.allocate();
        state_->first = static_cast< char * >( sctx.sp) - sctx.size;
        state_->last = state_->first;
        std::memset( state_->first, 0, sctx.size);
        ++state_->allocated;
        return sctx;
    }

    void deallocate( boost::context::stack_context & sctx) {
        state_->hash_at_deallocation = hash( state_->first, state_->last);
        salloc_.deallocate( sctx);
        ++state_->deallocated;
    }
};

// the returned object refers to a fiber that has ended on the calling thread
boost::fibers::fiber ended_fiber( stack_state & state) {
    bool ended = false;
    boost::fibers::fiber f(
        boost::fibers::launch::post,
        std::allocator_arg, observed_stack( state),
        [&state,&ended](){
            state.last = reinterpret_cast< char * >( boost::fibers::context::active() );
            ended = true;
        });
    while ( ! ended) {
        boost::this_fiber::yield();
    }
    // the scheduler has released its reference to the fiber when this fiber is woken
    boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
    state.hash_at_end = hash( state.first, state.last);
    return f;
}

void check_released( stack_state const& state) {
    BOOST_CHECK_EQUAL( 1, state.allocated);
    BOOST_CHECK_EQUAL( 1, state.deallocated.load() );
    // the ended fiber was not resumed
    BOOST_CHECK_EQUAL( state.hash_at_end, state.hash_at_deallocation);
}

void test_join() {
    stack_state state;
    boost::fibers::fiber f = ended_fiber( state);
    BOOST_CHECK_EQUAL( 0, state.deallocated.load() );
    f.join();
    check_released( state);
}

void test_detach() {
    stack_state state;
    boost::fibers::fiber f = ended_fiber( state);
    BOOST_CHECK_EQUAL( 0, state.deallocated.load() );
    f.detach();
    check_released( state);
}

struct throw_on_copy {
    throw_on_copy() = default;

    throw_on_copy( throw_on_copy const&) {
        throw std::runtime_error("copy");
    }

    void operator()() {
    }
};

void test_function_throws_on_copy() {
    stack_state state;
    throw_on_copy fn;
    BOOST_CHECK_THROW(
        boost::fibers::fiber(
            boost::fibers::launch::post,
            std::allocator_arg, observed_stack( state),
            fn),
        std::runtime_error);
    BOOST_CHECK_EQUAL( 1, state.allocated);
    BOOST_CHECK_EQUAL( 1, state.deallocated.load() );
}

// can only be copied, like a lambda expression that has captured a const variable
struct copied {
    std::shared_ptr< int >  resource;

    explicit copied( std::shared_ptr< int > const& resource_) :
        resource( resource_) {
    }

    copied( copied const&) = default;

    void operator()( copied const&) {
    }
};

// the function and its arguments must not live until the fiber is joined
void test_function_is_destroyed_by_fiber() {
    std::shared_ptr< int > resource = std::make_shared< int >( 0);
    boost::fibers::fiber f( boost::fibers::launch::dispatch, copied( resource), copied( resource) );
    // the fiber has ended
    BOOST_CHECK_EQUAL( 1, resource.use_count() );
    f.join();
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
void test_join_by_other_thread() {
    stack_state state;
    boost::fibers::fiber f = ended_fiber( state);
    std::thread([&f](){ f.join(); }).join();
    check_released( state);
}

void test_detach_by_other_thread() {
    stack_state state;
    boost::fibers::fiber f = ended_fiber( state);
    std::thread([&f](){ f.detach(); }).join();
    check_released( state);
}

void test_join_after_end_of_thread() {
    stack_state state;
    boost::fibers::fiber f;
    std::thread([&f,&state](){ f = ended_fiber( state); }).join();
    BOOST_CHECK_EQUAL( 0, state.deallocated.load() );
    f.join();
    check_released( state);
}

void test_join_running_fiber() {
    for ( int i = 0; i < 1000; ++i) {
        stack_state state;
        std::atomic< bool > returned{ false };
        bool ended = false;
        bool ended_before_return = false;
        boost::fibers::fiber f(
            boost::fibers::launch::post,
            std::allocator_arg, observed_stack( state),
            [&ended](){
                boost::this_fiber::yield();
                ended = true;
            });
        std::thread t([&f,&returned,&ended,&ended_before_return](){
            f.join();
            ended_before_return = ended;
            returned = true;
        });
        // the other thread or the scheduler of this thread releases the last reference
        while ( ! returned || 0 == state.deallocated) {
            boost::this_fiber::yield();
        }
        t.join();
        BOOST_REQUIRE( ended_before_return);
        BOOST_REQUIRE_EQUAL( 1, state.deallocated.load() );
    }
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: end of fiber test suite");

    test->add( BOOST_TEST_CASE( & test_join) );
    test->add( BOOST_TEST_CASE( & test_detach) );
    test->add( BOOST_TEST_CASE( & test_function_throws_on_copy) );
    test->add( BOOST_TEST_CASE( & test_function_is_destroyed_by_fiber) );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_join_by_other_thread) );
    test->add( BOOST_TEST_CASE( & test_detach_by_other_thread) );
    test->add( BOOST_TEST_CASE( & test_join_after_end_of_thread) );
    test->add( BOOST_TEST_CASE( & test_join_running_fiber) );
#endif

    return test;
}
