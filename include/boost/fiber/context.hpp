
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_CONTEXT_H
#define BOOST_FIBERS_CONTEXT_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

#include <boost/assert.hpp>
#include <boost/config.hpp>
#include <boost/core/ignore_unused.hpp>
#if defined(BOOST_NO_CXX17_STD_APPLY)
#include <boost/context/detail/apply.hpp>
#endif
#include <boost/context/fiber.hpp>
#include <boost/context/stack_context.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive/parent_from_member.hpp>
#include <boost/intrusive_ptr.hpp>
#include <boost/intrusive/set.hpp>
#include <boost/intrusive/slist.hpp>

#include <boost/fiber/detail/config.hpp>
#include <boost/fiber/detail/data.hpp>
#include <boost/fiber/detail/decay_copy.hpp>
#include <boost/fiber/detail/fss.hpp>
#include <boost/fiber/detail/spinlock.hpp>
#include <boost/fiber/exceptions.hpp>
#include <boost/fiber/fixedsize_stack.hpp>
#include <boost/fiber/policy.hpp>
#include <boost/fiber/properties.hpp>
#include <boost/fiber/segmented_stack.hpp>
#include <boost/fiber/type.hpp>
#include <boost/fiber/waker.hpp>
#include <boost/fiber/stack_allocator_wrapper.hpp>
#include <boost/fiber/algo/algorithm.hpp>

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

#ifdef _MSC_VER
# pragma warning(push)
# pragma warning(disable:4251)
#endif

namespace boost {
namespace fibers {

class context;
class fiber;
class scheduler;

namespace detail {

struct ready_tag;
typedef intrusive::list_member_hook<
    intrusive::tag< ready_tag >,
    intrusive::link_mode<
        intrusive::auto_unlink
    >
>                                       ready_hook;

struct sleep_tag;
typedef intrusive::set_member_hook<
    intrusive::tag< sleep_tag >,
    intrusive::link_mode<
        intrusive::auto_unlink
    >
>                                       sleep_hook;

struct worker_tag;
typedef intrusive::list_member_hook<
    intrusive::tag< worker_tag >,
    intrusive::link_mode<
        intrusive::auto_unlink
    >
>                                       worker_hook;

struct terminated_tag;
typedef intrusive::slist_member_hook<
    intrusive::tag< terminated_tag >,
    intrusive::link_mode<
        intrusive::safe_link
    >
>                                       terminated_hook;

struct remote_ready_tag;
typedef intrusive::slist_member_hook<
    intrusive::tag< remote_ready_tag >,
    intrusive::link_mode<
        intrusive::safe_link
    >
>                                       remote_ready_hook;

// stack allocator passed to boost::context::fiber: the stack is not deallocated at
// the end of the fiber, because it stores the context (see class context_on_stack)
struct keep_stack {
    // prevents an aggregate: GCC 4.8 can not initialize an aggregate with braces from
    // an object of the same type, as Boost.Context does
    keep_stack() noexcept {
    }

    void deallocate( boost::context::stack_context &) noexcept {
    }
};

}

class BOOST_FIBERS_DECL context {
private:
    friend class dispatcher_context;
    friend class main_context;
    template< typename Fn, typename ... Arg > friend class worker_context;
    friend class scheduler;
    friend class fiber_properties;

    struct fss_data {
        void                                *   vp{ nullptr };
        detail::fss_cleanup_function::ptr_t     cleanup_function{};

        fss_data() = default;

        fss_data( void * vp_,
                  detail::fss_cleanup_function::ptr_t fn) noexcept :
            vp( vp_),
            cleanup_function(std::move( fn)) {
            BOOST_ASSERT( cleanup_function);
        }

        void do_cleanup() {
            ( * cleanup_function)( vp);
        }
    };

