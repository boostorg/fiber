
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)
//
// Scheduling algorithms with properties, and the replacement of the algorithm of a thread
// that already executes fibers.

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <typeinfo>
#include <utility>
#include <vector>

#include <boost/config.hpp>
#include <boost/test/unit_test.hpp>

#include <boost/fiber/all.hpp>

typedef boost::fibers::algo::algorithm::ptr_t   algorithm_ptr;

// executes fn in a new thread, that means the thread has no scheduler yet
template< typename Fn >
void run( Fn fn) {
    std::thread( fn).join();
}

class priority_props : public boost::fibers::fiber_properties {
private:
    int     priority_{ 0 };

public:
    explicit priority_props( boost::fibers::context * ctx) :
        fiber_properties( ctx) {
    }

    int get_priority() const {
        return priority_;
    }

    void set_priority( int priority) {
        priority_ = priority;
        notify();
    }
};

class name_props : public boost::fibers::fiber_properties {
public:
    std::string     name{ "name" };

    explicit name_props( boost::fibers::context * ctx) :
        fiber_properties( ctx) {
    }
};

// The ready fibers are stored in an own container, a fiber with a higher priority is
// resumed first.
template< typename Props >
class scheduler_with_properties : public boost::fibers::algo::algorithm_with_properties< Props > {
private:
    typedef std::vector< boost::fibers::context * > queue_type;

    boost::fibers::algo::round_robin    rr_{};
    queue_type                          queue_{};

    int priority_( boost::fibers::context *, name_props const&) {
        return 0;
    }

    int priority_( boost::fibers::context * ctx, priority_props const& props) {
        // the dispatcher-context waits for the other fibers
        return ctx->is_context( boost::fibers::type::dispatcher_context)
            ? -1
            : props.get_priority();
    }

public:
    using boost::fibers::algo::algorithm_with_properties< Props >::awakened;

    void awakened( boost::fibers::context * ctx, Props & props) noexcept override {
        const int priority = priority_( ctx, props);
        queue_.insert(
            std::find_if( queue_.begin(), queue_.end(),
                          [this,priority]( boost::fibers::context * other){
                            return priority_( other, this->properties( other) ) < priority;
                          }),
            ctx);
    }

    boost::fibers::context * pick_next() noexcept override {
        if ( queue_.empty() ) {
            return nullptr;
        }
        boost::fibers::context * ctx = queue_.front();
        queue_.erase( queue_.begin() );
        return ctx;
    }

    bool has_ready_fibers() const noexcept override {
        return ! queue_.empty();
    }

    void suspend_until( std::chrono::steady_clock::time_point const& time_point) noexcept override {
        rr_.suspend_until( time_point);
    }

    void notify() noexcept override {
        rr_.notify();
    }

    void property_change( boost::fibers::context * ctx, Props & props) noexcept override {
        typename queue_type::iterator i = std::find( queue_.begin(), queue_.end(), ctx);
        if ( queue_.end() != i) {
            queue_.erase( i);
            awakened( ctx, props);
        }
    }
};

typedef scheduler_with_properties< priority_props > priority_scheduler;
typedef scheduler_with_properties< name_props >     name_scheduler;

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

// property_change() is called for each ready fiber, the container does not matter
void test_property_change() {
    std::string order;
    run([&order](){
        boost::fibers::use_scheduling_algorithm< priority_scheduler >();
        boost::fibers::fiber f1( boost::fibers::launch::post, [&order](){ order += '1'; });
        boost::fibers::fiber f2( boost::fibers::launch::post, [&order](){ order += '2'; });
        boost::fibers::fiber f3( boost::fibers::launch::post, [&order](){ order += '3'; });
        f3.properties< priority_props >().set_priority( 1);
        f1.join();
        f2.join();
        f3.join();
    });
    BOOST_CHECK_EQUAL( "312", order);
}

