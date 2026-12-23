#include <boost/test/unit_test.hpp>
#include <bit>
#include <cmath>

#include "eta/semantics/optimization_pass.h"
#include "eta/semantics/optimization_pipeline.h"
#include "eta/semantics/ir_visitor.h"
#include "eta/semantics/semantic_analyzer.h"
#include "eta/semantics/core_ir.h"
#include "eta/semantics/passes/constant_folding.h"
#include "eta/semantics/passes/dead_code_elimination.h"
#include "eta/semantics/passes/primitive_specialisation.h"
#include "eta/semantics/passes/let_inlining.h"
#include "eta/semantics/tail_marks.h"

/// Full pipeline includes for end-to-end tests
#include "eta/reader/lexer.h"
#include "eta/reader/parser.h"
#include "eta/reader/expander.h"
#include "eta/reader/module_linker.h"
#include "eta/semantics/emitter.h"
#include "eta/runtime/vm/vm.h"
#include "eta/runtime/vm/bytecode.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/builtin_env.h"
#include "eta/runtime/core_primitives.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/value_formatter.h"
#include "eta/runtime/vm/verifier.h"

#include <functional>

using namespace eta::semantics;
using namespace eta::runtime;
using namespace eta::runtime::vm;
using namespace eta::runtime::nanbox;

/**
 * A no-op pass to verify the pipeline mechanics
 */

struct NoOpPass : OptimizationPass {
    int run_count = 0;

    std::string_view name() const noexcept override { return "noop"; }

    void run(ModuleSemantics& /*mod*/) override {
        ++run_count;
    }
};

/// A counting pass to verify ordering
struct CountingPass : OptimizationPass {
    std::string label;
    std::vector<std::string>* log;

    CountingPass(std::string label, std::vector<std::string>* log)
        : label(std::move(label)), log(log) {}

    std::string_view name() const noexcept override { return label; }

    void run(ModuleSemantics& /*mod*/) override {
        log->push_back(std::string(label));
    }
};

/**
 * Fixture for compile-and-run optimization tests
 */

struct OptFixture {
    memory::heap::Heap heap;
    memory::intern::InternTable intern_table;
    BytecodeFunctionRegistry registry;
    BuiltinEnvironment builtins;

    OptFixture() : heap(4 * 1024 * 1024) {
        register_core_primitives(builtins, heap, intern_table);
    }

    /**
     * Compile a module through the full pipeline with the given optimization
     * passes applied, then execute and return the 'result' binding.
     */
    LispVal run_with_passes(std::string_view source,
                            std::vector<std::unique_ptr<OptimizationPass>> passes) {
        eta::reader::lexer::Lexer lex(0, source);
        eta::reader::parser::Parser p(lex);
        auto parsed = std::move(*p.parse_toplevel());

        eta::reader::expander::Expander ex;
        auto expanded = std::move(*ex.expand_many(parsed));

        eta::reader::ModuleLinker linker;
        (void) linker.index_modules(expanded);
        (void) linker.link();

        SemanticAnalyzer sa;
        auto sem_mods = std::move(*sa.analyze_all(expanded, linker, builtins));

        /// Apply optimization passes
        OptimizationPipeline pipeline;
        for (auto& pass : passes) pipeline.add_pass(std::move(pass));
        pipeline.run_all(sem_mods);

        auto& sem_mod = sem_mods[0];

        Emitter emitter(sem_mod, heap, intern_table, registry);
        auto* main_func = emitter.emit();

        VM vm(heap, intern_table);
        vm.set_function_resolver([this](uint32_t idx) { return registry.get(idx); });
        (void)builtins.install(heap, vm.globals(), sem_mod.total_globals);

        auto exec_res = vm.execute(*main_func);
        if (!exec_res) throw std::runtime_error("Execution error");

        for (const auto& bi : sem_mod.bindings) {
            if (bi.name == "result") return vm.globals()[bi.slot];
        }
        return exec_res.value();
    }

    /// Compile with given passes, return the emitted BytecodeFunction (module init).
    const BytecodeFunction& compile_with_passes(
            std::string_view source,
            std::vector<std::unique_ptr<OptimizationPass>> passes) {
        eta::reader::lexer::Lexer lex(0, source);
        eta::reader::parser::Parser p(lex);
        auto parsed = std::move(*p.parse_toplevel());

        eta::reader::expander::Expander ex;
        auto expanded = std::move(*ex.expand_many(parsed));

        eta::reader::ModuleLinker linker;
        (void) linker.index_modules(expanded);
        (void) linker.link();

        SemanticAnalyzer sa;
        auto sem_mods = std::move(*sa.analyze_all(expanded, linker, builtins));

        OptimizationPipeline pipeline;
        for (auto& pass : passes) pipeline.add_pass(std::move(pass));
        pipeline.run_all(sem_mods);

        Emitter emitter(sem_mods[0], heap, intern_table, registry);
        emitter.emit();
        return registry.all().back(); ///< module init is last
    }

