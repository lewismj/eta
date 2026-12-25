#pragma once

/**
 * @file linalg_primitives.h
 * @brief Eigen-backed dense linear algebra for std.linalg.
 *
 * A matrix is a vector (or list) of rows, each row a vector or list of
 * numbers; results are vectors of row vectors, the representation
 * std.linalg and its callers use. A right-hand side may also be a plain
 * vector of numbers, giving a vector back.
 *
 *   %linalg-mul      (a b)  product
 *   %linalg-solve    (a b)  a x = b by LU with partial pivoting; #f when a
 *                           is singular (a pivot below 1e-12 in size)
 *   %linalg-inverse  (a)    inverse, or #f when singular (same test)
 *   %linalg-cholesky (a)    lower-triangular L with a = L L^T, or #f when a
 *                           is not positive definite
 *   %linalg-lstsq    (a b)  least squares by column-pivoted QR
 *   %linalg-det      (a)    determinant
 *   %linalg-expm     (a)    matrix exponential (scaling and squaring
 *                           with Pade approximants, Higham 2005; plain
 *                           Eigen/Dense, no unsupported modules)
 *   %linalg-qp       (q c lo hi total)  the x minimising x'Qx/2 + c'x with
 *                           sum x = total and lo <= x <= hi; #f when there
 *                           is no such x or Q is not positive definite
 *   %linalg-dot      (a b)  inner product
 *   %linalg-axpy     (s x y)  y + s x
 *   %linalg-times    (a b)  entry by entry product
 *   %linalg-gram     (x w)  X'X, or X' diag(w) X; w is #f for none
 *   %linalg-cumsum   (a)    running totals
 *   %linalg-ranks    (a)    ranks from 0, equal values sharing their mean
 *   %linalg-spearman (a b)  correlation of those ranks; 0 when one side
 *                           does not vary
 *
 * Registered by register_stats_primitives, after %stats-ols-multi (the
 * order must match builtin_specs_seed.h).
 */

#include "eta/runtime/primitive_runtime.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <expected>
#include <numeric>
#include <optional>
#include <span>
#include <utility>
#include <string>
#include <vector>

#include <Eigen/Dense>

#include <eta/runtime/builtin_env.h>
#include <eta/runtime/error.h>
#include <eta/runtime/factory.h>
#include <eta/runtime/memory/heap.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/numeric_value.h>
#include <eta/runtime/stats_extract.h>
#include <eta/runtime/types/types.h>

namespace eta::linalg_bindings {

using namespace eta::runtime;
using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::factory;
using namespace eta::runtime::error;
using Args = std::span<const LispVal>;

/// Pivots smaller than this make a matrix singular, as in the Eta-level
/// Gauss-Jordan elimination std.linalg replaces.
inline constexpr double kSingularPivot = 1e-12;

inline RuntimeError linalg_error(const std::string& msg) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, msg}};
}

/// The elements of a vector or proper list, in order.
inline std::expected<std::vector<LispVal>, RuntimeError>
sequence_elements(Heap& heap, LispVal v, const char* who) {
    std::vector<LispVal> out;
    if (v == Nil) return out;
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject)
        return std::unexpected(linalg_error(std::string(who) + ": expected a vector or list"));
    if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(v))) {
        out = vec->elements;
        return out;
    }
    LispVal cur = v;
    while (cur != Nil) {
        if (!ops::is_boxed(cur) || ops::tag(cur) != Tag::HeapObject)
            return std::unexpected(linalg_error(std::string(who) + ": expected a proper list"));
        auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(cur));
        if (!cons) return std::unexpected(linalg_error(std::string(who) + ": expected a vector or list"));
        out.push_back(cons->car);
        cur = cons->cdr;
    }
    return out;
}

/// Is v a flat sequence of numbers (a vector right-hand side) rather than
/// a sequence of rows? An empty sequence counts as flat.
inline bool is_flat_numeric(Heap& heap, LispVal v) {
    auto elems = sequence_elements(heap, v, "linalg");
    if (!elems || elems->empty()) return true;
    return classify_numeric((*elems)[0], heap).is_valid();
}

