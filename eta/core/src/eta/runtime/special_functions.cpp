#include "eta/runtime/special_functions.h"

#include <cmath>
#include <limits>

#include <boost/math/policies/policy.hpp>
#include <boost/math/special_functions/beta.hpp>
#include <boost/math/special_functions/digamma.hpp>
#include <boost/math/special_functions/trigamma.hpp>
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

namespace {
    /// p[0] + p[1] x + ... + p[7] x^7.
    double poly7(const double (&p)[8], double x) {
        double s = p[7];
        for (int i = 6; i >= 0; --i) s = s * x + p[i];
        return s;
    }
}

/// Wichura's AS241 (PPND16, Applied Statistics 37, 1988): rational
/// approximations accurate to about 1e-16, several times faster than erfc_inv.
double norm_inv(double p) {
    if (!(p >= 0.0 && p <= 1.0)) return std::numeric_limits<double>::quiet_NaN();
    if (p == 0.0) return -std::numeric_limits<double>::infinity();
    if (p == 1.0) return std::numeric_limits<double>::infinity();

    static constexpr double a[8] = {
        3.3871328727963666080e0, 1.3314166789178437745e+2, 1.9715909503065514427e+3,
        1.3731693765509461125e+4, 4.5921953931549871457e+4, 6.7265770927008700853e+4,
        3.3430575583588128105e+4, 2.5090809287301226727e+3};
    static constexpr double b[8] = {
        1.0, 4.2313330701600911252e+1, 6.8718700749205790830e+2,
        5.3941960214247511077e+3, 2.1213794301586595867e+4, 3.9307895800092710610e+4,
        2.8729085735721942674e+4, 5.2264952788528545610e+3};
    static constexpr double c[8] = {
        1.42343711074968357734e0, 4.63033784615654529590e0, 5.76949722146069140550e0,
        3.64784832476320460504e0, 1.27045825245236838258e0, 2.41780725177450611770e-1,
        2.27238449892691845833e-2, 7.74545014278341407640e-4};
    static constexpr double d[8] = {
        1.0, 2.05319162663775882187e0, 1.67638483018380384940e0,
        6.89767334985100004550e-1, 1.48103976427480074590e-1, 1.51986665636164571966e-2,
        5.47593808499534494600e-4, 1.05075007164441684324e-9};
    static constexpr double e[8] = {
        6.65790464350110377720e0, 5.46378491116411436990e0, 1.78482653991729133580e0,
        2.96560571828504891230e-1, 2.65321895265761230930e-2, 1.24266094738807843860e-3,
        2.71155556874348757815e-5, 2.01033439929228813265e-7};
    static constexpr double f[8] = {
        1.0, 5.99832206555887937690e-1, 1.36929880922735805310e-1,
        1.48753612908506148525e-2, 7.86869131145613259100e-4, 1.84631831751005468180e-5,
        1.42151175831644588870e-7, 2.04426310338993978564e-15};

    const double q = p - 0.5;
    if (std::fabs(q) <= 0.425) {
        const double r = 0.180625 - q * q;
        return q * poly7(a, r) / poly7(b, r);
    }
    double r = std::sqrt(-std::log(q < 0.0 ? p : 1.0 - p));
    double x;
    if (r <= 5.0) {
        r -= 1.6;
        x = poly7(c, r) / poly7(d, r);
    } else {
        r -= 5.0;
        x = poly7(e, r) / poly7(f, r);
    }
    return q < 0.0 ? -x : x;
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
double trigamma(double x) { return boost::math::trigamma(x, Policy()); }
double beta(double a, double b) { return boost::math::beta(a, b, Policy()); }

double gamma_p(double a, double x) { return boost::math::gamma_p(a, x, Policy()); }
double gamma_q(double a, double x) { return boost::math::gamma_q(a, x, Policy()); }

double beta_inc(double a, double b, double x) { return boost::math::ibeta(a, b, x, Policy()); }

} ///< namespace eta::runtime::special