    /**
     * As run_with_passes, and checks what LetInlining promises along the way:
     * tail marks as a fresh computation sets them, and bytecode the verifier
     * accepts (which also runs it in the VM's fast loop). @p prepare may
     * change the IR before the passes run.
     */
    LispVal run_verified(std::string_view source,
                         std::vector<std::unique_ptr<OptimizationPass>> passes,
                         const std::function<void(ModuleSemantics&)>& prepare = {}) {
        eta::reader::lexer::Lexer lex(0, source);
        eta::reader::parser::Parser p(lex);
        auto parsed = std::move(*p.parse_toplevel());

        eta::reader::expander::Expander ex;
        auto expanded = std::move(*ex.expand_many(parsed));

        eta::reader::ModuleLinker linker;
        (void) linker.index_modules(expanded);
        (void) linker.link();

        SemanticAnalyzer sa;
        auto sem_mods = std::move(*sa.analyze_all(expanded, linker, builtins));
        auto& sem_mod = sem_mods[0];
        if (prepare) prepare(sem_mod);

        OptimizationPipeline pipeline;
        for (auto& pass : passes) pipeline.add_pass(std::move(pass));
        pipeline.run_all(sem_mods);
        BOOST_REQUIRE(tail_marks_consistent(sem_mod));

        const auto first = static_cast<std::uint32_t>(registry.size());
        Emitter emitter(sem_mod, heap, intern_table, registry);
        auto* main_func = emitter.emit();
        init_stack_size = main_func->stack_size;
        auto verified = verify_registry_range(registry, first, static_cast<std::uint32_t>(registry.size()),
                                              sem_mod.total_globals);
        BOOST_REQUIRE_MESSAGE(verified.has_value(), (verified ? std::string() : verified.error()));

        VM vm(heap, intern_table);
        vm.set_function_resolver([this](uint32_t idx) { return registry.get(idx); });
        (void)builtins.install(heap, vm.globals(), sem_mod.total_globals);

        auto exec_res = vm.execute(*main_func);
        if (!exec_res) throw std::runtime_error("Execution error");

        for (const auto& bi : sem_mod.bindings) {
            if (bi.name == "result") return vm.globals()[bi.slot];
        }
        return exec_res.value();
    }

    /// The module init's stack_size in the last run_verified.
    std::uint32_t init_stack_size{0};

    [[nodiscard]] std::string written(LispVal v) {
        return format_value(v, FormatMode::Write, heap, intern_table);
    }

    int count_opcode(const BytecodeFunction& func, OpCode op) const {
        int count = 0;
        for (const auto& instr : func.code) {
            if (instr.opcode == op) ++count;
        }
        return count;
    }

    int count_opcode_all(OpCode op) const {
        int count = 0;
        for (const auto& func : registry.all()) {
            for (const auto& instr : func.code) {
                if (instr.opcode == op) ++count;
            }
        }
        return count;
    }
};

BOOST_AUTO_TEST_SUITE(optimization_tests)

/**
 * Pipeline mechanics
 */

BOOST_AUTO_TEST_CASE(empty_pipeline_does_nothing) {
    OptimizationPipeline pipeline;
    BOOST_CHECK(pipeline.empty());
    BOOST_CHECK_EQUAL(pipeline.size(), 0u);

    ModuleSemantics mod;
    mod.name = "test";
    pipeline.run(mod); ///< should not crash
}

BOOST_AUTO_TEST_CASE(single_pass_runs) {
    auto pass = std::make_unique<NoOpPass>();
    auto* raw = pass.get();

    OptimizationPipeline pipeline;
    pipeline.add_pass(std::move(pass));
    BOOST_CHECK_EQUAL(pipeline.size(), 1u);
    BOOST_CHECK(!pipeline.empty());

    ModuleSemantics mod;
    mod.name = "test";
    pipeline.run(mod);
    BOOST_CHECK_EQUAL(raw->run_count, 1);
}

BOOST_AUTO_TEST_CASE(pipeline_runs_passes_in_order) {
    std::vector<std::string> log;

    OptimizationPipeline pipeline;
    pipeline.add_pass(std::make_unique<CountingPass>("A", &log));
    pipeline.add_pass(std::make_unique<CountingPass>("B", &log));
    pipeline.add_pass(std::make_unique<CountingPass>("C", &log));

    ModuleSemantics mod;
    mod.name = "test";
    pipeline.run(mod);

    BOOST_REQUIRE_EQUAL(log.size(), 3u);
    BOOST_CHECK_EQUAL(log[0], "A");
    BOOST_CHECK_EQUAL(log[1], "B");
    BOOST_CHECK_EQUAL(log[2], "C");
}