    typedef std::map< uintptr_t, fss_data >             fss_data_t;

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    std::atomic< std::size_t >                          use_count_;
#else
    std::size_t                                         use_count_;
#endif
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    detail::remote_ready_hook                           remote_ready_hook_{};
#endif
    detail::spinlock                                    splk_{};
    bool                                                terminated_{ false };
    // The next members are only used by the thread that owns the context, or by the fiber_pool
    // that contains it. The thread modifies them before it calls algorithm::awakened(), which
    // might pass the context to another thread.
    //
    // the deadline of wait_until() has woken the context
    bool                                                timed_out_{ false };
    // passed to algorithm::awakened(), but not returned by algorithm::pick_next() yet
    bool                                                ready_{ false };
    // the function of the fiber has been called
    bool                                                started_;
    wait_queue                                          wait_queue_{};
public:
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    std::atomic<size_t>                                 waker_epoch_{ 0 };
#else
    size_t                                              waker_epoch_{ 0 };
#endif
private:
    scheduler                                       *   scheduler_{ nullptr };
    // The pool to which *this was moved when it was suspended, nullptr if *this is running or if
    // it has remained in its scheduler. It is written before *this can be notified, and after
    // the last access of the thread that has notified *this.
    algo::fiber_pool                                *   pool_{ nullptr };
    fss_data_t                                          fss_data_{};
    detail::sleep_hook                                  sleep_hook_{};
    waker                                               sleep_waker_{};
    detail::ready_hook                                  ready_hook_{};
    detail::terminated_hook                             terminated_hook_{};
    detail::worker_hook                                 worker_hook_{};
    fiber_properties                                *   properties_{ nullptr };
    boost::context::fiber                               c_{};
    // see deadline()
    std::chrono::steady_clock::time_point               tp_;
    type                                                type_;
    launch                                              policy_;

    context( std::size_t initial_count, type t, launch policy) noexcept :
        use_count_{ initial_count },
        started_{ type::worker_context != t },
        tp_{ (std::chrono::steady_clock::time_point::max)() },
        type_{ t },
        policy_{ policy } {
    }

    // destroys the context and releases its memory
    virtual void deallocate_() noexcept = 0;

    // calls the cleanup function of the data that belong to key
    void cleanup_fss_data_( uintptr_t key);

    // calls the cleanup functions of the fiber-specific data, *this must be active
    void release_fss_data_() noexcept;

public:
    class id {
    private:
        friend std::hash<id>;
        context  *   impl_{ nullptr };

    public:
        id() = default;

        explicit id( context * impl) noexcept :
            impl_{ impl } {
        }

        bool operator==( id const& other) const noexcept {
            return impl_ == other.impl_;
        }

        bool operator!=( id const& other) const noexcept {
            return impl_ != other.impl_;
        }

        bool operator<( id const& other) const noexcept {
            return impl_ < other.impl_;
        }

        bool operator>( id const& other) const noexcept {
            return other.impl_ < impl_;
        }

        bool operator<=( id const& other) const noexcept {
            return ! ( * this > other);
        }

        bool operator>=( id const& other) const noexcept {
            return ! ( * this < other);
        }

        template< typename charT, class traitsT >
        friend std::basic_ostream< charT, traitsT > &
        operator<<( std::basic_ostream< charT, traitsT > & os, id const& other) {
            if ( nullptr != other.impl_) {
                return os << other.impl_;
            }
            return os << "{not-valid}";
        }

        explicit operator bool() const noexcept {
            return nullptr != impl_;
        }

        bool operator!() const noexcept {
            return nullptr == impl_;
        }
    };

    // Returns true if the thread could be initialize, false otherwise (it was already initialized previously).
    static bool initialize_thread(algo::algorithm::ptr_t algo, stack_allocator_wrapper&& salloc) noexcept;

    static context * active() noexcept;

    static void reset_active() noexcept;

    context( context const&) = delete;
    context( context &&) = delete;
    context & operator=( context const&) = delete;
    context & operator=( context &&) = delete;

    #if !defined(BOOST_EMBTC)
  
    friend bool
    operator==( context const& lhs, context const& rhs) noexcept {
        return & lhs == & rhs;
    }

    #else
  
    friend bool
    operator==( context const& lhs, context const& rhs) noexcept;

    #endif
      
    virtual ~context();

    scheduler * get_scheduler() const noexcept {
        return scheduler_;
    }

    id get_id() const noexcept;

    bool is_resumable() const noexcept {
        return static_cast<bool>(c_);
    }

    // Returns false as long as the function of the fiber has not been called: it is not determined
    // yet which thread executes it.
    bool is_started() const noexcept {
        return started_;
    }

