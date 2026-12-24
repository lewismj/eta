/**
 * @file random_tests.cpp
 * @brief The generators behind std.random: known answers, agreement with
 * Boost.Random, and distribution tests.
 */

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

#include <boost/math/special_functions/erf.hpp>
#include <boost/random/sobol.hpp>
#include <boost/random/xoshiro.hpp>

#include "eta/runtime/random_engines.h"
#include "eta/runtime/special_functions.h"

namespace rnd = eta::runtime::random;

namespace {

double boost_uniform(std::uint64_t bits) {
    return (static_cast<double>(bits >> 12) + 0.5) * 0x1.0p-52;
}

std::vector<double> uniforms(rnd::Bytes& g, std::size_t n) {
    std::vector<double> xs(n);
    BOOST_REQUIRE(rnd::fill_uniform(g, xs, false).has_value());
    return xs;
}

/// The Kolmogorov-Smirnov statistic of `xs` against the CDF `cdf`.
template <class Cdf>
double ks_statistic(std::vector<double> xs, Cdf cdf) {
    std::sort(xs.begin(), xs.end());
    const double n = static_cast<double>(xs.size());
    double d = 0.0;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        const double f = cdf(xs[i]);
        d = std::max({d, f - static_cast<double>(i) / n, static_cast<double>(i + 1) / n - f});
    }
    return d;
}

} // namespace

BOOST_AUTO_TEST_SUITE(random_tests)

/// Random123's kat_vectors for philox4x32_10.
BOOST_AUTO_TEST_CASE(philox_known_answers) {
    using A4 = std::array<std::uint32_t, 4>;
    BOOST_TEST((rnd::philox4x32_10({0, 0, 0, 0}, {0, 0}) == A4{0x6627e8d5, 0xe169c58d, 0xbc57ac4c, 0x9b00dbd8}));
    BOOST_TEST((rnd::philox4x32_10({0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff}, {0xffffffff, 0xffffffff})
                == A4{0x408f276d, 0x41c83b0e, 0xa20bc7c6, 0x6d5451fd}));
    BOOST_TEST((rnd::philox4x32_10({0x243f6a88, 0x85a308d3, 0x13198a2e, 0x03707344}, {0xa4093822, 0x299f31d0})
                == A4{0xd16cfe09, 0x94fdcceb, 0x5001e420, 0x24126ea1}));
}

/// Not seed 0: Boost's splitmix64 replaces 0 with a fixed state.
BOOST_AUTO_TEST_CASE(xoshiro_matches_boost) {
    for (const std::int64_t seed : {std::int64_t{1}, std::int64_t{42}, std::int64_t{-7}}) {
        auto g = rnd::make_xoshiro(seed, 0);
        boost::random::xoshiro256mm reference(static_cast<std::uint64_t>(seed));
        const auto xs = uniforms(g, 1000);
        for (const double x : xs) BOOST_TEST(x == boost_uniform(reference()));
    }
}

BOOST_AUTO_TEST_CASE(xoshiro_streams_are_boost_jumps) {
    auto g = rnd::make_xoshiro(42, 2);
    boost::random::xoshiro256mm reference(42);
    reference.jump();
    reference.jump();
    for (const double x : uniforms(g, 100)) BOOST_TEST(x == boost_uniform(reference()));

    /// split gives the parent's next blocks, and the parent moves past them.
    auto parent = rnd::make_xoshiro(42, 0);
    auto kids = rnd::split(parent, 2);
    BOOST_REQUIRE(kids.has_value());
    auto stream1 = rnd::make_xoshiro(42, 1);
    BOOST_TEST(uniforms((*kids)[1], 10) == uniforms(stream1, 10));
    auto stream2 = rnd::make_xoshiro(42, 2);
    BOOST_TEST(uniforms(parent, 10) == uniforms(stream2, 10));
}

BOOST_AUTO_TEST_CASE(sobol_matches_boost) {
    for (const std::uint32_t dims : {1u, 2u, 10u, 200u}) {
        auto s = rnd::make_sobol(dims, rnd::Scramble::None, 0, false);
        BOOST_REQUIRE(s.has_value());
        std::vector<double> xs(std::size_t{dims} * 1000);
        BOOST_REQUIRE(rnd::sobol_fill(*s, xs).has_value());
        boost::random::sobol_engine<std::uint32_t, 32> reference(dims);
        for (const double x : xs) BOOST_TEST(x * 0x1.0p32 == static_cast<double>(reference()));
    }
    BOOST_TEST(rnd::make_sobol(rnd::sobol_max_dims(), rnd::Scramble::Owen, 1, false).has_value());
    BOOST_TEST(!rnd::make_sobol(rnd::sobol_max_dims() + 1, rnd::Scramble::None, 0, false).has_value());
}

