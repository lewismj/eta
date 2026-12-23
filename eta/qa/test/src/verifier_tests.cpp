/**
 * @file verifier_tests.cpp
 * @brief The bytecode verifier: stack depth along every path, and that every
 * function a VM runs has been through it.
 */

#include <boost/test/unit_test.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "eta/interpreter/module_path.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/runtime/vm/verifier.h"
#include "eta/runtime/vm/vm.h"
#include "eta/semantics/emitter.h"
#include "eta/session/driver.h"

namespace fs = std::filesystem;

using eta::runtime::vm::BytecodeFunction;
using eta::runtime::vm::Instruction;
using eta::runtime::vm::OpCode;
using eta::runtime::vm::VerifyContext;

#ifndef ETA_STDLIB_DIR
#define ETA_STDLIB_DIR ""
#endif

namespace {

/// A function with one constant (Nil), a frame of @p stack_size and @p code.
BytecodeFunction function_of(std::vector<Instruction> code, std::uint32_t stack_size = 4) {
    BytecodeFunction func;
    func.name = "t";
    func.stack_size = stack_size;
    func.constants.push_back(eta::runtime::nanbox::Nil);
    func.code = std::move(code);
    return func;
}

auto verify(const BytecodeFunction& func) {
    return eta::runtime::vm::verify_function(func, VerifyContext{});
}

/// The verifier's message for @p func, or "" when it passes.
std::string rejection(const BytecodeFunction& func) {
    auto r = verify(func);
    return r ? std::string() : eta::runtime::vm::describe(func, r.error());
}

constexpr std::uint32_t back(int offset) { return static_cast<std::uint32_t>(offset); }

std::string diagnostics_of(const eta::session::Driver& driver) {
    std::ostringstream out;
    driver.diagnostics().print_all(out, /*use_color=*/false, driver.file_resolver());
    return out.str();
}

}  // namespace

BOOST_AUTO_TEST_SUITE(verifier_tests)

BOOST_AUTO_TEST_CASE(straight_line_code_passes_and_reports_its_depth) {
    auto r = verify(function_of({
        {OpCode::LoadConst, 0}, {OpCode::LoadConst, 0}, {OpCode::LoadConst, 0},
        {OpCode::Cons, 0}, {OpCode::Cons, 0}, {OpCode::Return, 0}}));
    BOOST_REQUIRE(r.has_value());
    BOOST_TEST(*r == 3u);
}

BOOST_AUTO_TEST_CASE(an_instruction_with_too_few_operands_is_rejected) {
    /// Return with nothing to return.
    auto r = verify(function_of({{OpCode::Return, 0}}));
    BOOST_REQUIRE(!r.has_value());
    BOOST_TEST(r.error().pc == 0u);

    /**
     * Pop with no operands: the run loop's own check counts from the frame
     * pointer, so this would have popped one of the frame's locals.
     */
    BOOST_TEST(!verify(function_of({{OpCode::Pop, 0}, {OpCode::LoadConst, 0}, {OpCode::Return, 0}})));

    /// A call takes the callee and its arguments.
    auto call = verify(function_of({{OpCode::LoadConst, 0}, {OpCode::Call, 1}, {OpCode::Return, 0}}));
    BOOST_REQUIRE(!call.has_value());
    BOOST_TEST(call.error().pc == 1u);
}