/// A matrix from a sequence of rows.
inline std::expected<Eigen::MatrixXd, RuntimeError>
to_matrix(Heap& heap, LispVal v, const char* who) {
    auto rows = sequence_elements(heap, v, who);
    if (!rows) return std::unexpected(rows.error());
    const auto n = static_cast<Eigen::Index>(rows->size());
    if (n == 0) return Eigen::MatrixXd(0, 0);
    Eigen::MatrixXd m;
    for (Eigen::Index i = 0; i < n; ++i) {
        auto row = stats::to_eigen(heap, (*rows)[static_cast<std::size_t>(i)], who);
        if (!row) return std::unexpected(row.error());
        if (i == 0) m.resize(n, row->size());
        else if (row->size() != m.cols())
            return std::unexpected(linalg_error(std::string(who) + ": rows of different lengths"));
        m.row(i) = row->transpose();
    }
    return m;
}

inline std::expected<LispVal, RuntimeError>
vector_value(Heap& heap, const Eigen::VectorXd& v) {
    std::vector<LispVal> elems;
    elems.reserve(static_cast<std::size_t>(v.size()));
    for (Eigen::Index i = 0; i < v.size(); ++i) {
        auto enc = ops::encode(v(i));
        if (!enc) return std::unexpected(linalg_error("linalg: failed to encode double"));
        elems.push_back(*enc);
    }
    return make_vector(heap, std::move(elems));
}

/// A vector of row vectors.
inline std::expected<LispVal, RuntimeError>
matrix_value(Heap& heap, const Eigen::MatrixXd& m) {
    /// Row vectors are held only in `rows` while the next one allocates.
    auto roots = heap.make_external_root_frame();
    std::vector<LispVal> rows;
    rows.reserve(static_cast<std::size_t>(m.rows()));
    for (Eigen::Index i = 0; i < m.rows(); ++i) {
        auto row = vector_value(heap, m.row(i).transpose());
        if (!row) return std::unexpected(row.error());
        roots.push(*row);
        rows.push_back(*row);
    }
    return make_vector(heap, std::move(rows));
}

/// A right-hand side: (matrix, was-a-flat-vector).
inline std::expected<std::pair<Eigen::MatrixXd, bool>, RuntimeError>
rhs_matrix(Heap& heap, LispVal v, const char* who) {
    if (is_flat_numeric(heap, v)) {
        auto vec = stats::to_eigen(heap, v, who);
        if (!vec) return std::unexpected(vec.error());
        Eigen::MatrixXd m = *vec;
        return std::make_pair(std::move(m), true);
    }
    auto m = to_matrix(heap, v, who);
    if (!m) return std::unexpected(m.error());
    return std::make_pair(std::move(*m), false);
}

inline std::expected<LispVal, RuntimeError>
rhs_value(Heap& heap, const Eigen::MatrixXd& x, bool flat) {
    if (flat) return vector_value(heap, x.col(0));
    return matrix_value(heap, x);
}

inline std::expected<Eigen::MatrixXd, RuntimeError>
square_matrix(Heap& heap, LispVal v, const char* who) {
    auto m = to_matrix(heap, v, who);
    if (!m) return std::unexpected(m.error());
    if (m->rows() != m->cols())
        return std::unexpected(linalg_error(std::string(who) + ": matrix must be square"));
    return m;
}

inline bool lu_singular(const Eigen::PartialPivLU<Eigen::MatrixXd>& lu) {
    const auto& d = lu.matrixLU().diagonal();
    for (Eigen::Index i = 0; i < d.size(); ++i)
        if (!(std::abs(d(i)) >= kSingularPivot)) return true;   // also catches NaN
    return false;
}

