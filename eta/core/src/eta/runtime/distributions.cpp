#include "eta/runtime/distributions.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include <boost/math/distributions/beta.hpp>
#include <boost/math/distributions/binomial.hpp>
#include <boost/math/distributions/chi_squared.hpp>
#include <boost/math/distributions/exponential.hpp>
#include <boost/math/distributions/fisher_f.hpp>
#include <boost/math/distributions/gamma.hpp>
#include <boost/math/distributions/lognormal.hpp>
#include <boost/math/distributions/non_central_chi_squared.hpp>
#include <boost/math/distributions/non_central_t.hpp>
#include <boost/math/distributions/normal.hpp>
#include <boost/math/distributions/poisson.hpp>
#include <boost/math/distributions/skew_normal.hpp>
#include <boost/math/distributions/students_t.hpp>
#include <boost/math/policies/policy.hpp>
#include <boost/math/special_functions/digamma.hpp>
#include <boost/math/special_functions/trigamma.hpp>

#include "eta/runtime/special_functions.h"

namespace eta::runtime::dist {

namespace {

namespace bm = boost::math;
namespace pol = boost::math::policies;

/// As special_functions.cpp: errors give NaN or an infinity, doubles stay
/// doubles. A discrete quantile is the smallest k with cdf(k) >= p.
using Policy = pol::policy<
    pol::domain_error<pol::errno_on_error>,
    pol::pole_error<pol::errno_on_error>,
    pol::overflow_error<pol::errno_on_error>,
    pol::evaluation_error<pol::errno_on_error>,
    pol::promote_double<false>,
    pol::discrete_quantile<pol::integer_round_up>>;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double inf = std::numeric_limits<double>::infinity();

struct Info {
    Family family;
    std::string_view name;
    std::string_view params;
    std::size_t count;
};

constexpr std::array<Info, 13> infos = {{
    {Family::Normal, "normal", "mu sigma", 2},
    {Family::Lognormal, "lognormal", "mu sigma", 2},
    {Family::StudentT, "t", "df", 1},
    {Family::ChiSquared, "chi-squared", "df", 1},
    {Family::F, "f", "df1 df2", 2},
    {Family::Gamma, "gamma", "shape scale", 2},
    {Family::Beta, "beta", "a b", 2},
    {Family::Exponential, "exponential", "rate", 1},
    {Family::Poisson, "poisson", "mean", 1},
    {Family::Binomial, "binomial", "n p", 2},
    {Family::NoncentralT, "noncentral-t", "df delta", 2},
    {Family::NoncentralChiSquared, "noncentral-chi-squared", "df lambda", 2},
    {Family::SkewNormal, "skew-normal", "location scale shape", 3},
}};

const Info& info(Family f) { return infos[static_cast<std::size_t>(f)]; }

/// Call `fn` with the Boost distribution for `f`.
template <class Fn>
double with(Family f, std::span<const double> p, Fn&& fn) {
    switch (f) {
        case Family::Normal: return fn(bm::normal_distribution<double, Policy>(p[0], p[1]));
        case Family::Lognormal: return fn(bm::lognormal_distribution<double, Policy>(p[0], p[1]));
        case Family::StudentT: return fn(bm::students_t_distribution<double, Policy>(p[0]));
        case Family::ChiSquared: return fn(bm::chi_squared_distribution<double, Policy>(p[0]));
        case Family::F: return fn(bm::fisher_f_distribution<double, Policy>(p[0], p[1]));
        case Family::Gamma: return fn(bm::gamma_distribution<double, Policy>(p[0], p[1]));
        case Family::Beta: return fn(bm::beta_distribution<double, Policy>(p[0], p[1]));
        case Family::Exponential: return fn(bm::exponential_distribution<double, Policy>(p[0]));
        case Family::Poisson: return fn(bm::poisson_distribution<double, Policy>(p[0]));
        case Family::Binomial: return fn(bm::binomial_distribution<double, Policy>(p[0], p[1]));
        case Family::NoncentralT: return fn(bm::non_central_t_distribution<double, Policy>(p[0], p[1]));
        case Family::NoncentralChiSquared:
            return fn(bm::non_central_chi_squared_distribution<double, Policy>(p[0], p[1]));
        case Family::SkewNormal: return fn(bm::skew_normal_distribution<double, Policy>(p[0], p[1], p[2]));
    }
    return nan;
}

/// Boost gives the largest double for an unbounded end of the support.
double open_end(double x) {
    if (x >= std::numeric_limits<double>::max()) return inf;
    if (x <= -std::numeric_limits<double>::max()) return -inf;
    return x;
}

/// Draws for sample(). The generator is checked first, so a draw cannot fail.
struct Draws {
    random::Bytes& g;
    double u() { return *random::uniform(g); }
    double z() { return *random::normal(g, random::NormalMethod::Inverse); }