// a fiber has properties as soon as it was launched, also if it was never ready
void test_properties_launch_dispatch() {
    int priority = 0;
    run([&priority](){
        boost::fibers::use_scheduling_algorithm< priority_scheduler >();
        boost::fibers::barrier b{ 2 };
        boost::fibers::fiber f( boost::fibers::launch::dispatch, [&b,&priority](){
            b.wait();
            priority = boost::this_fiber::properties< priority_props >().get_priority();
        });
        f.properties< priority_props >().set_priority( 7);
        b.wait();
        f.join();
    });
    BOOST_CHECK_EQUAL( 7, priority);
}

// the properties were created by the application
void test_own_properties() {
    int priority[3] = { 0, 0, 0 };
    run([&priority](){
        boost::fibers::use_scheduling_algorithm< priority_scheduler >();
        priority_props * props = new priority_props( nullptr);
        props->set_priority( 5);
        boost::fibers::fiber f(
            boost::fibers::launch::dispatch,
            props,
            [&priority](){
                priority_props & props = boost::this_fiber::properties< priority_props >();
                priority[0] = props.get_priority();
                props.set_priority( 6);
            });
        priority[1] = f.properties< priority_props >().get_priority();
        f.join();
    });
    // the default algorithm does not use properties
    run([&priority](){
        priority_props * props = new priority_props( nullptr);
        props->set_priority( 5);
        boost::fibers::fiber f( boost::fibers::launch::post, props, [](){});
        f.properties< priority_props >().set_priority( 7);
        priority[2] = f.properties< priority_props >().get_priority();
        f.join();
    });
    BOOST_CHECK_EQUAL( 5, priority[0]);
    BOOST_CHECK_EQUAL( 6, priority[1]);
    BOOST_CHECK_EQUAL( 7, priority[2]);
}

struct counted_props : public boost::fibers::fiber_properties {
    static int  instances;

    counted_props() :
        fiber_properties( nullptr) {
        ++instances;
    }

    ~counted_props() {
        --instances;
    }
};

int counted_props::instances = 0;

void test_properties_constructors() {
    int sum = 0, instances = 0;
    run([&sum,&instances](){
        boost::fibers::fixedsize_stack salloc;
        auto fn = [&sum]( int i){
            boost::this_fiber::properties< counted_props >();
            sum += i;
        };
        boost::fibers::fiber f1( new counted_props(), fn, 1);
        boost::fibers::fiber f2( boost::fibers::launch::dispatch, new counted_props(), fn, 2);
        boost::fibers::fiber f3( new counted_props(), std::allocator_arg, salloc, fn, 4);
        boost::fibers::fiber f4( boost::fibers::launch::post, new counted_props(), std::allocator_arg, salloc, fn, 8);
        // a pointer to the base class and a variable
        boost::fibers::fiber_properties * props = new counted_props();
        boost::fibers::fiber f5( props, fn, 16);
        instances = counted_props::instances;
        f1.join();
        f2.join();
        f3.join();
        f4.join();
        f5.join();
    });
    BOOST_CHECK_EQUAL( 31, sum);
    BOOST_CHECK_EQUAL( 5, instances);
    BOOST_CHECK_EQUAL( 0, counted_props::instances);
}

struct failing_allocator {
    boost::context::stack_context allocate() {
        throw std::bad_alloc();
    }

    void deallocate( boost::context::stack_context &) noexcept {
    }
};

struct failing_copy {
    failing_copy() = default;

    failing_copy( failing_copy const&) {
        throw std::runtime_error("copy");
    }

    void operator()() {
    }
};

// the fiber can not be created
void test_properties_are_destroyed() {
    BOOST_CHECK_THROW(
        boost::fibers::fiber( new counted_props(), std::allocator_arg, failing_allocator{}, [](){}),
        std::bad_alloc);
    BOOST_CHECK_EQUAL( 0, counted_props::instances);
    const failing_copy fn{};
    BOOST_CHECK_THROW( boost::fibers::fiber( new counted_props(), fn), std::runtime_error);
    BOOST_CHECK_EQUAL( 0, counted_props::instances);
}

