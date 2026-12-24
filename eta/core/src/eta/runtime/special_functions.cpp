#include "eta/runtime/special_functions.h"

#include <cmath>
#include <limits>

#include <boost/math/policies/policy.hpp>
#include <boost/math/special_functions/beta.hpp>
#include <boost/math/special_functions/digamma.hpp>
#include <boost/math/special_functions/erf.hpp>
#include <boost/math/special_functions/expm1.hpp>
#include <boost/math/special_functions/gamma.hpp>
#include <boost/math/special_functions/log1p.hpp>

namespace eta::runtime::special {

namespace {
    namespace pol = boost::math::policies;
    using Policy = pol::policy<
        pol::domain_error<pol::errno_on_error>,
        pol::pole_error<pol::errno_on_error>,
        pol::overflow_error<pol::errno_on_error>,
        pol::evaluation_error<pol::errno_on_error>,
        pol::promote_double<false>>;
}

double erf(double x)     { return boost::math::erf(x, Policy()); }
double erfc(double x)    { return boost::math::erfc(x, Policy()); }
double erf_inv(double x) { return boost::math::erf_inv(x, Policy()); }

double norm_cdf(double x) { return 0.5 * erfc(-x / std::numbers::sqrt2); }

double norm_inv(double p) {
    return -std::numbers::sqrt2 * boost::math::erfc_inv(2.0 * p, Policy());
}

double log1p(double x)   { return boost::math::log1p(x, Policy()); }
double expm1(double x)   { return boost::math::expm1(x, Policy()); }

/// Poles as in C: lgamma is +inf at 0 and the negative integers, tgamma is
/// +-inf at +-0 (and NaN at the negative integers, from Boost).
double lgamma(double x) {
    if (x <= 0.0 && x == std::floor(x)) return std::numeric_limits<double>::infinity();
    return boost::math::lgamma(x, Policy());
}

double tgamma(double x) {
    if (x == 0.0) return std::copysign(std::numeric_limits<double>::infinity(), x);
    return boost::math::tgamma(x, Policy());
}

double digamma(double x) { return boost::math::digamma(x, Policy()); }
double beta(double a, double b) { return boost::math::beta(a, b, Policy()); }

double gamma_p(double a, double x) { return boost::math::gamma_p(a, x, Policy()); }
double gamma_q(double a, double x) { return boost::math::gamma_q(a, x, Policy()); }

double beta_inc(double a, double b, double x) { return boost::math::ibeta(a, b, x, Policy()); }

} ///< namespace eta::runtime::special
