// Copyright (C) 2001-2003
// William E. Kempf
// Copyright (C) 2007 Anthony Williams
//
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <iostream>
#include <mutex>
#include <thread>

#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

boost::fibers::mutex check_mutex;
boost::fibers::mutex fss_mutex;
int fss_instances = 0;
int fss_total = 0;

struct fss_value_t {
    fss_value_t() {
        std::unique_lock<boost::fibers::mutex> lock(fss_mutex);
        ++fss_instances;
        ++fss_total;
        value = 0;
    }
    ~fss_value_t() {
        std::unique_lock<boost::fibers::mutex> lock(fss_mutex);
        --fss_instances;
    }
    int value;
};

boost::fibers::fiber_specific_ptr<fss_value_t> fss_value;

void fss_fiber() {
    fss_value.reset(new fss_value_t());
    for (int i=0; i<1000; ++i) {
        int& n = fss_value->value;
        if (n != i) {
            std::unique_lock<boost::fibers::mutex> lock(check_mutex);
            BOOST_CHECK_EQUAL(n, i);
        }
        ++n;
    }
}

void fss() {
    fss_instances = 0;
    fss_total = 0;

    boost::fibers::fiber f1( boost::fibers::launch::post, fss_fiber);
    boost::fibers::fiber f2( boost::fibers::launch::post, fss_fiber);
    boost::fibers::fiber f3( boost::fibers::launch::post, fss_fiber);
    boost::fibers::fiber f4( boost::fibers::launch::post, fss_fiber);
    boost::fibers::fiber f5( boost::fibers::launch::post, fss_fiber);
    f1.join();
    f2.join();
    f3.join();
    f4.join();
    f5.join();

    std::cout
        << "fss_instances = " << fss_instances
        << "; fss_total = " << fss_total
        << "\n";
    std::cout.flush();

    BOOST_CHECK_EQUAL(fss_instances, 0);
    BOOST_CHECK_EQUAL(fss_total, 5);
}

void test_fss() {
    boost::fibers::fiber( boost::fibers::launch::post, fss).join();
}

bool fss_cleanup_called=false;

struct Dummy {
};

void fss_custom_cleanup(Dummy* d) {
    delete d;
    fss_cleanup_called=true;
}

boost::fibers::fiber_specific_ptr<Dummy> fss_with_cleanup(fss_custom_cleanup);

void fss_fiber_with_custom_cleanup() {
    fss_with_cleanup.reset(new Dummy);
}

void fss_with_custom_cleanup() {
    boost::fibers::fiber f( boost::fibers::launch::post, fss_fiber_with_custom_cleanup);
    try {
        f.join();
    } catch(...) {
        f.join();
        throw;
    }

    BOOST_CHECK(fss_cleanup_called);
}

void test_fss_with_custom_cleanup() {
    boost::fibers::fiber( boost::fibers::launch::post, fss_with_custom_cleanup).join();
}

Dummy* fss_object=new Dummy;

void fss_fiber_with_custom_cleanup_and_release() {
    fss_with_cleanup.reset(fss_object);
    fss_with_cleanup.release();
}

void do_test_fss_does_no_cleanup_after_release() {
    fss_cleanup_called=false;
    boost::fibers::fiber f( boost::fibers::launch::post, fss_fiber_with_custom_cleanup_and_release);
    try {
        f.join();
    } catch(...) {
        f.join();
        throw;
    }

    BOOST_CHECK(!fss_cleanup_called);
    if(!fss_cleanup_called) {
        delete fss_object;
    }
}

struct dummy_class_tracks_deletions {
    static unsigned deletions;

    ~dummy_class_tracks_deletions() {
        ++deletions;
    }
};

unsigned dummy_class_tracks_deletions::deletions=0;

boost::fibers::fiber_specific_ptr<dummy_class_tracks_deletions> fss_with_null_cleanup(NULL);

void fss_fiber_with_null_cleanup(dummy_class_tracks_deletions* delete_tracker) {
    fss_with_null_cleanup.reset(delete_tracker);
}

void do_test_fss_does_no_cleanup_with_null_cleanup_function() {
    dummy_class_tracks_deletions* delete_tracker=new dummy_class_tracks_deletions;
    boost::fibers::fiber f( boost::fibers::launch::post, [&delete_tracker](){
        fss_fiber_with_null_cleanup( delete_tracker); });
    try {
        f.join();
    } catch(...) {
        f.join();
        throw;
    }

    BOOST_CHECK(!dummy_class_tracks_deletions::deletions);
    if(!dummy_class_tracks_deletions::deletions) {
        delete delete_tracker;
    }
}

