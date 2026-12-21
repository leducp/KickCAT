#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <system_error>
#include <type_traits>

#include "kickcat/Result.h"

using namespace kickcat;

namespace result_test
{
    enum class Error
    {
        timeout = 1,
        bad_frame,
    };

    class ErrorCategory : public std::error_category
    {
    public:
        char const* name() const noexcept override
        {
            return "kickcat.result_test";
        }

        std::string message(int ev) const override
        {
            switch (static_cast<Error>(ev))
            {
                case Error::timeout:   { return "timeout";   }
                case Error::bad_frame: { return "bad frame"; }
            }
            return "unknown result_test error (" + std::to_string(ev) + ")";
        }
    };

    std::error_category const& error_category()
    {
        static ErrorCategory category;
        return category;
    }

    std::error_code make_error_code(Error e)
    {
        return {static_cast<int>(e), error_category()};
    }
}

namespace std
{
    template<>
    struct is_error_code_enum<result_test::Error> : true_type
    { };
}

namespace
{
    using result_test::Error;

    struct Point
    {
        int x;
        int y;
    };

    result<std::string> parse(int input)
    {
        if (input < 0)
        {
            return kickcat::unexpected{Error::bad_frame};
        }
        return std::to_string(input);
    }
}

TEST(Result, value)
{
    result<int> r = 42;

    ASSERT_TRUE(r.has_value());
    ASSERT_TRUE(static_cast<bool>(r));
    ASSERT_EQ(42, r.value());
    ASSERT_EQ(42, *r);
    ASSERT_EQ(42, r.value_or(7));
}

TEST(Result, default_constructed_holds_a_value)
{
    result<int> r;

    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(0, *r);
}

TEST(Result, error)
{
    result<int> r = kickcat::unexpected{make_error_code(Error::timeout)};

    ASSERT_FALSE(r.has_value());
    ASSERT_FALSE(static_cast<bool>(r));
    ASSERT_EQ(r.error(), Error::timeout);
    ASSERT_EQ(&r.error().category(), &result_test::error_category());
    ASSERT_EQ("timeout", r.error().message());
    ASSERT_EQ(7, r.value_or(7));
}

TEST(Result, error_from_domain_enum)
{
    result<int> r = kickcat::unexpected{Error::bad_frame};

    ASSERT_FALSE(r.has_value());
    ASSERT_EQ(r.error(), Error::bad_frame);
    ASSERT_STREQ("kickcat.result_test", r.error().category().name());
    ASSERT_EQ("bad frame", r.error().message());
}

TEST(Result, returned_from_function)
{
    result<std::string> ok = parse(12);
    ASSERT_TRUE(ok);
    ASSERT_EQ("12", *ok);
    ASSERT_EQ(2u, ok->size());

    result<std::string> ko = parse(-1);
    ASSERT_FALSE(ko);
    ASSERT_EQ(ko.error(), Error::bad_frame);
    ASSERT_EQ("none", ko.value_or("none"));
}

TEST(Result, value_throws_on_error)
{
    result<int> r = kickcat::unexpected{Error::timeout};

    try
    {
        (void)r.value();
        FAIL() << "Shall never be reached";
    }
    catch (bad_expected_access<std::error_code> const& e)
    {
        ASSERT_EQ(e.error(), Error::timeout);
    }

    ASSERT_THROW((void)std::move(r).value(), std::exception);
}

TEST(Result, rvalue_value_throws_with_the_error)
{
    result<int, std::string> r = kickcat::unexpected{std::string{"lost"}};

    try
    {
        (void)std::move(r).value();
        FAIL() << "Shall never be reached";
    }
    catch (bad_expected_access<std::string> const& e)
    {
        ASSERT_EQ("lost", e.error());
    }
}

TEST(Result, arrow_and_mutation)
{
    result<Point> r = Point{1, 2};

    ASSERT_EQ(1, r->x);
    ASSERT_EQ(2, r->y);

    r->x = 10;
    (*r).y = 20;
    ASSERT_EQ(10, r.value().x);
    ASSERT_EQ(20, r.value().y);

    result<Point> const& cr = r;
    ASSERT_EQ(10, cr->x);
    ASSERT_EQ(20, (*cr).y);
}

TEST(Result, copy_keeps_state)
{
    result<int> value = 3;
    result<int> error = kickcat::unexpected{Error::timeout};

    result<int> value_copy = value;
    result<int> error_copy = error;
    ASSERT_EQ(3, *value_copy);
    ASSERT_EQ(error_copy.error(), Error::timeout);

    value_copy = error;
    ASSERT_FALSE(value_copy);
    ASSERT_EQ(value_copy.error(), Error::timeout);
}

TEST(Result, move_only_value)
{
    result<std::unique_ptr<int>> r = std::make_unique<int>(5);
    ASSERT_EQ(5, **r);

    std::unique_ptr<int> p = std::move(r).value();
    ASSERT_EQ(5, *p);

    result<std::unique_ptr<int>> other = std::make_unique<int>(6);
    std::unique_ptr<int> q = std::move(other).value_or(nullptr);
    ASSERT_EQ(6, *q);

    result<std::unique_ptr<int>> ko = kickcat::unexpected{Error::timeout};
    ASSERT_EQ(nullptr, std::move(ko).value_or(nullptr));
}

TEST(Result, rvalue_value_or_returns_the_fallback)
{
    result<std::string> ko = kickcat::unexpected{Error::timeout};

    ASSERT_EQ("fallback", std::move(ko).value_or(std::string{"fallback"}));
}

TEST(Result, value_and_error_of_the_same_type)
{
    result<int, int> value = 3;
    result<int, int> error = kickcat::unexpected{4};

    ASSERT_TRUE(value);
    ASSERT_EQ(3, *value);
    ASSERT_FALSE(error);
    ASSERT_EQ(4, error.error());
}

TEST(Result, custom_error_type)
{
    result<int, Error> r = kickcat::unexpected{Error::bad_frame};

    ASSERT_FALSE(r);
    ASSERT_EQ(Error::bad_frame, r.error());
}

TEST(Result, error_can_be_moved_out)
{
    result<int, std::unique_ptr<int>> r = kickcat::unexpected{std::make_unique<int>(8)};

    std::unique_ptr<int> e = std::move(r).error();
    ASSERT_EQ(8, *e);
    ASSERT_EQ(nullptr, r.error());
}

TEST(Result, void_value)
{
    result<void> r;

    ASSERT_TRUE(r.has_value());
    ASSERT_TRUE(static_cast<bool>(r));
    ASSERT_NO_THROW(r.value());
    static_assert(std::is_void<decltype(*r)>::value, "operator* of result<void> returns void");
}

TEST(Result, void_error)
{
    result<void> r = kickcat::unexpected{Error::timeout};

    ASSERT_FALSE(r.has_value());
    ASSERT_FALSE(static_cast<bool>(r));
    ASSERT_EQ(r.error(), Error::timeout);

    result<void> const& cr = r;
    try
    {
        cr.value();
        FAIL() << "Shall never be reached";
    }
    catch (bad_expected_access<std::error_code> const& e)
    {
        ASSERT_EQ(e.error(), Error::timeout);
    }
}

static_assert(not std::is_convertible<std::error_code, result<bool>>::value, "return ec; shall not compile");