BOOST_AUTO_TEST_CASE(sobol_continues_across_fills_and_states) {
    auto a = rnd::make_sobol(7, rnd::Scramble::Shift, 3, false);
    auto b = rnd::make_sobol(7, rnd::Scramble::Shift, 3, false);
    BOOST_REQUIRE(a.has_value() && b.has_value());
    std::vector<double> all(7 * 100), first(7 * 37), rest(7 * 63);
    BOOST_REQUIRE(rnd::sobol_fill(*a, all).has_value());
    BOOST_REQUIRE(rnd::sobol_fill(*b, first).has_value());
    auto st = rnd::state_of(*b);
    BOOST_REQUIRE(st.has_value());
    const std::vector<std::uint64_t> words(st->words.begin(), st->words.end());
    auto c = rnd::from_state(st->kind, words);
    BOOST_REQUIRE(c.has_value());
    BOOST_REQUIRE(rnd::sobol_fill(*c, rest).has_value());
    first.insert(first.end(), rest.begin(), rest.end());
    BOOST_TEST(all == first);
    for (const double x : all) BOOST_TEST((x > 0.0 && x < 1.0));
}

BOOST_AUTO_TEST_CASE(minstd_check_value) {
    auto g = rnd::from_state(rnd::Kind::Minstd, std::vector<std::uint64_t>{1});
    BOOST_REQUIRE(g.has_value());
    uniforms(*g, 10000);
    BOOST_TEST(rnd::state_of(*g)->words == std::vector<std::uint32_t>{1043618065});
}

BOOST_AUTO_TEST_CASE(normals_pass_kolmogorov_smirnov) {
    constexpr std::size_t n = 1'000'000;
    const double critical = 1.63 / std::sqrt(static_cast<double>(n));  ///< 1% level
    for (const auto method : {rnd::NormalMethod::Inverse, rnd::NormalMethod::Ziggurat}) {
        for (auto g : {rnd::make_philox(2024, 0), rnd::make_xoshiro(2024, 0)}) {
            std::vector<double> zs(n);
            BOOST_REQUIRE(rnd::fill_normal(g, zs, method, false).has_value());
            const double d = ks_statistic(std::move(zs), [](double z) {
                return eta::runtime::special::norm_cdf(z);
            });
            BOOST_TEST_CONTEXT("method " << static_cast<int>(method) << " kind "
                               << rnd::kind_name(*rnd::kind_of(g))) {
                BOOST_TEST(d < critical);
            }
        }
    }
    auto g = rnd::make_philox(7, 0);
    BOOST_TEST(ks_statistic(uniforms(g, n), [](double u) { return u; }) < critical);
}

