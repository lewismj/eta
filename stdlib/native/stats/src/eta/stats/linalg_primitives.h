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
 *
 * Registered by register_stats_primitives, after %stats-ols-multi (the
 * order must match builtin_specs_seed.h).
 */

#include "eta/runtime/primitive_runtime.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <expected>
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
}

} ///< namespace eta::linalg_bindings
