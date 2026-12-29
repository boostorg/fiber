//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_ALGO_ALGORITHM_H
#define BOOST_FIBERS_ALGO_ALGORITHM_H

#include <atomic>
#include <chrono>
#include <cstddef>

#include <boost/assert.hpp>
#include <boost/config.hpp>
#include <boost/intrusive_ptr.hpp>

#include <boost/fiber/properties.hpp>
#include <boost/fiber/detail/config.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {

class context;

namespace algo {

// The waiting fibers of an algorithm that shares fibers between threads. They do not belong to a
// thread, therefore the pool has to exist as long as a fiber waits.
class BOOST_FIBERS_DECL fiber_pool {
public:
    virtual ~fiber_pool() = default;

    // Makes a waiting context ready. Called by the thread that has notified the context, this
    // thread does not necessarily execute fibers. Returns false if the context belongs to a
    // scheduler again, then the caller passes it to this scheduler.
    virtual bool make_ready( context *) noexcept = 0;
};

class BOOST_FIBERS_DECL algorithm {
private:
    std::atomic< std::size_t >    use_count_{ 0 };

public:
    typedef intrusive_ptr< algorithm >  ptr_t;

    virtual ~algorithm() = default;

    virtual void awakened( context *) noexcept = 0;

    virtual context * pick_next() noexcept = 0;

    virtual bool has_ready_fibers() const noexcept = 0;

    virtual void suspend_until( std::chrono::steady_clock::time_point const&) noexcept = 0;

    virtual void notify() noexcept = 0;

    // Called by the scheduler if it starts to manage a context, or if this algorithm
    // replaces the algorithm of a thread -- don't directly call. Overridden by
    // algorithm_with_properties, other subclasses use awakened().
    virtual void attach_context_( context *) noexcept {
    }

    // Called by the scheduler before a thread uses this algorithm -- don't directly call.
    virtual void attach_thread_() noexcept {
    }

    // Called by the scheduler before the thread terminates (true) or replaces this algorithm
    // (false) -- don't directly call. From now on pick_next() and has_ready_fibers() only have
    // to deal with the fibers that no other thread resumes. Overridden by algorithms that share
    // fibers with other threads.
    virtual void detach_thread_( bool /* terminates */) noexcept {
    }

    // Called by the scheduler of a terminating thread that does not own a worker-context --
    // don't directly call. The thread continues to execute fibers until it returns true.
    // Overridden by algorithms with fibers that do not belong to a thread.
    virtual bool finished_() noexcept {
        return ! has_ready_fibers();
    }

    // Called by the scheduler after a context was suspended by a wait operation -- don't
    // directly call. The context can not be notified before this function returns. An algorithm
    // that shares fibers with other threads might move the context to a fiber_pool and return
    // true. Then the algorithm also has to wake the context at its deadline, if it has one.
    virtual bool suspended_( context *) noexcept {
        return false;
    }

    #if !defined(BOOST_EMBTC)
      
    friend void intrusive_ptr_add_ref( algorithm * algo) noexcept {
        BOOST_ASSERT( nullptr != algo);
        algo->use_count_.fetch_add( 1, std::memory_order_relaxed);
    }

    friend void intrusive_ptr_release( algorithm * algo) noexcept {
        BOOST_ASSERT( nullptr != algo);
        if ( 1 == algo->use_count_.fetch_sub( 1, std::memory_order_release) ) {
            std::atomic_thread_fence( std::memory_order_acquire);
            delete algo;
        }
    }
    
    #else
      
    friend void intrusive_ptr_add_ref( algorithm * algo) noexcept;
    friend void intrusive_ptr_release( algorithm * algo) noexcept;
    
    #endif
      
};

#if defined(BOOST_EMBTC)

    inline void intrusive_ptr_add_ref( algorithm * algo) noexcept {
        BOOST_ASSERT( nullptr != algo);
        algo->use_count_.fetch_add( 1, std::memory_order_relaxed);
    }

    inline void intrusive_ptr_release( algorithm * algo) noexcept {
        BOOST_ASSERT( nullptr != algo);
        if ( 1 == algo->use_count_.fetch_sub( 1, std::memory_order_release) ) {
            std::atomic_thread_fence( std::memory_order_acquire);
            delete algo;
        }
    }
    
#endif
    
class BOOST_FIBERS_DECL algorithm_with_properties_base : public algorithm {
public:
    // called by fiber_properties::notify() -- don't directly call
    virtual void property_change_( context * ctx, fiber_properties * props) noexcept = 0;

protected:
    static fiber_properties* get_properties( context * ctx) noexcept;
    static void set_properties( context * ctx, fiber_properties * p) noexcept;
};

template< typename PROPS >
struct algorithm_with_properties : public algorithm_with_properties_base {
    typedef algorithm_with_properties_base super;

    // called by the scheduler and awakened() -- don't directly call
    void attach_context_( context * ctx) noexcept final {
        fiber_properties * props = super::get_properties( ctx);
        // The properties might be of another class, if they were created by
        // an algorithm that was replaced by this one.
        if ( nullptr == dynamic_cast< PROPS * >( props) ) {
            // TODO: would be great if PROPS could be allocated on the new
            // fiber's stack somehow
            props = new_properties( ctx);
            // It is not good for new_properties() to return 0.
            BOOST_ASSERT_MSG( props, "new_properties() must return non-NULL");
            // new_properties() must return instance of (a subclass of) PROPS
            BOOST_ASSERT_MSG( dynamic_cast< PROPS * >( props),
                              "new_properties() must return properties class");
            super::set_properties( ctx, props);
        }
        props->set_algorithm( this);
    }

    // Mark this override 'final': algorithm_with_properties subclasses
    // must override awakened() with properties parameter instead. Otherwise
    // you'd have to remember to start every subclass awakened() override
    // with: algorithm_with_properties<PROPS>::awakened(fb);
    void awakened( context * ctx) noexcept final {
        fiber_properties * props = super::get_properties( ctx);
        // The scheduler has attached the context to this algorithm, unless
        // this method is called by another algorithm that delegates to it.
        if ( BOOST_UNLIKELY( nullptr == props || ! props->has_algorithm( this) ) ) {
            attach_context_( ctx);
        }

        // Okay, now forward the call to subclass override.
        awakened( ctx, properties( ctx) );
    }

    // subclasses override this method instead of the original awakened()
    virtual void awakened( context *, PROPS &) noexcept = 0;

    // used for all internal calls
    PROPS & properties( context * ctx) noexcept {
        return static_cast< PROPS & >( * super::get_properties( ctx) );
    }

    // override this to be notified by PROPS::notify()
    virtual void property_change( context * /* ctx */, PROPS & /* props */) noexcept {
    }

    // implementation for algorithm_with_properties_base method
    void property_change_( context * ctx, fiber_properties * props) noexcept final {
        property_change( ctx, * static_cast< PROPS * >( props) );
    }

    // Override this to customize instantiation of PROPS, e.g. use a different
    // allocator. Each PROPS instance is associated with a particular
    // context.
    virtual fiber_properties * new_properties( context * ctx) {
        return new PROPS( ctx);
    }
};

}}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_ALGO_ALGORITHM_H
