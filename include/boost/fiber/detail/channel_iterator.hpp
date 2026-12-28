
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_DETAIL_CHANNEL_ITERATOR_H
#define BOOST_FIBERS_DETAIL_CHANNEL_ITERATOR_H

#include <cstddef>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

#include <boost/assert.hpp>
#include <boost/config.hpp>
#include <boost/core/launder.hpp>

#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/exceptions.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {
namespace detail {

// Input iterator of the channels: takes the values out of the channel and owns the
// current one.
template< typename Channel >
class channel_iterator {
public:
    using iterator_category = std::input_iterator_tag;
    using value_type = typename Channel::value_type;
    using difference_type = std::ptrdiff_t;
    using pointer = value_type *;
    using reference = value_type &;

    using pointer_t = pointer;
    using reference_t = reference;

private:
    // storage_ contains a value if chan_ is not nullptr, an end-iterator has no channel
    Channel                         *   chan_{ nullptr };
    alignas( value_type) unsigned char  storage_[sizeof( value_type)];

    // Launder the pointer to the object placement-constructed in storage.
    value_type * get_value_ptr_() const noexcept {
        return boost::core::launder(
            reinterpret_cast< value_type * >( const_cast< unsigned char * >( storage_) ) );
    }

    template< typename U >
    void construct_( Channel * chan, U && value) {
        ::new ( static_cast< void * >( storage_) ) value_type( std::forward< U >( value) );
        chan_ = chan;
    }

    void destroy_() noexcept {
        if ( nullptr != chan_) {
            chan_ = nullptr;
            get_value_ptr_()->~value_type();
        }
    }

    void pop_( Channel * chan) {
        try {
            ::new ( static_cast< void * >( storage_) ) value_type( chan->value_pop() );
        } catch ( fiber_error const&) {
            // channel is closed
            return;
        }
        chan_ = chan;
    }

public:
    channel_iterator() noexcept {
    }

    explicit channel_iterator( Channel * chan) {
        pop_( chan);
    }

    ~channel_iterator() {
        destroy_();
    }

    channel_iterator( channel_iterator const& other) {
        if ( nullptr != other.chan_) {
            construct_( other.chan_, static_cast< value_type const& >( * other) );
        }
    }

    channel_iterator( channel_iterator && other)
            noexcept( std::is_nothrow_move_constructible< value_type >::value) {
        if ( nullptr != other.chan_) {
            construct_( other.chan_, std::move( * other) );
        }
    }

    channel_iterator & operator=( channel_iterator const& other) {
        if ( BOOST_LIKELY( this != & other) ) {
            destroy_();
            if ( nullptr != other.chan_) {
                construct_( other.chan_, static_cast< value_type const& >( * other) );
            }
        }
        return * this;
    }

    channel_iterator & operator=( channel_iterator && other)
            noexcept( std::is_nothrow_move_constructible< value_type >::value) {
        if ( BOOST_LIKELY( this != & other) ) {
            destroy_();
            if ( nullptr != other.chan_) {
                construct_( other.chan_, std::move( * other) );
            }
        }
        return * this;
    }

    bool operator==( channel_iterator const& other) const noexcept {
        return other.chan_ == chan_;
    }

    bool operator!=( channel_iterator const& other) const noexcept {
        return other.chan_ != chan_;
    }

    channel_iterator & operator++() {
        BOOST_ASSERT( nullptr != chan_);
        Channel * chan = chan_;
        destroy_();
        pop_( chan);
        return * this;
    }

    const channel_iterator operator++( int) = delete;

    reference_t operator*() const noexcept {
        BOOST_ASSERT( nullptr != chan_);
        return * get_value_ptr_();
    }

    pointer_t operator->() const noexcept {
        BOOST_ASSERT( nullptr != chan_);
        return get_value_ptr_();
    }
};

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_DETAIL_CHANNEL_ITERATOR_H
