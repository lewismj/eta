#pragma once

/**
 * @file distributions.h
 * @brief Probability distributions for std.stats: density, CDF, quantile,
 * moments, sampling with a std.random generator, and fitting to data.
 *
 * Evaluation is Boost.Math, in distributions.cpp, so this header needs no
 * Boost. Errors follow special_functions.h: a value outside a function's
 * domain gives NaN, not an exception. Parameters are checked once, by
 * check(); the other functions assume they are valid.
 *
 * Sampling is exact and takes its uniforms and normals from random_engines.h,
 * so a seed gives the same draws on every platform (up to the last bit of log
 * and exp): inverse CDF or a transformation for most families,
 * Marsaglia-Tsang for gamma (and so chi-squared, t, F and beta), PTRS for
 * Poisson with a mean of 10 or more, and inversion from the mode for binomial.
 */

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "eta/runtime/random_engines.h"

namespace eta::runtime::dist {

enum class Family : unsigned char {
    Normal,                 ///< mu sigma
    Lognormal,              ///< mu sigma, of the logarithm
    StudentT,               ///< df
    ChiSquared,             ///< df
    F,                      ///< df1 df2
    Gamma,                  ///< shape scale
    Beta,                   ///< a b
    Exponential,            ///< rate
    Poisson,                ///< mean
    Binomial,               ///< n p
    NoncentralT,            ///< df delta
    NoncentralChiSquared,   ///< df lambda
    SkewNormal,             ///< location scale shape
};

std::optional<Family> family_from_name(std::string_view name);
std::string_view family_name(Family f);
/// Every family's name, for error messages: "normal, lognormal, ...".
std::string family_names();
/// The parameters' names, such as "mu sigma".
std::string_view parameter_names(Family f);
std::size_t parameter_count(Family f);
bool is_discrete(Family f);

/// Why the parameters are not valid for the family, or nothing when they are.
std::optional<std::string> check(Family f, std::span<const double> params);

/// Density (probability mass for Poisson and binomial; 0 off the integers).
double pdf(Family f, std::span<const double> params, double x);
double cdf(Family f, std::span<const double> params, double x);
/// 1 - cdf, accurate in the upper tail.
double survival(Family f, std::span<const double> params, double x);
/// The smallest x with cdf(x) >= p; NaN outside [0, 1].
double quantile(Family f, std::span<const double> params, double p);
/// NaN where the moment does not exist (a t mean with df <= 1).
double mean(Family f, std::span<const double> params);
double variance(Family f, std::span<const double> params);

/// One draw, using `g` (any generator but a Sobol sequence).
std::expected<double, std::string> sample(Family f, std::span<const double> params, random::Bytes& g);

/// Parameters fitted to `xs` (cleaned of missing values): maximum likelihood
/// for normal, lognormal, exponential, gamma and Poisson; method of moments
/// for beta. Other families cannot be fitted.
std::expected<std::vector<double>, std::string> fit(Family f, std::span<const double> xs);
/// The families fit() takes: "normal, lognormal, ...".
std::string fit_family_names();

/// Kolmogorov's limiting distribution: P(sqrt(n) D > lambda).
double kolmogorov_survival(double lambda);

} ///< namespace eta::runtime::dist

namespace eta::runtime::stats {

/// Student's t CDF, quantile and two-sided p-value, and the standard normal
/// quantile (-inf at 0, +inf at 1), on Boost.Math.
double t_cdf(double t, double df);
double t_quantile(double p, double df);
double t_pvalue_two_tailed(double t, double df);
double normal_quantile(double p);

} ///< namespace eta::runtime::stats