BOOST_AUTO_TEST_CASE(run_all_processes_multiple_modules) {
    auto pass = std::make_unique<NoOpPass>();
    auto* raw = pass.get();

    OptimizationPipeline pipeline;
    pipeline.add_pass(std::move(pass));

    std::vector<ModuleSemantics> mods;
    mods.emplace_back();
    mods.back().name = "a";
    mods.emplace_back();
    mods.back().name = "b";
    mods.emplace_back();
    mods.back().name = "c";

    pipeline.run_all(mods);
    BOOST_CHECK_EQUAL(raw->run_count, 3);
}

BOOST_AUTO_TEST_CASE(pass_names_reported) {
    OptimizationPipeline pipeline;
    pipeline.add_pass(std::make_unique<CountingPass>("alpha", nullptr));
    pipeline.add_pass(std::make_unique<CountingPass>("beta", nullptr));

    auto names = pipeline.pass_names();
    BOOST_REQUIRE_EQUAL(names.size(), 2u);
    BOOST_CHECK_EQUAL(names[0], "alpha");
    BOOST_CHECK_EQUAL(names[1], "beta");
}

/**
 * IRVisitor smoke test
 */

BOOST_AUTO_TEST_CASE(ir_visitor_walks_const_node) {
    ModuleSemantics mod;
    mod.name = "test";
    eta::reader::parser::Span sp{};
    auto* node = mod.emplace<core::Const>(sp, core::Literal{int64_t{42}});

    struct Visitor : IRVisitor<Visitor> {
        int visited = 0;
        void pre_visit(core::Node*, bool) { ++visited; }
    };

    Visitor v;
    v.visit(node, false);
    BOOST_CHECK_EQUAL(v.visited, 1);
}

BOOST_AUTO_TEST_CASE(ir_visitor_walks_if_children) {
    ModuleSemantics mod;
    mod.name = "test";
    eta::reader::parser::Span sp{};
    auto* test_n  = mod.emplace<core::Const>(sp, core::Literal{true});
    auto* conseq  = mod.emplace<core::Const>(sp, core::Literal{int64_t{1}});
    auto* alt     = mod.emplace<core::Const>(sp, core::Literal{int64_t{2}});
    auto* if_node = mod.emplace<core::If>(sp, test_n, conseq, alt);

    struct Visitor : IRVisitor<Visitor> {
        int visited = 0;
        void pre_visit(core::Node*, bool) { ++visited; }
    };

    Visitor v;
    v.visit(if_node, false);
    BOOST_CHECK_EQUAL(v.visited, 4); ///< if + test + conseq + alt
}

/**
 */

BOOST_FIXTURE_TEST_CASE(constant_fold_add_fixnums, OptFixture) {
    /// (+ 2 3) should fold to 5 at the IR level
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define result (+ 2 3)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 5);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_add_doubles, OptFixture) {
    /// (+ 1.5 2.5) should fold to 4.0
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define result (+ 1.5 2.5)))", std::move(passes));

    double d = std::bit_cast<double>(result);
    if (ops::is_boxed(result)) {
        auto fix = ops::decode<int64_t>(result);
        if (fix) d = static_cast<double>(*fix);
    }
    BOOST_CHECK_CLOSE(d, 4.0, 1e-10);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_sub_fixnums, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define result (- 10 3)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 7);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_mul_fixnums, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define result (* 4 5)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 20);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_div_exact, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define result (/ 10 2)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 5);
}

BOOST_FIXTURE_TEST_CASE(no_fold_non_constant, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define x 10) (define result (+ x 1)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 11); ///< correct result, but via runtime computation
}

BOOST_FIXTURE_TEST_CASE(constant_fold_reduces_instructions, OptFixture) {
    /**
     * With folding, (+ 2 3) should emit fewer instructions (one LoadConst
     * instead of LoadConst + LoadConst + LoadGlobal + Call)
     */
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto& func = compile_with_passes(
        "(module m (define result (+ 2 3)))", std::move(passes));

    /// Should NOT contain a Call instruction (the call to + was folded away)
    BOOST_CHECK_EQUAL(count_opcode(func, OpCode::Call), 0);
}

BOOST_FIXTURE_TEST_CASE(no_fold_keeps_add, OptFixture) {
    /**
     * Without folding, (+ x 1) must still have a Call (the emitter compiles
     * arithmetic builtins as generic Call instructions when no primitive
     * specialisation pass is enabled.
     */
    auto& func = compile_with_passes(
        "(module m (define x 10) (define result (+ x 1)))", {});

    BOOST_CHECK_GE(count_opcode_all(OpCode::Call), 1);
}

