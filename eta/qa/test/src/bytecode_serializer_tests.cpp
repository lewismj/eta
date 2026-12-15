#include <boost/test/unit_test.hpp>
#include <array>
#include <sstream>

#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/runtime/vm/bytecode.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/factory.h"
#include "eta/semantics/emitter.h"

/// Reuse the emitter fixture for full round-trip tests
#include "eta/reader/lexer.h"
#include "eta/reader/expander.h"
#include "eta/semantics/semantic_analyzer.h"

using namespace eta;
using namespace eta::runtime;
using namespace eta::runtime::vm;
using namespace eta::runtime::nanbox;

/**
 * Fixture
 */

struct SerializerFixture {
    memory::heap::Heap heap{1024 * 1024};
    memory::intern::InternTable intern_table;
    BytecodeSerializer serializer{heap, intern_table};

    /// Round-trip helper: serialize then deserialize
    std::expected<EtacFile, SerializerError>
    roundtrip(const std::vector<ModuleEntry>& mods,
              const semantics::BytecodeFunctionRegistry& reg,
              uint64_t hash = 42,
              bool debug = true,
              uint32_t num_builtins = 0,
              const std::optional<PackageMetadata>& package_metadata = std::nullopt,
              const std::vector<DependencyHashEntry>& dependency_hashes = {},
              const std::array<uint8_t, 16>* compiler_id = nullptr,
              uint64_t extension_env_hash = 0) {
        std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
        if (!serializer.serialize(mods, reg, hash, debug, ss, {}, num_builtins,
                                  package_metadata, dependency_hashes, compiler_id,
                                  extension_env_hash)) {
            return std::unexpected(SerializerError::IOError);
        }
        ss.seekg(0);
        return serializer.deserialize(ss);
    }
};

BOOST_FIXTURE_TEST_SUITE(bytecode_serializer_tests, SerializerFixture)

/**
 * Basic round-trips
 */

BOOST_AUTO_TEST_CASE(roundtrip_empty_registry) {
    semantics::BytecodeFunctionRegistry reg;
    std::vector<ModuleEntry> mods;
    auto result = roundtrip(mods, reg);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION);
    BOOST_CHECK(result->has_extension_env_hash);
    BOOST_CHECK_EQUAL(result->extension_env_hash, 0u);
    BOOST_CHECK(result->has_compiler_id);
    BOOST_CHECK_EQUAL(result->modules.size(), 0u);
    BOOST_CHECK_EQUAL(result->registry.size(), 0u);
}

BOOST_AUTO_TEST_CASE(roundtrip_single_function) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "test_init";
    func.arity = 0;
    func.has_rest = false;
    func.stack_size = 8;
    func.code.push_back({OpCode::LoadConst, 0});
    func.code.push_back({OpCode::Return, 0});
    func.constants.push_back(Nil);
    func.source_map.push_back({});
    func.source_map.push_back({});
    reg.add(std::move(func));

    ModuleEntry mod;
    mod.name = "test";
    mod.init_func_index = 0;
    mod.total_globals = 10;

    auto result = roundtrip({mod}, reg);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->registry.size(), 1u);
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_CHECK_EQUAL(f->name, "test_init");
    BOOST_CHECK_EQUAL(f->arity, 0u);
    BOOST_CHECK_EQUAL(f->stack_size, 8u);
    BOOST_CHECK_EQUAL(f->code.size(), 2u);
    BOOST_CHECK(f->code[0].opcode == OpCode::LoadConst);
    BOOST_CHECK(f->code[1].opcode == OpCode::Return);
}

BOOST_AUTO_TEST_CASE(roundtrip_all_constant_types) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "consts";
    func.arity = 0;
    func.stack_size = 4;

    /// Nil
    func.constants.push_back(Nil);
    /// True
    func.constants.push_back(True);
    /// Fixnum
    auto fix = ops::encode(int64_t{12345}).value();
    func.constants.push_back(fix);
    /// Double
    auto dbl = ops::encode(3.14).value();
    func.constants.push_back(dbl);
    /// Char
    auto ch = ops::encode(char32_t{0x41}).value();
    func.constants.push_back(ch);
    /// String
    auto str_id = intern_table.intern("hello").value();
    func.constants.push_back(ops::box(Tag::String, str_id));
    /// Symbol
    auto sym_id = intern_table.intern("foo").value();
    func.constants.push_back(ops::box(Tag::Symbol, sym_id));
    /// FuncIndex
    func.constants.push_back(encode_func_index(99));

    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_CHECK_EQUAL(f->constants.size(), 8u);

    /// Nil
    BOOST_CHECK_EQUAL(f->constants[0], Nil);
    /// True
    BOOST_CHECK_EQUAL(f->constants[1], True);
    /// Fixnum
    auto decoded_fix = ops::decode<int64_t>(f->constants[2]);
    BOOST_CHECK(decoded_fix.has_value());
    BOOST_CHECK_EQUAL(*decoded_fix, 12345);
    /// Double
    auto decoded_dbl = ops::decode<double>(f->constants[3]);
    BOOST_CHECK(decoded_dbl.has_value());
    BOOST_CHECK_CLOSE(*decoded_dbl, 3.14, 0.001);
    /// Char
    auto decoded_ch = ops::decode<char32_t>(f->constants[4]);
    BOOST_CHECK(decoded_ch.has_value());
    BOOST_CHECK_EQUAL(static_cast<uint32_t>(*decoded_ch), uint32_t{0x41});
    /// String
    BOOST_CHECK(ops::is_boxed(f->constants[5]));
    BOOST_CHECK(ops::tag(f->constants[5]) == Tag::String);
    auto sv5 = intern_table.get_string(ops::payload(f->constants[5]));
    BOOST_CHECK(sv5.has_value());
    BOOST_CHECK_EQUAL(std::string(*sv5), "hello");
    /// Symbol
    BOOST_CHECK(ops::tag(f->constants[6]) == Tag::Symbol);
    auto sv6 = intern_table.get_string(ops::payload(f->constants[6]));
    BOOST_CHECK(sv6.has_value());
    BOOST_CHECK_EQUAL(std::string(*sv6), "foo");
    /// FuncIndex
    BOOST_CHECK(is_func_index(f->constants[7]));
    BOOST_CHECK_EQUAL(decode_func_index(f->constants[7]), 99u);
}

