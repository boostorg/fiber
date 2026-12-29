
//          Copyright Oliver Kowalke 2013.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#include "boost/fiber/context.hpp"

#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>

#include "boost/fiber/exceptions.hpp"
#include "boost/fiber/scheduler.hpp"
#include "boost/fiber/algo/round_robin.hpp"

// GCC emulates thread_local variables on Windows. At the end of a thread the memory of these
// variables might be released before the destructors are executed: a variable that is accessed
// after that is zero again.
#if defined(__MINGW32__) && defined(__GLIBCXX__)
# define BOOST_FIBERS_EMULATED_TLS
# include <cxxabi.h>
#endif

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_PREFIX
#endif

namespace boost {
namespace fibers {

class main_context final : public context {
private:
    void deallocate_() noexcept override {
        delete this;
    }

public:
    main_context() noexcept :
        context{ 1, type::main_context, launch::post } {
    }
};

class dispatcher_context : public context {
private:
    boost::context::fiber
#if (defined(BOOST_USE_UCONTEXT)||defined(BOOST_USE_WINFIB))
    run_( boost::context::fiber && c) {
        std::move( c).resume();
#else
    run_( boost::context::fiber &&) {
#endif
		// execute scheduler::dispatch()
		return get_scheduler()->dispatch();
    }

public:
    explicit dispatcher_context( boost::context::preallocated const& palloc) :
        context{ 0, type::dispatcher_context, launch::post } {
        c_ = boost::context::fiber{ std::allocator_arg, palloc, detail::keep_stack{},
                                    std::bind( & dispatcher_context::run_, this, std::placeholders::_1) };
#if (defined(BOOST_USE_UCONTEXT)||defined(BOOST_USE_WINFIB))
        c_ = std::move( c_).resume();
#endif
    }
};

// A context might be resumed by another thread than the one that has suspended it (see
// algo::shared_work), but a compiler assumes that a function is executed by one thread. It may
// determine the address of a thread_local variable once and use it again after a context switch.
// Therefore the functions that access the variables of context_initializer must not be inlined
// into functions that might suspend a fiber, neither here nor by link-time optimization.

// schwarz counter
struct context_initializer {
    static thread_local context *   active_;
    static thread_local std::size_t counter_;

    using default_scheduler = algo::round_robin;

    template< typename ... Args >
    context_initializer(Args && ... args) {
        if ( 0 == counter_++) {
            initialize(std::forward< Args >( args) ... );
        }
    }

#if defined(BOOST_FIBERS_EMULATED_TLS)
    // called at the end of the thread instead of the destructor
    static void _GLIBCXX_CDTOR_CALLABI at_thread_exit( void * main_ctx) {
        if ( nullptr == active_) {
            // the variables were released, active() must not create another scheduler
            active_ = static_cast< context * >( main_ctx);
            counter_ = 1;
        }
        deinitialize();
        counter_ = 0;
    }
#else
    ~context_initializer() {
        if ( 0 == --counter_) {
            deinitialize();
        }
    }
#endif

    void initialize()
    {
        initialize(new default_scheduler(), make_stack_allocator_wrapper<default_stack>());
    }

    void initialize(algo::algorithm::ptr_t algo, stack_allocator_wrapper&& salloc)
    {
        // main fiber context of this thread
        context * main_ctx = new main_context{};
        // make main context to active context, before the algorithm is called the first time
        active_ = main_ctx;
        // scheduler of this thread
        auto sched = new scheduler(algo);
        // attach main context to scheduler
        sched->attach_main_context( main_ctx);
        // create and attach dispatcher context to scheduler
        sched->attach_dispatcher_context( make_context_on_stack< dispatcher_context >( std::move( salloc) ) );
#if defined(BOOST_FIBERS_EMULATED_TLS)
        abi::__cxa_thread_atexit( & context_initializer::at_thread_exit, main_ctx, nullptr);
#endif
    }