/**
 * Primitive specialisation
 */

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_arithmetic_opcodes, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define x 10) "
        "  (define y 2) "
        "  (define a (+ x y)) "
        "  (define b (- x y)) "
        "  (define c (* x y)) "
        "  (define d (/ x y)) "
        "  (define result (+ a (+ b (+ c d)))))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 45);

    BOOST_CHECK_GE(count_opcode_all(OpCode::Add), 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Sub), 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Mul), 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Div), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
}

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_list_and_eq_opcodes, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define p (cons 1 2)) "
        "  (define l (car p)) "
        "  (define r (cdr p)) "
        "  (define same (= l 1)) "
        "  (define result (if same (+ l r) 0)))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 3);

    BOOST_CHECK_GE(count_opcode_all(OpCode::Cons), 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Car), 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Cdr), 1);
    /// Numeric = lowers to NumCmp, not Eq (eqv?)
    BOOST_CHECK_GE(count_opcode_all(OpCode::NumCmp), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Eq), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
}

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_lowers_variadic_plus_to_chain, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m (define result (+ 1 2 3)))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 6);

    /// (+ 1 2 3) -> (Add (Add 1 2) 3)
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Add), 2);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
}

namespace {

/// Left-fold semantics of the variadic primitives, including inexact division.
constexpr std::string_view kVariadicArithProgram =
    "(module m "
    "  (define a 10) (define b 4) (define c 2) (define d 3) "
    "  (define result (if (= (+ a b c d) 19) "
    "                   (if (= (- a b c d) 1) "
    "                     (if (= (* a b c d) 240) "
    "                       (if (= (/ a b c) 1.25) 1 0) 0) 0) 0)))";

/// 2^62 + 2^62 overflows int64 part-way through the chain and promotes to flonum.
constexpr std::string_view kVariadicOverflowProgram =
    "(module m (define big 4611686018427387904) (define result (+ big big 1)))";

} // namespace

BOOST_FIXTURE_TEST_CASE(variadic_arith_chain_semantics, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(kVariadicArithProgram, std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Add), 3);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Sub), 3);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Mul), 3);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Div), 2);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
}

BOOST_FIXTURE_TEST_CASE(variadic_arith_chain_matches_primitive, OptFixture) {
    auto result = run_with_passes(kVariadicArithProgram, {});
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
}

BOOST_FIXTURE_TEST_CASE(variadic_arith_chain_overflow_matches_primitive, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    auto chained = run_with_passes(kVariadicOverflowProgram, std::move(passes));
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Add), 2);

    auto primitive = run_with_passes(kVariadicOverflowProgram, {});

    BOOST_REQUIRE(!ops::is_boxed(chained));
    BOOST_REQUIRE(!ops::is_boxed(primitive));
    BOOST_CHECK_EQUAL(std::bit_cast<double>(chained), 9223372036854775808.0);
    BOOST_CHECK_EQUAL(std::bit_cast<double>(chained), std::bit_cast<double>(primitive));
}

BOOST_FIXTURE_TEST_CASE(nullary_and_unary_arith_stay_calls, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m (define a 4) "
        "  (define result (if (= (+) 0) (if (= (- a) -4) (if (= (/ a) 0.25) 1 0) 0) 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Add), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Sub), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Div), 0);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Call), 3);
}

BOOST_FIXTURE_TEST_CASE(variadic_arith_chain_division_by_zero_is_catchable, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m (define a 6) (define z 0) "
        "  (define p (catch 'runtime.type-error (/ a 2 z))) "
        "  (define result (if (pair? p) 1 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Div), 2);
}

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_respects_shadowed_plus, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define + (lambda (a b) (- a b))) "
        "  (define x 7) "
        "  (define y 2) "
        "  (define result (+ x y)))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 5);

    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Add), 0);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Call), 1);
}

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_lowers_predicates_and_vector_access, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define v (vector 10 20 30)) "
        "  (define l (list 1)) "
        "  (define result "
        "    (if (null? l) 0 "
        "      (if (pair? l) "
        "        (if (not (eq? l v)) (+ (vector-ref v 1) (vector-length v)) 0) "
        "        0))))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 23);

    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::IsNull), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::IsPair), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Not), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::IsEq), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::VectorRef), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::VectorLength), 1);
}

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_respects_shadowed_null, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    /// The module's own null? and vector-ref are called, not the built-ins.
    auto result = run_with_passes(
        "(module m "
        "  (define null? (lambda (x) 5)) "
        "  (define vector-ref (lambda (v i) 6)) "
        "  (define result (+ (null? '()) (vector-ref 0 0))))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 11);

    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::IsNull), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::VectorRef), 0);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Call), 2);
}

BOOST_FIXTURE_TEST_CASE(primitive_specialisation_rewrites_tail_primitive_call, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define add2 (lambda (x y) (+ x y))) "
        "  (define result (add2 1 2)))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 3);

    BOOST_CHECK_GE(count_opcode_all(OpCode::Add), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::TailCall), 0);
}