// The algorithm is replaced while fibers wait and other fibers are ready.
void test_replaced_algorithm() {
    std::string order;
    run([&order](){
        boost::fibers::use_scheduling_algorithm< priority_scheduler >();
        boost::fibers::barrier b{ 4 };
        boost::fibers::fiber f1( boost::fibers::launch::post, [&](){ b.wait(); order += '1'; });
        // f1 waits
        boost::this_fiber::yield();
        // f2 and f3 are ready
        boost::fibers::fiber f2( boost::fibers::launch::post, [&](){ b.wait(); order += '2'; });
        boost::fibers::fiber f3( boost::fibers::launch::post, [&](){ b.wait(); order += '3'; });
        // The new algorithm does not use properties, but they are still available. They must
        // not access the replaced algorithm.
        boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
        f1.properties< priority_props >().set_priority( 0);
        f2.properties< priority_props >().set_priority( 0);
        f3.properties< priority_props >().set_priority( 1);
        // the same class of properties, the values are kept
        boost::fibers::use_scheduling_algorithm< priority_scheduler >();
        // f2 and f3 wait
        boost::this_fiber::yield();
        // the main fiber is the last one, it returns immediately
        b.wait();
        f2.properties< priority_props >().set_priority( 2);
        f1.join();
        f2.join();
        f3.join();
    });
    BOOST_CHECK_EQUAL( "231", order);
}

// The new algorithm uses another class of properties.
void test_replaced_properties() {
    std::string name;
    bool bad_cast = false;
    run([&name,&bad_cast](){
        boost::fibers::use_scheduling_algorithm< priority_scheduler >();
        boost::fibers::barrier b{ 2 };
        boost::fibers::fiber f1( boost::fibers::launch::dispatch, [&b](){ b.wait(); });
        boost::fibers::fiber f2( boost::fibers::launch::post, [](){});
        boost::fibers::use_scheduling_algorithm< name_scheduler >();
        name += f1.properties< name_props >().name.front();
        name += f2.properties< name_props >().name.front();
        name += boost::this_fiber::properties< name_props >().name.front();
        try {
            f1.properties< priority_props >();
        } catch ( std::bad_cast const&) {
            bad_cast = true;
        }
        b.wait();
        f1.join();
        f2.join();
    });
    BOOST_CHECK_EQUAL( "nnn", name);
    BOOST_CHECK( bad_cast);
}

// Drives an event-loop: the dispatcher-context executes a completion handler, either while it
// looks for the next fiber or while it waits.
class event_loop : public boost::fibers::algo::round_robin {
public:
    typedef std::function< void() >     handler_type;

private:
    handler_type    pick_handler_;
    handler_type    suspend_handler_;
    bool        &   destroyed_;

    // the algorithm must not be destroyed while the handler is executed
    void run_( handler_type & handler) {
        bool & destroyed = destroyed_;
        handler_type fn;
        fn.swap( handler);
        fn();
        BOOST_REQUIRE( ! destroyed);
    }

public:
    event_loop( handler_type pick_handler, handler_type suspend_handler, bool & destroyed) :
        pick_handler_( pick_handler),
        suspend_handler_( suspend_handler),
        destroyed_( destroyed) {
    }

    // not inlined: gcc emits false array-bounds warnings if algo::round_robin
    // is used by the same translation unit
    BOOST_NOINLINE ~event_loop() {
        destroyed_ = true;
    }

    boost::fibers::context * pick_next() noexcept override {
        if ( pick_handler_ && boost::fibers::context::active()->is_context(
                    boost::fibers::type::dispatcher_context) ) {
            run_( pick_handler_);
        }
        return boost::fibers::algo::round_robin::pick_next();
    }

    void suspend_until( std::chrono::steady_clock::time_point const& time_point) noexcept override {
        if ( suspend_handler_) {
            run_( suspend_handler_);
        } else {
            boost::fibers::algo::round_robin::suspend_until( time_point);
        }
    }
};

