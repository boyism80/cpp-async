// © Microsoft Corporation. All rights reserved.

#pragma once

#include <coroutine>
#include <exception>
#include "awaitable_result.h"
#include "awaitable_resume_t.h"
#include "propagation.h"

namespace async::details
{
    struct then_task final
    {
        struct promise_type final
        {
            constexpr then_task get_return_object() const noexcept { return {}; }
            constexpr std::suspend_never initial_suspend() const noexcept { return {}; }
            void unhandled_exception() const { std::rethrow_exception(std::current_exception()); }
            constexpr void return_void() const noexcept {}
            constexpr std::suspend_never final_suspend() const noexcept { return {}; }
        };
    };

    // ---------------------------------------------------------------------------
    // suspension_probe
    //
    // Wraps an awaiter to detect whether co_await actually suspends.
    // `suspended` is set to true only when await_suspend is called and returns
    // true or void (coroutine actually suspends, or symmetric-transfers away).
    // When await_ready() returns true (no await_suspend call), or when
    // await_suspend returns false (eager-cancel), `suspended` stays false.
    // ---------------------------------------------------------------------------
    template <typename Inner>
    struct suspension_probe
    {
        Inner _inner;
        bool& _suspended;

        bool await_ready() noexcept(noexcept(_inner.await_ready()))
        {
            return _inner.await_ready();
        }

        template <typename Handle>
        decltype(auto) await_suspend(Handle h) noexcept(noexcept(_inner.await_suspend(h)))
        {
            decltype(auto) r = _inner.await_suspend(h);
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(r)>, bool>)
                _suspended = r;
            else
                _suspended = true; // void or coroutine_handle: always suspends
            return r;
        }

        decltype(auto) await_resume()
        {
            return _inner.await_resume();
        }
    };

    // ---------------------------------------------------------------------------
    // then_task_factory — used by awaitable_then (continuation takes result only)
    // ---------------------------------------------------------------------------
    template <typename T, typename Awaitable, typename Continuation>
    struct then_task_factory final
    {
        static then_task create(Awaitable awaitable, propagation::token snapshot, Continuation continuation)
        {
            propagation::token snapshot_copy{ snapshot };
            propagation::set_pending(std::move(snapshot));

            Awaitable captured_awaitable{ std::move(awaitable) };
            awaitable_result<T> result{};

            try
            {
                result.set_value(co_await std::move(captured_awaitable));
            }
            catch (...)
            {
                result.set_exception(std::current_exception());
            }

            propagation::scoped_guard guard{ std::move(snapshot_copy) };
            continuation(std::move(result));
            co_return;
        }
    };

    template <typename Awaitable, typename Continuation>
    struct then_task_factory<void, Awaitable, Continuation> final
    {
        static then_task create(Awaitable awaitable, propagation::token snapshot, Continuation continuation)
        {
            propagation::token snapshot_copy{ snapshot };
            propagation::set_pending(std::move(snapshot));

            Awaitable captured_awaitable{ std::move(awaitable) };
            std::exception_ptr exception{};

            try
            {
                co_await std::move(captured_awaitable);
            }
            catch (...)
            {
                exception = std::current_exception();
            }

            propagation::scoped_guard guard{ std::move(snapshot_copy) };
            continuation(awaitable_result<void>{ exception });
            co_return;
        }
    };

    // ---------------------------------------------------------------------------
    // then_task_factory_immediate
    //
    // Used by awaitable_then_immediate.
    // Continuation signature: void(awaitable_result<T>, bool immediate)
    //   - `immediate` is true  when the pipeline never suspended (sync path)
    //   - `immediate` is false when the pipeline suspended (async path)
    //
    // `completed_immediately` (out-param) is written only in the sync path while
    // the caller's stack frame is still alive; the async path must not touch it.
    // ---------------------------------------------------------------------------
    template <typename T, typename Awaitable, typename Continuation>
    struct then_task_factory_immediate final
    {
        static then_task create(Awaitable awaitable, propagation::token snapshot,
                                Continuation continuation, bool& completed_immediately)
        {
            propagation::token snapshot_copy{ snapshot };
            propagation::set_pending(std::move(snapshot));

            Awaitable captured_awaitable{ std::move(awaitable) };
            awaitable_result<T> result{};
            bool did_suspend = false;

            try
            {
                result.set_value(
                    co_await suspension_probe<Awaitable>{ std::move(captured_awaitable), did_suspend });
            }
            catch (...)
            {
                result.set_exception(std::current_exception());
            }

            // Write completed_immediately only in the sync path. In the async path
            // the caller's stack is gone and the reference would be dangling.
            if (!did_suspend)
                completed_immediately = true;

            propagation::scoped_guard guard{ std::move(snapshot_copy) };
            continuation(std::move(result), !did_suspend);
            co_return;
        }
    };

    template <typename Awaitable, typename Continuation>
    struct then_task_factory_immediate<void, Awaitable, Continuation> final
    {
        static then_task create(Awaitable awaitable, propagation::token snapshot,
                                Continuation continuation, bool& completed_immediately)
        {
            propagation::token snapshot_copy{ snapshot };
            propagation::set_pending(std::move(snapshot));

            Awaitable captured_awaitable{ std::move(awaitable) };
            std::exception_ptr exception{};
            bool did_suspend = false;

            try
            {
                co_await suspension_probe<Awaitable>{ std::move(captured_awaitable), did_suspend };
            }
            catch (...)
            {
                exception = std::current_exception();
            }

            if (!did_suspend)
                completed_immediately = true;

            propagation::scoped_guard guard{ std::move(snapshot_copy) };
            continuation(awaitable_result<void>{ exception }, !did_suspend);
            co_return;
        }
    };
}

namespace async
{
    template <typename Awaitable, typename Continuation>
    inline void awaitable_then(Awaitable awaitable, Continuation continuation)
    {
        using T = awaitable_resume_t<Awaitable>;

        propagation::token snapshot{ propagation::capture() };
        details::then_task_factory<T, Awaitable, Continuation>::create(
            std::move(awaitable), std::move(snapshot), std::move(continuation));
    }

    // Returns true if the awaitable completed synchronously (never suspended).
    //
    // The continuation receives two arguments:
    //   (awaitable_result<T> result, bool immediate)
    //
    // `immediate` mirrors the return value: true when called from the sync path
    // (before awaitable_then_immediate returns), false from the async path.
    // This lets the continuation avoid a shared_ptr for the sync/async decision:
    //
    //   auto imm = awaitable_then_immediate(task, [lua](auto result, bool immediate) {
    //       result();
    //       if (!immediate) lua->resume(0);
    //   });
    //   return imm ? 0 : lua->yield(0);
    template <typename Awaitable, typename Continuation>
    [[nodiscard]] inline bool awaitable_then_immediate(Awaitable awaitable, Continuation continuation)
    {
        using T = awaitable_resume_t<Awaitable>;

        bool completed_immediately = false;
        propagation::token snapshot{ propagation::capture() };
        details::then_task_factory_immediate<T, Awaitable, Continuation>::create(
            std::move(awaitable), std::move(snapshot), std::move(continuation), completed_immediately);
        return completed_immediately;
    }
}