BOOST_FIXTURE_TEST_CASE(pipeline_constant_fold_then_specialise, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto& func = compile_with_passes(
        "(module m (define result (+ 2 3)))",
        std::move(passes));

    BOOST_CHECK_EQUAL(count_opcode(func, OpCode::Call), 0);
    BOOST_CHECK_EQUAL(count_opcode(func, OpCode::Add), 0);
}

BOOST_FIXTURE_TEST_CASE(pipeline_specialises_non_constant_arithmetic, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto& func = compile_with_passes(
        "(module m (define x 10) (define result (+ x 1)))",
        std::move(passes));

    BOOST_CHECK_EQUAL(count_opcode(func, OpCode::Call), 0);
    BOOST_CHECK_GE(count_opcode(func, OpCode::Add), 1);
}

/**
 * Numeric comparison: NumCmp opcode must agree with the = < > <= >= primitives
 */

namespace {

/// Same program run with and without specialisation must give the same answer.
constexpr std::string_view kNumericEqProgram =
    "(module m "
    "  (define i 1) (define f 1.0) (define z 0.0) (define nz -0.0) (define nan +nan.0) "
    "  (define result (if (= i f) "
    "                   (if (= z nz) "
    "                     (if (= nan nan) 0 "
    "                       (if (= i 2) 0 1)) 0) 0)))";

constexpr std::string_view kComparisonProgram =
    "(module m "
    "  (define a 1) (define b 2.5) (define c 2) (define nan +nan.0) "
    "  (define result (if (< a b) "
    "                   (if (> b c) "
    "                     (if (<= c c) "
    "                       (if (>= c a) "
    "                         (if (< a nan) 0 "
    "                           (if (> a nan) 0 1)) 0) 0) 0) 0)))";

} // namespace

BOOST_FIXTURE_TEST_CASE(numcmp_numeric_eq_semantics, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    /// (= 1 1.0) #t, (= 0.0 -0.0) #t, (= nan nan) #f, (= 1 2) #f
    auto result = run_with_passes(kNumericEqProgram, std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::NumCmp), 4);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Eq), 0);
}

BOOST_FIXTURE_TEST_CASE(numcmp_numeric_eq_matches_primitive, OptFixture) {
    auto result = run_with_passes(kNumericEqProgram, {});
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::NumCmp), 0);
}

BOOST_FIXTURE_TEST_CASE(numcmp_ordering_semantics, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(kComparisonProgram, std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::NumCmp), 6);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
}

BOOST_FIXTURE_TEST_CASE(numcmp_ordering_matches_primitive, OptFixture) {
    auto result = run_with_passes(kComparisonProgram, {});
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
}

BOOST_FIXTURE_TEST_CASE(numcmp_variadic_comparison_stays_call, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m (define a 1) (define result (if (< a 2 3) 1 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::NumCmp), 0);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Call), 1);
}

BOOST_FIXTURE_TEST_CASE(numcmp_type_error_is_catchable, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define a 1) "
        "  (define p (catch 'runtime.type-error (< a 'x))) "
        "  (define result (if (pair? p) (if (eq? (car p) 'runtime-error) 1 0) 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::NumCmp), 1);
}

BOOST_FIXTURE_TEST_CASE(arith_opcode_type_error_is_catchable, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define a 1) "
        "  (define p (catch 'runtime.type-error (+ a 'x))) "
        "  (define q (catch 'runtime.type-error (/ a 0))) "
        "  (define result (if (pair? p) (if (pair? q) 1 0) 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Add), 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Div), 1);
}

BOOST_FIXTURE_TEST_CASE(car_cdr_opcode_type_error_is_catchable, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());

    auto result = run_with_passes(
        "(module m "
        "  (define a 1) "
        "  (define p (catch 'runtime.type-error (car a))) "
        "  (define q (catch 'runtime.type-error (cdr a))) "
        "  (define result (if (pair? p) (if (pair? q) 1 0) 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Car), 1);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Cdr), 1);
}

BOOST_FIXTURE_TEST_CASE(plus_negative_zero_matches_opcode, OptFixture) {
    /// (+ -0.0 -0.0) is -0.0 through both the Add opcode and the primitive
    constexpr std::string_view program =
        "(module m (define nz -0.0) (define result (+ nz nz)))";

    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    auto opcode = run_with_passes(program, std::move(passes));
    auto primitive = run_with_passes(program, {});

    BOOST_REQUIRE(!ops::is_boxed(opcode));
    BOOST_REQUIRE(!ops::is_boxed(primitive));
    BOOST_CHECK(std::signbit(std::bit_cast<double>(opcode)));
    BOOST_CHECK(std::signbit(std::bit_cast<double>(primitive)));
}

