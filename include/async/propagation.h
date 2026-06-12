// © Microsoft Corporation. All rights reserved.

#pragma once

#include <coroutine>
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
    };

    hooks& runtime();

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

    template <typename Awaitable>
    struct propagation_awaiter final
    {
        Awaitable awaitable;
        token     propagation;

        [[nodiscard]] decltype(auto) await_ready() noexcept(noexcept(std::declval<Awaitable>().await_ready()))
        {
            return awaitable.await_ready();
        }

        template <typename Promise>
        decltype(auto) await_suspend(std::coroutine_handle<Promise> handle)
        {
            propagation = capture();
            return awaitable.await_suspend(handle);
        }

        decltype(auto) await_resume()
        {
            if (propagation)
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
