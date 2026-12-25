#pragma once

/**
 * @file stats_primitives.h
 * @brief Eigen-backed multi-variate statistical primitives for Eta.
 *
 * Provides polymorphic multi-variate statistics that operate on any
 * combination of numeric sequences (lists, vectors, fact-table columns):
 *   - Column-wise means and variances
 *   - Covariance and correlation matrices
 *   - Column-wise quantiles
 *   - Multi-variate OLS regression (via QR decomposition)
 *
 * Every primitive reads its data with stats::read_inputs (stats_extract.h):
 *   (a) a list of numeric sequences (each a list or vector), or
 *   (b) a fact table and a list of columns, by name or index,
 * then the option 'missing 'error | 'skip (| 'pairwise for the matrices).
 * Results are keyed by column name when the columns were given by name.
 */

#include "eta/runtime/primitive_runtime.h"
#include <cmath>
#include <string>
#include <vector>

#include <Eigen/Dense>

#include <eta/runtime/builtin_env.h>
#include <eta/runtime/memory/heap.h>
#include <eta/runtime/memory/intern_table.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/error.h>
#include <eta/runtime/numeric_value.h>
#include <eta/runtime/factory.h>
#include <eta/runtime/types/fact_table.h>
#include <eta/runtime/stats_math.h>
#include <eta/runtime/stats_extract.h>
#include <eta/runtime/vm/vm.h>

#include "eta/stats/linalg_primitives.h"

namespace eta::stats_bindings {

using namespace eta::runtime;
using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::intern;
using namespace eta::runtime::memory::factory;
using namespace eta::runtime::error;
using Args = std::span<const LispVal>;


inline RuntimeError stats_error(const std::string& msg) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, msg}};
}