BOOST_AUTO_TEST_CASE(roundtrip_all_opcodes) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "all_ops";
    func.arity = 0;
    func.stack_size = 4;

    /// Add one of each opcode
    func.code.push_back({OpCode::Nop, 0});
    func.code.push_back({OpCode::LoadConst, 0});
    func.code.push_back({OpCode::LoadLocal, 1});
    func.code.push_back({OpCode::StoreLocal, 2});
    func.code.push_back({OpCode::LoadUpval, 3});
    func.code.push_back({OpCode::StoreUpval, 4});
    func.code.push_back({OpCode::LoadGlobal, 5});
    func.code.push_back({OpCode::StoreGlobal, 6});
    func.code.push_back({OpCode::Pop, 0});
    func.code.push_back({OpCode::Dup, 0});
    func.code.push_back({OpCode::Jump, 7});
    func.code.push_back({OpCode::JumpIfFalse, 8});
    func.code.push_back({OpCode::Call, 2});
    func.code.push_back({OpCode::TailCall, 3});
    func.code.push_back({OpCode::Return, 0});
    func.code.push_back({OpCode::MakeClosure, 0});
    func.code.push_back({OpCode::Cons, 0});
    func.code.push_back({OpCode::Car, 0});
    func.code.push_back({OpCode::Cdr, 0});
    func.code.push_back({OpCode::Add, 0});
    func.code.push_back({OpCode::Sub, 0});
    func.code.push_back({OpCode::Mul, 0});
    func.code.push_back({OpCode::Div, 0});
    func.code.push_back({OpCode::Eq, 0});
    func.code.push_back({OpCode::Values, 2});
    func.code.push_back({OpCode::CallWithValues, 0});
    func.code.push_back({OpCode::DynamicWind, 0});
    func.code.push_back({OpCode::CallCC, 0});
    func.code.push_back({OpCode::PatchClosureUpval, 0});
    func.code.push_back({OpCode::Apply, 1});
    func.code.push_back({OpCode::TailApply, 1});
    func.code.push_back({OpCode::SetupCatch, 0});
    func.code.push_back({OpCode::PopCatch, 0});
    func.code.push_back({OpCode::Throw, 0});
    func.code.push_back({OpCode::MakeLogicVar, 0});
    func.code.push_back({OpCode::Unify, 0});
    func.code.push_back({OpCode::DerefLogicVar, 0});
    func.code.push_back({OpCode::TrailMark, 0});
    func.code.push_back({OpCode::UnwindTrail, 0});
    func.code.push_back({OpCode::CopyTerm, 0});
    func.code.push_back({OpCode::_Reserved1, 0});
    func.code.push_back({OpCode::_Reserved2, 0});
    func.code.push_back({OpCode::NumCmp, 1});
    func.code.push_back({OpCode::MakeCell, 0});
    func.code.push_back({OpCode::CellRef, 0});
    func.code.push_back({OpCode::CellSet, 0});
    func.code.push_back({OpCode::WamGetVar, 1});
    func.code.push_back({OpCode::WamGetVal, 2});
    func.code.push_back({OpCode::WamGetConst, 3});
    func.code.push_back({OpCode::WamGetStruct, 4});
    func.code.push_back({OpCode::WamGetList, 5});
    func.code.push_back({OpCode::WamPutVar, 6});
    func.code.push_back({OpCode::WamPutVal, 7});
    func.code.push_back({OpCode::WamPutConst, 8});
    func.code.push_back({OpCode::WamPutStruct, 9});
    func.code.push_back({OpCode::WamPutList, 10});
    func.code.push_back({OpCode::WamUnifyVar, 11});
    func.code.push_back({OpCode::WamUnifyVal, 12});
    func.code.push_back({OpCode::WamUnifyConst, 13});
    func.code.push_back({OpCode::WamUnifyVoid, 14});
    func.code.push_back({OpCode::WamAllocate, 15});
    func.code.push_back({OpCode::WamDeallocate, 16});
    func.code.push_back({OpCode::WamCall, 17});
    func.code.push_back({OpCode::WamExecute, 18});
    func.code.push_back({OpCode::WamProceed, 19});
    func.code.push_back({OpCode::WamTryMeElse, 20});
    func.code.push_back({OpCode::WamRetryMeElse, 21});
    func.code.push_back({OpCode::WamTrustMe, 22});
    func.code.push_back({OpCode::WamSwitchOnTerm, 23});
    func.code.push_back({OpCode::WamSwitchOnConst, 24});
    func.code.push_back({OpCode::WamSwitchOnStruct, 25});

    func.constants.push_back(Nil);
    for (size_t i = 0; i < func.code.size(); ++i)
        func.source_map.push_back({});
    /// Satisfy the verifier: upvals 3 and 4 exist, and MakeClosure (const 0,
    /// zero upvals) names an upval-free function.
    func.upval_names.resize(5);
    func.constants[0] = encode_func_index(1);
    reg.add(std::move(func));

    BytecodeFunction leaf;
    leaf.name = "leaf";
    leaf.code.push_back({OpCode::Return, 0});
    leaf.source_map.push_back({});
    reg.add(std::move(leaf));

    ModuleEntry mod;
    mod.name = "all_ops";
    mod.total_globals = 7;   ///< LoadGlobal 5 / StoreGlobal 6
    mod.func_count = 2;

    auto result = roundtrip({mod}, reg);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_CHECK_EQUAL(f->code.size(), 71u);
    /// Spot-check some opcodes
    BOOST_CHECK(f->code[0].opcode == OpCode::Nop);
    BOOST_CHECK(f->code[12].opcode == OpCode::Call);
    BOOST_CHECK_EQUAL(f->code[12].arg, 2u);
    BOOST_CHECK(f->code[14].opcode == OpCode::Return);
    BOOST_CHECK(f->code[41].opcode == OpCode::_Reserved2);
    BOOST_CHECK(f->code[42].opcode == OpCode::NumCmp);
    BOOST_CHECK_EQUAL(f->code[42].arg, 1u);
    BOOST_CHECK(f->code[70].opcode == OpCode::WamSwitchOnStruct);
}

BOOST_AUTO_TEST_CASE(roundtrip_source_map) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "spans";
    func.arity = 0;
    func.stack_size = 2;
    func.code.push_back({OpCode::Return, 0});
    reader::lexer::Span sp{};
    sp.file_id = 7;
    sp.start.line = 10;
    sp.start.column = 5;
    sp.end.line = 10;
    sp.end.column = 20;
    func.source_map.push_back(sp);
    reg.add(std::move(func));

    auto result = roundtrip({}, reg, 0, /*debug=*/true);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_REQUIRE_EQUAL(f->source_map.size(), 1u);
    BOOST_CHECK_EQUAL(f->source_map[0].file_id, 7u);
    BOOST_CHECK_EQUAL(f->source_map[0].start.line, 10u);
    BOOST_CHECK_EQUAL(f->source_map[0].start.column, 5u);
    BOOST_CHECK_EQUAL(f->source_map[0].end.line, 10u);
    BOOST_CHECK_EQUAL(f->source_map[0].end.column, 20u);
}

BOOST_AUTO_TEST_CASE(roundtrip_local_and_upval_names) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "names";
    func.arity = 2;
    func.stack_size = 4;
    func.local_names = {"x", "y", "", "temp"};
    func.upval_names = {"captured_a", "captured_b"};
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_REQUIRE_EQUAL(f->local_names.size(), 4u);
    BOOST_CHECK_EQUAL(f->local_names[0], "x");
    BOOST_CHECK_EQUAL(f->local_names[1], "y");
    BOOST_CHECK_EQUAL(f->local_names[2], "");
    BOOST_CHECK_EQUAL(f->local_names[3], "temp");
    BOOST_REQUIRE_EQUAL(f->upval_names.size(), 2u);
    BOOST_CHECK_EQUAL(f->upval_names[0], "captured_a");
    BOOST_CHECK_EQUAL(f->upval_names[1], "captured_b");
}

BOOST_AUTO_TEST_CASE(roundtrip_multiple_functions) {
    semantics::BytecodeFunctionRegistry reg;
    for (int i = 0; i < 5; ++i) {
        BytecodeFunction func;
        func.name = "f" + std::to_string(i);
        func.arity = static_cast<uint32_t>(i);
        func.stack_size = static_cast<uint32_t>(i + 2);
        func.code.push_back({OpCode::Return, 0});
        func.source_map.push_back({});
        reg.add(std::move(func));
    }

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->registry.size(), 5u);
    for (int i = 0; i < 5; ++i) {
        auto* f = result->registry.get(static_cast<uint32_t>(i));
        BOOST_REQUIRE(f);
        BOOST_CHECK_EQUAL(f->name, "f" + std::to_string(i));
        BOOST_CHECK_EQUAL(f->arity, static_cast<uint32_t>(i));
    }
}

BOOST_AUTO_TEST_CASE(roundtrip_main_flag) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "app_init";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    ModuleEntry mod;
    mod.name = "app";
    mod.init_func_index = 0;
    mod.total_globals = 20;
    mod.main_func_slot = 15;

    auto result = roundtrip({mod}, reg);
    BOOST_REQUIRE(result.has_value());
    BOOST_REQUIRE_EQUAL(result->modules.size(), 1u);
    BOOST_CHECK_EQUAL(result->modules[0].name, "app");
    BOOST_CHECK(result->modules[0].main_func_slot.has_value());
    BOOST_CHECK_EQUAL(*result->modules[0].main_func_slot, 15u);
}