// a completion handler replaces the algorithm that executes it
void check_replaced_by_handler( event_loop::handler_type pick_handler,
                                event_loop::handler_type suspend_handler) {
    bool destroyed = false;
    bool destroyed_in_time = false;
    int resumed = 0;
    run([&](){
        boost::fibers::use_scheduling_algorithm< event_loop >( pick_handler, suspend_handler, destroyed);
        // the main fiber and two other fibers have to be resumed by the new algorithm
        std::vector< boost::fibers::fiber > fibers;
        for ( int i = 0; i < 2; ++i) {
            fibers.emplace_back( boost::fibers::launch::post, [&resumed](){
                for ( int j = 0; j < 3; ++j) {
                    boost::this_fiber::yield();
                    boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
                }
                ++resumed;
            });
        }
        for ( boost::fibers::fiber & f : fibers) {
            f.join();
        }
        destroyed_in_time = destroyed;
    });
    BOOST_CHECK( destroyed_in_time);
    BOOST_CHECK_EQUAL( 2, resumed);
}

void replace_algorithm() {
    boost::fibers::use_scheduling_algorithm< boost::fibers::algo::round_robin >();
}

// the dispatcher-context is suspended until the fiber waits or terminates
void replace_algorithm_dispatch() {
    boost::fibers::fiber( boost::fibers::launch::dispatch, [](){
        replace_algorithm();
        boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
    }).detach();
}

// The algorithm of the handler is not installed before the dispatcher-context is resumed. If a fiber
// replaces the algorithm in the meantime, then its algorithm is the later one.
void test_replaced_after_handler() {
    typedef event_loop::handler_type    handler_type;

    bool handled = false;
    bool destroyed = false;
    bool earlier_destroyed = false;
    bool later_destroyed = false;
    bool in_use = false;
    run([&](){
        boost::fibers::use_scheduling_algorithm< event_loop >(
            [&handled,&earlier_destroyed](){
                boost::fibers::use_scheduling_algorithm< event_loop >(
                    handler_type(), handler_type(), earlier_destroyed);
                handled = true;
            },
            handler_type(), destroyed);
        boost::fibers::fiber f( boost::fibers::launch::post, [&](){
            BOOST_CHECK( handled);
            boost::fibers::use_scheduling_algorithm< event_loop >(
                handler_type(), handler_type(), later_destroyed);
            // resumes the dispatcher-context
            boost::this_fiber::sleep_for( std::chrono::milliseconds( 1) );
            in_use = ! later_destroyed;
        });
        boost::this_fiber::yield();
        f.join();
    });
    BOOST_CHECK( destroyed);
    BOOST_CHECK( earlier_destroyed);
    BOOST_CHECK( in_use);
}

void test_replaced_by_handler() {
    check_replaced_by_handler( event_loop::handler_type(), replace_algorithm);
    check_replaced_by_handler( replace_algorithm, event_loop::handler_type() );
    check_replaced_by_handler( event_loop::handler_type(), replace_algorithm_dispatch);
    check_replaced_by_handler( replace_algorithm_dispatch, event_loop::handler_type() );
}

boost::unit_test::test_suite * init_unit_test_suite( int, char* []) {
    boost::unit_test::test_suite * test =
        BOOST_TEST_SUITE("Boost.Fiber: scheduling algorithm test suite");

    test->add( BOOST_TEST_CASE( & test_same_algorithm) );
    test->add( BOOST_TEST_CASE( & test_property_change) );
    test->add( BOOST_TEST_CASE( & test_properties_launch_dispatch) );
    test->add( BOOST_TEST_CASE( & test_own_properties) );
    test->add( BOOST_TEST_CASE( & test_properties_constructors) );
    test->add( BOOST_TEST_CASE( & test_properties_are_destroyed) );
    test->add( BOOST_TEST_CASE( & test_replaced_algorithm) );
    test->add( BOOST_TEST_CASE( & test_replaced_properties) );
    test->add( BOOST_TEST_CASE( & test_replaced_after_handler) );
    test->add( BOOST_TEST_CASE( & test_replaced_by_handler) );

    return test;
}