/// Convert an Eigen::VectorXd to an Eta list of flonums (built in reverse).
inline std::expected<LispVal, RuntimeError>
eigen_to_list(const Eigen::VectorXd& v, Heap& heap) {
    /// The list built so far is held only in `result` while the next cell allocates.
    auto roots = heap.make_external_root_frame();
    LispVal result = Nil;
    for (Eigen::Index i = v.size() - 1; i >= 0; --i) {
        auto enc = ops::encode(v(i));
        if (!enc)
            return std::unexpected(stats_error("stats: failed to encode double"));
        auto cell = make_cons(heap, *enc, result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/// Convert an Eigen::MatrixXd to a nested Eta list (list of row-lists).
inline std::expected<LispVal, RuntimeError>
matrix_to_list(const Eigen::MatrixXd& m, Heap& heap) {
    /// Both the current row and the outer list are held only in locals while cells allocate.
    auto roots = heap.make_external_root_frame();
    LispVal result = Nil;
    for (Eigen::Index i = m.rows() - 1; i >= 0; --i) {
        LispVal row = Nil;
        for (Eigen::Index j = m.cols() - 1; j >= 0; --j) {
            auto enc = ops::encode(m(i, j));
            if (!enc) return std::unexpected(stats_error("stats: failed to encode double"));
            auto cell = make_cons(heap, *enc, row);
            if (!cell) return std::unexpected(cell.error());
            row = *cell;
            roots.push(row);
        }
        auto cell = make_cons(heap, row, result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/// Build an alist pair: (symbol . value).
inline std::expected<LispVal, RuntimeError>
make_alist_pair(Heap& heap, InternTable& intern_table, const char* key, LispVal value) {
    auto sym = intern_table.intern(key);
    if (!sym) return std::unexpected(stats_error(std::string("stats: failed to intern symbol: ") + key));
    auto sym_val = ops::box(Tag::Symbol, *sym);
    return make_cons(heap, sym_val, value);
}


/// Several series of a slot, one result each: keyed by name when the columns were named.
inline std::expected<LispVal, RuntimeError>
values_result(Heap& heap, InternTable& intern, const stats::Inputs& in, std::size_t slot, const Eigen::VectorXd& v) {
    if (!in.keyed(slot)) return eigen_to_list(v, heap);
    std::vector<LispVal> values;
    for (Eigen::Index i = 0; i < v.size(); ++i) values.push_back(*ops::encode(v(i)));
    return stats::keyed_list(heap, intern, stats::names_of(in.slots[slot]), values);
}

/// A square matrix over the series of a slot: rows keyed by name, each an alist, when named.
inline std::expected<LispVal, RuntimeError>
matrix_result(Heap& heap, InternTable& intern, const stats::Inputs& in, std::size_t slot, const Eigen::MatrixXd& m) {
    if (!in.keyed(slot)) return matrix_to_list(m, heap);
    const auto names = stats::names_of(in.slots[slot]);
    auto roots = heap.make_external_root_frame();
    std::vector<LispVal> rows;
    for (Eigen::Index i = 0; i < m.rows(); ++i) {
        std::vector<LispVal> values;
        for (Eigen::Index j = 0; j < m.cols(); ++j) values.push_back(*ops::encode(m(i, j)));
        auto row = stats::keyed_list(heap, intern, names, values);
        if (!row) return std::unexpected(row.error());
        roots.push(*row);
        rows.push_back(*row);
    }
    return stats::keyed_list(heap, intern, names, rows);
}

/// The series of slot 0, each on its own, missing values handled.
inline std::expected<std::vector<Eigen::VectorXd>, RuntimeError>
each_series(const stats::Inputs& in, const std::string& who) {
    std::vector<Eigen::VectorXd> out;
    for (const auto& s : in.slots[0]) {
        auto v = stats::clean(s, in.missing, who);
        if (!v) return std::unexpected(v.error());
        out.push_back(std::move(*v));
    }
    return out;
}

/**
 * The sample covariance matrix of the series of slot 0. With 'missing
 * 'pairwise each pair uses the rows both have; otherwise the rows every
 * series has ('skip) or all rows ('error).
 */
inline std::expected<Eigen::MatrixXd, RuntimeError>
covariance_matrix(const stats::Inputs& in, const std::string& who, bool correlation) {
    const auto& series = in.slots[0];
    const auto p = static_cast<Eigen::Index>(series.size());
    std::vector<Eigen::VectorXd> listwise;
    if (in.missing != stats::Missing::Pairwise) {
        auto rows = stats::clean_rows(series, in.missing, who);
        if (!rows) return std::unexpected(rows.error());
        listwise = std::move(*rows);
    }
    Eigen::MatrixXd out(p, p);
    for (Eigen::Index i = 0; i < p; ++i) {
        for (Eigen::Index j = i; j < p; ++j) {
            Eigen::VectorXd a, b;
            if (in.missing == stats::Missing::Pairwise) {
                const stats::Series* pair[] = {&series[static_cast<std::size_t>(i)], &series[static_cast<std::size_t>(j)]};
                auto rows = stats::clean_rows(std::span<const stats::Series* const>(pair), stats::Missing::Skip, who);
                if (!rows) return std::unexpected(rows.error());
                a = std::move((*rows)[0]);
                b = std::move((*rows)[1]);
            } else {
                a = listwise[static_cast<std::size_t>(i)];
                b = listwise[static_cast<std::size_t>(j)];
            }
            if (a.size() < 2)
                return std::unexpected(stats_error(who + ": need at least 2 rows"));
            a.array() -= a.mean();
            b.array() -= b.mean();
            double v = a.dot(b) / static_cast<double>(a.size() - 1);
            if (correlation) {
                const double d = std::sqrt(a.squaredNorm() * b.squaredNorm());
                v = i == j ? 1.0 : (d > 0.0 ? a.dot(b) / d : 0.0);
            }
            out(i, j) = out(j, i) = v;
        }
    }
    return out;
}

inline void register_stats_primitives(BuiltinEnvironment& env, Heap& heap,
                                       InternTable& intern_table,
                                       [[maybe_unused]] vm::VM* vm = nullptr) {
    const auto rt = eta::runtime::PrimitiveRuntime::for_registration(heap, intern_table, vm);
    static constexpr stats::Slot many[] = {stats::Slot::Many};

    /// (%stats-mean-vec data . options) and (%stats-var-vec data . options): one result per series.
    auto def_per_series = [&env, rt](const char* name, const char* who, bool variance) {
        env.register_builtin(name, 1, true, [rt, who, variance](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto in = stats::read_inputs(heap, rt.intern_table(), args, many, 0, who);
            if (!in) return std::unexpected(in.error());
            auto cols = each_series(*in, who);
            if (!cols) return std::unexpected(cols.error());
            Eigen::VectorXd out(static_cast<Eigen::Index>(cols->size()));
            for (std::size_t i = 0; i < cols->size(); ++i) {
                const auto& c = (*cols)[i];
                if (variance && c.size() < 2)
                    return std::unexpected(stats_error(std::string(who) + ": each series needs at least 2 values"));
                out(static_cast<Eigen::Index>(i)) = variance ? stats::variance(c) : (c.size() ? c.mean() : 0.0);
            }
            return values_result(heap, rt.intern_table(), *in, 0, out);
        });
    };
    def_per_series("%stats-mean-vec", "stats:mean-vec", false);
    def_per_series("%stats-var-vec", "stats:var-vec", true);

    /// (%stats-cov-matrix data . options) and (%stats-cor-matrix data . options)
    auto def_matrix = [&env, rt](const char* name, const char* who, bool correlation) {
        env.register_builtin(name, 1, true, [rt, who, correlation](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto in = stats::read_inputs(heap, rt.intern_table(), args, many, 0, who, /*allow_pairwise=*/true);
            if (!in) return std::unexpected(in.error());
            auto m = covariance_matrix(*in, who, correlation);
            if (!m) return std::unexpected(m.error());
            return matrix_result(heap, rt.intern_table(), *in, 0, *m);
        });
    };
    def_matrix("%stats-cov-matrix", "stats:cov-matrix", false);
    def_matrix("%stats-cor-matrix", "stats:cor-matrix", true);

    /// (%stats-quantile-vec data p . options): the p-quantile of each series.
    env.register_builtin("%stats-quantile-vec", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "stats:quantile-vec";
        auto in = stats::read_inputs(heap, rt.intern_table(), args, many, 1, who);
        if (!in) return std::unexpected(in.error());
        auto pv = classify_numeric(in->params[0], heap);
        if (!pv.is_valid()) return std::unexpected(stats_error(who + ": p must be a number"));
        auto cols = each_series(*in, who);
        if (!cols) return std::unexpected(cols.error());
        Eigen::VectorXd out(static_cast<Eigen::Index>(cols->size()));
        for (std::size_t i = 0; i < cols->size(); ++i)
            out(static_cast<Eigen::Index>(i)) = stats::percentile(std::move((*cols)[i]), pv.as_double());
        return values_result(heap, rt.intern_table(), *in, 0, out);
    });

    /**
     * (%stats-ols-multi y xs . options): least squares with an intercept, by
     * Eigen's ColPivHouseholderQR. Returns the alist
     * ((coefficients ...) (std-errors ...) (t-stats ...) (p-values ...)
     *  (r-squared . r2) (adj-r-squared . r2) (residual-se . s)),
     * the first four in the order intercept, then the predictors; alists
     * keyed intercept and the predictor names when the predictors were named.
     */
    env.register_builtin("%stats-ols-multi", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto& intern_table = rt.intern_table();
        const std::string who = "stats:ols-multi";
        static constexpr stats::Slot slots[] = {stats::Slot::One, stats::Slot::Many};
        auto in = stats::read_inputs(heap, intern_table, args, slots, 0, who);
        if (!in) return std::unexpected(in.error());
        std::vector<const stats::Series*> series{&in->one(0)};
        for (const auto& s : in->slots[1]) series.push_back(&s);
        auto rows = stats::clean_rows(std::span<const stats::Series* const>(series), in->missing, who);
        if (!rows) return std::unexpected(rows.error());
        const Eigen::VectorXd& y = (*rows)[0];

        auto n = y.size();
        auto k = static_cast<Eigen::Index>(rows->size() - 1);

        if (n < k + 2)
            return std::unexpected(stats_error(who + ": need at least (k+2) rows for k predictors"));

        Eigen::MatrixXd X(n, k + 1);
        X.col(0).setOnes();  ///< intercept
        for (Eigen::Index j = 0; j < k; ++j)
            X.col(j + 1) = (*rows)[static_cast<std::size_t>(j + 1)];

        Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(X);
        if (qr.rank() < k + 1)
            return std::unexpected(stats_error(who + ": design matrix is rank-deficient"));

        Eigen::VectorXd beta = qr.solve(y);

        /// Residuals
        Eigen::VectorXd residuals = y - X * beta;
        double sse = residuals.squaredNorm();
        double df_resid = static_cast<double>(n - k - 1);
        double mse = sse / df_resid;
        double residual_se = std::sqrt(mse);

        double y_mean = y.mean();
        double sst = (y.array() - y_mean).square().sum();
        double r_squared = (sst > 0.0) ? 1.0 - sse / sst : 0.0;
        double adj_r_squared = 1.0 - (1.0 - r_squared) * (static_cast<double>(n) - 1.0) / df_resid;

        Eigen::MatrixXd XtX = X.transpose() * X;
        Eigen::MatrixXd XtX_inv = XtX.inverse();
        Eigen::VectorXd se_beta(k + 1);
        for (Eigen::Index i = 0; i <= k; ++i)
            se_beta(i) = std::sqrt(XtX_inv(i, i) * mse);

        /// t-statistics and p-values
        Eigen::VectorXd t_stats(k + 1);
        Eigen::VectorXd p_values(k + 1);
        for (Eigen::Index i = 0; i <= k; ++i) {
            t_stats(i) = (se_beta(i) > 0.0) ? beta(i) / se_beta(i) : 0.0;
            p_values(i) = (se_beta(i) > 0.0) ? stats::t_pvalue_two_tailed(t_stats(i), df_resid) : 1.0;
        }

        /// Build the result alist; every list, pair and partial chain is held only in a local.
        auto roots = heap.make_external_root_frame();
        std::vector<std::string> terms{"intercept"};
        for (const auto& s : in->slots[1]) terms.push_back(s.name);
        auto term_list = [&, keyed = in->keyed(1)](const Eigen::VectorXd& v) -> std::expected<LispVal, RuntimeError> {
            if (!keyed) return eigen_to_list(v, heap);
            std::vector<LispVal> values;
            for (Eigen::Index i = 0; i < v.size(); ++i) values.push_back(*ops::encode(v(i)));
            return stats::keyed_list(heap, intern_table, terms, values);
        };
        auto coeff_list = term_list(beta);
        if (!coeff_list) return std::unexpected(coeff_list.error());
        roots.push(*coeff_list);
        auto se_list = term_list(se_beta);
        if (!se_list) return std::unexpected(se_list.error());
        roots.push(*se_list);
        auto t_list = term_list(t_stats);
        if (!t_list) return std::unexpected(t_list.error());
        roots.push(*t_list);
        auto p_list = term_list(p_values);
        if (!p_list) return std::unexpected(p_list.error());
        roots.push(*p_list);

        auto r2_enc = ops::encode(r_squared);
        if (!r2_enc) return std::unexpected(stats_error("%stats-ols-multi: encoding error"));
        auto ar2_enc = ops::encode(adj_r_squared);
        if (!ar2_enc) return std::unexpected(stats_error("%stats-ols-multi: encoding error"));
        auto rse_enc = ops::encode(residual_se);
        if (!rse_enc) return std::unexpected(stats_error("%stats-ols-multi: encoding error"));

        /// Build alist pairs
        auto p7 = make_alist_pair(heap, intern_table, "residual-se",   *rse_enc);
        if (!p7) return std::unexpected(p7.error());
        roots.push(*p7);
        auto p6 = make_alist_pair(heap, intern_table, "adj-r-squared", *ar2_enc);
        if (!p6) return std::unexpected(p6.error());
        roots.push(*p6);
        auto p5 = make_alist_pair(heap, intern_table, "r-squared",     *r2_enc);
        if (!p5) return std::unexpected(p5.error());
        roots.push(*p5);
        auto p4 = make_alist_pair(heap, intern_table, "p-values",      *p_list);
        if (!p4) return std::unexpected(p4.error());
        roots.push(*p4);
        auto p3 = make_alist_pair(heap, intern_table, "t-stats",       *t_list);
        if (!p3) return std::unexpected(p3.error());
        roots.push(*p3);
        auto p2 = make_alist_pair(heap, intern_table, "std-errors",    *se_list);
        if (!p2) return std::unexpected(p2.error());
        roots.push(*p2);
        auto p1 = make_alist_pair(heap, intern_table, "coefficients",  *coeff_list);
        if (!p1) return std::unexpected(p1.error());
        roots.push(*p1);

        /// Chain into alist
        auto l7 = make_cons(heap, *p7, Nil);    if (!l7) return std::unexpected(l7.error()); roots.push(*l7);
        auto l6 = make_cons(heap, *p6, *l7);    if (!l6) return std::unexpected(l6.error()); roots.push(*l6);
        auto l5 = make_cons(heap, *p5, *l6);    if (!l5) return std::unexpected(l5.error()); roots.push(*l5);
        auto l4 = make_cons(heap, *p4, *l5);    if (!l4) return std::unexpected(l4.error()); roots.push(*l4);
        auto l3 = make_cons(heap, *p3, *l4);    if (!l3) return std::unexpected(l3.error()); roots.push(*l3);
        auto l2 = make_cons(heap, *p2, *l3);    if (!l2) return std::unexpected(l2.error()); roots.push(*l2);
        auto l1 = make_cons(heap, *p1, *l2);    if (!l1) return std::unexpected(l1.error());
        return *l1;
    });

    /// std.linalg (linalg_primitives.h); after %stats-ols-multi.
    linalg_bindings::register_linalg_primitives(env, heap, rt);
}


} ///< namespace eta::stats_bindings