BOOST_AUTO_TEST_CASE(running_past_the_last_instruction_is_rejected) {
    auto r = verify(function_of({{OpCode::LoadConst, 0}}));
    BOOST_REQUIRE(!r.has_value());
    BOOST_TEST(r.error().message.find("past the last instruction") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(both_arms_of_an_if_leave_one_value) {
    BOOST_TEST(rejection(function_of({
        {OpCode::LoadConst, 0},      ///< 0: test
        {OpCode::JumpIfFalse, 2},    ///< 1: to 4
        {OpCode::LoadConst, 0},      ///< 2: then
        {OpCode::Jump, 1},           ///< 3: to 5
        {OpCode::LoadConst, 0},      ///< 4: else
        {OpCode::Return, 0},         ///< 5
    })) == "");
}

BOOST_AUTO_TEST_CASE(paths_that_meet_with_different_depths_are_rejected) {
    auto r = verify(function_of({
        {OpCode::LoadConst, 0},      ///< 0
        {OpCode::JumpIfFalse, 1},    ///< 1: to 3 with nothing on the stack
        {OpCode::LoadConst, 0},      ///< 2: falls into 3 with one value
        {OpCode::LoadConst, 0},      ///< 3
        {OpCode::Return, 0},         ///< 4
    }));
    BOOST_REQUIRE(!r.has_value());
    BOOST_TEST(r.error().message.find("paths meet at instruction 3") != std::string::npos);

    /// A backward jump that is not to the entry keeps its depth.
    BOOST_TEST(!verify(function_of({
        {OpCode::Nop, 0}, {OpCode::LoadConst, 0}, {OpCode::Jump, back(-2)}})));
}

BOOST_AUTO_TEST_CASE(a_catch_handler_starts_with_the_payload_pushed) {
    /// The handler is reached both by a throw (payload) and from PopCatch (body value).
    BOOST_TEST(rejection(function_of({
        {OpCode::SetupCatch, 2},     ///< 0: tag constant 0, handler 3
        {OpCode::LoadConst, 0},      ///< 1: body
        {OpCode::PopCatch, 0},       ///< 2
        {OpCode::Return, 0},         ///< 3: handler
    })) == "");

    /// A body that leaves nothing disagrees with the handler.
    BOOST_TEST(!verify(function_of({
        {OpCode::SetupCatch, 1}, {OpCode::PopCatch, 0}, {OpCode::Return, 0}})));
}

BOOST_AUTO_TEST_CASE(a_self_tail_call_back_to_the_entry_starts_again_with_an_empty_stack) {
    BOOST_TEST(rejection(function_of({
        {OpCode::LoadConst, 0},      ///< 0
        {OpCode::LoadConst, 0},      ///< 1
        {OpCode::JumpIfFalse, 2},    ///< 2: to 5
        {OpCode::Jump, back(-4)},    ///< 3: to 0, one value left behind
        {OpCode::Nop, 0},            ///< 4: never reached
        {OpCode::Return, 0},         ///< 5
    })) == "");
}

BOOST_AUTO_TEST_CASE(locals_must_lie_inside_the_frame) {
    /// With no stack size, the frame holds just the arguments.
    auto with_arity = [](std::vector<Instruction> code) {
        auto func = function_of(std::move(code), /*stack_size=*/0);
        func.arity = 1;
        return func;
    };
    BOOST_TEST(rejection(with_arity({{OpCode::LoadLocal, 0}, {OpCode::Return, 0}})) == "");
    const auto outside = rejection(with_arity({{OpCode::LoadLocal, 1}, {OpCode::Return, 0}}));
    BOOST_TEST(outside.find("outside the frame") != std::string::npos);

    /// A rest list needs a slot after the required arguments.
    auto rest = function_of({{OpCode::LoadConst, 0}, {OpCode::Return, 0}}, /*stack_size=*/1);
    rest.arity = 1;
    rest.has_rest = true;
    BOOST_TEST(!verify(rest));
}

BOOST_AUTO_TEST_CASE(an_unimplemented_opcode_ends_its_path) {
    /// run_loop stops with an error there, so nothing follows it.
    BOOST_TEST(rejection(function_of({{OpCode::WamProceed, 0}})) == "");
}

BOOST_AUTO_TEST_CASE(the_message_names_the_function_and_instruction) {
    BOOST_TEST(rejection(function_of({{OpCode::Return, 0}})).find(
                   "bytecode verifier: t, instruction 0 (Return)") == 0u);
}

BOOST_AUTO_TEST_CASE(a_registry_range_is_marked_verified) {
    eta::semantics::BytecodeFunctionRegistry registry;
    registry.add(function_of({{OpCode::LoadConst, 0}, {OpCode::Return, 0}}));

    BytecodeFunction outer;
    outer.name = "outer";
    outer.stack_size = 4;
    outer.constants.push_back(eta::runtime::vm::encode_func_index(0));
    outer.code = {{OpCode::MakeClosure, (0u << 16) | 0u}, {OpCode::Return, 0}};
    BytecodeFunction standalone = outer;
    registry.add(std::move(outer));

    auto r = eta::runtime::vm::verify_registry_range(registry, 0, 2, std::nullopt);
    BOOST_REQUIRE_MESSAGE(r.has_value(), (r ? std::string() : r.error()));
    BOOST_TEST(registry.get(0)->verified);
    BOOST_TEST(registry.get(1)->verified);
    BOOST_TEST(registry.get(1)->max_stack_depth == 1u);

    /// Outside a registry there is nothing for MakeClosure to name.
    auto alone = eta::runtime::vm::verify_standalone(standalone, std::nullopt);
    BOOST_REQUIRE(!alone.has_value());
    BOOST_TEST(alone.error().find("no function table") != std::string::npos);
    BOOST_TEST(!standalone.verified);
}

BOOST_AUTO_TEST_CASE(every_function_compiled_from_source_is_verified) {
    const fs::path stdlib(ETA_STDLIB_DIR);
    BOOST_REQUIRE(fs::is_directory(stdlib));
    eta::session::Driver driver(eta::interpreter::ModulePathResolver({stdlib}));

    /// Some of the stdlib, and an actor, whose code the child VM verifies again.
    eta::runtime::nanbox::LispVal result{eta::runtime::nanbox::Nil};
    const bool ok = driver.run_source(
        "(module verifier.check\n"
        "  (import std.core std.collections std.actor)\n"
        "  (begin\n"
        "    (define result\n"
        "      (let ((me (self)))\n"
        "        (spawn (lambda () (send me (list 'done (+ 40 2)))))\n"
        "        (car (cdr (receive-match\n"
        "                    (lambda (m) (and (pair? m) (eq? (car m) 'done)))\n"
        "                    60000)))))))\n",
        &result, "result");
    BOOST_REQUIRE_MESSAGE(ok, diagnostics_of(driver));
    BOOST_TEST(eta::runtime::nanbox::ops::decode<std::int64_t>(result).value_or(0) == 42);

    std::size_t unverified = 0;
    std::string first;
    for (const auto& func : driver.registry().all()) {
        if (func.verified) continue;
        if (unverified++ == 0) first = func.name;
    }
    BOOST_TEST(driver.registry().size() > 0u);
    BOOST_CHECK_MESSAGE(unverified == 0u,
                        unverified << " functions unverified, the first " << first);
}

BOOST_AUTO_TEST_CASE(an_empty_begin_leaves_nil) {
    /**
     * The verifier's first find: (begin) emitted nothing, so (list 3 (begin) 4)
     * built (() 3 4) from whatever lay below on the stack, and an empty arm
     * of when/unless returned by taking a value from the frame's spare slots.
     */
    eta::session::Driver driver(eta::interpreter::ModulePathResolver{});
    eta::runtime::nanbox::LispVal result{eta::runtime::nanbox::Nil};
    const bool ok = driver.run_source(
        "(module verifier.empty-begin\n"
        "  (begin\n"
        "    (define (arm x) (if x (begin) 'other))\n"
        "    (define l (list 3 (begin) 4))\n"
        "    (define result\n"
        "      (and (= (length l) 3) (= (car l) 3) (null? (car (cdr l)))\n"
        "           (null? (arm #t)) (eq? (arm #f) 'other)))))\n",
        &result, "result");
    BOOST_REQUIRE_MESSAGE(ok, diagnostics_of(driver));
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(the_loader_rejects_an_etac_whose_stack_goes_wrong) {
    eta::session::Driver driver(eta::interpreter::ModulePathResolver{});

    /**
     * Pop on an empty stack, then return Nil.  The file is well formed, so it
     * reads; before the verifier, the Pop took one of the frame's locals.
     */
    eta::semantics::BytecodeFunctionRegistry file_registry;
    auto bad = function_of({{OpCode::Pop, 0}, {OpCode::LoadConst, 0}, {OpCode::Return, 0}});
    bad.name = "bad_init";
    bad.source_map.resize(bad.code.size());
    file_registry.add(std::move(bad));

    eta::runtime::vm::ModuleEntry mod;
    mod.name = "verifier.bad";
    mod.init_func_index = 0;
    mod.total_globals = static_cast<std::uint32_t>(driver.builtin_count());
    mod.first_func_index = 0;
    mod.func_count = 1;

    const fs::path dir = fs::temp_directory_path() /
        ("eta_verifier_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const fs::path artifact = dir / "bad.etac";
    /// The source written beside it later; the hash matches, so the .etac is not stale.
    const std::string source_text = "(module verifier.bad (begin (define result 7)))\n";
    {
        eta::runtime::vm::BytecodeSerializer serializer(driver.heap(), driver.intern_table());
        std::ofstream out(artifact, std::ios::binary);
        BOOST_REQUIRE(serializer.serialize({mod}, file_registry,
                                           eta::runtime::vm::BytecodeSerializer::hash_source(source_text),
                                           /*include_debug=*/false, out, {},
                                           static_cast<std::uint32_t>(driver.builtin_count()),
                                           std::nullopt, {}, nullptr,
                                           driver.extension_env_hash()));
    }

    const bool ok = driver.run_etac_file(artifact);
    const auto diagnostics = diagnostics_of(driver);
    BOOST_TEST(!ok);
    BOOST_TEST(diagnostics.find("bytecode verifier: bad_init, instruction 0 (Pop)") != std::string::npos,
               diagnostics);
    BOOST_TEST(diagnostics.find("no sibling source") != std::string::npos, diagnostics);

    /// With the source beside it, the program runs from the source instead.
    {
        std::ofstream source(dir / "bad.eta", std::ios::binary);
        source << source_text;
    }
    eta::session::Driver second(eta::interpreter::ModulePathResolver{});
    const bool fell_back = second.run_etac_file(artifact);
    const auto second_diagnostics = diagnostics_of(second);
    std::error_code ec;
    fs::remove_all(dir, ec);

    BOOST_TEST(fell_back, second_diagnostics);
    BOOST_TEST(second_diagnostics.find("stale") == std::string::npos, second_diagnostics);
    BOOST_TEST(second_diagnostics.find("rejected .etac bad.etac: bytecode verifier") != std::string::npos,
               second_diagnostics);
    BOOST_TEST(second_diagnostics.find("falling back to source") != std::string::npos,
               second_diagnostics);
}

BOOST_AUTO_TEST_SUITE_END()

/**
 * The fast loop: verified functions run without per-instruction checks and
 * poll at calls, returns and backward jumps; anything else runs checked.
 */
BOOST_AUTO_TEST_SUITE(fast_loop_tests)

namespace {

using eta::runtime::vm::VM;

eta::runtime::nanbox::LispVal fixnum(std::int64_t n) {
    auto v = eta::runtime::nanbox::ops::encode<std::int64_t>(n);
    BOOST_REQUIRE(v.has_value());
    return *v;
}

/// Sum 1..100 with a backward jump: (let loop ((i 100) (acc 0)) (if (eqv? i 0) acc (loop (- i 1) (+ acc i))))
BytecodeFunction summing_loop() {
    auto func = function_of({
        {OpCode::LoadConst, 1}, {OpCode::StoreLocal, 0},   //  0: i = 100
        {OpCode::LoadConst, 2}, {OpCode::StoreLocal, 1},   //  2: acc = 0
        {OpCode::LoadLocal, 0}, {OpCode::LoadConst, 2},    //  4: loop: i == 0 ?
        {OpCode::Eq, 0},        {OpCode::JumpIfFalse, 2},  //  6
        {OpCode::LoadLocal, 1}, {OpCode::Return, 0},       //  8: return acc
        {OpCode::LoadLocal, 1}, {OpCode::LoadLocal, 0},    // 10: acc = acc + i
        {OpCode::Add, 0},       {OpCode::StoreLocal, 1},   // 12
        {OpCode::LoadLocal, 0}, {OpCode::LoadConst, 3},    // 14: i = i - 1
        {OpCode::Sub, 0},       {OpCode::StoreLocal, 0},   // 16
        {OpCode::Jump, back(-15)},                         // 18: to 4
    }, 2);
    func.name = "summing_loop";
    func.constants.push_back(fixnum(100));
    func.constants.push_back(fixnum(0));
    func.constants.push_back(fixnum(1));
    return func;
}

std::string message_of(const eta::runtime::error::RuntimeError& err) {
    if (const auto* vm_err = std::get_if<eta::runtime::error::VMError>(&err)) return vm_err->message;
    return "(not a VM error)";
}

struct VmFixture {
    eta::runtime::memory::heap::Heap heap{1024 * 1024};
    eta::runtime::memory::intern::InternTable intern_table;
    VM vm{heap, intern_table};
};

} // namespace

BOOST_FIXTURE_TEST_CASE(verified_and_unverified_code_agree_on_result_and_reductions, VmFixture) {
    auto checked = summing_loop();
    auto fast = summing_loop();
    BOOST_REQUIRE(eta::runtime::vm::verify_standalone(fast, std::nullopt).has_value());
    BOOST_REQUIRE(fast.verified);
    BOOST_REQUIRE(!checked.verified);

    auto slow_result = vm.execute(checked);
    BOOST_REQUIRE(slow_result.has_value());
    const auto slow_reductions = vm.reductions();
    vm.reset_reductions();

    auto fast_result = vm.execute(fast);
    BOOST_REQUIRE(fast_result.has_value());
    BOOST_TEST(*fast_result == fixnum(5050));
    BOOST_TEST(*fast_result == *slow_result);
    /// One per instruction in both loops; the fast one adds them up at safepoints and on leaving.
    BOOST_TEST(vm.reductions() == slow_reductions);
}

BOOST_FIXTURE_TEST_CASE(a_verified_loop_yields_at_backward_jumps_and_resumes, VmFixture) {
    auto func = summing_loop();
    BOOST_REQUIRE(eta::runtime::vm::verify_standalone(func, std::nullopt).has_value());

    VM::ExecuteSliceOptions options;
    options.enable_yield = true;
    options.reduction_budget = 10;

    int slices = 0;
    for (;;) {
        auto slice = vm.execute_with_status(func, options);
        BOOST_REQUIRE_MESSAGE(slice.has_value(), message_of(slice.error()));
        ++slices;
        if (slice->status == VM::ExecuteSliceStatus::Finished) {
            BOOST_TEST(slice->value == fixnum(5050));
            break;
        }
        BOOST_REQUIRE(slice->status == VM::ExecuteSliceStatus::BudgetExhausted);
        BOOST_REQUIRE(slices < 10000);
    }
    /// About 1500 instructions at 10 a slice, give or take a loop body.
    BOOST_TEST(slices > 50);
}

BOOST_FIXTURE_TEST_CASE(an_interrupt_stops_a_verified_loop, VmFixture) {
    /// Loops for ever: a jump back to the entry.
    auto func = function_of({{OpCode::Jump, back(-1)}});
    BOOST_REQUIRE(eta::runtime::vm::verify_standalone(func, std::nullopt).has_value());

    vm.request_interrupt();
    /// A budget, so a missed interrupt shows as a yield rather than a hang.
    VM::ExecuteSliceOptions options;
    options.enable_yield = true;
    options.reduction_budget = 1000;
    auto result = vm.execute_with_status(func, options);
    BOOST_REQUIRE(!result.has_value());
    BOOST_TEST(message_of(result.error()) == "Execution interrupted");
}

BOOST_FIXTURE_TEST_CASE(a_verified_function_hands_unverified_code_to_the_checked_loop, VmFixture) {
    /// Pops an empty stack: only the checked loop's operand check stops it.
    auto bad = function_of({{OpCode::Pop, 0}, {OpCode::LoadConst, 0}, {OpCode::Return, 0}}, 0);
    bad.name = "bad";
    vm.set_function_resolver([&](std::uint32_t index) -> const BytecodeFunction* {
        return index == 0 ? &bad : nullptr;
    });

    BytecodeFunction main;
    main.name = "main";
    main.stack_size = 1;
    main.constants.push_back(eta::runtime::vm::encode_func_index(0));
    main.code = {{OpCode::MakeClosure, (0u << 16) | 0u}, {OpCode::Call, 0}, {OpCode::Return, 0}};
    /// Verified with a function table in real use; marked by hand here.
    main.verified = true;

    auto result = vm.execute(main);
    BOOST_REQUIRE(!result.has_value());
    BOOST_TEST(message_of(result.error()) == "stack underflow in Pop");
}

BOOST_AUTO_TEST_SUITE_END()