/**
 * Matrix exponential by scaling and squaring (N. J. Higham, "The scaling
 * and squaring method for the matrix exponential revisited", SIAM J.
 * Matrix Anal. Appl. 26(4), 2005, Algorithm 2.3), the method of MATLAB's
 * expm and SciPy's expm: the [m/m] Pade approximant for the smallest m in
 * {3, 5, 7, 9} whose bound theta_m covers the 1-norm, else m = 13 after
 * scaling by 2^-s, squared back s times. Backward error at most the unit
 * roundoff in exact arithmetic.
 */
inline Eigen::MatrixXd expm_pade(const Eigen::MatrixXd& a0) {
    using Eigen::MatrixXd;
    const Eigen::Index n = a0.rows();
    const MatrixXd ident = MatrixXd::Identity(n, n);

    // theta_m: the largest 1-norm for which the [m/m] approximant is
    // accurate to the unit roundoff (Higham 2005, Table 2.3).
    constexpr std::array<double, 4> theta = {
        1.495585217958292e-2, 2.539398330063230e-1, 9.504178996162932e-1, 2.097847961257068e0};
    constexpr double theta13 = 5.371920351148152e0;
    // Pade coefficients b_0 .. b_m.
    static const std::array<std::vector<double>, 4> b_low = {{
        {120.0, 60.0, 12.0, 1.0},
        {30240.0, 15120.0, 3360.0, 420.0, 30.0, 1.0},
        {17297280.0, 8648640.0, 1995840.0, 277200.0, 25200.0, 1512.0, 56.0, 1.0},
        {17643225600.0, 8821612800.0, 2075673600.0, 302702400.0, 30270240.0, 2162160.0, 110880.0,
         3960.0, 90.0, 1.0},
    }};
    constexpr std::array<double, 14> b13 = {
        64764752532480000.0, 32382376266240000.0, 7771770303897600.0, 1187353796428800.0,
        129060195264000.0,   10559470521600.0,    670442572800.0,    33522128640.0,
        1323241920.0,        40840800.0,          960960.0,          16380.0,
        182.0,               1.0};

    // (V - U)^-1 (V + U) with U the odd part, V the even part.
    auto finish = [](const MatrixXd& u, const MatrixXd& v) -> MatrixXd {
        return (v - u).partialPivLu().solve(v + u);
    };

    const double norm1 = a0.cwiseAbs().colwise().sum().maxCoeff();
    for (std::size_t k = 0; k < theta.size(); ++k) {
        if (norm1 <= theta[k]) {
            const auto& b = b_low[k];
            const int m = static_cast<int>(b.size()) - 1;      // 3, 5, 7, 9
            const MatrixXd a2 = a0 * a0;
            MatrixXd power = ident;                             // A^(2j)
            MatrixXd u_inner = b[1] * ident;
            MatrixXd v = b[0] * ident;
            for (int j = 1; 2 * j <= m; ++j) {
                power = power * a2;
                v += b[static_cast<std::size_t>(2 * j)] * power;
                if (2 * j + 1 <= m) u_inner += b[static_cast<std::size_t>(2 * j + 1)] * power;
            }
            return finish(a0 * u_inner, v);
        }
    }

    const int s = std::max(0, static_cast<int>(std::ceil(std::log2(norm1 / theta13))));
    const MatrixXd a = a0 / std::ldexp(1.0, s);
    const MatrixXd a2 = a * a;
    const MatrixXd a4 = a2 * a2;
    const MatrixXd a6 = a4 * a2;
    const MatrixXd u = a * (a6 * (b13[13] * a6 + b13[11] * a4 + b13[9] * a2)
                            + b13[7] * a6 + b13[5] * a4 + b13[3] * a2 + b13[1] * ident);
    const MatrixXd v = a6 * (b13[12] * a6 + b13[10] * a4 + b13[8] * a2)
                       + b13[6] * a6 + b13[4] * a4 + b13[2] * a2 + b13[0] * ident;
    MatrixXd r = finish(u, v);
    for (int i = 0; i < s; ++i) r = r * r;
    return r;
}

enum class QpStatus : std::uint8_t { Optimal, Infeasible, NotConvex, NoConvergence };

struct QpResult {
    QpStatus status{QpStatus::Infeasible};
    Eigen::VectorXd x;
};