BOOST_AUTO_TEST_CASE(roundtrip_source_hash) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "h";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    uint64_t expected_hash = 0xDEADBEEFCAFEull;
    auto result = roundtrip({}, reg, expected_hash);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->source_hash, expected_hash);
}

BOOST_AUTO_TEST_CASE(roundtrip_metadata_sections_with_compiler_and_deps) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "meta";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    std::array<uint8_t, 16> compiler_id{};
    for (std::size_t i = 0; i < compiler_id.size(); ++i) {
        compiler_id[i] = static_cast<uint8_t>(i + 1u);
    }

    PackageMetadata package_metadata{
        .name = "mathx",
        .version = "1.4.2",
        .manifest_hash = 0xAABBCCDDEEFF0011ull,
    };
    const std::vector<DependencyHashEntry> dep_hashes{
        {"std.math", 0x101ull},
        {"stats.core", 0x202ull},
    };
    constexpr uint64_t extension_env_hash = 0x1122334455667788ull;

    auto result = roundtrip({}, reg, /*hash=*/77, /*debug=*/true,
                            /*num_builtins=*/123, package_metadata, dep_hashes, &compiler_id,
                            extension_env_hash);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION);
    BOOST_CHECK(result->has_compiler_id);
    BOOST_CHECK(result->compiler_id == compiler_id);
    BOOST_CHECK_EQUAL(result->builtin_count, 123u);
    BOOST_CHECK(result->has_extension_env_hash);
    BOOST_CHECK_EQUAL(result->extension_env_hash, extension_env_hash);

    BOOST_REQUIRE(result->package_metadata.has_value());
    BOOST_CHECK_EQUAL(result->package_metadata->name, "mathx");
    BOOST_CHECK_EQUAL(result->package_metadata->version, "1.4.2");
    BOOST_CHECK_EQUAL(result->package_metadata->manifest_hash, 0xAABBCCDDEEFF0011ull);

    BOOST_REQUIRE_EQUAL(result->dependency_hashes.size(), 2u);
    BOOST_CHECK_EQUAL(result->dependency_hashes[0].dependency, "std.math");
    BOOST_CHECK_EQUAL(result->dependency_hashes[0].etac_hash, 0x101ull);
    BOOST_CHECK_EQUAL(result->dependency_hashes[1].dependency, "stats.core");
    BOOST_CHECK_EQUAL(result->dependency_hashes[1].etac_hash, 0x202ull);
}

BOOST_AUTO_TEST_CASE(roundtrip_v6_module_relocation_metadata) {
    semantics::BytecodeFunctionRegistry reg;

    BytecodeFunction helper;
    helper.name = "std.test.helper";
    helper.code.push_back({OpCode::Return, 0});
    helper.source_map.push_back({});
    reg.add(std::move(helper));

    BytecodeFunction init;
    init.name = "std.test._init";
    init.code.push_back({OpCode::Return, 0});
    init.source_map.push_back({});
    reg.add(std::move(init));

    ModuleEntry mod;
    mod.name = "std.test";
    mod.init_func_index = 1;
    mod.total_globals = 700;
    mod.main_func_slot = 620;
    mod.first_func_index = 0;
    mod.func_count = 2;
    mod.owned_global_slots = {610, 611, 620};

    ModuleEntry::ImportBinding ib;
    ib.local_slot = 450;
    ib.from_module = "std.core";
    ib.remote_name = "make-test";
    mod.import_bindings.push_back(ib);

    ModuleEntry::ExportBinding eb0;
    eb0.name = "make-test";
    eb0.slot = 610;
    mod.export_bindings.push_back(eb0);

    ModuleEntry::ExportBinding eb1;
    eb1.name = "run";
    eb1.slot = 611;
    mod.export_bindings.push_back(eb1);

    auto result = roundtrip({mod}, reg);
    BOOST_REQUIRE(result.has_value());
    BOOST_REQUIRE_EQUAL(result->modules.size(), 1u);

    const auto& roundtripped = result->modules.front();
    BOOST_CHECK_EQUAL(roundtripped.first_func_index, 0u);
    BOOST_CHECK_EQUAL(roundtripped.func_count, 2u);
    BOOST_CHECK(roundtripped.main_func_slot.has_value());
    BOOST_CHECK_EQUAL(*roundtripped.main_func_slot, 620u);

    BOOST_REQUIRE_EQUAL(roundtripped.owned_global_slots.size(), 3u);
    BOOST_CHECK_EQUAL(roundtripped.owned_global_slots[0], 610u);
    BOOST_CHECK_EQUAL(roundtripped.owned_global_slots[1], 611u);
    BOOST_CHECK_EQUAL(roundtripped.owned_global_slots[2], 620u);

    BOOST_REQUIRE_EQUAL(roundtripped.import_bindings.size(), 1u);
    BOOST_CHECK_EQUAL(roundtripped.import_bindings[0].local_slot, 450u);
    BOOST_CHECK_EQUAL(roundtripped.import_bindings[0].from_module, "std.core");
    BOOST_CHECK_EQUAL(roundtripped.import_bindings[0].remote_name, "make-test");

    BOOST_REQUIRE_EQUAL(roundtripped.export_bindings.size(), 2u);
    BOOST_CHECK_EQUAL(roundtripped.export_bindings[0].name, "make-test");
    BOOST_CHECK_EQUAL(roundtripped.export_bindings[0].slot, 610u);
    BOOST_CHECK_EQUAL(roundtripped.export_bindings[1].name, "run");
    BOOST_CHECK_EQUAL(roundtripped.export_bindings[1].slot, 611u);
}

BOOST_AUTO_TEST_CASE(roundtrip_heap_cons_constant) {
    /// Quoted list '(1 2) materializes as heap cons cells
    auto two = ops::encode(int64_t{2}).value();
    auto cons2 = memory::factory::make_cons(heap, two, Nil);
    BOOST_REQUIRE(cons2.has_value());
    auto one = ops::encode(int64_t{1}).value();
    auto cons1 = memory::factory::make_cons(heap, one, *cons2);
    BOOST_REQUIRE(cons1.has_value());

    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "quoted";
    func.constants.push_back(*cons1);
    func.code.push_back({OpCode::LoadConst, 0});
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_CHECK_EQUAL(f->constants.size(), 1u);

    /// The deserialized constant should be a heap cons
    auto val = f->constants[0];
    BOOST_CHECK(ops::is_boxed(val));
    BOOST_CHECK(ops::tag(val) == Tag::HeapObject);
    auto* c = heap.try_get_as<memory::heap::ObjectKind::Cons, types::Cons>(ops::payload(val));
    BOOST_REQUIRE(c);
    auto car_val = ops::decode<int64_t>(c->car);
    BOOST_CHECK(car_val.has_value());
    BOOST_CHECK_EQUAL(*car_val, 1);
}

/**
 * Constant nesting.  A list's cdr spine is iterative in both directions, so
 * only car/vector nesting counts towards MAX_CONST_DEPTH.
 */

namespace {

/// One function whose only constant is @p c.
semantics::BytecodeFunctionRegistry single_constant_registry(LispVal c) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "nested";
    func.constants.push_back(c);
    func.code.push_back({OpCode::LoadConst, 0});
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    func.source_map.push_back({});
    reg.add(std::move(func));
    return reg;
}

/// (((... (k) ...))) with @p levels conses nested in the car.
LispVal nest_in_car(memory::heap::Heap& heap, memory::heap::Heap::ExternalRootFrame& roots,
                    uint32_t levels, int64_t k) {
    LispVal v = ops::encode(k).value();
    for (uint32_t i = 0; i < levels; ++i) {
        v = memory::factory::make_cons(heap, v, Nil).value();
        roots.push(v);
    }
    return v;
}

} ///< namespace

