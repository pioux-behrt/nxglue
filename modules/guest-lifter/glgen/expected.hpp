// glgen's C++23 vocabulary on every compiler it builds with. SPDX-License-Identifier: MIT. guest-lifter's own code.
// glgen builds as C++23 (-std=c++2b): buildbox g++ 13 / clang 18 and the release build
// (tools/gamebuild/glgen/build.sh: zig c++, libc++) have std::expected, older libraries (libstdc++ 11) do not.
// One spelling: glgen::Expected<T, E> / glgen::Unexpected<E> are std::expected / std::unexpected where the library has
// them, else the minimal own class below (only what glgen uses: has_value, operator bool, value, error, operator* / ->).
// GLGEN_EXPECTED_SHIM=1 forces the own class (tests/glgen_unit.cpp checks both).
// Rule (series G, owner 11-25): Expected is for input and decode errors with a shallow handler; "cannot lift this
// form" stays an exception (Unsupported / GenError).
#pragma once

#include <type_traits>
#include <utility>
#include <version>

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L && !GLGEN_EXPECTED_SHIM
#include <expected>
#define GLGEN_STD_EXPECTED 1
#else
#define GLGEN_STD_EXPECTED 0
#include <new>
#endif

namespace glgen {

#if GLGEN_STD_EXPECTED
template <class E> using Unexpected = std::unexpected<E>;
template <class T, class E> using Expected = std::expected<T, E>;
#else
template <class E> class Unexpected {
public:
    constexpr explicit Unexpected(E e) : e_(std::move(e)) {}
    constexpr const E &error() const & noexcept { return e_; }
    constexpr E &error() & noexcept { return e_; }
    constexpr E &&error() && noexcept { return std::move(e_); }

private:
    E e_;
};
template <class E> Unexpected(E) -> Unexpected<E>;

template <class X> struct is_unexpected : std::false_type {};
template <class G> struct is_unexpected<Unexpected<G>> : std::true_type {};

template <class T, class E> class Expected {
    static_assert(!std::is_reference_v<T> && !std::is_reference_v<E>, "Expected holds values");

public:
    using value_type = T;
    using error_type = E;
    Expected() requires std::is_default_constructible_v<T> : ok_(true) { new (&v_) T(); }
    template <class U = T>
        requires(std::is_constructible_v<T, U &&> && !std::is_same_v<std::remove_cvref_t<U>, Expected> &&
                 !is_unexpected<std::remove_cvref_t<U>>::value)
    Expected(U &&v) : ok_(true) { new (&v_) T(std::forward<U>(v)); }
    template <class G> Expected(Unexpected<G> u) : ok_(false) { new (&e_) E(std::move(u).error()); }
    Expected(const Expected &o) : ok_(o.ok_) { if (ok_) new (&v_) T(o.v_); else new (&e_) E(o.e_); }
    Expected(Expected &&o) noexcept(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_constructible_v<E>)
        : ok_(o.ok_) { if (ok_) new (&v_) T(std::move(o.v_)); else new (&e_) E(std::move(o.e_)); }
    Expected &operator=(Expected o) {
        this->~Expected();
        new (this) Expected(std::move(o));
        return *this;
    }
    ~Expected() { if (ok_) v_.~T(); else e_.~E(); }

    constexpr bool has_value() const noexcept { return ok_; }
    constexpr explicit operator bool() const noexcept { return ok_; }
    constexpr T &value() & { return v_; }
    constexpr const T &value() const & { return v_; }
    constexpr T &&value() && { return std::move(v_); }
    constexpr const E &error() const & { return e_; }
    constexpr E &error() & { return e_; }
    constexpr T &operator*() & { return v_; }
    constexpr const T &operator*() const & { return v_; }
    constexpr T &&operator*() && { return std::move(v_); }
    constexpr T *operator->() { return &v_; }
    constexpr const T *operator->() const { return &v_; }

private:
    bool ok_;
    union {
        T v_;
        E e_;
    };
};
#endif

// std::to_underlying (C++23, libstdc++ 12): the enum's value as its underlying type.
template <class En> constexpr std::underlying_type_t<En> to_underlying(En e) noexcept {
    return static_cast<std::underlying_type_t<En>>(e);
}

}  // namespace glgen