/**
 * Minimise x'Qx/2 + c'x subject to sum x = total and lo <= x <= hi, with Q
 * symmetric positive definite and finite bounds: long-only portfolios,
 * mixtures and the like.
 *
 * A primal active-set method. Each variable is free or held at a bound.
 * The free ones are moved to their optimum given the rest, by Cholesky on
 * their block of Q: p = u - m v with Q u = -g, Q v = 1 and m chosen so that
 * the total does not change. If a bound is in the way, go as far as it and
 * hold that variable there. Otherwise compare what the held variables would
 * gain by moving: while some pair (one that may rise, one that may fall)
 * gains, release both; when none does, the Karush-Kuhn-Tucker conditions
 * hold and x is the optimum, which is unique. The work per step depends on
 * the free variables only, unlike the general solver in clp/qp_solver.cpp.
 */
inline QpResult box_budget_qp(const Eigen::MatrixXd& q0, const Eigen::VectorXd& c,
                              const Eigen::VectorXd& lo, const Eigen::VectorXd& hi,
                              const double total) {
    using Eigen::Index;
    using Eigen::VectorXd;
    enum class At : std::uint8_t { Free, Low, High, Fixed };

    const Index n = c.size();
    const double scale = std::max({1.0, std::abs(total), lo.cwiseAbs().sum(), hi.cwiseAbs().sum()});
    const double slack = 1e-12 * scale;
    if ((lo.array() > hi.array()).any() || lo.sum() > total + slack || hi.sum() < total - slack)
        return {};

    const Eigen::MatrixXd q = 0.5 * (q0 + q0.transpose());

    /// Start the same fraction of the way between every pair of bounds.
    const double width = (hi - lo).sum();
    const double part = width > 0.0 ? std::clamp((total - lo.sum()) / width, 0.0, 1.0) : 0.0;
    VectorXd x = lo + part * (hi - lo);
    std::vector<At> at(static_cast<std::size_t>(n), At::Free);
    for (Index i = 0; i < n; ++i) {
        auto& a = at[static_cast<std::size_t>(i)];
        if (lo(i) == hi(i)) a = At::Fixed;
        else if (x(i) <= lo(i)) a = At::Low;
        else if (x(i) >= hi(i)) a = At::High;
    }

    std::vector<Index> loose;
    loose.reserve(static_cast<std::size_t>(n));
    const std::size_t limit = 200 + 50 * static_cast<std::size_t>(n);
    for (std::size_t iter = 0; iter < limit; ++iter) {
        loose.clear();
        for (Index i = 0; i < n; ++i)
            if (at[static_cast<std::size_t>(i)] == At::Free) loose.push_back(i);
        VectorXd g = q * x + c;

        if (loose.size() > 1) {
            const Eigen::LLT<Eigen::MatrixXd> llt(q(loose, loose));
            if (llt.info() != Eigen::Success) return {.status = QpStatus::NotConvex, .x = {}};
            const VectorXd u = llt.solve(-g(loose));
            const VectorXd v = llt.solve(VectorXd::Ones(static_cast<Index>(loose.size())));
            const VectorXd p = u - (u.sum() / v.sum()) * v;
            if (!p.allFinite()) return {.status = QpStatus::NotConvex, .x = {}};

            double step = 1.0;
            std::optional<std::size_t> hit;
            for (std::size_t k = 0; k < loose.size(); ++k) {
                const Index i = loose[k];
                const double pk = p(static_cast<Index>(k));
                if (pk == 0.0) continue;
                const double room = (pk > 0.0 ? hi(i) - x(i) : lo(i) - x(i)) / pk;
                if (room < step) {
                    step = std::max(0.0, room);
                    hit = k;
                }
            }
            for (std::size_t k = 0; k < loose.size(); ++k)
                x(loose[k]) = std::clamp(x(loose[k]) + step * p(static_cast<Index>(k)), lo(loose[k]), hi(loose[k]));
            if (hit) {
                const Index i = loose[*hit];
                const bool up = p(static_cast<Index>(*hit)) > 0.0;
                x(i) = up ? hi(i) : lo(i);
                at[static_cast<std::size_t>(i)] = up ? At::High : At::Low;
                continue;
            }
            g = q * x + c;
        }

        /// The variable it pays most to raise, and the one to lower.
        Index raise = -1;
        Index lower = -1;
        for (Index i = 0; i < n; ++i) {
            const At a = at[static_cast<std::size_t>(i)];
            if (a == At::Fixed) continue;
            if (a != At::High && (raise < 0 || g(i) < g(raise))) raise = i;
            if (a != At::Low && (lower < 0 || g(i) > g(lower))) lower = i;
        }
        const double size = std::max(c.cwiseAbs().maxCoeff(), (q.cwiseAbs() * x.cwiseAbs()).maxCoeff());
        if (raise < 0 || lower < 0 || g(lower) - g(raise) <= 1e-11 * size)
            return {.status = QpStatus::Optimal, .x = std::move(x)};
        at[static_cast<std::size_t>(raise)] = At::Free;
        at[static_cast<std::size_t>(lower)] = At::Free;
    }
    return {.status = QpStatus::NoConvergence, .x = {}};
}

