// © Microsoft Corporation. All rights reserved.

#pragma once

#include <type_traits>
#include <utility>

namespace async::details
{
    // std::void_t is an alias template, so clang canonicalizes every
    // std::void_t<...> to plain void and treats partial specializations that
    // differ only inside void_t as redefinitions. A class-template member type
    // stays dependent and keeps the specializations distinct on every compiler.
    template <typename...>
    struct make_void
    {
        using type = void;
    };

    template <typename T, typename = void>
    struct has_member_co_await : std::false_type
    {
    };

    template <typename T>
    struct has_member_co_await<T, typename make_void<decltype(std::declval<T>().operator co_await())>::type>
        : std::true_type
    {
    };

    template <typename T, typename = void>
    struct has_free_co_await : std::false_type
    {
    };

    template <typename T>
    struct has_free_co_await<T, typename make_void<decltype(operator co_await(std::declval<T>()))>::type>
        : std::true_type
    {
    };

    template <typename T, bool Member = has_member_co_await<T>::value, bool Free = has_free_co_await<T>::value>
    struct co_await_operator_or_self final
    {
        using type = T;
    };

    template <typename T, bool Free>
    struct co_await_operator_or_self<T, true, Free> final
    {
        using type = decltype(std::declval<T>().operator co_await());
    };

    template <typename T>
    struct co_await_operator_or_self<T, false, true> final
    {
        using type = decltype(operator co_await(std::declval<T>()));
    };

    template <typename T>
    using co_await_t = typename co_await_operator_or_self<T>::type;

    template <typename T>
    struct awaitable_resume final
    {
        using type = decltype(std::declval<co_await_t<T>>().await_resume());
    };
}

namespace async
{
    template <typename T>
    using awaitable_resume_t = typename details::awaitable_resume<T>::type;
}
