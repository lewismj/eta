#include <cmath>
#include <expected>
#include <string>

#include "eta/runtime/core_primitives_internal.h"
#include "eta/runtime/primitives/core_primitives_math_helpers.h"
#include "eta/runtime/aad_unary_helpers.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/numeric_value.h"
#include "eta/runtime/special_functions.h"
#include "eta/runtime/string_view.h"
#include "eta/runtime/types/tape.h"
#include "eta/runtime/types/tape_ref.h"
#include "eta/runtime/vm/vm.h"

namespace eta::runtime {

void PrimReg::register_math() {
    const auto rt = this->rt;
    using Args = PrimReg::Args;
    auto& env = this->env;
    auto& heap = this->heap;
    auto& intern_table = this->intern_table;
    auto* vm = this->vm;

    /**
     * Transcendental math: sin cos tan asin acos atan exp log sqrt pow
     */

    env.register_builtin("sin", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "sin");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "sin", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double val = std::sin((*tape)->entries[*idx].primal);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Sin, *idx, val, "sin");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "sin",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::sin(n.as_double()));
                });
        });

    env.register_builtin("cos", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "cos");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "cos", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double val = std::cos((*tape)->entries[*idx].primal);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Cos, *idx, val, "cos");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "cos",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::cos(n.as_double()));
                });
        });

    env.register_builtin("tan", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "tan");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "tan", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double val = std::tan((*tape)->entries[*idx].primal);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Tan, *idx, val, "tan");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "tan",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::tan(n.as_double()));
                });
        });

    env.register_builtin("asin", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "asin");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "asin", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double x = (*tape)->entries[*idx].primal;
                if (x < -1.0 || x > 1.0) {
                    return std::unexpected(PrimReg::make_unary_domain_error("asin", x, "requires -1 <= x <= 1"));
                }
                const double val = std::asin(x);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Asin, *idx, val, "asin");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "asin",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::asin(n.as_double()));
                });
        });

    env.register_builtin("acos", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "acos");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "acos", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double x = (*tape)->entries[*idx].primal;
                if (x < -1.0 || x > 1.0) {
                    return std::unexpected(PrimReg::make_unary_domain_error("acos", x, "requires -1 <= x <= 1"));
                }
                const double val = std::acos(x);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Acos, *idx, val, "acos");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "acos",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::acos(n.as_double()));
                });
        });

    env.register_builtin("atan", 1, true,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (args.size() == 1 && vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "atan");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "atan", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double val = std::atan((*tape)->entries[*idx].primal);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Atan, *idx, val, "atan");
            }
            auto a = classify_numeric(args[0], heap);
            if (!a.is_valid()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError, "atan: argument is not a number"}});
            }
            if (args.size() == 2) {
                auto b = classify_numeric(args[1], heap);
                if (!b.is_valid()) {
                    return std::unexpected(RuntimeError{VMError{
                        RuntimeErrorCode::TypeError, "atan: argument is not a number"}});
                }
                return make_flonum(std::atan2(a.as_double(), b.as_double()));
            }
            return make_flonum(std::atan(a.as_double()));
        });

    env.register_builtin("exp", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "exp");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "exp", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double val = std::exp((*tape)->entries[*idx].primal);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Exp, *idx, val, "exp");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "exp",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::exp(n.as_double()));
                });
        });

    env.register_builtin("log", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "log");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "log", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double x = (*tape)->entries[*idx].primal;
                if (x <= 0.0) {
                    return std::unexpected(PrimReg::make_unary_domain_error("log", x, "requires x > 0"));
                }
                const double val = std::log(x);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Log, *idx, val, "log");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "log",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::log(n.as_double()));
                });
        });

    env.register_builtin("sqrt", 1, false,
        [rt](Args args)
            -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (vm && types::tape_ref::is_tape_ref(args[0])) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "sqrt");
                if (!tape) return std::unexpected(tape.error());
                auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], "sqrt", "arg");
                if (!idx) return std::unexpected(idx.error());
                const double x = (*tape)->entries[*idx].primal;
                if (x < 0.0) {
                    return std::unexpected(PrimReg::make_unary_domain_error("sqrt", x, "requires x >= 0"));
                }
                const double val = std::sqrt(x);
                return detail::aad_unary::push_unary_tape_entry(
                    *tape, types::TapeOp::Sqrt, *idx, val, "sqrt");
            }
            return detail::aad_unary::dispatch_numeric_fallback(
                heap,
                args[0],
                "sqrt",
                [](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                    return make_flonum(std::sqrt(n.as_double()));
                });
        });

    env.register_builtin("pow", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto lhs_is_ref = types::tape_ref::is_tape_ref(args[0]);
            auto rhs_is_ref = types::tape_ref::is_tape_ref(args[1]);

            if (vm && (lhs_is_ref || rhs_is_ref)) {
                auto tape = PrimReg::get_active_tape_for_op(heap, vm, "pow");
                if (!tape) return std::unexpected(tape.error());

                auto lhs_idx = detail::core_primitives_math::resolve_tape_numeric(
                    heap, *tape, args[0], "pow", "base");
                if (!lhs_idx) return std::unexpected(lhs_idx.error());
                auto rhs_idx = detail::core_primitives_math::resolve_tape_numeric(
                    heap, *tape, args[1], "pow", "exponent");
                if (!rhs_idx) return std::unexpected(rhs_idx.error());

                const double base = (*tape)->entries[*lhs_idx].primal;
                const double exponent = (*tape)->entries[*rhs_idx].primal;
                const bool exponent_is_integer = std::isfinite(exponent) && std::floor(exponent) == exponent;

                if (base < 0.0 && !exponent_is_integer) {
                    return std::unexpected(PrimReg::make_domain_error(
                        "pow", base, exponent, "negative base requires an integer exponent"));
                }
                if (base == 0.0 && exponent < 0.0) {
                    return std::unexpected(PrimReg::make_domain_error(
                        "pow", base, exponent, "0 raised to a negative exponent is undefined"));
                }
                if (PrimReg::policy_is_strict(vm)) {
                    if (base == 0.0 && exponent == 0.0) {
                        return std::unexpected(PrimReg::make_domain_error(
                            "pow", base, exponent, "strict mode rejects derivative at pow(0, 0)"));
                    }
                    if (base == 0.0 && exponent > 0.0 && exponent < 1.0) {
                        return std::unexpected(PrimReg::make_domain_error(
                            "pow", base, exponent, "strict mode rejects singular derivative at base=0"));
                    }
                }

                double primal = 0.0;
                if (base == 0.0 && exponent == 0.0) {
                    primal = 1.0;
                } else {
                    primal = std::pow(base, exponent);
                }

                const uint32_t out = (*tape)->push({
                    types::TapeOp::Pow, *lhs_idx, *rhs_idx, primal, 0.0});
                return detail::core_primitives_math::make_tape_ref_result(*tape, out, "pow");
            }

            auto a = classify_numeric(args[0], heap);
            auto b = classify_numeric(args[1], heap);
            if (!a.is_valid() || !b.is_valid()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError, "pow: arguments must be numbers"}});
            }
            return make_flonum(std::pow(a.as_double(), b.as_double()));
        });

    /**
     * Special functions with a tape rule: builtins, like exp, so code can
     * differentiate through them without importing std.math. A builtin
     * that std.math exports under another name (%math-norm-inv as norm-inv)
     * gives that name in its errors.
     * @p in_domain is checked on the tape only, as log does: off the tape a
     * value outside it gives NaN or an infinity.
     */
    const auto def_tape_unary_as = [&env, rt](const char* name, const char* public_name, types::TapeOp op,
                                              double (*f)(double), bool (*in_domain)(double), const char* domain) {
        env.register_builtin(name, 1, false,
            [rt, public_name, op, f, in_domain, domain](Args args) -> std::expected<LispVal, RuntimeError> {
                auto& heap = rt.heap();
                auto* vm = rt.vm();
                if (vm && types::tape_ref::is_tape_ref(args[0])) {
                    auto tape = PrimReg::get_active_tape_for_op(heap, vm, public_name);
                    if (!tape) return std::unexpected(tape.error());
                    auto idx = PrimReg::validate_ref_for_tape(*tape, args[0], public_name, "arg");
                    if (!idx) return std::unexpected(idx.error());
                    const double x = (*tape)->entries[*idx].primal;
                    if (in_domain && !in_domain(x))
                        return std::unexpected(PrimReg::make_unary_domain_error(public_name, x, domain));
                    return detail::aad_unary::push_unary_tape_entry(*tape, op, *idx, f(x), public_name);
                }
                return detail::aad_unary::dispatch_numeric_fallback(
                    heap, args[0], public_name,
                    [f](NumericValue n) -> std::expected<LispVal, RuntimeError> {
                        return make_flonum(f(n.as_double()));
                    });
            });
    };
    const auto def_tape_unary = [&def_tape_unary_as](const char* name, types::TapeOp op, double (*f)(double),
                                                     bool (*in_domain)(double), const char* domain) {
        def_tape_unary_as(name, name, op, f, in_domain, domain);
    };

    def_tape_unary("tanh", types::TapeOp::Tanh, special::tanh, nullptr, nullptr);
    def_tape_unary("log1p", types::TapeOp::Log1p, special::log1p,
                   [](double x) { return x > -1.0; }, "requires x > -1");
    def_tape_unary("expm1", types::TapeOp::Expm1, special::expm1, nullptr, nullptr);
    def_tape_unary("erf", types::TapeOp::Erf, special::erf, nullptr, nullptr);
    def_tape_unary("erfc", types::TapeOp::Erfc, special::erfc, nullptr, nullptr);
    def_tape_unary("norm-cdf", types::TapeOp::NormCdf, special::norm_cdf, nullptr, nullptr);
    def_tape_unary("lgamma", types::TapeOp::Lgamma, special::lgamma,
                   [](double x) { return x > 0.0 || x != std::floor(x); }, "requires x not a non-positive integer");

    /**
     * Special functions without a tape rule, exported by std.math under the
     * name after %math-. A value on a tape is an error, not a silent zero
     * derivative.
     */
    const auto def_plain = [&env, rt](const char* name, const char* public_name, uint32_t arity,
                                      double (*f)(const double*)) {
        env.register_builtin(name, arity, false,
            [rt, public_name, arity, f](Args args) -> std::expected<LispVal, RuntimeError> {
                double x[3]{};
                for (uint32_t i = 0; i < arity; ++i) {
                    if (types::tape_ref::is_tape_ref(args[i])) {
                        return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                            std::string(public_name) + ": has no derivative rule, so it cannot take a value being differentiated"}});
                    }
                    const auto n = classify_numeric(args[i], rt.heap());
                    if (!n.is_valid()) {
                        return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                            std::string(public_name) + ": arguments must be numbers"}});
                    }
                    x[i] = n.as_double();
                }
                return make_flonum(f(x));
            });
    };

    /// With a tape rule as well, but exported by std.math under the second name.
    const auto non_pole = [](double x) { return x > 0.0 || x != std::floor(x); };
    def_tape_unary_as("%math-erf-inv", "erf-inv", types::TapeOp::ErfInv, special::erf_inv,
                      [](double x) { return x > -1.0 && x < 1.0; }, "requires -1 < x < 1");
    def_tape_unary_as("%math-norm-inv", "norm-inv", types::TapeOp::NormInv, special::norm_inv,
                      [](double p) { return p > 0.0 && p < 1.0; }, "requires 0 < p < 1");
    def_tape_unary_as("%math-gamma", "gamma-fn", types::TapeOp::Gamma, special::tgamma,
                      non_pole, "requires x not a non-positive integer");
    def_tape_unary_as("%math-digamma", "digamma", types::TapeOp::Digamma, special::digamma,
                      non_pole, "requires x not a non-positive integer");
    def_plain("%math-beta",     "beta-fn",  2, [](const double* x) { return special::beta(x[0], x[1]); });
    def_plain("%math-gamma-p",  "gamma-p",  2, [](const double* x) { return special::gamma_p(x[0], x[1]); });
    def_plain("%math-gamma-q",  "gamma-q",  2, [](const double* x) { return special::gamma_q(x[0], x[1]); });
    def_plain("%math-beta-inc", "beta-inc", 3, [](const double* x) { return special::beta_inc(x[0], x[1], x[2]); });

    env.register_builtin("set-aad-nondiff-policy!", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto* vm = rt.vm();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            if (!vm) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError, "set-aad-nondiff-policy!: requires a running VM"}});
            }
            auto name = get_symbol_name(args[0], intern_table);
            if (!name) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError,
                    "set-aad-nondiff-policy!: argument must be a symbol ('strict or 'zero-subgrad)"}});
            }
            if (*name == "strict") {
                vm->set_aad_nondiff_policy(vm::VM::AadNondiffPolicy::Strict);
                return True;
            }
            if (*name == "zero-subgrad") {
                vm->set_aad_nondiff_policy(vm::VM::AadNondiffPolicy::ZeroSubgrad);
                return True;
            }
            return std::unexpected(RuntimeError{VMError{
                RuntimeErrorCode::TypeError,
                "set-aad-nondiff-policy!: expected 'strict or 'zero-subgrad"}});
        });

    env.register_builtin("aad-nondiff-policy", 0, false,
        [rt](Args /*args*/) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto* vm = rt.vm();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            if (!vm) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError, "aad-nondiff-policy: requires a running VM"}});
            }
            const char* name =
                (vm->aad_nondiff_policy() == vm::VM::AadNondiffPolicy::Strict)
                ? "strict"
                : "zero-subgrad";
            return make_symbol(intern_table, name);
        });
}

} // namespace eta::runtime