    // returns max() unless *this waits with a deadline
    std::chrono::steady_clock::time_point deadline() const noexcept {
        return tp_;
    }

    void resume() noexcept;
    void resume( detail::spinlock_lock &) noexcept;
    void resume( context *) noexcept;

    void suspend() noexcept;
    void suspend( detail::spinlock_lock &) noexcept;

    // the active fiber ends if it returns the result from its fiber-function,
    // then `this` is resumed
    boost::context::fiber resume_on_exit() noexcept;
    boost::context::fiber terminate() noexcept;

    void join();

    void yield() noexcept;

    // Return false if the deadline was reached before the context was signaled. In this case the
    // thread that has suspended the context might still own the spinlock, if another thread has
    // resumed the context: lock it before the synchronization object is destroyed.
    bool wait_until( std::chrono::steady_clock::time_point const&) noexcept;
    bool wait_until( std::chrono::steady_clock::time_point const&,
                     detail::spinlock_lock &,
                     waker &&) noexcept;

    bool wake(const size_t) noexcept;

    // first step of wake(): returns false if the epoch is outdated, otherwise the
    // caller has to call make_ready()
    bool claim(const size_t) noexcept;

    // second step of wake(): passes *this to its scheduler, can be called by a thread
    // that has no scheduler
    void make_ready() noexcept;

    waker create_waker() noexcept {
        // this operation makes all previously created wakers to be outdated
        return { this, ++waker_epoch_ };
    }

    void schedule( context *) noexcept;

    bool is_context( type t) const noexcept {
        return type::none != ( type_ & t);
    }

    void * get_fss_data( void const * vp) const;

    void set_fss_data(
        void const * vp,
        detail::fss_cleanup_function::ptr_t const& cleanup_fn,
        void * data,
        bool cleanup_existing);

    void set_properties( fiber_properties * props) noexcept;

    fiber_properties * get_properties() const noexcept {
        return properties_;
    }

    launch get_policy() const noexcept {
        return policy_;
    }

    bool worker_is_linked() const noexcept;

    bool ready_is_linked() const noexcept;

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    bool remote_ready_is_linked() const noexcept;
#endif

    bool sleep_is_linked() const noexcept;

    bool terminated_is_linked() const noexcept;

    template< typename List >
    void worker_link( List & lst) noexcept {
        static_assert( std::is_same< typename List::value_traits::hook_type, detail::worker_hook >::value, "not a worker-queue");
        BOOST_ASSERT( ! worker_is_linked() );
        lst.push_back( * this);
    }

    template< typename List >
    void ready_link( List & lst) noexcept {
        static_assert( std::is_same< typename List::value_traits::hook_type, detail::ready_hook >::value, "not a ready-queue");
        BOOST_ASSERT( ! ready_is_linked() );
        lst.push_back( * this);
    }

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    template< typename List >
    void remote_ready_link( List & lst) noexcept {
        static_assert( std::is_same< typename List::value_traits::hook_type, detail::remote_ready_hook >::value, "not a remote-ready-queue");
        BOOST_ASSERT( ! remote_ready_is_linked() );
        lst.push_back( * this);
    }
#endif

    template< typename Set >
    void sleep_link( Set & set) noexcept {
        static_assert( std::is_same< typename Set::value_traits::hook_type,detail::sleep_hook >::value, "not a sleep-queue");
        BOOST_ASSERT( ! sleep_is_linked() );
        // hint: often all fibers wait for the same period, then the new deadline is the last one
        set.insert( set.end(), * this);
    }

    template< typename List >
    void terminated_link( List & lst) noexcept {
        static_assert( std::is_same< typename List::value_traits::hook_type, detail::terminated_hook >::value, "not a terminated-queue");
        BOOST_ASSERT( ! terminated_is_linked() );
        lst.push_back( * this);
    }

    void worker_unlink() noexcept;

    void ready_unlink() noexcept;

    void sleep_unlink() noexcept;

    // Migrates a ready worker-context: algorithm::awakened() calls detach() in the thread that
    // owns *this, before it makes *this available to other threads. algorithm::pick_next() calls
    // context::active()->attach() in the thread that resumes the context next.
    void detach() noexcept;

