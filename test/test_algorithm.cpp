
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Replaces the scheduling algorithm of a thread that already executes fibers.

#include <string>
#include <thread>

#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

typedef boost::fibers::algo::algorithm::ptr_t   algorithm_ptr;

// executes fn in a new thread, that means the thread has no scheduler yet
template< typename Fn >
void run( Fn fn) {
    std::thread( fn).join();
}

bool initialize_thread( algorithm_ptr algo) {
    return boost::fibers::initialize_thread(
            algo,
            boost::fibers::make_stack_allocator_wrapper< boost::fibers::default_stack >() );
}

void test_same_algorithm() {
    std::string order;
    bool first = false, second = true;
    run([&](){
        algorithm_ptr algo{ new boost::fibers::algo::round_robin() };
        first = initialize_thread( algo);
        boost::fibers::fiber f1( boost::fibers::launch::post, [&order](){ order += '1'; });
        boost::fibers::fiber f2( boost::fibers::launch::post, [&order](){ order += '2'; });
        second = initialize_thread( algo);
        f1.join();
        f2.join();
    });
    BOOST_CHECK( first);
    BOOST_CHECK( ! second);
    BOOST_CHECK_EQUAL( "12", order);
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: scheduling algorithm test suite");

    test->add( BOOST_TEST_CASE( & test_same_algorithm) );

    return test;
}