BOOST_FIXTURE_TEST_CASE(constant_fold_after_specialisation_folds_chain, OptFixture) {
    /// Driver order: specialisation always runs first, then etac -O's folding
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    passes.push_back(std::make_unique<passes::ConstantFolding>());
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto result = run_with_passes(
        "(module m (define result (* (+ 1 2 3) 2)))", std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 12);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Add), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Mul), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_after_specialisation_keeps_division_by_zero, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define p (catch 'runtime.type-error (/ 1 0))) "
        "  (define result (if (pair? p) 1 0)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
    BOOST_CHECK_GE(count_opcode_all(OpCode::Div), 1);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_respects_shadowed_plus, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m "
        "  (define + (lambda (a b) (- a b))) "
        "  (define result (+ 7 2)))",
        std::move(passes));
    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 5);
}

BOOST_FIXTURE_TEST_CASE(constant_fold_overflow_promotes_like_runtime, OptFixture) {
    /// 2^62 * 4 overflows int64: folding must promote to flonum, as the runtime does
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());

    auto result = run_with_passes(
        "(module m (define result (* 4611686018427387904 4)))", std::move(passes));

    BOOST_REQUIRE(!ops::is_boxed(result));
    BOOST_CHECK_EQUAL(std::bit_cast<double>(result), 18446744073709551616.0);
}

/**
 */

BOOST_FIXTURE_TEST_CASE(dead_code_elimination_begin, OptFixture) {
    /// After dead-code elimination, only 99 remains.
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto result = run_with_passes(
        "(module m (define result (begin 42 99)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 99);
}

BOOST_FIXTURE_TEST_CASE(dead_code_elimination_reduces_pop, OptFixture) {
    /**
     * With dead-code elimination, (begin 42 99) should not emit a Pop
     * for the dead constant 42.  One Pop remains: the module-init top-level
     * Pop that the emitter adds after every toplevel form.
     */
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto& func = compile_with_passes(
        "(module m (define result (begin 42 99)))", std::move(passes));

    /**
     * The dead constant + Pop pair inside the Begin is eliminated; only the
     * structural module-init Pop remains.
     */
    BOOST_CHECK_EQUAL(count_opcode(func, OpCode::Pop), 1);
}

BOOST_FIXTURE_TEST_CASE(dead_code_keeps_side_effects, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto result = run_with_passes(
        "(module m (define x 0) (define result (begin (set! x 1) x)))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 1);
}

BOOST_FIXTURE_TEST_CASE(dead_code_multiple_dead, OptFixture) {
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto result = run_with_passes(
        "(module m (define result (begin 1 2 3 4 5)))", std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 5);
}

/**
 */

BOOST_FIXTURE_TEST_CASE(pipeline_fold_then_dce, OptFixture) {
    /**
     * (begin (+ 1 2) (+ 3 4))
     * After constant folding: (begin 3 7)
     * After dead-code elimination: 7
     */
    std::vector<std::unique_ptr<OptimizationPass>> passes;
    passes.push_back(std::make_unique<passes::ConstantFolding>());
    passes.push_back(std::make_unique<passes::DeadCodeElimination>());

    auto result = run_with_passes(
        "(module m (define result (begin (+ 1 2) (+ 3 4))))",
        std::move(passes));

    auto decoded = ops::decode<int64_t>(result);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_CHECK_EQUAL(*decoded, 7);
}

// ---------------------------------------------------------------------------
// LetInlining
// ---------------------------------------------------------------------------

namespace {

/// The -O passes, with or without LetInlining.
std::vector<std::unique_ptr<OptimizationPass>> o_passes(bool inline_lets) {
    std::vector<std::unique_ptr<OptimizationPass>> out;
    out.push_back(std::make_unique<passes::PrimitiveSpecialisation>());
    if (inline_lets) out.push_back(std::make_unique<passes::LetInlining>());
    out.push_back(std::make_unique<passes::ConstantFolding>());
    out.push_back(std::make_unique<passes::DeadCodeElimination>());
    return out;
}

std::int64_t fixnum(LispVal v) {
    auto decoded = ops::decode<std::int64_t>(v);
    BOOST_REQUIRE(decoded.has_value());
    return *decoded;
}

const BytecodeFunction* function_named(const BytecodeFunctionRegistry& registry, std::string_view name) {
    for (const auto& func : registry.all()) {
        if (func.name == name) return &func;
    }
    return nullptr;
}

/// Runs @p source with and without LetInlining; the results, written, must match.
std::string same_with_and_without(std::string_view source) {
    OptFixture plain;
    OptFixture inlined;
    const auto expected = plain.written(plain.run_verified(source, o_passes(false)));
    const auto got = inlined.written(inlined.run_verified(source, o_passes(true)));
    BOOST_TEST(got == expected);
    return got;
}

} // namespace

BOOST_AUTO_TEST_CASE(let_inlining_removes_the_closure_and_the_call) {
    const char* source =
        "(module m "
        "  (define (f x) (let ((a (+ x 1)) (b 2)) (* a b))) "
        "  (define result (f 4)))";

    OptFixture plain;
    BOOST_CHECK_EQUAL(fixnum(plain.run_verified(source, o_passes(false))), 10);
    BOOST_CHECK_EQUAL(plain.count_opcode_all(OpCode::MakeClosure), 2);
    BOOST_CHECK_EQUAL(plain.count_opcode_all(OpCode::TailCall), 1);

    OptFixture inlined;
    BOOST_CHECK_EQUAL(fixnum(inlined.run_verified(source, o_passes(true))), 10);
    BOOST_CHECK_EQUAL(inlined.count_opcode_all(OpCode::MakeClosure), 1);  ///< f's
    BOOST_CHECK_EQUAL(inlined.count_opcode_all(OpCode::TailCall), 0);
    BOOST_CHECK_EQUAL(inlined.count_opcode_all(OpCode::Call), 1);         ///< (f 4)
}

BOOST_FIXTURE_TEST_CASE(let_inlining_at_module_level_with_let_star_and_nesting, OptFixture) {
    auto result = run_verified(
        "(module m "
        "  (define result "
        "    (let* ((a 1) (b (+ a 1)) (c (* b 3))) "
        "      (let ((d (- c a))) "
        "        (+ (* a 1000) (* b 100) (* c 10) d)))))",
        o_passes(true));
    BOOST_CHECK_EQUAL(fixnum(result), 1265);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::MakeClosure), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::Call), 0);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::TailCall), 0);
    /// Four variables, now slots of the module's init function.
    BOOST_CHECK_GE(init_stack_size, kFrameReserve + 4);
}

