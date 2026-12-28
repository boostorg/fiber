
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Boost.Fiber uses only one of its spinlocks, which is selected by macros. This test covers
// all of them independent of the macros.

#include <cstddef>
#include <mutex>
#include <thread>
#include <vector>

#include <boost/test/unit_test.hpp>

#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/spinlock_ttas.hpp>
#include <boost/fiber/detail/spinlock_ttas_adaptive.hpp>
// WaitOnAddress() of Windows requires Synchronization.lib, which the tests are not linked to
#if defined(BOOST_FIBERS_HAS_FUTEX) && ! BOOST_OS_WINDOWS
# define TEST_FUTEX_SPINLOCKS
# include <boost/fiber/detail/spinlock_ttas_adaptive_futex.hpp>
# include <boost/fiber/detail/spinlock_ttas_futex.hpp>
#endif
#if defined(BOOST_USE_TSX)
# include <boost/fiber/detail/spinlock_rtm.hpp>
#endif

using namespace boost::fibers::detail;

template< typename Spinlock >
void test_try_lock() {
    Spinlock splk;
    BOOST_REQUIRE( splk.try_lock() );
    splk.unlock();
    splk.lock();
    bool locked = true;
    std::thread([&splk,&locked](){
        locked = splk.try_lock();
        if ( locked) {
            splk.unlock();
        }
    }).join();
    BOOST_CHECK( ! locked);
    splk.unlock();
    BOOST_CHECK( splk.try_lock() );
    splk.unlock();
}

// each thread has to see the modifications of the other threads
template< typename Spinlock >
void test_threads() {
    static const std::size_t count = 50000;

    Spinlock splk;
    std::size_t locked = 0;
    std::size_t try_locked = 0;
    std::vector< std::thread > threads;
    for ( int t = 0; t < 4; ++t) {
        threads.emplace_back([&splk,&locked,&try_locked](){
            for ( std::size_t i = 0; i < count; ++i) {
                {
                    std::unique_lock< Spinlock > lk( splk);
                    ++locked;
                }
                std::unique_lock< Spinlock > lk( splk, std::defer_lock);
                while ( ! lk.try_lock() ) {
                    std::this_thread::yield();
                }
                ++try_locked;
            }
        });
    }
    for ( std::thread & t : threads) {
        t.join();
    }
    BOOST_CHECK_EQUAL( 4 * count, locked);
    BOOST_CHECK_EQUAL( 4 * count, try_locked);
}

#if defined(BOOST_USE_TSX)
// a system call aborts each transaction: try_lock() needs a fallback
template< typename Spinlock >
void test_system_call() {
    Spinlock splk;
    bool locked = false;
    for ( int i = 0; i < 100 && ! locked; ++i) {
        std::unique_lock< Spinlock > lk( splk, std::try_to_lock);
        if ( lk) {
            std::this_thread::yield();
            locked = true;
        }
    }
    BOOST_CHECK( locked);
}
#endif

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: spinlock test suite");

    test->add( BOOST_TEST_CASE( & test_try_lock< spinlock_ttas >) );
    test->add( BOOST_TEST_CASE( & test_try_lock< spinlock_ttas_adaptive >) );
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_ttas >) );
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_ttas_adaptive >) );
#if defined(TEST_FUTEX_SPINLOCKS)
    test->add( BOOST_TEST_CASE( & test_try_lock< spinlock_ttas_futex >) );
    test->add( BOOST_TEST_CASE( & test_try_lock< spinlock_ttas_adaptive_futex >) );
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_ttas_futex >) );
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_ttas_adaptive_futex >) );
#endif
#if defined(BOOST_USE_TSX)
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_rtm< spinlock_ttas > >) );
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_rtm< spinlock_ttas_adaptive > >) );
    test->add( BOOST_TEST_CASE( & test_system_call< spinlock_rtm< spinlock_ttas > >) );
    test->add( BOOST_TEST_CASE( & test_system_call< spinlock_rtm< spinlock_ttas_adaptive > >) );
# if defined(TEST_FUTEX_SPINLOCKS)
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_rtm< spinlock_ttas_futex > >) );
    test->add( BOOST_TEST_CASE( & test_threads< spinlock_rtm< spinlock_ttas_adaptive_futex > >) );
    test->add( BOOST_TEST_CASE( & test_system_call< spinlock_rtm< spinlock_ttas_futex > >) );
    test->add( BOOST_TEST_CASE( & test_system_call< spinlock_rtm< spinlock_ttas_adaptive_futex > >) );
# endif
#endif

    return test;
}