    // Moves a waiting worker-context to a pool: algorithm::suspended_() calls it in the thread
    // that owns *this. The thread that notifies *this calls fiber_pool::make_ready().
    void detach( algo::fiber_pool *) noexcept;

    // the context belongs to the scheduler of this thread till it is detached or destroyed
    void attach( context *) noexcept;

    #if !defined(BOOST_EMBTC)
      
    friend void intrusive_ptr_add_ref( context * ctx) noexcept {
        BOOST_ASSERT( nullptr != ctx);
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
        ctx->use_count_.fetch_add( 1, std::memory_order_relaxed);
#else
        ++ctx->use_count_;
#endif
    }

    friend void intrusive_ptr_release( context * ctx) noexcept {
        BOOST_ASSERT( nullptr != ctx);
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
        if ( 1 == ctx->use_count_.fetch_sub( 1, std::memory_order_release) ) {
            std::atomic_thread_fence( std::memory_order_acquire);
#else
        if ( 0 == --ctx->use_count_) {
#endif
            // might be executed by any thread: the fiber has already ended
            // on its own thread and is not resumed
            ctx->deallocate_();
        }
    }
    
    #else
      
    friend void intrusive_ptr_add_ref( context * ctx) noexcept;
    friend void intrusive_ptr_release( context * ctx) noexcept;
    
    #endif
      
};

#if defined(BOOST_EMBTC)

    inline bool
    operator==( context const& lhs, context const& rhs) noexcept {
        return & lhs == & rhs;
    }

    inline void intrusive_ptr_add_ref( context * ctx) noexcept {
        BOOST_ASSERT( nullptr != ctx);
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
        ctx->use_count_.fetch_add( 1, std::memory_order_relaxed);
#else
        ++ctx->use_count_;
#endif
    }

