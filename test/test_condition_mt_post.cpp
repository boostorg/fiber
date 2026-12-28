
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// This test is based on the tests of Boost.Thread 

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <boost/chrono.hpp>
#include <boost/cstdint.hpp>
#include <boost/function.hpp>
#include <boost/ref.hpp>
#include <boost/test/unit_test.hpp>
#include <boost/thread.hpp>
#include <boost/utility.hpp>

#include <boost/fiber/all.hpp>

typedef boost::chrono::milliseconds ms;

std::atomic< int > value1;

void wait_fn( boost::barrier & b,
              boost::fibers::mutex & mtx,
              boost::fibers::condition_variable & cond,
              bool & flag) {
    b.wait();
	std::unique_lock< boost::fibers::mutex > lk( mtx);
	cond.wait( lk, [&flag](){ return flag; });
	++value1;
}

void notify_one_fn( boost::barrier & b,
                    boost::fibers::mutex & mtx,
                    boost::fibers::condition_variable & cond,
                    bool & flag) {
    b.wait();
	std::unique_lock< boost::fibers::mutex > lk( mtx);
    flag = true;
    lk.unlock();
	cond.notify_one();
}

void notify_all_fn( boost::barrier & b,
                    boost::fibers::mutex & mtx,
                    boost::fibers::condition_variable & cond,
                    bool & flag) {
    b.wait();
	std::unique_lock< boost::fibers::mutex > lk( mtx);
    flag = true;
    lk.unlock();
	cond.notify_all();
}

void fn1( boost::barrier & b,
          boost::fibers::mutex & mtx,
          boost::fibers::condition_variable & cond,
          bool & flag) {
    boost::fibers::fiber(
                boost::fibers::launch::post,
                wait_fn,
                std::ref( b),
                std::ref( mtx),
                std::ref( cond),
                std::ref( flag) ).join();
}

void fn2( boost::barrier & b,
          boost::fibers::mutex & mtx,
          boost::fibers::condition_variable & cond,
          bool & flag) {
	boost::fibers::fiber(
                boost::fibers::launch::post,
                notify_one_fn,
                std::ref( b),
                std::ref( mtx),
                std::ref( cond),
                std::ref( flag) ).join();
}

void fn3( boost::barrier & b,
          boost::fibers::mutex & mtx,
          boost::fibers::condition_variable & cond,
          bool & flag) {
	boost::fibers::fiber(
                boost::fibers::launch::post,
                notify_all_fn,
                std::ref( b),
                std::ref( mtx),
                std::ref( cond),
                std::ref( flag) ).join();
}

void test_one_waiter_notify_one() {
    for ( int i = 0; i < 10; ++i) {
        boost::barrier b( 2);

        bool flag = false;
        value1 = 0;
        boost::fibers::mutex mtx;
        boost::fibers::condition_variable cond;

        BOOST_CHECK( 0 == value1);

        boost::thread t1(std::bind( fn1, std::ref( b), std::ref( mtx), std::ref( cond), std::ref( flag) ) );
        boost::thread t2(std::bind( fn2, std::ref( b), std::ref( mtx), std::ref( cond), std::ref( flag) ) );

        t1.join();
        t2.join();

        BOOST_CHECK( 1 == value1);
    }
}

void test_two_waiter_notify_all() {
    for ( int i = 0; i < 10; ++i) {
        boost::barrier b( 3);

        bool flag = false;
        value1 = 0;
        boost::fibers::mutex mtx;
        boost::fibers::condition_variable cond;

        BOOST_CHECK( 0 == value1);

        boost::thread t1(std::bind( fn1, std::ref( b), std::ref( mtx), std::ref( cond), std::ref( flag) ) );
        boost::thread t2(std::bind( fn1, std::ref( b), std::ref( mtx), std::ref( cond), std::ref( flag) ) );
        boost::thread t3(std::bind( fn3, std::ref( b), std::ref( mtx), std::ref( cond), std::ref( flag) ) );

        t1.join();
        t2.join();
        t3.join();

        BOOST_CHECK( 2 == value1);
    }
}

// Reader/writer lock that is composed of a mutex and a condition variable. unlock() and
// unlock_shared() suspend the fiber if a fiber of another thread owns the mutex.
class shared_mutex {
private:
    boost::fibers::mutex                mtx_{};
    boost::fibers::condition_variable   cond_{};
    int                                 readers_{ 0 };
    bool                                writer_{ false };

public:
    void lock() {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        cond_.wait( lk, [this](){ return ! writer_ && 0 == readers_; });
        writer_ = true;
    }

    void unlock() {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        writer_ = false;
        cond_.notify_all();
    }

    void lock_shared() {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        cond_.wait( lk, [this](){ return ! writer_; });
        ++readers_;
    }

    void unlock_shared() {
        std::unique_lock< boost::fibers::mutex > lk( mtx_);
        if ( 0 == --readers_) {
            cond_.notify_all();
        }
    }
};

struct reader {
    shared_mutex    &   mtx;

    void lock() {
        mtx.lock_shared();
    }

    void unlock() {
        mtx.unlock_shared();
    }
};

const int last_value = 1000;

// four fibers wait for new values, one fiber publishes them
void shared_mutex_fn( shared_mutex & mtx, boost::fibers::condition_variable_any & cond, int & value) {
    std::vector< boost::fibers::fiber > fibers;
    for ( int i = 0; i < 4; ++i) {
        fibers.emplace_back( boost::fibers::launch::post, [&mtx,&cond,&value](){
            reader r{ mtx };
            std::unique_lock< reader > lk( r);
            int seen = 0;
            while ( last_value > seen) {
                cond.wait( lk, [&value,&seen](){ return value > seen; });
                seen = value;
            }
            ++value1;
        });
    }
    fibers.emplace_back( boost::fibers::launch::post, [&mtx,&cond,&value](){
        bool finished = false;
        while ( ! finished) {
            {
                std::unique_lock< shared_mutex > lk( mtx);
                if ( last_value > value) {
                    ++value;
                }
                finished = last_value == value;
            }
            cond.notify_all();
            boost::this_fiber::yield();
        }
    });
    for ( boost::fibers::fiber & f : fibers) {
        f.join();
    }
}

void test_condition_variable_any_shared_mutex() {
    value1 = 0;
    int value = 0;
    shared_mutex mtx;
    boost::fibers::condition_variable_any cond;

    boost::thread t1(std::bind( shared_mutex_fn, std::ref( mtx), std::ref( cond), std::ref( value) ) );
    boost::thread t2(std::bind( shared_mutex_fn, std::ref( mtx), std::ref( cond), std::ref( value) ) );

    t1.join();
    t2.join();

    BOOST_CHECK( 8 == value1);
}

void test_dummy() {
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* [])
{
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: multithreaded condition_variable test suite");

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    test->add( BOOST_TEST_CASE( & test_one_waiter_notify_one) );
    test->add( BOOST_TEST_CASE( & test_two_waiter_notify_all) );
    test->add( BOOST_TEST_CASE( & test_condition_variable_any_shared_mutex) );
#else
    test->add( BOOST_TEST_CASE( & test_dummy) );
#endif

	return test;
}