/// A list far longer than any safe recursion depth round-trips intact.
BOOST_AUTO_TEST_CASE(roundtrip_long_list_constant) {
    constexpr int64_t kLen = 100'000;
    /// The fixture's 1 MiB heap has no GC hook, so it can't hold the list and its copy.
    memory::heap::Heap big_heap{64 * 1024 * 1024};
    BytecodeSerializer big_serializer{big_heap, intern_table};
    auto roots = big_heap.make_external_root_frame();
    LispVal list = Nil;
    for (int64_t i = kLen; i > 0; --i) {
        list = memory::factory::make_cons(big_heap, ops::encode(i).value(), list).value();
        roots.push(list);
    }

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    BOOST_REQUIRE(big_serializer.serialize({}, single_constant_registry(list), 42, true, ss));
    ss.seekg(0);
    auto result = big_serializer.deserialize(ss);
    BOOST_REQUIRE(result.has_value());
    LispVal cur = result->registry.get(0)->constants[0];
    roots.push(cur);
    /// One assertion for the whole walk: a per-element BOOST_REQUIRE logs 200k lines at --log_level=all
    int64_t matched = 0;
    for (int64_t i = 1; i <= kLen; ++i) {
        if (!ops::is_boxed(cur) || ops::tag(cur) != Tag::HeapObject) break;
        auto* c = big_heap.try_get_as<memory::heap::ObjectKind::Cons, types::Cons>(ops::payload(cur));
        if (!c || ops::decode<int64_t>(c->car).value_or(-1) != i) break;
        ++matched;
        cur = c->cdr;
    }
    BOOST_REQUIRE_EQUAL(matched, kLen);
    BOOST_CHECK(cur == Nil);
}

/// Car nesting at MAX_CONST_DEPTH round-trips; one level more is refused by the writer.
BOOST_AUTO_TEST_CASE(constant_car_nesting_limit) {
    auto roots = heap.make_external_root_frame();
    const auto at_limit = nest_in_car(heap, roots, BytecodeSerializer::MAX_CONST_DEPTH, 7);
    BOOST_CHECK(roundtrip({}, single_constant_registry(at_limit)).has_value());

    const auto over = nest_in_car(heap, roots, BytecodeSerializer::MAX_CONST_DEPTH + 1, 7);
    auto result = roundtrip({}, single_constant_registry(over));
    BOOST_REQUIRE(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::IOError);
}

/// The reader enforces the limit itself, for files the writer would never produce.
BOOST_AUTO_TEST_CASE(deserialize_rejects_constant_nested_too_deep) {
    constexpr int64_t kMarker = 0x1234'5678'9ABC; ///< fits a fixnum; unlikely elsewhere in the file
    auto roots = heap.make_external_root_frame();
    const auto at_limit = nest_in_car(heap, roots, BytecodeSerializer::MAX_CONST_DEPTH, kMarker);

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    BOOST_REQUIRE(serializer.serialize({}, single_constant_registry(at_limit), 42, true, ss));
    std::string bytes = ss.str();

    /// Wrap the innermost fixnum in one more cons: CT_Fixnum k  ->  CT_HeapCons CT_Fixnum k CT_Nil.
    std::string fixnum(1, '\x02');
    for (int i = 0; i < 8; ++i) fixnum.push_back(static_cast<char>((kMarker >> (8 * i)) & 0xFF));
    const auto pos = bytes.find(fixnum);
    BOOST_REQUIRE(pos != std::string::npos);
    bytes.replace(pos, fixnum.size(), std::string(1, '\x08') + fixnum + std::string(1, '\x00'));

    std::stringstream crafted(bytes, std::ios::in | std::ios::binary);
    BOOST_CHECK(!serializer.deserialize(crafted).has_value());
}

/**
 * Error cases
 */

BOOST_AUTO_TEST_CASE(deserialize_bad_magic) {
    std::stringstream ss("JUNK", std::ios::in | std::ios::binary);
    auto result = serializer.deserialize(ss);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::BadMagic);
}

BOOST_AUTO_TEST_CASE(deserialize_truncated) {
    std::stringstream ss("ETAC", std::ios::in | std::ios::binary);
    auto result = serializer.deserialize(ss);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::Truncated);
}

BOOST_AUTO_TEST_CASE(deserialize_version_mismatch) {
    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    uint16_t bad_ver = 999;
    ss.write(reinterpret_cast<const char*>(&bad_ver), 2);
    /// Pad enough to not truncate on version read
    uint16_t flags = 0;
    ss.write(reinterpret_cast<const char*>(&flags), 2);
    ss.seekg(0);
    auto result = serializer.deserialize(ss);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::VersionMismatch);
}

BOOST_AUTO_TEST_CASE(deserialize_v3_legacy_format_is_supported) {
    auto write_u16_le = [](std::ostream& os, uint16_t v) {
        const char bytes[2] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
        };
        os.write(bytes, 2);
    };
    auto write_u32_le = [](std::ostream& os, uint32_t v) {
        const char bytes[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        os.write(bytes, 4);
    };
    auto write_u64_le = [](std::ostream& os, uint64_t v) {
        const char bytes[8] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
            static_cast<char>((v >> 32) & 0xFFu),
            static_cast<char>((v >> 40) & 0xFFu),
            static_cast<char>((v >> 48) & 0xFFu),
            static_cast<char>((v >> 56) & 0xFFu),
        };
        os.write(bytes, 8);
    };

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    write_u16_le(ss, BytecodeSerializer::FORMAT_VERSION_V3); // version
    write_u16_le(ss, 0);                                     // flags
    write_u64_le(ss, 0x1234u);                              // source hash
    write_u32_le(ss, 7);                                    // builtin count
    write_u32_le(ss, 0);                                    // num modules
    write_u32_le(ss, 0);                                    // num functions
    write_u32_le(ss, 0);                                    // num imports

    ss.seekg(0);
    auto result = serializer.deserialize(ss);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION_V3);
    BOOST_CHECK(!result->has_extension_env_hash);
    BOOST_CHECK_EQUAL(result->extension_env_hash, 0u);
    BOOST_CHECK(!result->has_compiler_id);
    BOOST_CHECK_EQUAL(result->builtin_count, 7u);
    BOOST_CHECK_EQUAL(result->modules.size(), 0u);
    BOOST_CHECK_EQUAL(result->registry.size(), 0u);
}

BOOST_AUTO_TEST_CASE(deserialize_v4_legacy_format_is_supported) {
    auto write_u16_le = [](std::ostream& os, uint16_t v) {
        const char bytes[2] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
        };
        os.write(bytes, 2);
    };
    auto write_u32_le = [](std::ostream& os, uint32_t v) {
        const char bytes[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        os.write(bytes, 4);
    };
    auto write_u64_le = [](std::ostream& os, uint64_t v) {
        const char bytes[8] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
            static_cast<char>((v >> 32) & 0xFFu),
            static_cast<char>((v >> 40) & 0xFFu),
            static_cast<char>((v >> 48) & 0xFFu),
            static_cast<char>((v >> 56) & 0xFFu),
        };
        os.write(bytes, 8);
    };

    std::array<uint8_t, 16> compiler_id{};
    for (std::size_t i = 0; i < compiler_id.size(); ++i) {
        compiler_id[i] = static_cast<uint8_t>(i + 1u);
    }

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    write_u16_le(ss, BytecodeSerializer::FORMAT_VERSION_V4); // version
    write_u16_le(ss, 0);                                     // flags
    write_u64_le(ss, 0x5678u);                              // source hash
    write_u32_le(ss, 9);                                    // builtin count
    ss.write(reinterpret_cast<const char*>(compiler_id.data()),
             static_cast<std::streamsize>(compiler_id.size()));
    write_u32_le(ss, 0);                                    // num modules
    write_u32_le(ss, 0);                                    // num functions
    write_u32_le(ss, 0);                                    // num imports

    ss.seekg(0);
    auto result = serializer.deserialize(ss);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION_V4);
    BOOST_CHECK(!result->has_extension_env_hash);
    BOOST_CHECK_EQUAL(result->extension_env_hash, 0u);
    BOOST_CHECK(result->has_compiler_id);
    BOOST_CHECK(result->compiler_id == compiler_id);
    BOOST_CHECK_EQUAL(result->builtin_count, 9u);
    BOOST_CHECK_EQUAL(result->modules.size(), 0u);
    BOOST_CHECK_EQUAL(result->registry.size(), 0u);
}