    inline void intrusive_ptr_release( context * ctx) noexcept {
        BOOST_ASSERT( nullptr != ctx);
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
        if ( 1 == ctx->use_count_.fetch_sub( 1, std::memory_order_release) ) {
            std::atomic_thread_fence( std::memory_order_acquire);
#else
        if ( 0 == --ctx->use_count_) {
#endif
            // might be executed by any thread: the fiber has already ended
            // on its own thread and is not resumed
            ctx->deallocate_();
        }
    }
    
#endif
    
inline
bool operator<( context const& l, context const& r) noexcept {
    return l.get_id() < r.get_id();
}

// A context is stored at the top of the stack of its fiber. Therefore the stack is
// deallocated together with the context and not at the end of the fiber.
template< typename Ctx, typename StackAlloc >
class context_on_stack final : public Ctx {
private:
    boost::context::stack_context                       sctx_;
    typename std::decay< StackAlloc >::type             salloc_;

    void deallocate_() noexcept override {
        typename std::decay< StackAlloc >::type salloc = std::move( salloc_);
        boost::context::stack_context sctx = sctx_;
        // destruct context
        this->~context_on_stack();
        // deallocate stack
        salloc.deallocate( sctx);
    }

public:
    // the stack allocator is moved at last: the caller needs it in order to
    // deallocate the stack if the construction of the context fails
    template< typename ... Args >
    context_on_stack( StackAlloc && salloc,
                      boost::context::preallocated const& palloc,
                      Args && ... args) :
            Ctx{ palloc, std::forward< Args >( args) ... },
            sctx_( palloc.sctx),
            salloc_( std::forward< StackAlloc >( salloc) ) {
    }
};

template< typename Ctx, typename StackAlloc, typename ... Args >
intrusive_ptr< context > make_context_on_stack( StackAlloc && salloc, Args && ... args) {
    typedef context_on_stack< Ctx, StackAlloc >     context_t;

    auto sctx = salloc.allocate();
    // reserve space for control structure
    void * storage = reinterpret_cast< void * >(
            ( reinterpret_cast< uintptr_t >( sctx.sp) - static_cast< uintptr_t >( sizeof( context_t) ) )
            & ~ static_cast< uintptr_t >( 0xff) );
    void * stack_bottom = reinterpret_cast< void * >(
            reinterpret_cast< uintptr_t >( sctx.sp) - static_cast< uintptr_t >( sctx.size) );
    const std::size_t size = reinterpret_cast< uintptr_t >( storage) - reinterpret_cast< uintptr_t >( stack_bottom);
    try {
        // placement new of context on top of fiber's stack
        return intrusive_ptr< context >{
                new ( storage) context_t{
                    std::forward< StackAlloc >( salloc),
                    boost::context::preallocated{ storage, size, sctx },
                    std::forward< Args >( args) ... } };
    } catch (...) {
        salloc.deallocate( sctx);
        throw;
    }
}

template< typename Fn, typename ... Arg >
class worker_context : public context {
private:
    struct task {
        typename std::decay< Fn >::type     fn;
        std::tuple< Arg ... >               arg;

        task( Fn && fn_, Arg && ... arg_) :
            fn( std::forward< Fn >( fn_) ),
            arg( std::forward< Arg >( arg_) ... ) {
        }
    };

    struct destroy_task {
        void operator()( task * t) const {
            t->~task();
        }
    };

    alignas( task) unsigned char                        storage_[sizeof( task)];
    // stored in storage_
    std::unique_ptr< task, destroy_task >               task_;

    boost::context::fiber
    run_( boost::context::fiber && c) {
#if (defined(BOOST_USE_UCONTEXT)||defined(BOOST_USE_WINFIB))
        // returns to the constructor, another thread might resume *this for the first time
        std::move( c).resume();
#else
        boost::ignore_unused(c);
#endif
        started_ = true;
#if defined(BOOST_NO_CXX17_STD_APPLY)
        boost::context::detail::apply( std::move( task_->fn), std::move( task_->arg) );
#else
        std::apply( std::move( task_->fn), std::move( task_->arg) );
#endif
        // The function and its arguments belong to the execution of the fiber: their destructors
        // might suspend it and must have returned before join() returns.
        task_.reset();
        // terminate context
        return terminate();
    }

public:
    worker_context( boost::context::preallocated const& palloc,
                    launch policy,
                    std::unique_ptr< fiber_properties > && properties,
                    Fn && fn, Arg ... arg) :
            context{ 1, type::worker_context, policy },
            task_{ ::new ( static_cast< void * >( storage_) )
                       task( std::forward< Fn >( fn), std::forward< Arg >( arg) ... ) } {
        if ( properties) {
            properties->set_context( this);
            set_properties( properties.release() );
        }
        c_ = boost::context::fiber{ std::allocator_arg, palloc, detail::keep_stack{},
                                    std::bind( & worker_context::run_, this, std::placeholders::_1) };
#if (defined(BOOST_USE_UCONTEXT)||defined(BOOST_USE_WINFIB))
        c_ = std::move( c_).resume();
#endif
    }
};


template< typename StackAlloc, typename Fn, typename ... Arg >
static intrusive_ptr< context > make_worker_context_with_properties( launch policy,
                                                     fiber_properties* properties,
                                                     StackAlloc && salloc,
                                                     Fn && fn, Arg ... arg) {
    // destroys the properties if the stack can not be allocated or if fn can not be copied
    std::unique_ptr< fiber_properties > guard{ properties };
    return make_context_on_stack< worker_context< Fn, Arg ... > >(
            std::forward< StackAlloc >( salloc),
            policy,
            std::move( guard),
            std::forward< Fn >( fn),
            std::forward< Arg >( arg) ... );
}

template< typename StackAlloc, typename Fn, typename ... Arg >
static intrusive_ptr< context > make_worker_context( launch policy,
                                                     StackAlloc && salloc,
                                                     Fn && fn, Arg ... arg){
    return make_worker_context_with_properties( policy, nullptr, std::forward<StackAlloc>(salloc),
                                                std::forward<Fn>( fn ), std::forward<Arg>( arg ) ... );
}


}}

// std::hash specialization
namespace std {

template <>
struct hash< ::boost::fibers::context::id > {
    std::size_t
    operator() ( ::boost::fibers::context::id const& id ) const noexcept {
        return std::hash< ::boost::fibers::context * >{}( id.impl_);
    }
};

}

#ifdef _MSC_VER
# pragma warning(pop)
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif

#endif // BOOST_FIBERS_CONTEXT_H