BOOST_AUTO_TEST_CASE(integers_are_unbiased) {
    auto g = rnd::make_philox(5, 0);
    std::vector<std::int64_t> ks(300'000);
    BOOST_REQUIRE(rnd::fill_integer(g, ks, 3).has_value());
    std::array<double, 3> counts{};
    for (const auto k : ks) {
        BOOST_REQUIRE((k >= 0 && k < 3));
        counts[static_cast<std::size_t>(k)] += 1;
    }
    double chi2 = 0.0;
    for (const double c : counts) chi2 += (c - 100'000.0) * (c - 100'000.0) / 100'000.0;
    BOOST_TEST(chi2 < 13.8);  ///< two degrees of freedom, 0.1% level

    const std::int64_t big = (std::int64_t{1} << 46) - 1;
    BOOST_REQUIRE(rnd::fill_integer(g, ks, big).has_value());
    for (const auto k : ks) BOOST_TEST((k >= 0 && k < big));
}

BOOST_AUTO_TEST_CASE(skip_lands_where_draws_would) {
    for (auto g : {rnd::make_philox(9, 4), rnd::make_xoshiro(9, 0), rnd::make_minstd(9)}) {
        auto h = g;
        uniforms(g, 12345);
        BOOST_REQUIRE(rnd::skip(h, 12345).has_value());
        BOOST_TEST(uniforms(g, 10) == uniforms(h, 10));
    }
}

BOOST_AUTO_TEST_CASE(states_round_trip) {
    for (auto g : {rnd::make_philox(-3, 11), rnd::make_xoshiro(-3, 1), rnd::make_minstd(-3)}) {
        uniforms(g, 7);
        auto st = rnd::state_of(g);
        BOOST_REQUIRE(st.has_value());
        const std::vector<std::uint64_t> words(st->words.begin(), st->words.end());
        auto h = rnd::from_state(st->kind, words);
        BOOST_REQUIRE(h.has_value());
        BOOST_TEST(uniforms(g, 10) == uniforms(*h, 10));
    }
    BOOST_TEST(!rnd::from_state(rnd::Kind::Xoshiro, std::vector<std::uint64_t>(8, 0)).has_value());
    BOOST_TEST(!rnd::from_state(rnd::Kind::Philox, std::vector<std::uint64_t>{1, 2, 3}).has_value());
    BOOST_TEST(!rnd::from_state(rnd::Kind::Philox, std::vector<std::uint64_t>{1, 2, 3, 4, 5, 1ULL << 32})
                    .has_value());
}

BOOST_AUTO_TEST_CASE(kind_of_rejects_other_bytes) {
    BOOST_TEST(!rnd::kind_of(std::vector<std::uint8_t>{}).has_value());
    BOOST_TEST(!rnd::kind_of(std::vector<std::uint8_t>(40, 7)).has_value());
    auto g = rnd::make_philox(1, 0);
    g.push_back(0);
    BOOST_TEST(!rnd::kind_of(g).has_value());
}

/// Equal steps from 1 to 4: the first normal sets W(4), the second W(2), the
/// third W(1) and the fourth W(3).
BOOST_AUTO_TEST_CASE(brownian_bridge_bisects_coarse_first) {
    const std::vector<double> times{1.0, 2.0, 3.0, 4.0};
    const double h = std::sqrt(0.5);
    const std::array<std::array<double, 4>, 4> expected{{
        {0.5, 0.5, 0.5, 0.5},
        {0.5, 0.5, -0.5, -0.5},
        {h, -h, 0.0, 0.0},
        {0.0, 0.0, h, -h},
    }};
    for (std::size_t k = 0; k < 4; ++k) {
        std::vector<double> z(4, 0.0);
        z[k] = 1.0;
        auto dw = rnd::brownian_bridge(times, z);
        BOOST_REQUIRE(dw.has_value());
        for (std::size_t i = 0; i < 4; ++i) BOOST_TEST((*dw)[i] == expected[k][i], boost::test_tools::tolerance(1e-15));
    }
}

BOOST_AUTO_TEST_CASE(secure_bytes_vary) {
    auto a = rnd::secure_bytes(64);
    auto b = rnd::secure_bytes(64);
    BOOST_REQUIRE(a.has_value() && b.has_value());
    BOOST_TEST(a->size() == 64u);
    BOOST_TEST(*a != *b);
}

/// norm_inv is our AS241; Boost's erfc_inv is the reference, over both tails
/// from 1e-300 and the middle. Against a 60-digit reference AS241 is within
/// 7.5e-16 on this grid; the bound leaves room for erfc_inv's own error.
BOOST_AUTO_TEST_CASE(norm_inv_matches_boost) {
    const auto reference = [](double p) { return -std::numbers::sqrt2 * boost::math::erfc_inv(2.0 * p); };
    double worst = 0.0;
    for (double lg = -300.0; lg < -0.302; lg += 0.0625) {
        const double p = std::pow(10.0, lg);
        for (const double x : {p, 1.0 - p, 0.5 - p / 2}) {
            if (x <= 0.0 || x >= 1.0) continue;
            const double want = reference(x);
            const double got = eta::runtime::special::norm_inv(x);
            const double rel = want == 0.0 ? std::fabs(got) : std::fabs(got - want) / std::fabs(want);
            worst = std::max(worst, rel);
            BOOST_TEST_CONTEXT("p = " << x) { BOOST_TEST(rel < 2e-15); }
        }
    }
    BOOST_TEST_MESSAGE("norm_inv: worst relative difference from erfc_inv " << worst);
    BOOST_TEST(eta::runtime::special::norm_inv(0.5) == 0.0);
    BOOST_TEST(std::isinf(eta::runtime::special::norm_inv(0.0)));
    BOOST_TEST(eta::runtime::special::norm_inv(0.0) < 0.0);
    BOOST_TEST(std::isinf(eta::runtime::special::norm_inv(1.0)));
    BOOST_TEST(std::isnan(eta::runtime::special::norm_inv(-0.1)));
    BOOST_TEST(std::isnan(eta::runtime::special::norm_inv(1.5)));
    BOOST_TEST(std::isnan(eta::runtime::special::norm_inv(std::nan(""))));
}

BOOST_AUTO_TEST_SUITE_END()
