// © Microsoft Corporation. All rights reserved.

#pragma once

#include <coroutine>
#include <exception>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace async::propagation
{
    using token = std::shared_ptr<void>;

    struct hooks final
    {
        std::function<token()>     capture;
        std::function<void(token)> install;
        std::function<void(token)> restore;
        std::function<void()>      on_suspend;
        std::function<void()>      on_complete;
        std::function<bool(const token&, std::coroutine_handle<>)> resume;
    };

    hooks& runtime();

    inline void notify_suspend()
    {
        hooks& registered{ runtime() };
        if (registered.on_suspend)
        {
            registered.on_suspend();
        }
    }

    inline void notify_complete() noexcept
    {
        try
        {
            hooks& registered{ runtime() };
            if (registered.on_complete)
            {
                registered.on_complete();
            }
        }
        catch (...)
        {
            std::terminate();
        }
    }

    inline token capture()
    {
        hooks& registered{ runtime() };
        if (registered.capture)
        {
            return registered.capture();
        }

        return {};
    }

    inline void install(token context)
    {
        hooks& registered{ runtime() };
        if (registered.install)
        {
            registered.install(std::move(context));
        }
    }

    inline void restore(token context)
    {
        hooks& registered{ runtime() };
        if (registered.restore)
        {
            registered.restore(std::move(context));
        }
    }

    /// Lets the runtime resume a waiting coroutine somewhere else. Returns true when the runtime took the handle.
    inline bool resume_elsewhere(const token& context, std::coroutine_handle<> handle) noexcept
    {
        try
        {
            hooks& registered{ runtime() };
            if (registered.resume)
            {
                return registered.resume(context, handle);
            }
        }
        catch (...)
        {
            std::terminate();
        }

        return false;
    }

    void set_pending(token context);
    token take_pending();

    class scoped_guard final
    {
    public:
        explicit scoped_guard(token snapshot) :
            m_previous{ capture() }
        {
            install(std::move(snapshot));
        }

        scoped_guard(const scoped_guard&)            = delete;
        scoped_guard& operator=(const scoped_guard&) = delete;

        ~scoped_guard() { restore(std::move(m_previous)); }

    private:
        token m_previous;
    };
}

namespace async::propagation::details
{
    inline hooks& runtime_storage()
    {
        static hooks registered{};
        return registered;
    }

    inline token& pending_storage()
    {
        thread_local token pending{};
        return pending;
    }

    inline void promise_init(token& propagation)
    {
        if (auto pending = take_pending())
        {
            propagation = std::move(pending);
        }
        else
        {
            propagation = capture();
        }

        install(propagation);
    }

    template <typename Result>
    bool suspends_after_await_suspend(const Result& result)
    {
        if constexpr (std::is_same_v<Result, bool>)
        {
            return result;
        }
        else if constexpr (std::is_void_v<Result>)
        {
            return true;
        }
        else
        {
            return static_cast<bool>(result);
        }
    }

    template <typename Awaitable>
    struct propagation_awaiter final
    {
        Awaitable awaitable;
        token     propagation;
        bool      captured{ false };

        [[nodiscard]] decltype(auto) await_ready() noexcept(noexcept(std::declval<Awaitable>().await_ready()))
        {
            return awaitable.await_ready();
        }

        template <typename Promise>
        decltype(auto) await_suspend(std::coroutine_handle<Promise> handle)
        {
            propagation = capture();
            captured = true;

            using suspend_result = decltype(awaitable.await_suspend(handle));

            if constexpr (std::is_void_v<suspend_result>)
            {
                awaitable.await_suspend(handle);
                notify_suspend();
            }
            else
            {
                auto result = awaitable.await_suspend(handle);
                if (suspends_after_await_suspend(result))
                {
                    notify_suspend();
                }

                return result;
            }
        }

        decltype(auto) await_resume()
        {
            if (captured)
            {
                install(std::move(propagation));
            }

            return awaitable.await_resume();
        }
    };

    template <typename Awaitable>
    auto wrap_awaitable(Awaitable&& awaitable)
    {
        return propagation_awaiter<std::decay_t<Awaitable>>{ std::forward<Awaitable>(awaitable) };
    }
}

inline async::propagation::hooks& async::propagation::runtime()
{
    return details::runtime_storage();
}

inline void async::propagation::set_pending(token context)
{
    details::pending_storage() = std::move(context);
}

inline async::propagation::token async::propagation::take_pending()
{
    return std::exchange(details::pending_storage(), {});
}
