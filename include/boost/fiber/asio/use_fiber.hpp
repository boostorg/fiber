//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_ASIO_USE_FIBER_H
#define BOOST_FIBERS_ASIO_USE_FIBER_H

#include <exception>
#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

#include <boost/asio/async_result.hpp>
#include <boost/asio/disposition.hpp>
#include <boost/asio/error.hpp>
#include <boost/assert.hpp>
#include <boost/config.hpp>
#include <boost/core/launder.hpp>
#include <boost/system/system_error.hpp>

#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/one_shot_event.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace asio {

// Completion token: suspends the calling fiber until the asynchronous
// operation has completed and returns the result of the operation. An error
// is thrown, in the case of an error_code as system_error.
struct use_fiber_t {
    constexpr use_fiber_t() noexcept {
    }
};

BOOST_INLINE_CONSTEXPR use_fiber_t use_fiber{};

namespace detail {

// () -> void, (T) -> T, (T0, T1, ...) -> std::tuple< T0, T1, ... >
template< typename ... Ts >
struct result {
    typedef std::tuple< Ts ... >    type;

    static type get( std::tuple< Ts ... > & t) {
        return std::move( t);
    }
};

template< typename T >
struct result< T > {
    typedef T   type;

    static type get( std::tuple< T > & t) {
        return std::move( std::get< 0 >( t) );
    }
};

template<>
struct result<> {
    typedef void    type;

    static type get( std::tuple<> &) {
    }
};

// lives on the stack of the suspended fiber
//
// Asynchronous Method Invocation pattern: the result object of the invocation,
// see async_result<>::initiate()
template< typename ... Ts >
class operation_state {
private:
    typedef std::tuple< Ts ... >            tuple_type;

    boost::fibers::detail::one_shot_event   event_{};
    std::exception_ptr                      except_{};
    bool                                    has_value_{ false };
    alignas( tuple_type) unsigned char      storage_[sizeof( tuple_type)];

    // Launder the pointer to the object placement-constructed in storage.
    tuple_type * get_value_ptr_() noexcept {
        return boost::core::launder(
                reinterpret_cast< tuple_type * >( std::addressof( storage_) ) );
    }

public:
    typedef typename result< Ts ... >::type result_type;

    operation_state() = default;

    operation_state( operation_state const&) = delete;
    operation_state & operator=( operation_state const&) = delete;

    ~operation_state() {
        if ( has_value_) {
            get_value_ptr_()->~tuple_type();
        }
    }

    // *this must not be accessed after set_value()/set_exception()
    template< typename ... Args >
    void set_value( Args && ... args) noexcept {
        try {
            ::new ( static_cast< void * >( std::addressof( storage_) ) ) tuple_type( std::forward< Args >( args) ... );
            has_value_ = true;
        } catch (...) {
            except_ = std::current_exception();
        }
        event_.signal();
    }

    void set_exception( std::exception_ptr except) noexcept {
        except_ = std::move( except);
        event_.signal();
    }

    result_type get() {
        event_.wait();
        if ( except_) {
            std::rethrow_exception( except_);
        }
        return result< Ts ... >::get( * get_value_ptr_() );
    }
};

// signature without disposition
template< typename Enable, typename ... Ts >
struct completion {
    typedef operation_state< Ts ... >   state_type;

    template< typename ... Args >
    static void complete( state_type & state, Args && ... args) noexcept {
        state.set_value( std::forward< Args >( args) ... );
    }
};

// signature with leading disposition: error_code, exception_ptr, user-defined
template< typename D, typename ... Ts >
struct completion< typename std::enable_if< boost::asio::is_disposition< D >::value >::type, D, Ts ... > {
    typedef operation_state< Ts ... >   state_type;

    template< typename ... Args >
    static void complete( state_type & state, D d, Args && ... args) noexcept {
        if ( d != boost::asio::no_error) {
            state.set_exception( boost::asio::to_exception_ptr( std::move( d) ) );
        } else {
            state.set_value( std::forward< Args >( args) ... );
        }
    }
};

// Proactor pattern: the completion handler. The proactor, usually an
// io_context, invokes it after the asynchronous operation has completed.
template< typename ... Args >
class fiber_handler {
public:
    typedef completion< void, typename std::decay< Args >::type ... >   completion_type;
    typedef typename completion_type::state_type                        state_type;

private:
    // Asynchronous Completion Token pattern: the pointer is passed to the
    // operation and comes back unchanged with its completion. Thereby the
    // handler finds the waiting fiber without a lookup.
    // use_fiber is a completion token as defined by Asio, not this pattern.
    state_type  *   state_;

public:
    explicit fiber_handler( state_type & state) noexcept :
        state_{ & state } {
    }

    fiber_handler( fiber_handler && other) noexcept :
        state_{ other.state_ } {
        other.state_ = nullptr;
    }

    fiber_handler( fiber_handler const&) = delete;
    fiber_handler & operator=( fiber_handler const&) = delete;

    ~fiber_handler() {
        if ( nullptr != state_) {
            // destroyed without having been invoked
            state_->set_exception( std::make_exception_ptr(
                    boost::system::system_error( make_error_code( boost::asio::error::operation_aborted) ) ) );
        }
    }

    void operator()( Args ... args) noexcept {
        BOOST_ASSERT( nullptr != state_);
        state_type * state = state_;
        state_ = nullptr;
        completion_type::complete( * state, std::forward< Args >( args) ... );
    }
};

}}}}

namespace boost {
namespace asio {

template< typename R, typename ... Args >
class async_result< boost::fibers::asio::use_fiber_t, R( Args ... ) > {
private:
    typedef boost::fibers::asio::detail::fiber_handler< Args ... >  handler_type;
    typedef typename handler_type::state_type                       state_type;

public:
    typedef typename state_type::result_type                        return_type;

    // Proactor pattern: the initiator, it starts the asynchronous operation for
    // the calling fiber.
    // Asynchronous Method Invocation pattern: the function object initiation
    // starts the operation without waiting for its end, get() waits for the
    // result. Only the calling fiber is suspended, not the thread.
    template< typename Initiation, typename ... InitArgs >
    static return_type initiate( Initiation && initiation,
                                 boost::fibers::asio::use_fiber_t,
                                 InitArgs && ... init_args) {
        state_type state;
        std::forward< Initiation >( initiation)(
                handler_type{ state },
                std::forward< InitArgs >( init_args) ... );
        return state.get();
    }
};

}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_ASIO_USE_FIBER_H