/// Ranks from 0, equal values sharing the mean of their ranks.
inline Eigen::VectorXd mid_ranks(const Eigen::VectorXd& v) {
    std::vector<Eigen::Index> order(static_cast<std::size_t>(v.size()));
    std::iota(order.begin(), order.end(), Eigen::Index{0});
    std::sort(order.begin(), order.end(), [&v](auto a, auto b) { return v(a) < v(b); });
    Eigen::VectorXd out(v.size());
    for (std::size_t i = 0; i < order.size();) {
        std::size_t end = i + 1;
        while (end < order.size() && v(order[end]) == v(order[i])) ++end;
        const double mid = 0.5 * static_cast<double>(i + end - 1);
        for (; i < end; ++i) out(order[i]) = mid;
    }
    return out;
}

/// Two vectors of one length.
inline std::expected<std::pair<Eigen::VectorXd, Eigen::VectorXd>, RuntimeError>
vector_pair(Heap& heap, LispVal a, LispVal b, const char* who) {
    auto x = stats::to_eigen(heap, a, who);
    if (!x) return std::unexpected(x.error());
    auto y = stats::to_eigen(heap, b, who);
    if (!y) return std::unexpected(y.error());
    if (x->size() != y->size())
        return std::unexpected(linalg_error(std::string(who) + ": sizes do not match"));
    return std::make_pair(std::move(*x), std::move(*y));
}

/// A bound for each of n variables, from one number or a sequence.
inline std::expected<Eigen::VectorXd, RuntimeError>
bound_vector(Heap& heap, LispVal v, Eigen::Index n, const char* who) {
    if (const auto num = classify_numeric(v, heap); num.is_valid())
        return Eigen::VectorXd::Constant(n, num.as_double());
    auto b = stats::to_eigen(heap, v, who);
    if (b && b->size() != n)
        return std::unexpected(linalg_error(std::string(who) + ": sizes do not match"));
    return b;
}

inline std::expected<LispVal, RuntimeError> number_value(double d) {
    auto enc = ops::encode(d);
    if (!enc) return std::unexpected(linalg_error("linalg: failed to encode double"));
    return *enc;
}

