#ifndef KICKCAT_RESULT_H
#define KICKCAT_RESULT_H

#include <cstddef>
#include <exception>
#include <memory>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

// Subset of std::expected (C++23), with the same call sites: it becomes an alias of it when KickCAT moves to C++23.
// Not switched on the consumer standard: an installed header would then change layout under the built library.
namespace kickcat
{
    template<typename E>
    class bad_expected_access : public std::exception
    {
    public:
        explicit bad_expected_access(E e)
            : error_(std::move(e))
        { }

        char const* what() const noexcept override
        {
            return "bad access to result without value";
        }

        E&       error() &       { return error_;            }
        E const& error() const&  { return error_;            }
        E&&      error() &&      { return std::move(error_); }

    private:
        E error_;
    };

    template<typename E>
    class unexpected
    {
    public:
        template<typename Err = E,
                 std::enable_if_t<not std::is_same<std::decay_t<Err>, unexpected>::value
                              and not std::is_same<std::decay_t<Err>, std::in_place_t>::value
                              and std::is_constructible<E, Err>::value, int> = 0>
        constexpr explicit unexpected(Err&& e)
            : error_(std::forward<Err>(e))
        { }

        constexpr E&       error() &       { return error_;            }
        constexpr E const& error() const&  { return error_;            }
        constexpr E&&      error() &&      { return std::move(error_); }

    private:
        E error_;
    };

    template<typename E>
    unexpected(E) -> unexpected<E>;

    namespace detail
    {
        template<typename T>
        struct is_unexpected : std::false_type
        { };

        template<typename E>
        struct is_unexpected<unexpected<E>> : std::true_type
        { };
    }

    template<typename T, typename E = std::error_code>
    class result
    {
        static constexpr std::size_t VALUE_INDEX = 0;
        static constexpr std::size_t ERROR_INDEX = 1;

    public:
        constexpr result() = default;

        template<typename U = T,
                 std::enable_if_t<not std::is_same<std::decay_t<U>, std::in_place_t>::value
                              and not std::is_same<std::decay_t<U>, result>::value
                              and not detail::is_unexpected<std::decay_t<U>>::value
                              and std::is_convertible<U, T>::value, int> = 0>
        constexpr result(U&& v)
            : storage_(std::in_place_index<VALUE_INDEX>, std::forward<U>(v))
        { }

        template<typename G, std::enable_if_t<std::is_convertible<G const&, E>::value, int> = 0>
        constexpr result(unexpected<G> const& e)
            : storage_(std::in_place_index<ERROR_INDEX>, e.error())
        { }

        template<typename G, std::enable_if_t<std::is_convertible<G, E>::value, int> = 0>
        constexpr result(unexpected<G>&& e)
            : storage_(std::in_place_index<ERROR_INDEX>, std::move(e).error())
        { }

        constexpr bool has_value() const noexcept
        {
            return storage_.index() == VALUE_INDEX;
        }

        constexpr explicit operator bool() const noexcept
        {
            return has_value();
        }

        constexpr T& value() &
        {
            if (not has_value())
            {
                throw bad_expected_access<E>(error());
            }
            return std::get<VALUE_INDEX>(storage_);
        }

        constexpr T const& value() const&
        {
            if (not has_value())
            {
                throw bad_expected_access<E>(error());
            }
            return std::get<VALUE_INDEX>(storage_);
        }

        constexpr T&& value() &&
        {
            if (not has_value())
            {
                throw bad_expected_access<E>(std::move(*this).error());
            }
            return std::get<VALUE_INDEX>(std::move(storage_));
        }

        constexpr T&       operator*() &       { return std::get<VALUE_INDEX>(storage_);            }
        constexpr T const& operator*() const&  { return std::get<VALUE_INDEX>(storage_);            }
        constexpr T&&      operator*() &&      { return std::get<VALUE_INDEX>(std::move(storage_)); }

        constexpr T*       operator->()        { return std::addressof(std::get<VALUE_INDEX>(storage_)); }
        constexpr T const* operator->() const  { return std::addressof(std::get<VALUE_INDEX>(storage_)); }

        constexpr E&       error() &       { return std::get<ERROR_INDEX>(storage_);            }
        constexpr E const& error() const&  { return std::get<ERROR_INDEX>(storage_);            }
        constexpr E&&      error() &&      { return std::get<ERROR_INDEX>(std::move(storage_)); }

        template<typename U>
        constexpr T value_or(U&& fallback) const&
        {
            if (has_value())
            {
                return **this;
            }
            return static_cast<T>(std::forward<U>(fallback));
        }

        template<typename U>
        constexpr T value_or(U&& fallback) &&
        {
            if (has_value())
            {
                return std::move(**this);
            }
            return static_cast<T>(std::forward<U>(fallback));
        }

    private:
        std::variant<T, E> storage_;
    };

    template<typename E>
    class result<void, E>
    {
        static constexpr std::size_t VALUE_INDEX = 0;
        static constexpr std::size_t ERROR_INDEX = 1;

    public:
        constexpr result() = default;

        template<typename G, std::enable_if_t<std::is_convertible<G const&, E>::value, int> = 0>
        constexpr result(unexpected<G> const& e)
            : storage_(std::in_place_index<ERROR_INDEX>, e.error())
        { }

        template<typename G, std::enable_if_t<std::is_convertible<G, E>::value, int> = 0>
        constexpr result(unexpected<G>&& e)
            : storage_(std::in_place_index<ERROR_INDEX>, std::move(e).error())
        { }

        constexpr bool has_value() const noexcept
        {
            return storage_.index() == VALUE_INDEX;
        }

        constexpr explicit operator bool() const noexcept
        {
            return has_value();
        }

        constexpr void value() const&
        {
            if (not has_value())
            {
                throw bad_expected_access<E>(error());
            }
        }

        constexpr void value() &&
        {
            if (not has_value())
            {
                throw bad_expected_access<E>(std::move(*this).error());
            }
        }

        constexpr void operator*() const noexcept
        { }

        constexpr E&       error() &       { return std::get<ERROR_INDEX>(storage_);            }
        constexpr E const& error() const&  { return std::get<ERROR_INDEX>(storage_);            }
        constexpr E&&      error() &&      { return std::get<ERROR_INDEX>(std::move(storage_)); }

    private:
        std::variant<std::monostate, E> storage_;
    };
}

#endif