BOOST_AUTO_TEST_CASE(let_inlining_keeps_scopes_apart) {
    /// Shadowing, an initialiser that has a let of its own, a parallel swap,
    /// siblings, and a lambda three deep that captures from an inlined let.
    BOOST_TEST(same_with_and_without(
        "(module m "
        "  (define (g x) (let ((a (let ((b (* x 2))) (+ b 1)))) (let ((x a)) (* x 10)))) "
        "  (define result "
        "    (list (g 3) "
        "          (let ((x 1) (y 2)) (let ((x y) (y x)) (list x y))) "
        "          (let ((x 1)) (list (let ((x 2)) x) x)) "
        "          (list (let ((a 1)) a) (let ((b 'two)) b)) "
        "          (let ((x 5)) (let ((f (lambda () (lambda () (lambda () x))))) (((f))))))))")
        == "(70 (2 1) (2 1) (1 two) 5)");
}

BOOST_FIXTURE_TEST_CASE(let_inlining_leaves_other_calls, OptFixture) {
    /// A rest parameter, and a callee that is a variable, stay calls.
    auto result = run_verified(
        "(module m "
        "  (define f (lambda (y) y)) "
        "  (define result (+ ((lambda (a . more) (+ a (car more))) 1 2) (f 4))))",
        o_passes(true));
    BOOST_CHECK_EQUAL(fixnum(result), 7);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::MakeClosure), 2);
}

BOOST_AUTO_TEST_CASE(let_inlining_leaves_a_wrong_argument_count_to_fail_as_before) {
    const char* source =
        "(module m "
        "  (define result "
        "    (let ((e (catch ((lambda (a b) a) 1)))) "
        "      (list (car (cdr e)) (car (cdr (cdr e)))))))";
    BOOST_TEST(same_with_and_without(source).find("runtime.invalid-arity") != std::string::npos);

    OptFixture inlined;
    (void)inlined.run_verified(source, o_passes(true));
    BOOST_CHECK_EQUAL(inlined.count_opcode_all(OpCode::MakeClosure), 1);
}

BOOST_AUTO_TEST_CASE(let_inlining_keeps_error_messages_and_positions) {
    /// Errors in an initialiser and in a body: same tag, message and span.
    const auto got = same_with_and_without(
        "(module m\n"
        "  (define (where e) (list (car (cdr e)) (car (cdr (cdr e))) (car (cdr (cdr (cdr e))))))\n"
        "  (define (in-init x)\n"
        "    (let ((a (car x)))\n"
        "      a))\n"
        "  (define (in-body x)\n"
        "    (let ((i 1))\n"
        "      (vector-ref x i)))\n"
        "  (define result (list (where (catch (in-init 5))) (where (catch (in-body 5))))))");
    BOOST_TEST(got.find("(span 0 4 ") != std::string::npos);  ///< (car x), line 4
    BOOST_TEST(got.find("(span 0 8 ") != std::string::npos);  ///< (vector-ref x i), line 8
}