inline void register_linalg_primitives(BuiltinEnvironment& env,
                                       [[maybe_unused]] Heap& heap,
                                       const eta::runtime::PrimitiveRuntime rt) {

    env.register_builtin("%linalg-mul", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = to_matrix(heap, args[0], "linalg:mul");
        if (!a) return std::unexpected(a.error());
        auto b = rhs_matrix(heap, args[1], "linalg:mul");
        if (!b) return std::unexpected(b.error());
        if (a->cols() != b->first.rows())
            return std::unexpected(linalg_error("linalg:mul: sizes do not match"));
        Eigen::MatrixXd c = (*a) * b->first;
        return rhs_value(heap, c, b->second);
    });

    env.register_builtin("%linalg-solve", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = square_matrix(heap, args[0], "linalg:solve");
        if (!a) return std::unexpected(a.error());
        auto b = rhs_matrix(heap, args[1], "linalg:solve");
        if (!b) return std::unexpected(b.error());
        if (a->rows() != b->first.rows())
            return std::unexpected(linalg_error("linalg:solve: sizes do not match"));
        if (a->rows() == 0) return rhs_value(heap, b->first, b->second);
        Eigen::PartialPivLU<Eigen::MatrixXd> lu(*a);
        if (lu_singular(lu)) return False;
        Eigen::MatrixXd x = lu.solve(b->first);
        return rhs_value(heap, x, b->second);
    });

    env.register_builtin("%linalg-inverse", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = square_matrix(heap, args[0], "linalg:inverse");
        if (!a) return std::unexpected(a.error());
        if (a->rows() == 0) return matrix_value(heap, *a);
        Eigen::PartialPivLU<Eigen::MatrixXd> lu(*a);
        if (lu_singular(lu)) return False;
        Eigen::MatrixXd inv = lu.inverse();
        return matrix_value(heap, inv);
    });

    env.register_builtin("%linalg-cholesky", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = square_matrix(heap, args[0], "linalg:cholesky");
        if (!a) return std::unexpected(a.error());
        if (a->rows() == 0) return matrix_value(heap, *a);
        Eigen::LLT<Eigen::MatrixXd> llt(*a);
        if (llt.info() != Eigen::Success) return False;
        Eigen::MatrixXd l = llt.matrixL();
        return matrix_value(heap, l);
    });

    env.register_builtin("%linalg-lstsq", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = to_matrix(heap, args[0], "linalg:lstsq");
        if (!a) return std::unexpected(a.error());
        auto b = rhs_matrix(heap, args[1], "linalg:lstsq");
        if (!b) return std::unexpected(b.error());
        if (a->rows() != b->first.rows())
            return std::unexpected(linalg_error("linalg:lstsq: sizes do not match"));
        Eigen::MatrixXd x = a->colPivHouseholderQr().solve(b->first);
        return rhs_value(heap, x, b->second);
    });

    env.register_builtin("%linalg-det", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = square_matrix(heap, args[0], "linalg:det");
        if (!a) return std::unexpected(a.error());
        const double d = a->rows() == 0 ? 1.0 : a->determinant();
        auto enc = ops::encode(d);
        if (!enc) return std::unexpected(linalg_error("linalg: failed to encode double"));
        return *enc;
    });

    env.register_builtin("%linalg-expm", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto a = square_matrix(heap, args[0], "linalg:expm");
        if (!a) return std::unexpected(a.error());
        if (a->rows() == 0) return matrix_value(heap, *a);
        if (!a->allFinite()) return std::unexpected(linalg_error("linalg:expm: matrix has non-finite entries"));
        Eigen::MatrixXd e = expm_pade(*a);
        return matrix_value(heap, e);
    });

    env.register_builtin("%linalg-qp", 5, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        constexpr const char* who = "linalg:qp";
        auto q = square_matrix(heap, args[0], who);
        if (!q) return std::unexpected(q.error());
        auto c = stats::to_eigen(heap, args[1], who);
        if (!c) return std::unexpected(c.error());
        if (c->size() != q->rows()) return std::unexpected(linalg_error("linalg:qp: sizes do not match"));
        auto lo = bound_vector(heap, args[2], c->size(), who);
        if (!lo) return std::unexpected(lo.error());
        auto hi = bound_vector(heap, args[3], c->size(), who);
        if (!hi) return std::unexpected(hi.error());
        const auto total = classify_numeric(args[4], heap);
        if (!total.is_valid()) return std::unexpected(linalg_error("linalg:qp: the total must be a number"));
        if (!q->allFinite() || !c->allFinite() || !lo->allFinite() || !hi->allFinite()
            || !std::isfinite(total.as_double()))
            return std::unexpected(linalg_error("linalg:qp: every entry and bound must be finite"));
        if (c->size() == 0) {
            if (total.as_double() != 0.0) return False;
            return vector_value(heap, *c);
        }
        const auto r = box_budget_qp(*q, *c, *lo, *hi, total.as_double());
        if (r.status == QpStatus::NoConvergence)
            return std::unexpected(linalg_error("linalg:qp: did not converge"));
        if (r.status != QpStatus::Optimal) return False;
        return vector_value(heap, r.x);
    });

    env.register_builtin("%linalg-dot", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto v = vector_pair(rt.heap(), args[0], args[1], "linalg:dot");
        if (!v) return std::unexpected(v.error());
        return number_value(v->first.dot(v->second));
    });

    env.register_builtin("%linalg-axpy", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const auto s = classify_numeric(args[0], heap);
        if (!s.is_valid()) return std::unexpected(linalg_error("linalg:axpy: the first argument must be a number"));
        auto v = vector_pair(heap, args[1], args[2], "linalg:axpy");
        if (!v) return std::unexpected(v.error());
        return vector_value(heap, v->second + s.as_double() * v->first);
    });

    env.register_builtin("%linalg-times", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto v = vector_pair(heap, args[0], args[1], "linalg:times");
        if (!v) return std::unexpected(v.error());
        return vector_value(heap, v->first.cwiseProduct(v->second));
    });

    env.register_builtin("%linalg-gram", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto x = to_matrix(heap, args[0], "linalg:gram");
        if (!x) return std::unexpected(x.error());
        if (args[1] == False) {
            const Eigen::MatrixXd g = x->transpose() * (*x);
            return matrix_value(heap, g);
        }
        auto w = stats::to_eigen(heap, args[1], "linalg:gram");
        if (!w) return std::unexpected(w.error());
        if (w->size() != x->rows()) return std::unexpected(linalg_error("linalg:gram: sizes do not match"));
        const Eigen::MatrixXd g = x->transpose() * w->asDiagonal() * (*x);
        return matrix_value(heap, g);
    });

    env.register_builtin("%linalg-cumsum", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto v = stats::to_eigen(heap, args[0], "linalg:cumsum");
        if (!v) return std::unexpected(v.error());
        for (Eigen::Index i = 1; i < v->size(); ++i) (*v)(i) += (*v)(i - 1);
        return vector_value(heap, *v);
    });

    /// (%linalg-ranks data . options): std.stats data arguments (stats_extract.h).
    env.register_builtin("%linalg-ranks", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        static constexpr stats::Slot one[] = {stats::Slot::One};
        auto in = stats::read_inputs(heap, rt.intern_table(), args, one, 0, "stats:ranks");
        if (!in) return std::unexpected(in.error());
        auto v = stats::clean(in->one(0), in->missing, "stats:ranks");
        if (!v) return std::unexpected(v.error());
        return vector_value(heap, mid_ranks(*v));
    });

    /// (%linalg-spearman x y . options): rows aligned; skipping leaves out a row missing in either.
    env.register_builtin("%linalg-spearman", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        static constexpr stats::Slot two[] = {stats::Slot::One, stats::Slot::One};
        auto in = stats::read_inputs(rt.heap(), rt.intern_table(), args, two, 0, "stats:spearman");
        if (!in) return std::unexpected(in.error());
        const stats::Series* both[] = {&in->one(0), &in->one(1)};
        auto v = stats::clean_rows(std::span<const stats::Series* const>(both), in->missing, "stats:spearman");
        if (!v) return std::unexpected(v.error());
        if ((*v)[0].size() == 0) return number_value(0.0);
        Eigen::VectorXd a = mid_ranks((*v)[0]);
        Eigen::VectorXd b = mid_ranks((*v)[1]);
        a.array() -= a.mean();
        b.array() -= b.mean();
        const double d = std::sqrt(a.squaredNorm() * b.squaredNorm());
        return number_value(d > 0.0 ? std::clamp(a.dot(b) / d, -1.0, 1.0) : 0.0);
    });
}

} ///< namespace eta::linalg_bindings