void test_fss_does_no_cleanup_after_release() {
    boost::fibers::fiber( boost::fibers::launch::post, do_test_fss_does_no_cleanup_after_release).join();
}

void test_fss_does_no_cleanup_with_null_cleanup_function() {
    boost::fibers::fiber( boost::fibers::launch::post, do_test_fss_does_no_cleanup_with_null_cleanup_function).join();
}


void fiber_with_local_fss_ptr() {
    {
        boost::fibers::fiber_specific_ptr<Dummy> local_fss(fss_custom_cleanup);

        local_fss.reset(new Dummy);
    }
    BOOST_CHECK(fss_cleanup_called);
    fss_cleanup_called=false;
}

void fss_does_not_call_cleanup_after_ptr_destroyed() {
    boost::fibers::fiber( boost::fibers::launch::post, fiber_with_local_fss_ptr).join();
    BOOST_CHECK(!fss_cleanup_called);
}

void test_fss_does_not_call_cleanup_after_ptr_destroyed() {
    boost::fibers::fiber( boost::fibers::launch::post, fss_does_not_call_cleanup_after_ptr_destroyed).join();
}


void fss_cleanup_not_called_for_null_pointer() {
    boost::fibers::fiber_specific_ptr<Dummy> local_fss(fss_custom_cleanup);
    local_fss.reset(new Dummy);
    fss_cleanup_called=false;
    local_fss.reset(0);
    BOOST_CHECK(fss_cleanup_called);
    fss_cleanup_called=false;
    local_fss.reset(new Dummy);
    BOOST_CHECK(!fss_cleanup_called);
}

void test_fss_cleanup_not_called_for_null_pointer() {
    boost::fibers::fiber( boost::fibers::launch::post, fss_cleanup_not_called_for_null_pointer).join();
}


void fss_at_the_same_adress() {
  for(int i=0; i<2; i++) {
    fss_cleanup_called=false;
    {
      boost::fibers::fiber_specific_ptr<Dummy> local_fss(fss_custom_cleanup);
      BOOST_CHECK(!local_fss.get());
      local_fss.reset(new Dummy);
      BOOST_CHECK(!fss_cleanup_called);
    }
    BOOST_CHECK(fss_cleanup_called);
  }
}

void test_fss_at_the_same_adress() {
    boost::fibers::fiber( boost::fibers::launch::post, fss_at_the_same_adress).join();
}

int fss_cleanup_calls = 0;
int fss_cleanup_null_calls = 0;

void fss_count_cleanup(Dummy* d) {
    if (d) {
        ++fss_cleanup_calls;
        delete d;
    } else {
        ++fss_cleanup_null_calls;
    }
}

// the cleanup function is not called if the fiber did not set a value
void test_fss_cleanup_not_called_for_unset_pointer() {
    fss_cleanup_calls = 0;
    fss_cleanup_null_calls = 0;
    boost::fibers::fiber_specific_ptr<Dummy> fss(fss_count_cleanup);
    boost::fibers::fiber( boost::fibers::launch::post, [](){
        boost::fibers::fiber_specific_ptr<Dummy> local_fss(fss_count_cleanup);
        BOOST_CHECK(!local_fss.get());
    }).join();
    boost::fibers::fiber( boost::fibers::launch::post, [&fss](){
        BOOST_CHECK(!fss.release());
    }).join();
    boost::fibers::fiber( boost::fibers::launch::post, [&fss](){
        fss.reset(new Dummy);
        fss.reset(nullptr);
    }).join();
    BOOST_CHECK_EQUAL(1, fss_cleanup_calls);
    BOOST_CHECK_EQUAL(0, fss_cleanup_null_calls);
}

// the main fiber of a thread exits if the thread terminates
void test_fss_main_fiber() {
    fss_cleanup_calls = 0;
    boost::fibers::fiber_specific_ptr<Dummy> fss(fss_count_cleanup);
    std::thread([&fss](){ fss.reset(new Dummy); }).join();
    BOOST_CHECK_EQUAL(1, fss_cleanup_calls);
}

bool fss_suspending_cleanup_returned = false;

void fss_suspending_cleanup(Dummy* d) {
    boost::this_fiber::yield();
    delete d;
    fss_suspending_cleanup_returned = true;
}