    static void deinitialize()
    {
        context * main_ctx = active_;
        if ( BOOST_UNLIKELY( ! main_ctx->is_context( type::main_context) ) ) {
            // A fiber has called std::exit(), which never returns. Therefore neither the main
            // fiber nor any other fiber of this thread can be resumed. The process ends, the
            // scheduler is not destroyed.
            return;
        }
        scheduler * sched = main_ctx->get_scheduler();
        delete sched;
        intrusive_ptr_release( main_ctx);
    }
};

// zero-initialization
thread_local context * context_initializer::active_{ nullptr };
thread_local std::size_t context_initializer::counter_{ 0 };

BOOST_NOINLINE
bool context::initialize_thread(algo::algorithm::ptr_t algo, stack_allocator_wrapper&& salloc) noexcept
{
    // Does this thread have a scheduler? counter_ is already zero while a terminating thread
    // executes its remaining fibers.
    if (context_initializer::active_ == nullptr)
    {
        // Initilization is not done yet, so do it now with a local variable
        // context_initializer which will decrease the counter when leaving this function.
        context_initializer ctx_initializer(algo, std::move(salloc));

        // Now call active() to register a thread local context_initializer which will
        // ensure resources are free'ed when the thread exits.
        active();

        return true;
    }
    else
    {
        // It's too late already to initialize the dispatcher stack allocator, still we can update
        // the algo.
        active()->get_scheduler()->set_algo(algo);

        return false;
    }
}

BOOST_NOINLINE
context *
context::active() noexcept {
    // initialized the first time control passes; per thread
    thread_local static context_initializer ctx_initializer;
    return context_initializer::active_;
}

BOOST_NOINLINE
void
context::reset_active() noexcept {
    context_initializer::active_ = nullptr;
}

context::~context() {
    // protect for concurrent access
    std::unique_lock< detail::spinlock > lk{ splk_ };
    BOOST_ASSERT( ! ready_is_linked() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    BOOST_ASSERT( ! remote_ready_is_linked() );
#endif
    BOOST_ASSERT( ! sleep_is_linked() );
    if ( is_context( type::dispatcher_context) ) {
        BOOST_ASSERT( nullptr == active() );
    }
    BOOST_ASSERT( wait_queue_.empty() );
    delete properties_;
}

context::id
context::get_id() const noexcept {
    return id{ const_cast< context * >( this) };
}

BOOST_NOINLINE
void
context::resume() noexcept {
    context * prev = this;
    // context_initializer::active_ will point to `this`
    // prev will point to previous active context
    std::swap( context_initializer::active_, prev);
    // pass pointer to the context that resumes `this`
    std::move( c_).resume_with([prev](boost::context::fiber && c){
                prev->c_ = std::move( c);
                return boost::context::fiber{};
            });
}

BOOST_NOINLINE
void
context::resume( detail::spinlock_lock & lk) noexcept {
    BOOST_ASSERT( lk.owns_lock() );
    context * prev = this;
    // context_initializer::active_ will point to `this`
    // prev will point to previous active context
    std::swap( context_initializer::active_, prev);
    // As soon as the spinlock is released, another thread might resume prev. lk is stored on
    // the stack of prev, therefore only prev itself accesses it.
    detail::spinlock * splk = lk.release();
    // pass pointer to the context that resumes `this`
    // Boost.Context might store the function in a std::function<>: libstdc++ does not allocate
    // memory for two pointers, but for three
    std::move( c_).resume_with([prev,splk](boost::context::fiber && c){
                prev->c_ = std::move( c);
                prev->get_scheduler()->suspended( prev);
                splk->unlock();
                return boost::context::fiber{};
            });
    // the caller might lock it again
    lk = detail::spinlock_lock{ * splk, std::defer_lock };
}

BOOST_NOINLINE
void
context::resume( context * ready_ctx) noexcept {
    context * prev = this;
    // context_initializer::active_ will point to `this`
    // prev will point to previous active context
    std::swap( context_initializer::active_, prev);
    // pass pointer to the context that resumes `this`
    std::move( c_).resume_with([prev,ready_ctx](boost::context::fiber && c){
                prev->c_ = std::move( c);
                context::active()->schedule( ready_ctx);
                return boost::context::fiber{};
            });
}

void
context::suspend() noexcept {
    get_scheduler()->suspend();
}

void
context::suspend( detail::spinlock_lock & lk) noexcept {
    get_scheduler()->suspend( lk);
}

void
context::join() {
    // get active context
    context * active_ctx = context::active();
    // protect for concurrent access
    std::unique_lock< detail::spinlock > lk{ splk_ };
    // wait for context which is not terminated
    if ( ! terminated_) {
        // push active context to wait-queue, member
        // of the context which has to be joined by
        // the active context
        wait_queue_.suspend_and_wait( lk, active_ctx);
        // active context resumed
        BOOST_ASSERT( context::active() == active_ctx);
    }
}

void
context::yield() noexcept {
    context * active_ctx = context::active();
    if ( BOOST_UNLIKELY( active_ctx->is_context( type::dispatcher_context) ) ) {
        // The dispatcher-context must not be suspended. It executes the completion handlers
        // of an event-loop. If such a handler waits for a lock, then another thread owns the
        // lock for a short time.
        std::this_thread::yield();
        return;
    }
    // yield active context
    get_scheduler()->yield( active_ctx);
}

BOOST_NOINLINE
boost::context::fiber
context::resume_on_exit() noexcept {
    // the ending fiber does not use context_initializer::active_ any more
    context_initializer::active_ = this;
    return std::move( c_);
}

void
context::cleanup_fss_data_( uintptr_t key) {
    // The cleanup function might access and modify the fiber-specific data, also those that
    // belong to the same key. It still gets the old pointer, but the pointer is not cleaned
    // up twice. If it stores another pointer, then this one is cleaned up too.
    for (;;) {
        auto i = fss_data_.find( key);
        if ( fss_data_.end() == i || ! i->second.cleanup_function) {
            return;
        }
        fss_data data;
        data.vp = i->second.vp;
        data.cleanup_function.swap( i->second.cleanup_function);
        data.do_cleanup();
    }
}

void
context::release_fss_data_() noexcept {
    BOOST_ASSERT( this == active() );
    while ( ! fss_data_.empty() ) {
        const uintptr_t key = fss_data_.begin()->first;
        cleanup_fss_data_( key);
        fss_data_.erase( key);
    }
}

boost::context::fiber
context::terminate() noexcept {
    // release fiber-specific-data: the cleanup functions belong to the execution of the
    // fiber, they might suspend it and must have returned before join() returns
    release_fss_data_();
    // protect for concurrent access
    std::unique_lock< detail::spinlock > lk{ splk_ };
    // mark as terminated
    terminated_ = true;
    // notify all waiting fibers
    wait_queue_.notify_all();
    BOOST_ASSERT( wait_queue_.empty() );
    // switch to another context
    return get_scheduler()->terminate( lk, this);
}

bool
context::wait_until( std::chrono::steady_clock::time_point const& tp) noexcept {
    BOOST_ASSERT( nullptr != get_scheduler() );
    BOOST_ASSERT( this == active() );
    return get_scheduler()->wait_until( this, tp);
}

bool
context::wait_until( std::chrono::steady_clock::time_point const& tp,
                     detail::spinlock_lock & lk,
                     waker && w) noexcept {
    BOOST_ASSERT( nullptr != get_scheduler() );
    BOOST_ASSERT( this == active() );
    return get_scheduler()->wait_until( this, tp, lk, std::move(w));
}


bool context::claim(const size_t epoch) noexcept
{
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    size_t expected = epoch;
    return waker_epoch_.compare_exchange_strong(expected, epoch + 1, std::memory_order_acq_rel);
#else
    if ( epoch != waker_epoch_) {
        return false;
    }
    ++waker_epoch_;
    return true;
#endif
}

bool context::wake(const size_t epoch) noexcept
{
    if ( ! claim( epoch) ) {
        // waker_epoch_ has been incremented before, so consider this wake
        // operation as outdated and do nothing
        return false;
    }

    make_ready();
    return true;
}

BOOST_NOINLINE
void
context::make_ready() noexcept {
    // Do not call active(), it creates a scheduler for this thread.
    context * active_ctx = context_initializer::active_;
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    if ( nullptr == active_ctx) {
        // This thread does not execute fibers or it terminates and its scheduler has
        // already been destroyed: *this belongs to a pool or to another thread.
        if ( nullptr == pool_ || ! pool_->make_ready( this) ) {
            get_scheduler()->schedule_from_remote( this);
        }
        return;
    }
#endif
    active_ctx->schedule( this);
}

void
context::schedule( context * ctx) noexcept {
    //BOOST_ASSERT( nullptr != ctx);
    BOOST_ASSERT( this != ctx);
    BOOST_ASSERT( nullptr != get_scheduler() );
    if ( nullptr != ctx->pool_ && ctx->pool_->make_ready( ctx) ) {
        // another thread might already have resumed and destroyed ctx
        return;
    }
    BOOST_ASSERT( nullptr != ctx->get_scheduler() );
#if ! defined(BOOST_FIBERS_NO_ATOMICS)
    // The scheduler of a suspended context that does not belong to a pool does not change: only
    // its own thread detaches it, after it has been passed to scheduler::schedule(). A ready
    // worker-context in a shared queue is attached to its new scheduler in pick_next() before
    // it is resumed.
    if ( scheduler_ == ctx->get_scheduler() ) {
        // local
        get_scheduler()->schedule( ctx);
    } else {
        // remote
        ctx->get_scheduler()->schedule_from_remote( ctx);
    }
#else
    BOOST_ASSERT( get_scheduler() == ctx->get_scheduler() );
    get_scheduler()->schedule( ctx);
#endif
}

void *
context::get_fss_data( void const * vp) const {
    auto key = reinterpret_cast< uintptr_t >( vp);
    auto i = fss_data_.find( key);
    return fss_data_.end() != i ? i->second.vp : nullptr;
}

void
context::set_fss_data( void const * vp,
                       detail::fss_cleanup_function::ptr_t const& cleanup_fn,
                       void * data,
                       bool cleanup_existing) {
    BOOST_ASSERT( cleanup_fn);
    auto key = reinterpret_cast< uintptr_t >( vp);
    if ( cleanup_existing) {
        // no iterator is valid after this call
        cleanup_fss_data_( key);
    }
    if ( nullptr != data) {
        fss_data_[key] = fss_data{ data, cleanup_fn };
    } else {
        fss_data_.erase( key);
    }
}

void
context::set_properties( fiber_properties * props) noexcept {
    delete properties_;
    properties_ = props;
}

bool
context::worker_is_linked() const noexcept {
    return worker_hook_.is_linked();
}

bool
context::ready_is_linked() const noexcept {
    return ready_hook_.is_linked();
}

#if ! defined(BOOST_FIBERS_NO_ATOMICS)
bool
context::remote_ready_is_linked() const noexcept {
    return remote_ready_hook_.is_linked();
}
#endif

bool
context::sleep_is_linked() const noexcept {
    return sleep_hook_.is_linked();
}

bool
context::terminated_is_linked() const noexcept {
    return terminated_hook_.is_linked();
}

void
context::worker_unlink() noexcept {
    BOOST_ASSERT( worker_is_linked() );
    worker_hook_.unlink();
}

void
context::ready_unlink() noexcept {
    BOOST_ASSERT( ready_is_linked() );
    ready_hook_.unlink();
}

void
context::sleep_unlink() noexcept {
    BOOST_ASSERT( sleep_is_linked() );
    sleep_hook_.unlink();
    // the context does not wait for the deadline any more
    tp_ = (std::chrono::steady_clock::time_point::max)();
}

void
context::detach() noexcept {
    BOOST_ASSERT( context::active() != this);
    get_scheduler()->detach_worker_context( this);
}

void
context::detach( algo::fiber_pool * pool) noexcept {
    BOOST_ASSERT( nullptr != pool);
    detach();
    pool_ = pool;
}

void
context::attach( context * ctx) noexcept {
    BOOST_ASSERT( nullptr != ctx);
    get_scheduler()->attach_worker_context( ctx);
}

}}

#ifdef BOOST_HAS_ABI_HEADERS
#  include BOOST_ABI_SUFFIX
#endif
