#pragma once

/**
 * @file special_functions.h
 * @brief Special functions for std.math and their tape rules.
 *
 * Implemented on Boost.Math in special_functions.cpp, so this header (which
 * the tape, and through it most of the SDK, includes) needs no Boost.Math.
 *
 * Errors follow C rather than throwing: overflow and the poles of lgamma
 * and tgamma give an infinity, other domain errors and poles NaN. Doubles
 * are not promoted to long double, so results are the same on Windows
 * (where long double is double) and Linux.
 */

#include <cmath>
#include <numbers>

namespace eta::runtime::special {

double erf(double x);
double erfc(double x);
double erf_inv(double x);

/// Standard normal density.
inline double norm_pdf(double x) {
    return std::exp(-0.5 * x * x) / std::sqrt(2.0 * std::numbers::pi);
}

/// Standard normal CDF, through erfc so the lower tail keeps its precision.
double norm_cdf(double x);

/// Inverse standard normal CDF, by Wichura's AS241 (about 1e-16 relative):
/// -inf at 0, +inf at 1, NaN outside [0, 1].
double norm_inv(double p);

double log1p(double x);
double expm1(double x);
inline double tanh(double x) { return std::tanh(x); }
double lgamma(double x);
double tgamma(double x);
double digamma(double x);
double trigamma(double x);
double beta(double a, double b);

/// Regularised lower and upper incomplete gamma, P(a, x) and Q(a, x).
double gamma_p(double a, double x);
double gamma_q(double a, double x);

/// Regularised incomplete beta I_x(a, b).
double beta_inc(double a, double b, double x);

} ///< namespace eta::runtime::special