BOOST_AUTO_TEST_CASE(deserialize_v5_legacy_format_is_supported) {
    auto write_u16_le = [](std::ostream& os, uint16_t v) {
        const char bytes[2] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
        };
        os.write(bytes, 2);
    };
    auto write_u32_le = [](std::ostream& os, uint32_t v) {
        const char bytes[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        os.write(bytes, 4);
    };
    auto write_u64_le = [](std::ostream& os, uint64_t v) {
        const char bytes[8] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
            static_cast<char>((v >> 32) & 0xFFu),
            static_cast<char>((v >> 40) & 0xFFu),
            static_cast<char>((v >> 48) & 0xFFu),
            static_cast<char>((v >> 56) & 0xFFu),
        };
        os.write(bytes, 8);
    };

    std::array<uint8_t, 16> compiler_id{};
    for (std::size_t i = 0; i < compiler_id.size(); ++i) {
        compiler_id[i] = static_cast<uint8_t>(0xA0u + i);
    }

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    write_u16_le(ss, BytecodeSerializer::FORMAT_VERSION_V5); // version
    write_u16_le(ss, 0);                                     // flags
    write_u64_le(ss, 0xABCDu);                              // source hash
    write_u32_le(ss, 11);                                   // builtin count
    ss.write(reinterpret_cast<const char*>(compiler_id.data()),
             static_cast<std::streamsize>(compiler_id.size()));
    write_u32_le(ss, 0);                                    // num modules
    write_u32_le(ss, 0);                                    // num functions
    write_u32_le(ss, 0);                                    // num imports

    ss.seekg(0);
    auto result = serializer.deserialize(ss);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION_V5);
    BOOST_CHECK(!result->has_extension_env_hash);
    BOOST_CHECK_EQUAL(result->extension_env_hash, 0u);
    BOOST_CHECK(result->has_compiler_id);
    BOOST_CHECK(result->compiler_id == compiler_id);
    BOOST_CHECK_EQUAL(result->builtin_count, 11u);
    BOOST_CHECK_EQUAL(result->modules.size(), 0u);
    BOOST_CHECK_EQUAL(result->registry.size(), 0u);
}

BOOST_AUTO_TEST_CASE(deserialize_builtin_count_mismatch) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "b";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    const bool ok = serializer.serialize({}, reg, /*hash=*/9, /*debug=*/true, ss,
                                         /*imports=*/{}, /*num_builtins=*/17);
    BOOST_REQUIRE(ok);
    ss.seekg(0);

    auto result = serializer.deserialize(ss, /*expected_builtins=*/23);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::BuiltinCountMismatch);
}

/**
 * Negative double constants (regression: bit-63 collision with FUNC_INDEX_TAG)
 */

BOOST_AUTO_TEST_CASE(roundtrip_negative_double_constants) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "neg_doubles";
    func.arity = 0;
    func.stack_size = 4;

    /// Negative doubles that previously collided with FUNC_INDEX_TAG (bit 63 = sign bit)
    std::vector<double> test_values = {
        -0.5, -1.0, -0.356563782, -1.821255978, -3.14159,
        0.0, 1.0, -0.0  ///< include edge cases
    };
    for (double d : test_values) {
        auto enc = ops::encode(d);
        BOOST_REQUIRE(enc.has_value());
        func.constants.push_back(*enc);
    }

    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_REQUIRE_EQUAL(f->constants.size(), test_values.size());

    for (std::size_t i = 0; i < test_values.size(); ++i) {
        auto decoded = ops::decode<double>(f->constants[i]);
        BOOST_CHECK_MESSAGE(decoded.has_value(),
            "constant[" << i << "] = " << test_values[i] << " failed to decode as double");
        if (decoded) {
            if (std::isnan(test_values[i])) {
                BOOST_CHECK(std::isnan(*decoded));
            } else {
                BOOST_CHECK_CLOSE(*decoded, test_values[i], 1e-10);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(roundtrip_func_index_not_confused_with_negative_double) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "mixed";
    func.arity = 0;
    func.stack_size = 4;

    /// Mix func_index values with negative doubles in the same function
    func.constants.push_back(encode_func_index(42));   ///< func_index
    auto neg = ops::encode(-0.5).value();
    func.constants.push_back(neg);                       ///< negative double
    func.constants.push_back(encode_func_index(100));   ///< func_index
    auto neg2 = ops::encode(-3.14).value();
    func.constants.push_back(neg2);                      ///< negative double

    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    auto* f = result->registry.get(0);
    BOOST_REQUIRE(f);
    BOOST_REQUIRE_EQUAL(f->constants.size(), 4u);

    /// func_index(42)
    BOOST_CHECK(is_func_index(f->constants[0]));
    BOOST_CHECK_EQUAL(decode_func_index(f->constants[0]), 42u);

    /// -0.5
    BOOST_CHECK(!is_func_index(f->constants[1]));
    auto d1 = ops::decode<double>(f->constants[1]);
    BOOST_CHECK(d1.has_value());
    BOOST_CHECK_CLOSE(*d1, -0.5, 1e-10);

    /// func_index(100)
    BOOST_CHECK(is_func_index(f->constants[2]));
    BOOST_CHECK_EQUAL(decode_func_index(f->constants[2]), 100u);

    /// -3.14
    BOOST_CHECK(!is_func_index(f->constants[3]));
    auto d2 = ops::decode<double>(f->constants[3]);
    BOOST_CHECK(d2.has_value());
    BOOST_CHECK_CLOSE(*d2, -3.14, 1e-10);
}

/**
 * hash_source
 */

BOOST_AUTO_TEST_CASE(hash_source_deterministic) {
    auto h1 = BytecodeSerializer::hash_source("(module hello)");
    auto h2 = BytecodeSerializer::hash_source("(module hello)");
    BOOST_CHECK_EQUAL(h1, h2);
}

BOOST_AUTO_TEST_CASE(hash_source_differs) {
    auto h1 = BytecodeSerializer::hash_source("(module a)");
    auto h2 = BytecodeSerializer::hash_source("(module b)");
    BOOST_CHECK_NE(h1, h2);
}

BOOST_AUTO_TEST_CASE(freshness_reports_compiler_mismatch) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "fresh";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg, /*hash=*/11);
    BOOST_REQUIRE(result.has_value());

    FreshnessContext ctx;
    auto expected_compiler = BytecodeSerializer::default_compiler_id();
    expected_compiler[0] ^= 0x5Au;
    ctx.expected_compiler_id = expected_compiler;

    auto freshness = BytecodeSerializer::check_freshness(*result, ctx);
    BOOST_CHECK(!freshness.fresh());
    BOOST_CHECK(freshness.status == FreshnessStatus::CompilerIdMismatch);
}

BOOST_AUTO_TEST_CASE(freshness_reports_extension_env_hash_mismatch) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "fresh_ext_hash";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    constexpr uint64_t artifact_hash = 0xAA55AA55AA55AA55ull;
    auto result = roundtrip({}, reg, /*hash=*/17, /*debug=*/true, /*num_builtins=*/0,
                            std::nullopt, {}, nullptr, artifact_hash);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK(result->has_extension_env_hash);
    BOOST_CHECK_EQUAL(result->extension_env_hash, artifact_hash);

    /// A v6/v7 artifact has fixed extension slots, so the hash must match.
    result->format_version = BytecodeSerializer::FORMAT_VERSION_V7;
    FreshnessContext ctx;
    ctx.expected_extension_env_hash = artifact_hash ^ 0xFFFFu;
    auto freshness = BytecodeSerializer::check_freshness(*result, ctx);
    BOOST_CHECK(!freshness.fresh());
    BOOST_CHECK(freshness.status == FreshnessStatus::ExtensionEnvHashMismatch);
}