    /// Gamma(shape, 1), by Marsaglia and Tsang (2000).
    double gamma(double shape) {
        if (shape < 1.0) {
            const double w = u();
            return gamma(shape + 1.0) * std::pow(w, 1.0 / shape);
        }
        const double d = shape - 1.0 / 3.0;
        const double c = 1.0 / std::sqrt(9.0 * d);
        for (;;) {
            const double x = z();
            double v = 1.0 + c * x;
            if (v <= 0.0) continue;
            v = v * v * v;
            const double w = u();
            if (w < 1.0 - 0.0331 * x * x * x * x) return d * v;
            if (std::log(w) < 0.5 * x * x + d * (1.0 - v + std::log(v))) return d * v;
        }
    }

    double chi_squared(double df) { return 2.0 * gamma(0.5 * df); }

    /// Inversion for a small mean, else PTRS (Hormann, 1993).
    double poisson(double mean) {
        if (mean < 10.0) {
            const double w = u();
            double p = std::exp(-mean);
            double cdf = p;
            double k = 0.0;
            while (w > cdf && p > 0.0) {
                k += 1.0;
                p *= mean / k;
                cdf += p;
            }
            return k;
        }
        const double slam = std::sqrt(mean);
        const double log_mean = std::log(mean);
        const double b = 0.931 + 2.53 * slam;
        const double a = -0.059 + 0.02483 * b;
        const double inv_alpha = 1.1239 + 1.1328 / (b - 3.4);
        const double vr = 0.9277 - 3.6224 / (b - 2.0);
        for (;;) {
            const double uu = u() - 0.5;
            const double v = u();
            const double us = 0.5 - std::fabs(uu);
            const double k = std::floor((2.0 * a / us + b) * uu + mean + 0.43);
            if (us >= 0.07 && v <= vr) return k;
            if (k < 0.0 || (us < 0.013 && v > us)) continue;
            if (std::log(v) + std::log(inv_alpha) - std::log(a / (us * us) + b)
                <= -mean + k * log_mean - special::lgamma(k + 1.0)) {
                return k;
            }
        }
    }