BOOST_FIXTURE_TEST_CASE(let_inlining_call_in_the_tail_of_a_non_tail_let_returns_to_it, OptFixture) {
    /// Were (g) still a tail call, f and h would return 5 instead of 15.
    auto result = run_verified(
        "(module m "
        "  (define (g) 5) "
        "  (define (f) (+ (let ((a 1)) (g)) 10)) "
        "  (define (h) (+ (let ((a 1)) (if (= a 1) (begin (g) (g)) 0)) 10)) "
        "  (define result (+ (f) (h))))",
        o_passes(true));
    BOOST_CHECK_EQUAL(fixnum(result), 30);
    BOOST_CHECK_EQUAL(count_opcode_all(OpCode::TailCall), 0);
}

BOOST_FIXTURE_TEST_CASE(let_inlining_call_in_the_tail_of_a_tail_let_stays_a_tail_call, OptFixture) {
    auto result = run_verified(
        "(module m "
        "  (define (count n) (let ((m (- n 1))) (if (= m 0) 'done (count m)))) "
        "  (define (loop-sum) "
        "    (let loop ((i 0)) (let ((j (+ i 1))) (if (= j 1000000) j (loop j))))) "
        "  (define result (if (eq? (count 1000000) 'done) (loop-sum) 0)))",
        o_passes(true));
    BOOST_CHECK_EQUAL(fixnum(result), 1000000);

    const auto* count = function_named(registry, "m:count");
    BOOST_REQUIRE(count);
    BOOST_CHECK_EQUAL(count_opcode(*count, OpCode::Call), 0);
    BOOST_CHECK_EQUAL(count_opcode(*count, OpCode::TailCall), 1);

    /// The loop's call, once inside a let of its own, is now its own tail: a jump.
    const auto* loop = function_named(registry, "m:loop");
    BOOST_REQUIRE(loop);
    BOOST_CHECK_EQUAL(count_opcode(*loop, OpCode::Call), 0);
    BOOST_CHECK_EQUAL(count_opcode(*loop, OpCode::TailCall), 0);
    BOOST_CHECK_GE(count_opcode(*loop, OpCode::Jump), 1);
}

BOOST_AUTO_TEST_CASE(let_inlining_stops_at_the_slot_limit) {
    const char* source = "(module m (define result (let ((a 2)) (* a 21))))";

    /// A full frame: the let stays a call.
    OptFixture full;
    auto result = full.run_verified(source, o_passes(true), [](ModuleSemantics& mod) {
        mod.stack_size = kFrameReserve + passes::LetInlining::kMaxSlots;
    });
    BOOST_CHECK_EQUAL(fixnum(result), 42);
    BOOST_CHECK_EQUAL(full.count_opcode_all(OpCode::MakeClosure), 1);

    /// One slot left: room for it.
    OptFixture room;
    result = room.run_verified(source, o_passes(true), [](ModuleSemantics& mod) {
        mod.stack_size = kFrameReserve + passes::LetInlining::kMaxSlots - 1;
    });
    BOOST_CHECK_EQUAL(fixnum(result), 42);
    BOOST_CHECK_EQUAL(room.count_opcode_all(OpCode::MakeClosure), 0);
}

BOOST_AUTO_TEST_CASE(let_inlining_keeps_letrec_and_named_let) {
    BOOST_TEST(same_with_and_without(
        "(module m "
        "  (define (parity n) "
        "    (letrec ((ev? (lambda (k) (if (= k 0) #t (od? (- k 1))))) "
        "             (od? (lambda (k) (if (= k 0) #f (ev? (- k 1)))))) "
        "      (if (ev? n) 'even 'odd))) "
        "  (define (sum-to n) (let loop ((i 0) (acc 0)) (if (> i n) acc (loop (+ i 1) (+ acc i))))) "
        "  (define result (list (parity 10) (parity 7) (sum-to 100))))")
        == "(even odd 5050)");
}

BOOST_AUTO_TEST_CASE(let_inlining_gives_each_run_its_own_cell) {
    /// Each pass of the loop binds n afresh; each closure keeps its own.
    BOOST_TEST(same_with_and_without(
        "(module m "
        "  (define (counters) "
        "    (let loop ((i 0) (acc '())) "
        "      (if (= i 3) acc "
        "          (let ((n (* i 10))) "
        "            (loop (+ i 1) (cons (lambda () (set! n (+ n 1)) n) acc)))))) "
        "  (define result "
        "    (let ((cs (counters))) "
        "      (list ((car cs)) ((car cs)) ((car (cdr cs))) ((car (cdr (cdr cs))))))))")
        == "(21 22 11 1)");
}

BOOST_AUTO_TEST_SUITE_END()