// join() waits for the cleanup functions, they are allowed to suspend the fiber
void test_fss_cleanup_before_join_returns() {
    static boost::fibers::fiber_specific_ptr<Dummy> fss(fss_suspending_cleanup);
    boost::fibers::fiber f( boost::fibers::launch::post, [](){ fss.reset(new Dummy); });
    f.join();
    BOOST_CHECK(fss_suspending_cleanup_returned);
}

boost::fibers::fiber_specific_ptr<Dummy>* fss_other = nullptr;

void fss_cleanup_sets_other(Dummy* d) {
    ++fss_cleanup_calls;
    delete d;
    fss_other->reset(new Dummy);
}

// a cleanup function might use other instances of fiber_specific_ptr
void test_fss_cleanup_sets_other_pointer() {
    fss_cleanup_calls = 0;
    boost::fibers::fiber_specific_ptr<Dummy> first(fss_count_cleanup);
    boost::fibers::fiber_specific_ptr<Dummy> second(fss_cleanup_sets_other);
    boost::fibers::fiber_specific_ptr<Dummy> third(fss_count_cleanup);
    // two calls: both orders of the addresses are tested
    for (boost::fibers::fiber_specific_ptr<Dummy>* other : { &first, &third }) {
        fss_other = other;
        boost::fibers::fiber( boost::fibers::launch::post, [&second](){ second.reset(new Dummy); }).join();
    }
    BOOST_CHECK_EQUAL(4, fss_cleanup_calls);
}

boost::fibers::fiber_specific_ptr<Dummy>* fss_same = nullptr;

void fss_cleanup_releases_same(Dummy* d) {
    ++fss_cleanup_calls;
    BOOST_CHECK(d == fss_same->release());
    delete d;
}

void fss_cleanup_resets_same(Dummy* d) {
    ++fss_cleanup_calls;
    BOOST_CHECK(d == fss_same->get());
    fss_same->reset(nullptr);
    delete d;
}

void fss_cleanup_stores_other_object(Dummy* d) {
    if (1 == ++fss_cleanup_calls) {
        fss_same->reset(new Dummy);
    }
    delete d;
}

void check_fss_cleanup_modifies_same_pointer(void(*cleanup)(Dummy*), int additional_calls) {
    fss_cleanup_calls = 0;
    boost::fibers::fiber_specific_ptr<Dummy> fss(cleanup);
    fss_same = &fss;
    boost::fibers::fiber( boost::fibers::launch::post, [&fss,additional_calls](){
        fss.reset(new Dummy);
        Dummy* second = new Dummy;
        fss.reset(second);
        BOOST_CHECK_EQUAL(1 + additional_calls, fss_cleanup_calls);
        BOOST_CHECK(second == fss.get());
    }).join();
    BOOST_CHECK_EQUAL(2 + additional_calls, fss_cleanup_calls);
}

// a cleanup function might use the instance of fiber_specific_ptr it belongs to
void test_fss_cleanup_modifies_same_pointer() {
    check_fss_cleanup_modifies_same_pointer(fss_cleanup_releases_same, 0);
    check_fss_cleanup_modifies_same_pointer(fss_cleanup_resets_same, 0);
    check_fss_cleanup_modifies_same_pointer(fss_cleanup_stores_other_object, 1);
}

boost::unit_test::test_suite* init_unit_test_suite(int, char*[]) {
    boost::unit_test::test_suite* test =
        BOOST_TEST_SUITE("Boost.Fiber: fss test suite");

    test->add(BOOST_TEST_CASE(test_fss));
    test->add(BOOST_TEST_CASE(test_fss_with_custom_cleanup));
    test->add(BOOST_TEST_CASE(test_fss_does_no_cleanup_after_release));
    test->add(BOOST_TEST_CASE(test_fss_does_no_cleanup_with_null_cleanup_function));
    test->add(BOOST_TEST_CASE(test_fss_does_not_call_cleanup_after_ptr_destroyed));
    test->add(BOOST_TEST_CASE(test_fss_cleanup_not_called_for_null_pointer));
    test->add(BOOST_TEST_CASE(test_fss_at_the_same_adress));
    test->add(BOOST_TEST_CASE(test_fss_cleanup_not_called_for_unset_pointer));
    test->add(BOOST_TEST_CASE(test_fss_main_fiber));
    test->add(BOOST_TEST_CASE(test_fss_cleanup_before_join_returns));
    test->add(BOOST_TEST_CASE(test_fss_cleanup_sets_other_pointer));
    test->add(BOOST_TEST_CASE(test_fss_cleanup_modifies_same_pointer));

    return test;
}