BOOST_AUTO_TEST_CASE(freshness_ignores_extension_env_hash_from_v8) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "v8_ext_hash";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    constexpr uint64_t artifact_hash = 0x1234ull;
    auto result = roundtrip({}, reg, /*hash=*/17, /*debug=*/true, /*num_builtins=*/0,
                            std::nullopt, {}, nullptr, artifact_hash);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION);

    /// The loader links v8 extension bindings by name instead.
    FreshnessContext ctx;
    ctx.expected_extension_env_hash = artifact_hash ^ 0xFFFFu;
    BOOST_CHECK(BytecodeSerializer::check_freshness(*result, ctx).fresh());
}

/// Format 9 only added opcodes, so an .etac compiled by 0.4.0 or 0.4.1 still loads.
BOOST_AUTO_TEST_CASE(v8_file_still_loads) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "v8_closure";
    func.upval_names = {"x"};
    func.constants.push_back(Nil);
    func.code = {{OpCode::LoadConst, 0}, {OpCode::StoreUpval, 0},
                 {OpCode::LoadUpval, 0}, {OpCode::Return, 0}};
    func.source_map.resize(func.code.size());
    reg.add(std::move(func));

    ModuleEntry mod;
    mod.name = "v8";
    mod.total_globals = 4;
    mod.extension_bindings.push_back({.slot = 1, .name = "ext", .arity = 2, .has_rest = false});

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    BOOST_REQUIRE(serializer.serialize({mod}, reg, 42, true, ss, {}, 0));
    auto bytes = ss.str();
    BOOST_REQUIRE_EQUAL(static_cast<int>(bytes[4]), static_cast<int>(BytecodeSerializer::FORMAT_VERSION));
    bytes[4] = static_cast<char>(BytecodeSerializer::FORMAT_VERSION_V8);

    std::istringstream v8(bytes, std::ios::binary);
    auto result = serializer.deserialize(v8);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->format_version, BytecodeSerializer::FORMAT_VERSION_V8);
    BOOST_REQUIRE_EQUAL(result->modules.size(), 1u);
    BOOST_REQUIRE_EQUAL(result->modules[0].extension_bindings.size(), 1u);
    BOOST_CHECK_EQUAL(result->modules[0].extension_bindings[0].name, "ext");
    BOOST_CHECK(result->registry.get(0)->code[1].opcode == OpCode::StoreUpval);

    FreshnessContext ctx;
    ctx.expected_extension_env_hash = 0x1234u;
    BOOST_CHECK(BytecodeSerializer::check_freshness(*result, ctx).fresh());
}

BOOST_AUTO_TEST_CASE(roundtrip_extension_bindings) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "init";
    func.code.push_back({OpCode::LoadGlobal, 4});
    func.code.push_back({OpCode::Return, 0});
    func.source_map.resize(2);
    reg.add(std::move(func));

    ModuleEntry mod;
    mod.name = "uses_ext";
    mod.total_globals = 6;
    mod.func_count = 1;
    mod.extension_bindings.push_back({3u, "pkg/open", 1u, false});
    mod.extension_bindings.push_back({4u, "pkg/query", 2u, true});

    auto result = roundtrip({mod}, reg, /*hash=*/42, /*debug=*/true, /*num_builtins=*/3);
    BOOST_REQUIRE(result.has_value());
    BOOST_REQUIRE_EQUAL(result->modules.size(), 1u);
    const auto& bindings = result->modules[0].extension_bindings;
    BOOST_REQUIRE_EQUAL(bindings.size(), 2u);
    BOOST_CHECK_EQUAL(bindings[0].slot, 3u);
    BOOST_CHECK_EQUAL(bindings[0].name, "pkg/open");
    BOOST_CHECK_EQUAL(bindings[0].arity, 1u);
    BOOST_CHECK(!bindings[0].has_rest);
    BOOST_CHECK_EQUAL(bindings[1].slot, 4u);
    BOOST_CHECK_EQUAL(bindings[1].name, "pkg/query");
    BOOST_CHECK_EQUAL(bindings[1].arity, 2u);
    BOOST_CHECK(bindings[1].has_rest);
}

BOOST_AUTO_TEST_CASE(extension_binding_in_builtin_range_is_rejected) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "init";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    ModuleEntry mod;
    mod.name = "bad_ext";
    mod.total_globals = 6;
    mod.func_count = 1;
    mod.extension_bindings.push_back({1u, "pkg/open", 1u, false}); ///< slot 1 is a builtin

    auto result = roundtrip({mod}, reg, /*hash=*/42, /*debug=*/true, /*num_builtins=*/3);
    BOOST_REQUIRE(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

BOOST_AUTO_TEST_CASE(freshness_reports_missing_extension_env_hash_for_v5_when_nonzero_required) {
    auto write_u16_le = [](std::ostream& os, uint16_t v) {
        const char bytes[2] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
        };
        os.write(bytes, 2);
    };
    auto write_u32_le = [](std::ostream& os, uint32_t v) {
        const char bytes[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        os.write(bytes, 4);
    };
    auto write_u64_le = [](std::ostream& os, uint64_t v) {
        const char bytes[8] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
            static_cast<char>((v >> 32) & 0xFFu),
            static_cast<char>((v >> 40) & 0xFFu),
            static_cast<char>((v >> 48) & 0xFFu),
            static_cast<char>((v >> 56) & 0xFFu),
        };
        os.write(bytes, 8);
    };

    std::array<uint8_t, 16> compiler_id{};
    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    write_u16_le(ss, BytecodeSerializer::FORMAT_VERSION_V5);
    write_u16_le(ss, 0);
    write_u64_le(ss, 0x11u);
    write_u32_le(ss, 0);
    ss.write(reinterpret_cast<const char*>(compiler_id.data()),
             static_cast<std::streamsize>(compiler_id.size()));
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    ss.seekg(0);

    auto parsed = serializer.deserialize(ss);
    BOOST_REQUIRE(parsed.has_value());
    BOOST_CHECK(!parsed->has_extension_env_hash);

    FreshnessContext ctx;
    ctx.expected_extension_env_hash = 1;
    auto freshness = BytecodeSerializer::check_freshness(*parsed, ctx);
    BOOST_CHECK(!freshness.fresh());
    BOOST_CHECK(freshness.status == FreshnessStatus::MissingExtensionEnvHash);
}

BOOST_AUTO_TEST_CASE(freshness_accepts_v5_missing_extension_env_hash_when_zero_required) {
    auto write_u16_le = [](std::ostream& os, uint16_t v) {
        const char bytes[2] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
        };
        os.write(bytes, 2);
    };
    auto write_u32_le = [](std::ostream& os, uint32_t v) {
        const char bytes[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        os.write(bytes, 4);
    };
    auto write_u64_le = [](std::ostream& os, uint64_t v) {
        const char bytes[8] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
            static_cast<char>((v >> 32) & 0xFFu),
            static_cast<char>((v >> 40) & 0xFFu),
            static_cast<char>((v >> 48) & 0xFFu),
            static_cast<char>((v >> 56) & 0xFFu),
        };
        os.write(bytes, 8);
    };

    std::array<uint8_t, 16> compiler_id{};
    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    write_u16_le(ss, BytecodeSerializer::FORMAT_VERSION_V5);
    write_u16_le(ss, 0);
    write_u64_le(ss, 0x22u);
    write_u32_le(ss, 0);
    ss.write(reinterpret_cast<const char*>(compiler_id.data()),
             static_cast<std::streamsize>(compiler_id.size()));
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    ss.seekg(0);

    auto parsed = serializer.deserialize(ss);
    BOOST_REQUIRE(parsed.has_value());
    BOOST_CHECK(!parsed->has_extension_env_hash);

    FreshnessContext ctx;
    ctx.expected_extension_env_hash = 0;
    auto freshness = BytecodeSerializer::check_freshness(*parsed, ctx);
    BOOST_CHECK(freshness.fresh());
    BOOST_CHECK(freshness.status == FreshnessStatus::Fresh);
}