    /// Inversion, searching from the mode: O(sqrt(n p (1 - p))) steps.
    double binomial(double n, double p) {
        if (n == 0.0 || p == 0.0) return 0.0;
        if (p == 1.0) return n;
        if (p > 0.5) return n - binomial(n, 1.0 - p);
        const double ratio = p / (1.0 - p);
        const double m = std::min(n, std::floor((n + 1.0) * p));
        double pk = std::exp(special::lgamma(n + 1.0) - special::lgamma(m + 1.0) - special::lgamma(n - m + 1.0)
                             + m * std::log(p) + (n - m) * special::log1p(-p));
        double cdf = bm::cdf(bm::binomial_distribution<double, Policy>(n, p), m);
        double k = m;
        const double w = u();
        if (w <= cdf) {
            for (;;) {
                if (k == 0.0) return 0.0;
                const double below = cdf - pk;
                if (w > below) return k;
                pk *= k / (n - k + 1.0) / ratio;
                cdf = below;
                k -= 1.0;
            }
        }
        while (w > cdf && k < n) {
            pk *= (n - k) / (k + 1.0) * ratio;
            k += 1.0;
            cdf += pk;
        }
        return k;
    }
};

std::string need(Family f, std::string_view what) {
    return std::string(info(f).name) + " needs " + std::string(what);
}

double mean_of(std::span<const double> xs) {
    double s = 0.0;
    for (double x : xs) s += x;
    return s / static_cast<double>(xs.size());
}

/// The mean of (x - m)^2, dividing by n.
double central_second(std::span<const double> xs, double m) {
    double s = 0.0;
    for (double x : xs) s += (x - m) * (x - m);
    return s / static_cast<double>(xs.size());
}

} // namespace

std::optional<Family> family_from_name(std::string_view name) {
    for (const auto& i : infos)
        if (i.name == name) return i.family;
    return std::nullopt;
}

std::string_view family_name(Family f) { return info(f).name; }
std::string_view parameter_names(Family f) { return info(f).params; }
std::size_t parameter_count(Family f) { return info(f).count; }
bool is_discrete(Family f) { return f == Family::Poisson || f == Family::Binomial; }

std::string family_names() {
    std::string out;
    for (const auto& i : infos) out += (out.empty() ? "" : ", ") + std::string(i.name);
    return out;
}

std::optional<std::string> check(Family f, std::span<const double> p) {
    if (p.size() != parameter_count(f)) {
        return std::string(family_name(f)) + " takes " + std::to_string(parameter_count(f))
            + (parameter_count(f) == 1 ? " parameter: " : " parameters: ") + std::string(parameter_names(f));
    }
    for (double x : p)
        if (!std::isfinite(x)) return std::string(family_name(f)) + " needs finite parameters";
    switch (f) {
        case Family::Normal:
        case Family::Lognormal:
            if (p[1] <= 0.0) return need(f, "sigma > 0");
            break;
        case Family::StudentT:
        case Family::ChiSquared:
            if (p[0] <= 0.0) return need(f, "df > 0");
            break;
        case Family::F:
            if (p[0] <= 0.0 || p[1] <= 0.0) return need(f, "df1 > 0 and df2 > 0");
            break;
        case Family::Gamma:
            if (p[0] <= 0.0 || p[1] <= 0.0) return need(f, "shape > 0 and scale > 0");
            break;
        case Family::Beta:
            if (p[0] <= 0.0 || p[1] <= 0.0) return need(f, "a > 0 and b > 0");
            break;
        case Family::Exponential:
            if (p[0] <= 0.0) return need(f, "rate > 0");
            break;
        case Family::Poisson:
            if (p[0] <= 0.0) return need(f, "mean > 0");
            break;
        case Family::Binomial:
            if (p[0] < 0.0 || p[0] != std::floor(p[0])) return need(f, "n a whole number >= 0");
            if (p[1] < 0.0 || p[1] > 1.0) return need(f, "0 <= p <= 1");
            break;
        case Family::NoncentralT:
            if (p[0] <= 0.0) return need(f, "df > 0");
            break;
        case Family::NoncentralChiSquared:
            if (p[0] <= 0.0 || p[1] < 0.0) return need(f, "df > 0 and lambda >= 0");
            break;
        case Family::SkewNormal:
            if (p[1] <= 0.0) return need(f, "scale > 0");
            break;
    }
    return std::nullopt;
}

double pdf(Family f, std::span<const double> p, double x) {
    if (std::isnan(x)) return nan;
    if (is_discrete(f) && x != std::floor(x)) return 0.0;
    return with(f, p, [x](const auto& d) {
        const auto range = bm::support(d);
        if (x < range.first || x > range.second) return 0.0;
        return bm::pdf(d, x);
    });
}

double cdf(Family f, std::span<const double> p, double x) {
    if (std::isnan(x)) return nan;
    if (is_discrete(f)) x = std::floor(x);
    return with(f, p, [x](const auto& d) {
        const auto range = bm::support(d);
        if (x < range.first) return 0.0;
        if (x >= range.second) return 1.0;
        return bm::cdf(d, x);
    });
}

double survival(Family f, std::span<const double> p, double x) {
    if (std::isnan(x)) return nan;
    if (is_discrete(f)) x = std::floor(x);
    return with(f, p, [x](const auto& d) {
        const auto range = bm::support(d);
        if (x < range.first) return 1.0;
        if (x >= range.second) return 0.0;
        return bm::cdf(bm::complement(d, x));
    });
}

double quantile(Family f, std::span<const double> p, double prob) {
    if (!(prob >= 0.0 && prob <= 1.0)) return nan;
    return with(f, p, [prob](const auto& d) {
        const auto range = bm::support(d);
        if (prob == 0.0) return open_end(range.first);
        if (prob == 1.0) return open_end(range.second);
        return bm::quantile(d, prob);
    });
}

double mean(Family f, std::span<const double> p) {
    return with(f, p, [](const auto& d) { return bm::mean(d); });
}

double variance(Family f, std::span<const double> p) {
    return with(f, p, [](const auto& d) { return bm::variance(d); });
}

std::expected<double, std::string> sample(Family f, std::span<const double> p, random::Bytes& g) {
    const auto kind = random::kind_of(g);
    if (!kind) return std::unexpected(std::string("not a random generator"));
    if (*kind == random::Kind::Sobol) {
        return std::unexpected(std::string("a Sobol sequence gives points, not draws; use random:sobol-next!"));
    }
    Draws d{g};
    switch (f) {
        case Family::Normal: return p[0] + p[1] * d.z();
        case Family::Lognormal: return std::exp(p[0] + p[1] * d.z());
        case Family::StudentT: return d.z() / std::sqrt(d.chi_squared(p[0]) / p[0]);
        case Family::ChiSquared: return d.chi_squared(p[0]);
        case Family::F: {
            const double a = d.chi_squared(p[0]) / p[0];
            return a / (d.chi_squared(p[1]) / p[1]);
        }
        case Family::Gamma: return p[1] * d.gamma(p[0]);
        case Family::Beta: {
            const double x = d.gamma(p[0]);
            return x / (x + d.gamma(p[1]));
        }
        case Family::Exponential: return -std::log(d.u()) / p[0];
        case Family::Poisson: return d.poisson(p[0]);
        case Family::Binomial: return d.binomial(p[0], p[1]);
        case Family::NoncentralT: {
            const double x = d.z() + p[1];
            return x / std::sqrt(d.chi_squared(p[0]) / p[0]);
        }
        case Family::NoncentralChiSquared: {
            const double n = p[1] > 0.0 ? d.poisson(0.5 * p[1]) : 0.0;
            return d.chi_squared(p[0] + 2.0 * n);
        }
        case Family::SkewNormal: {
            const double delta = p[2] / std::sqrt(1.0 + p[2] * p[2]);
            const double a = std::fabs(d.z());
            return p[0] + p[1] * (delta * a + std::sqrt(1.0 - delta * delta) * d.z());
        }
    }
    return nan;
}

std::string fit_family_names() { return "normal, lognormal, exponential, gamma, beta, poisson"; }

std::expected<std::vector<double>, std::string> fit(Family f, std::span<const double> xs) {
    const auto n = xs.size();
    const auto all = [&](auto pred) { return std::all_of(xs.begin(), xs.end(), pred); };
    const std::string name(family_name(f));
    if (n < 2) return std::unexpected(name + " needs at least 2 values to fit");

    switch (f) {
        case Family::Normal: {
            const double m = mean_of(xs);
            const double v = central_second(xs, m);
            if (v <= 0.0) return std::unexpected(std::string("the values do not vary"));
            return std::vector<double>{m, std::sqrt(v)};
        }
        case Family::Lognormal: {
            if (!all([](double x) { return x > 0.0; })) return std::unexpected(name + " needs values > 0");
            std::vector<double> logs(n);
            std::transform(xs.begin(), xs.end(), logs.begin(), [](double x) { return std::log(x); });
            const double m = mean_of(logs);
            const double v = central_second(logs, m);
            if (v <= 0.0) return std::unexpected(std::string("the values do not vary"));
            return std::vector<double>{m, std::sqrt(v)};
        }
        case Family::Exponential: {
            if (!all([](double x) { return x >= 0.0; })) return std::unexpected(name + " needs values >= 0");
            const double m = mean_of(xs);
            if (m <= 0.0) return std::unexpected(name + " needs a positive mean");
            return std::vector<double>{1.0 / m};
        }
        case Family::Gamma: {
            if (!all([](double x) { return x > 0.0; })) return std::unexpected(name + " needs values > 0");
            const double m = mean_of(xs);
            double mean_log = 0.0;
            for (double x : xs) mean_log += std::log(x);
            mean_log /= static_cast<double>(n);
            const double s = std::log(m) - mean_log;
            if (!(s > 0.0)) return std::unexpected(std::string("the values do not vary"));
            /// Newton on log(k) - digamma(k) = s, from Minka's approximation.
            double k = (3.0 - s + std::sqrt((s - 3.0) * (s - 3.0) + 24.0 * s)) / (12.0 * s);
            for (int i = 0; i < 100; ++i) {
                const double step = (std::log(k) - bm::digamma(k, Policy()) - s)
                                  / (1.0 / k - bm::trigamma(k, Policy()));
                k = std::max(k - step, 0.5 * k);
                if (std::fabs(step) <= 1e-14 * k) break;
            }
            return std::vector<double>{k, m / k};
        }
        case Family::Beta: {
            if (!all([](double x) { return x > 0.0 && x < 1.0; })) {
                return std::unexpected(name + " needs values between 0 and 1");
            }
            const double m = mean_of(xs);
            const double v = central_second(xs, m);
            if (v <= 0.0) return std::unexpected(std::string("the values do not vary"));
            if (v >= m * (1.0 - m)) return std::unexpected(name + ": the variance is too large for a beta");
            const double common = m * (1.0 - m) / v - 1.0;
            return std::vector<double>{m * common, (1.0 - m) * common};
        }
        case Family::Poisson: {
            if (!all([](double x) { return x >= 0.0 && x == std::floor(x); })) {
                return std::unexpected(name + " needs whole numbers >= 0");
            }
            const double m = mean_of(xs);
            if (m <= 0.0) return std::unexpected(name + " needs a positive mean");
            return std::vector<double>{m};
        }
        default:
            return std::unexpected("cannot fit " + name + "; the families it fits are " + fit_family_names());
    }
}

/// Numerical Recipes' two series for Q_KS, each used where it converges fast.
double kolmogorov_survival(double lambda) {
    if (!(lambda > 0.0)) return 1.0;
    if (lambda < 1.18) {
        const double y = std::exp(-std::numbers::pi * std::numbers::pi / (8.0 * lambda * lambda));
        const double cdf = std::sqrt(2.0 * std::numbers::pi) / lambda
                         * (y + std::pow(y, 9.0) + std::pow(y, 25.0) + std::pow(y, 49.0));
        return std::clamp(1.0 - cdf, 0.0, 1.0);
    }
    const double x = std::exp(-2.0 * lambda * lambda);
    return std::clamp(2.0 * (x - std::pow(x, 4.0) + std::pow(x, 9.0)), 0.0, 1.0);
}

} ///< namespace eta::runtime::dist

namespace eta::runtime::stats {

namespace {
    using StudentT = boost::math::students_t_distribution<double, eta::runtime::dist::Policy>;
}

double t_cdf(double t, double df) {
    if (std::isnan(t) || !(df > 0.0)) return std::numeric_limits<double>::quiet_NaN();
    if (std::isinf(t)) return t > 0.0 ? 1.0 : 0.0;
    return boost::math::cdf(StudentT(df), t);
}

double t_quantile(double p, double df) {
    if (!(p >= 0.0 && p <= 1.0) || !(df > 0.0)) return std::numeric_limits<double>::quiet_NaN();
    if (p == 0.0) return -std::numeric_limits<double>::infinity();
    if (p == 1.0) return std::numeric_limits<double>::infinity();
    return boost::math::quantile(StudentT(df), p);
}

double t_pvalue_two_tailed(double t, double df) { return 2.0 * t_cdf(-std::fabs(t), df); }

double normal_quantile(double p) { return special::norm_inv(p); }

} ///< namespace eta::runtime::stats