BOOST_AUTO_TEST_CASE(freshness_reports_missing_compiler_id_for_v3) {
    auto write_u16_le = [](std::ostream& os, uint16_t v) {
        const char bytes[2] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
        };
        os.write(bytes, 2);
    };
    auto write_u32_le = [](std::ostream& os, uint32_t v) {
        const char bytes[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        os.write(bytes, 4);
    };
    auto write_u64_le = [](std::ostream& os, uint64_t v) {
        const char bytes[8] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
            static_cast<char>((v >> 32) & 0xFFu),
            static_cast<char>((v >> 40) & 0xFFu),
            static_cast<char>((v >> 48) & 0xFFu),
            static_cast<char>((v >> 56) & 0xFFu),
        };
        os.write(bytes, 8);
    };

    std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
    ss.write("ETAC", 4);
    write_u16_le(ss, BytecodeSerializer::FORMAT_VERSION_V3);
    write_u16_le(ss, 0);
    write_u64_le(ss, 0x99u);
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    write_u32_le(ss, 0);
    ss.seekg(0);

    auto parsed = serializer.deserialize(ss);
    BOOST_REQUIRE(parsed.has_value());

    FreshnessContext ctx;
    ctx.expected_compiler_id = BytecodeSerializer::default_compiler_id();
    auto freshness = BytecodeSerializer::check_freshness(*parsed, ctx);
    BOOST_CHECK(!freshness.fresh());
    BOOST_CHECK(freshness.status == FreshnessStatus::MissingCompilerId);
}

BOOST_AUTO_TEST_CASE(freshness_reports_source_manifest_and_dependency_mismatch) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = "fresh_ctx";
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    PackageMetadata pkg_meta{
        .name = "demo",
        .version = "0.1.0",
        .manifest_hash = 100,
    };
    const std::vector<DependencyHashEntry> dep_hashes{
        {"demo.dep", 111},
    };

    auto parsed = roundtrip({}, reg, /*hash=*/50, /*debug=*/true, /*num_builtins=*/7,
                            pkg_meta, dep_hashes);
    BOOST_REQUIRE(parsed.has_value());

    {
        FreshnessContext ctx;
        ctx.expected_source_hash = 51;
        auto freshness = BytecodeSerializer::check_freshness(*parsed, ctx);
        BOOST_CHECK(!freshness.fresh());
        BOOST_CHECK(freshness.status == FreshnessStatus::SourceHashMismatch);
    }

    {
        FreshnessContext ctx;
        ctx.expected_manifest_hash = 101;
        auto freshness = BytecodeSerializer::check_freshness(*parsed, ctx);
        BOOST_CHECK(!freshness.fresh());
        BOOST_CHECK(freshness.status == FreshnessStatus::ManifestHashMismatch);
    }

    {
        FreshnessContext ctx;
        ctx.expected_dependency_hashes = {DependencyHashEntry{"demo.dep", 999}};
        auto freshness = BytecodeSerializer::check_freshness(*parsed, ctx);
        BOOST_CHECK(!freshness.fresh());
        BOOST_CHECK(freshness.status == FreshnessStatus::DependencyHashMismatch);
    }
}

/**
 * Bytecode verifier tests (bug fix: untrusted bytecode)
 */

/// An opcode byte that is not mapped by OpCode::to_string must be rejected.
BOOST_AUTO_TEST_CASE(verifier_invalid_opcode_byte) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "bad_op";
    func.stack_size = 2;
    func.constants.push_back(Nil);
    /// 0x7F is currently an unmapped hole between legacy and WAM opcodes.
    func.code.push_back({static_cast<OpCode>(0x7F), 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// LoadConst with arg >= constants.size() must be rejected.
BOOST_AUTO_TEST_CASE(verifier_loadconst_oob) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "bad_lc";
    func.stack_size = 2;
    func.constants.push_back(Nil);   ///< only index 0 is valid
    func.code.push_back({OpCode::LoadConst, 99u}); ///< 99 >= 1
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// LoadLocal with arg >= stack_size must be rejected.
BOOST_AUTO_TEST_CASE(verifier_loadlocal_oob) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "bad_ll";
    func.stack_size = 2;
    func.constants.push_back(Nil);
    func.code.push_back({OpCode::LoadLocal, 99u}); ///< 99 >= stack_size (2)
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// StoreLocal with arg >= stack_size must be rejected.
BOOST_AUTO_TEST_CASE(verifier_storelocal_oob) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "bad_sl";
    func.stack_size = 3;
    func.constants.push_back(Nil);
    func.code.push_back({OpCode::StoreLocal, 3u}); ///< 3 >= stack_size (3)
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// MakeClosure const_idx (arg >> 16) out of bounds must be rejected.
BOOST_AUTO_TEST_CASE(verifier_makeclosure_const_oob) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "bad_mc";
    func.stack_size = 2;
    func.constants.push_back(Nil); ///< only index 0 valid
    /// const_idx = 5 (arg = 5 << 16 | 0), 5 >= constants.size() (1)
    func.code.push_back({OpCode::MakeClosure, (5u << 16) | 0u});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// NumCmp with an arg beyond the last comparison operator must be rejected.
BOOST_AUTO_TEST_CASE(verifier_numcmp_bad_operator) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "bad_cmp";
    func.stack_size = 2;
    func.constants.push_back(Nil);
    func.code.push_back({OpCode::NumCmp, 5u}); ///< valid range is 0..4
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// NumCmp with every valid operator must pass the verifier.
BOOST_AUTO_TEST_CASE(verifier_numcmp_valid_operators) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "ok_cmp";
    func.stack_size = 2;
    func.constants.push_back(Nil);
    for (uint32_t op = 0; op <= 4; ++op) func.code.push_back({OpCode::NumCmp, op});
    func.code.push_back({OpCode::Return, 0});
    func.source_map.resize(func.code.size());
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_CHECK(result.has_value());
}

/**
 * DoS guard: string/vector length cap (bug fix: unbounded allocation)
 */

/// A function name > MAX_STRING_LEN must be rejected during deserialization.
BOOST_AUTO_TEST_CASE(deserialize_string_too_long) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    /// Create a name longer than MAX_STRING_LEN (64 KiB)
    func.name = std::string(BytecodeSerializer::MAX_STRING_LEN + 1, 'x');
    func.stack_size = 0;
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    /// The writer enforces the same cap, so it refuses to emit the artifact.
    auto result = roundtrip({}, reg);
    BOOST_CHECK(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::IOError);
}

/// A string of exactly MAX_STRING_LEN is accepted by both writer and reader.
BOOST_AUTO_TEST_CASE(roundtrip_string_at_limit) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name = std::string(BytecodeSerializer::MAX_STRING_LEN, 'x');
    func.code.push_back({OpCode::Return, 0});
    func.source_map.push_back({});
    reg.add(std::move(func));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(result.has_value());
    BOOST_CHECK_EQUAL(result->registry.get(0)->name.size(), BytecodeSerializer::MAX_STRING_LEN);
}

/**
 * Hostile counts: every table length is bounded by the bytes left in the
 * stream, so a tiny file cannot request a multi-GiB allocation.
 */

namespace {

void put_u8(std::string& out, uint8_t v) { out.push_back(static_cast<char>(v)); }
void put_u16(std::string& out, uint16_t v) { for (int i = 0; i < 2; ++i) put_u8(out, static_cast<uint8_t>(v >> (8 * i))); }
void put_u32(std::string& out, uint32_t v) { for (int i = 0; i < 4; ++i) put_u8(out, static_cast<uint8_t>(v >> (8 * i))); }
void put_u64(std::string& out, uint64_t v) { for (int i = 0; i < 8; ++i) put_u8(out, static_cast<uint8_t>(v >> (8 * i))); }

/// v6 header up to (and including) the module/function/import counts.
std::string etac_header(uint32_t num_modules, uint32_t num_functions, uint32_t num_imports) {
    std::string out(BytecodeSerializer::MAGIC, 4);
    put_u16(out, BytecodeSerializer::FORMAT_VERSION);
    put_u16(out, 0);            ///< flags
    put_u64(out, 0);            ///< source hash
    put_u32(out, 0);            ///< builtins
    put_u64(out, 0);            ///< extension env hash
    out.append(16, '\0');       ///< compiler id
    put_u32(out, num_modules);
    put_u32(out, num_functions);
    put_u32(out, num_imports);
    return out;
}

/// Function header with an empty name, followed by the constant count.
void put_function_prefix(std::string& out, uint32_t num_consts) {
    put_u32(out, 0);            ///< name length
    put_u32(out, 0);            ///< arity
    put_u8(out, 0);             ///< has_rest
    put_u32(out, 0);            ///< stack_size
    put_u32(out, num_consts);
}

/// One-function registry whose body is @p code followed by Return.
semantics::BytecodeFunctionRegistry single_function(std::vector<Instruction> code,
                                                    std::size_t upvals = 0) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction func;
    func.name       = "verify";
    func.stack_size = 4;
    func.constants.push_back(Nil);
    func.upval_names.resize(upvals);
    func.code = std::move(code);
    func.code.push_back({OpCode::Return, 0});
    func.source_map.resize(func.code.size());
    reg.add(std::move(func));
    return reg;
}

ModuleEntry module_with_globals(uint32_t total_globals) {
    ModuleEntry mod;
    mod.name = "verify";
    mod.total_globals = total_globals;
    mod.func_count = 1;
    return mod;
}

} // namespace

BOOST_AUTO_TEST_CASE(deserialize_rejects_counts_larger_than_stream) {
    const uint32_t huge = 0xFFFFFFF0u;
    std::vector<std::string> inputs;
    inputs.push_back(etac_header(huge, 0, 0));      ///< modules
    inputs.push_back(etac_header(0, huge, 0));      ///< functions
    inputs.push_back(etac_header(0, 0, huge));      ///< imports
    {
        auto s = etac_header(0, 1, 0);              ///< constants (the fuzzer's OOM input)
        put_function_prefix(s, huge);
        inputs.push_back(std::move(s));
    }
    {
        auto s = etac_header(0, 1, 0);              ///< instructions
        put_function_prefix(s, 0);
        put_u32(s, huge);
        inputs.push_back(std::move(s));
    }
    {
        auto s = etac_header(0, 0, 1);              ///< string length within MAX_STRING_LEN
        put_u32(s, BytecodeSerializer::MAX_STRING_LEN);
        inputs.push_back(std::move(s));
    }

    for (const auto& bytes : inputs) {
        std::istringstream in(bytes, std::ios::binary);
        auto result = serializer.deserialize(in);
        BOOST_REQUIRE(!result.has_value());
        BOOST_CHECK(result.error() == SerializerError::Truncated);
    }
}

/**
 * Verifier: control flow, globals, upvalues and call arity
 */

BOOST_AUTO_TEST_CASE(verifier_rejects_bad_instructions) {
    struct Case { const char* what; std::vector<Instruction> code; };
    const std::vector<Case> cases = {
        {"jump past end",        {{OpCode::Jump, 5}}},
        {"jump before start",    {{OpCode::Jump, static_cast<uint32_t>(-2)}}},
        {"jump-if-false wraps",  {{OpCode::JumpIfFalse, 0xFFFFFFFFu}}},
        {"setup-catch past end", {{OpCode::SetupCatch, 0x0005u}}},
        {"setup-catch bad tag",  {{OpCode::SetupCatch, (7u << 16) | 0u}}},
        {"load-global oob",      {{OpCode::LoadGlobal, 4}}},
        {"store-global wraps",   {{OpCode::StoreGlobal, 0xFFFFFFFFu}}},
        {"load-upval oob",       {{OpCode::LoadUpval, 1}}},
        {"store-upval oob",      {{OpCode::StoreUpval, 1}}},
        {"closure of non-func",  {{OpCode::MakeClosure, 0}}},
        {"call argc huge",       {{OpCode::Call, 0xFFFFFFFFu}}},
        {"values huge",          {{OpCode::Values, 0xFFFFFFFFu}}},
        {"apply without list",   {{OpCode::Apply, 0}}},
        {"tail-apply huge",      {{OpCode::TailApply, 0xFFFFFFFFu}}},
    };
    for (const auto& c : cases) {
        BOOST_TEST_INFO(c.what);
        auto result = roundtrip({module_with_globals(4)}, single_function(c.code, /*upvals=*/1));
        BOOST_REQUIRE(!result.has_value());
        BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
    }
}

BOOST_AUTO_TEST_CASE(verifier_accepts_in_range_instructions) {
    auto result = roundtrip({module_with_globals(4)}, single_function({
        {OpCode::Jump, 0},          ///< to the next instruction
        {OpCode::JumpIfFalse, 0},
        {OpCode::SetupCatch, 0},
        {OpCode::LoadGlobal, 3},
        {OpCode::StoreGlobal, 3},
        {OpCode::LoadUpval, 0},
        {OpCode::Apply, 1},
        {OpCode::Jump, static_cast<uint32_t>(-8)},  ///< back to pc 0
    }, /*upvals=*/1));
    BOOST_CHECK(result.has_value());
}

/// MakeClosure must capture exactly as many upvalues as the target declares.
BOOST_AUTO_TEST_CASE(verifier_makeclosure_upval_count_mismatch) {
    semantics::BytecodeFunctionRegistry reg;
    BytecodeFunction outer;
    outer.name = "outer";
    outer.constants.push_back(encode_func_index(1));
    outer.code.push_back({OpCode::MakeClosure, (0u << 16) | 3u});
    outer.code.push_back({OpCode::Return, 0});
    outer.source_map.resize(outer.code.size());
    reg.add(std::move(outer));

    BytecodeFunction inner;
    inner.name = "inner";
    inner.upval_names.resize(2);
    inner.code.push_back({OpCode::Return, 0});
    inner.source_map.resize(inner.code.size());
    reg.add(std::move(inner));

    auto result = roundtrip({}, reg);
    BOOST_REQUIRE(!result.has_value());
    BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
}

/// Module metadata slots and function ranges must lie inside the artifact.
BOOST_AUTO_TEST_CASE(deserialize_rejects_bad_module_table) {
    auto check_rejected = [&](const ModuleEntry& mod) {
        auto result = roundtrip({mod}, single_function({}));
        BOOST_REQUIRE(!result.has_value());
        BOOST_CHECK(result.error() == SerializerError::InvalidBytecode);
    };

    auto mod = module_with_globals(4);
    mod.main_func_slot = 4;
    check_rejected(mod);

    mod = module_with_globals(4);
    mod.init_func_index = 1;
    check_rejected(mod);

    mod = module_with_globals(4);
    mod.first_func_index = 1;
    check_rejected(mod);

    mod = module_with_globals(4);
    mod.owned_global_slots = {4};
    check_rejected(mod);

    mod = module_with_globals(4);
    mod.import_bindings.push_back({.local_slot = 9, .from_module = "a", .remote_name = "b"});
    check_rejected(mod);

    mod = module_with_globals(4);
    mod.export_bindings.push_back({.name = "x", .slot = 4});
    check_rejected(mod);

    check_rejected(module_with_globals(BytecodeSerializer::MAX_GLOBALS + 1));
}

BOOST_AUTO_TEST_SUITE_END()

