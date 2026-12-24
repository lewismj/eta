/**
 * @file etac_loader_tests.cpp
 * @brief Unit tests for eta::session::EtacLoader.
 */

#include <boost/test/unit_test.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "eta/diagnostic/diagnostic.h"
#include "eta/interpreter/module_path.h"
#include "eta/reader/module_linker.h"
#include "eta/runtime/builtin_env.h"
#include "eta/runtime/error.h"
#include "eta/runtime/extension_env.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/string_view.h"
#include "eta/runtime/types/types.h"
#include "eta/runtime/types/primitive.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/runtime/vm/vm.h"
#include "eta/semantics/optimization_pipeline.h"
#include "eta/session/compilation_session.h"
#include "eta/session/etac_loader.h"
#include "eta/session/runtime_primitives.h"

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;

    TempDir() {
        const auto stamp = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path = fs::temp_directory_path() / ("eta_etac_loader_test_" + stamp);
        fs::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    fs::path write_file(const std::string& rel, const std::string& content) const {
        const auto full = path / rel;
        fs::create_directories(full.parent_path());
        std::ofstream out(full, std::ios::out | std::ios::binary | std::ios::trunc);
        out << content;
        return full;
    }
};

class EtacLoaderFixture final
    : public eta::session::CompilationSession::Host,
      public eta::session::EtacLoader::Host {
public:
    explicit EtacLoaderFixture(
        std::vector<std::string> command_line_arguments = {},
        eta::interpreter::ModulePathResolver resolver = eta::interpreter::ModulePathResolver{})
        : resolver_(std::move(resolver)),
          heap_(16ull * 1024ull * 1024ull),
          vm_(heap_, intern_table_),
          primitive_installer_(heap_, builtins_, extensions_),
          command_line_arguments_(std::move(command_line_arguments)),
          etac_loader_(*this, compilation_, *this) {
        vm_.set_function_resolver([this](uint32_t index) {
            return registry_.get(index);
        });
    }

    bool ensure_package_sidecars_loaded(std::optional<fs::path>) override {
        return true;
    }

    std::optional<fs::path> resolve_import_path(
        const std::string& module_name,
        const fs::path& importing_dir,
        bool* shadow_conflict) override {
        if (shadow_conflict) *shadow_conflict = false;
        return resolver_.resolve(module_name, importing_dir);
    }

    bool run_module_file(const fs::path& path) override {
        if (path.extension() == ".etac") return etac_loader_.run_etac_file(path);
        return run_source_file(path);
    }

    bool run_source_file(const fs::path& path) override {
        std::ifstream in(path, std::ios::in | std::ios::binary);
        if (!in) {
            diagnostics_.emit_error(
                eta::diagnostic::DiagnosticCode::ModuleNotFound, {},
                "cannot open file: " + path.string());
            return false;
        }

        std::ostringstream buf;
        buf << in.rdbuf();
        return compilation_.run_source_impl(
            *this, buf.str(), /*file_id=*/0u, nullptr, {}, true, nullptr, path);
    }

    void emit_link_error(const eta::reader::LinkError& error) override {
        diagnostics_.emit(eta::diagnostic::to_diagnostic(error));
    }

    void emit_runtime_error(const eta::runtime::error::RuntimeError& error) override {
        std::visit([this](auto&& e) {
            diagnostics_.emit(eta::diagnostic::to_diagnostic(e));
        }, error);
    }

    eta::diagnostic::DiagnosticEngine& diagnostics() noexcept override {
        return diagnostics_;
    }

    eta::runtime::vm::VM& vm() noexcept override {
        return vm_;
    }

    eta::runtime::memory::heap::Heap& heap() noexcept override {
        return heap_;
    }

    eta::runtime::memory::intern::InternTable& intern_table() noexcept override {
        return intern_table_;
    }

    eta::semantics::BytecodeFunctionRegistry& registry() noexcept override {
        return registry_;
    }

    eta::runtime::BuiltinEnvironment& builtins() noexcept override {
        return builtins_;
    }

    eta::runtime::ExtensionEnvironment& extensions() noexcept override {
        return extensions_;
    }

    eta::session::RuntimePrimitiveInstaller& primitive_installer() noexcept override {
        return primitive_installer_;
    }

    eta::semantics::OptimizationPipeline& optimization_pipeline() noexcept override {
        return optimization_pipeline_;
    }

    std::size_t total_primitive_count() const noexcept override {
        return primitive_installer_.total_primitive_count();
    }

    std::span<const std::string> command_line_arguments() const noexcept override {
        return std::span<const std::string>(command_line_arguments_);
    }

    std::size_t builtin_count() const noexcept override {
        return primitive_installer_.builtin_count();
    }

    const eta::runtime::BuiltinEnvironment& builtin_environment() const noexcept override {
        return builtins_;
    }

    const eta::runtime::ExtensionEnvironment& extension_environment() const noexcept override {
        return extensions_;
    }

    bool run_etac_file(const fs::path& path) {
        return etac_loader_.run_etac_file(path);
    }

    /// A core builtin named @p name, taking @p arity arguments, that returns @p value.
    void add_builtin(const std::string& name, std::int64_t value, std::uint32_t arity = 0u) {
        const auto encoded = *eta::runtime::nanbox::ops::encode<std::int64_t>(value);
        builtins_.register_builtin(
            name,
            arity,
            false,
            [encoded](eta::runtime::types::PrimitiveArgs) {
                return std::expected<
                    eta::runtime::nanbox::LispVal,
                    eta::runtime::error::RuntimeError>(encoded);
            });
        primitive_installer_.invalidate();
    }

    /// A zero-argument extension primitive (as a native package registers)
    /// that returns @p value.
    void add_extension(const std::string& name, std::int64_t value) {
        const auto encoded = *eta::runtime::nanbox::ops::encode<std::int64_t>(value);
        extensions_.register_extension(
            name,
            0u,
            false,
            [encoded](eta::runtime::types::PrimitiveArgs) {
                return std::expected<
                    eta::runtime::nanbox::LispVal,
                    eta::runtime::error::RuntimeError>(encoded);
            });
        primitive_installer_.invalidate();
    }

    /// An extension primitive named @p name that takes @p arity arguments.
    void add_extension_with_arity(const std::string& name, std::uint32_t arity) {
        extensions_.register_extension(
            name,
            arity,
            false,
            [](eta::runtime::types::PrimitiveArgs) {
                return std::expected<
                    eta::runtime::nanbox::LispVal,
                    eta::runtime::error::RuntimeError>(eta::runtime::nanbox::Nil);
            });
        primitive_installer_.invalidate();
    }

    std::optional<uint32_t> runtime_export_slot(
        std::string_view module_name,
        std::string_view export_name) const {
        return compilation_.runtime_export_slot(module_name, export_name);
    }

    std::string diagnostics_text() const {
        std::ostringstream out;
        diagnostics_.print_all(
            out,
            /*use_color=*/false,
            [](uint32_t) { return std::string{}; });
        return out.str();
    }

    bool compile_source_to_etac(const fs::path& source_file,
                                const fs::path& etac_file,
                                std::string* error_message) {
        std::ifstream source_in(source_file, std::ios::in | std::ios::binary);
        if (!source_in) {
            if (error_message) *error_message = "failed to read source file";
            return false;
        }
        std::ostringstream source_buf;
        source_buf << source_in.rdbuf();
        const std::string source = source_buf.str();

        eta::session::CompilationSession::CompileResult compile_result;
        if (!compilation_.run_source_impl(
                *this,
                source,
                /*file_id=*/0u,
                /*result=*/nullptr,
                /*result_binding=*/{},
                /*execute=*/false,
                &compile_result,
                source_file)) {
            if (error_message) *error_message = diagnostics_text();
            return false;
        }
        if (compile_result.modules.empty()) {
            if (error_message) *error_message = "compile result had no modules";
            return false;
        }

        eta::semantics::BytecodeFunctionRegistry file_registry;
        const auto& all_funcs = registry_.all();
        for (uint32_t i = compile_result.base_func_idx;
             i < compile_result.end_func_idx;
             ++i) {
            auto func = eta::runtime::vm::BytecodeFunction(all_funcs[i]);
            func.rebase_func_indices(-static_cast<int32_t>(compile_result.base_func_idx));
            file_registry.add(std::move(func));
        }

        const auto module_entries = eta::session::etac_module_entries(compile_result);

        eta::runtime::vm::BytecodeSerializer serializer(heap_, intern_table_);
        std::ofstream out(etac_file, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error_message) *error_message = "failed to open output .etac";
            return false;
        }

        const uint64_t source_hash =
            eta::runtime::vm::BytecodeSerializer::hash_source(source);
        if (!serializer.serialize(
                module_entries,
                file_registry,
                source_hash,
                /*include_debug=*/true,
                out,
                compile_result.imports)) {
            if (error_message) *error_message = "bytecode serializer failed";
            return false;
        }

        return true;
    }

private:
    eta::interpreter::ModulePathResolver resolver_;
    eta::runtime::memory::heap::Heap heap_;
    eta::runtime::memory::intern::InternTable intern_table_;
    eta::runtime::vm::VM vm_;
    eta::semantics::BytecodeFunctionRegistry registry_;
    eta::runtime::BuiltinEnvironment builtins_;
    eta::runtime::ExtensionEnvironment extensions_;
    eta::session::RuntimePrimitiveInstaller primitive_installer_;
    eta::diagnostic::DiagnosticEngine diagnostics_;
    eta::semantics::OptimizationPipeline optimization_pipeline_;
    eta::session::CompilationSession compilation_;
    std::vector<std::string> command_line_arguments_;
    eta::session::EtacLoader etac_loader_;
};

std::vector<std::string> decode_string_list(
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table,
    eta::runtime::nanbox::LispVal list) {
    using eta::runtime::memory::heap::ObjectKind;
    using eta::runtime::nanbox::Nil;
    using eta::runtime::nanbox::ops::is_boxed;
    using eta::runtime::nanbox::ops::payload;
    using eta::runtime::nanbox::ops::tag;
    std::vector<std::string> out;
    auto cur = list;
    while (cur != Nil) {
        BOOST_REQUIRE(is_boxed(cur));
        BOOST_REQUIRE(tag(cur) == eta::runtime::nanbox::Tag::HeapObject);
        auto* cell = heap.try_get_as<ObjectKind::Cons, eta::runtime::types::Cons>(payload(cur));
        BOOST_REQUIRE(cell != nullptr);
        auto text = eta::runtime::StringView::try_from(cell->car, intern_table);
        BOOST_REQUIRE(text.has_value());
        out.emplace_back(text->view());
        cur = cell->cdr;
    }
    return out;
}

} // namespace

BOOST_AUTO_TEST_SUITE(etac_loader_tests)

BOOST_AUTO_TEST_CASE(run_etac_file_stale_source_hash_falls_back_to_source) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/sample.eta",
        "(module etac.loader.sample\n"
        "  (export answer)\n"
        "  (define answer 1))\n");
    const auto etac_file = source_file.parent_path() / "sample.etac";

    EtacLoaderFixture compiler_fixture;
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    (void)temp.write_file(
        "etac/loader/sample.eta",
        "(module etac.loader.sample\n"
        "  (export answer)\n"
        "  (define answer 2))\n");

    EtacLoaderFixture runner_fixture;
    const bool ok = runner_fixture.run_etac_file(etac_file);
    BOOST_REQUIRE(ok);

    const auto diagnostics = runner_fixture.diagnostics_text();
    BOOST_TEST(diagnostics.find("stale .etac detected") != std::string::npos);
    BOOST_TEST(diagnostics.find("falling back to source") != std::string::npos);

    const auto answer_slot =
        runner_fixture.runtime_export_slot("etac.loader.sample", "answer");
    BOOST_REQUIRE(answer_slot.has_value());
    const auto decoded =
        eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*answer_slot]);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_TEST(*decoded == 2);
}

/// Rewrites an .etac's format version, as an artifact from an older etac has.
void set_etac_format_version(const fs::path& etac_file, std::uint16_t version) {
    std::string bytes;
    {
        std::ifstream in(etac_file, std::ios::in | std::ios::binary);
        std::ostringstream buf;
        buf << in.rdbuf();
        bytes = buf.str();
    }
    BOOST_REQUIRE(bytes.size() > 6);
    bytes[4] = static_cast<char>(version & 0xFFu);
    bytes[5] = static_cast<char>((version >> 8) & 0xFFu);
    std::ofstream out(etac_file, std::ios::out | std::ios::binary | std::ios::trunc);
    out << bytes;
}

BOOST_AUTO_TEST_CASE(run_etac_file_older_format_falls_back_to_source) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/older.eta",
        "(module etac.loader.older\n"
        "  (export answer)\n"
        "  (define answer 4))\n");
    const auto etac_file = source_file.parent_path() / "older.etac";

    EtacLoaderFixture compiler_fixture;
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);
    set_etac_format_version(etac_file, eta::runtime::vm::BytecodeSerializer::FORMAT_VERSION - 1);

    EtacLoaderFixture runner_fixture;
    BOOST_REQUIRE_MESSAGE(
        runner_fixture.run_etac_file(etac_file),
        runner_fixture.diagnostics_text());

    const auto diagnostics = runner_fixture.diagnostics_text();
    BOOST_TEST(diagnostics.find("stale .etac detected: unsupported .etac version") != std::string::npos);
    BOOST_TEST(diagnostics.find("falling back to source") != std::string::npos);

    const auto answer_slot = runner_fixture.runtime_export_slot("etac.loader.older", "answer");
    BOOST_REQUIRE(answer_slot.has_value());
    const auto decoded =
        eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*answer_slot]);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_TEST(*decoded == 4);
}

BOOST_AUTO_TEST_CASE(run_etac_file_older_format_without_source_reports_error) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/stale.eta",
        "(module etac.loader.stale\n"
        "  (export answer)\n"
        "  (define answer 1))\n");
    const auto etac_file = source_file.parent_path() / "stale.etac";

    EtacLoaderFixture compiler_fixture;
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);
    set_etac_format_version(etac_file, eta::runtime::vm::BytecodeSerializer::FORMAT_VERSION - 1);

    std::error_code ec;
    fs::remove(source_file, ec);
    BOOST_REQUIRE_MESSAGE(!ec, "failed to remove sibling source before stale run");

    EtacLoaderFixture runner_fixture;
    const bool ok = runner_fixture.run_etac_file(etac_file);
    BOOST_TEST(!ok);

    const auto diagnostics = runner_fixture.diagnostics_text();
    BOOST_TEST(diagnostics.find("stale .etac detected") != std::string::npos);
    BOOST_TEST(diagnostics.find("no sibling source found for fallback") != std::string::npos);
}

/**
 * Core builtins are linked by name, so a runtime that adds a builtin before
 * the ones a .etac uses, or registers them in another order, still runs it.
 */
BOOST_AUTO_TEST_CASE(run_etac_file_links_builtins_by_name) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/builtins.eta",
        "(module etac.loader.builtins\n"
        "  (export from-one from-two)\n"
        "  (define from-one (fixture.one))\n"
        "  (define from-two (fixture.two)))\n");
    const auto etac_file = source_file.parent_path() / "builtins.etac";

    EtacLoaderFixture compiler_fixture;
    compiler_fixture.add_builtin("fixture.one", 1);
    compiler_fixture.add_builtin("fixture.two", 2);
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    /// A builtin inserted ahead of both, and the two swapped: every slot moves.
    EtacLoaderFixture runner_fixture;
    runner_fixture.add_builtin("fixture.inserted", 99);
    runner_fixture.add_builtin("fixture.two", 2);
    runner_fixture.add_builtin("fixture.one", 1);
    BOOST_REQUIRE_MESSAGE(
        runner_fixture.run_etac_file(etac_file),
        runner_fixture.diagnostics_text());

    /// Loaded from bytecode, not recompiled from source.
    BOOST_TEST(runner_fixture.diagnostics_text().find("stale .etac") == std::string::npos);

    const auto from_one = runner_fixture.runtime_export_slot("etac.loader.builtins", "from-one");
    const auto from_two = runner_fixture.runtime_export_slot("etac.loader.builtins", "from-two");
    BOOST_REQUIRE(from_one.has_value());
    BOOST_REQUIRE(from_two.has_value());
    const auto one = eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*from_one]);
    const auto two = eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*from_two]);
    BOOST_REQUIRE(one.has_value());
    BOOST_REQUIRE(two.has_value());
    BOOST_TEST(*one == 1);
    BOOST_TEST(*two == 2);
}

BOOST_AUTO_TEST_CASE(run_etac_file_builtin_with_other_arity_falls_back_to_source) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/builtin_arity.eta",
        "(module etac.loader.builtin-arity\n"
        "  (export answer)\n"
        "  (define answer 6)\n"
        "  (define (later) (fixture.one)))\n");
    const auto etac_file = source_file.parent_path() / "builtin_arity.etac";

    EtacLoaderFixture compiler_fixture;
    compiler_fixture.add_builtin("fixture.one", 1);
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    /// Same name, another signature: the runtime's builtin has changed.
    EtacLoaderFixture runner_fixture;
    runner_fixture.add_builtin("fixture.one", 1, /*arity=*/2u);
    (void)runner_fixture.run_etac_file(etac_file);
    const auto diagnostics = runner_fixture.diagnostics_text();
    BOOST_TEST(diagnostics.find("uses primitives this program does not have (fixture.one)")
               != std::string::npos);
    BOOST_TEST(diagnostics.find("falling back to source") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(run_etac_file_links_extension_primitives_by_name) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/ext.eta",
        "(module etac.loader.ext\n"
        "  (export from-a from-b)\n"
        "  (define from-a (fixture.a))\n"
        "  (define from-b (fixture.b)))\n");
    const auto etac_file = source_file.parent_path() / "ext.etac";

    /// Compiled where the packages registered a, then b.
    EtacLoaderFixture compiler_fixture;
    compiler_fixture.add_extension("fixture.a", 1);
    compiler_fixture.add_extension("fixture.b", 2);
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    /// Run where another package comes first and b precedes a: every slot moves.
    EtacLoaderFixture runner_fixture;
    runner_fixture.add_extension("fixture.x", 99);
    runner_fixture.add_extension("fixture.b", 2);
    runner_fixture.add_extension("fixture.a", 1);
    BOOST_REQUIRE_MESSAGE(
        runner_fixture.run_etac_file(etac_file),
        runner_fixture.diagnostics_text());

    /// Loaded from bytecode, not recompiled from source.
    BOOST_TEST(runner_fixture.diagnostics_text().find("stale .etac") == std::string::npos);

    const auto from_a = runner_fixture.runtime_export_slot("etac.loader.ext", "from-a");
    const auto from_b = runner_fixture.runtime_export_slot("etac.loader.ext", "from-b");
    BOOST_REQUIRE(from_a.has_value());
    BOOST_REQUIRE(from_b.has_value());
    const auto a = eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*from_a]);
    const auto b = eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*from_b]);
    BOOST_REQUIRE(a.has_value());
    BOOST_REQUIRE(b.has_value());
    BOOST_TEST(*a == 1);
    BOOST_TEST(*b == 2);
}

BOOST_AUTO_TEST_CASE(run_etac_file_without_extensions_ignores_the_programs_extensions) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/plain.eta",
        "(module etac.loader.plain\n"
        "  (export answer)\n"
        "  (define answer 5))\n");
    const auto etac_file = source_file.parent_path() / "plain.etac";

    /// Compiled with no packages, as the stdlib is.
    EtacLoaderFixture compiler_fixture;
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    /// Run by a program with a package's primitives registered.
    EtacLoaderFixture runner_fixture;
    runner_fixture.add_extension("fixture.a", 1);
    BOOST_REQUIRE_MESSAGE(
        runner_fixture.run_etac_file(etac_file),
        runner_fixture.diagnostics_text());
    BOOST_TEST(runner_fixture.diagnostics_text().find("stale .etac") == std::string::npos);

    const auto answer_slot = runner_fixture.runtime_export_slot("etac.loader.plain", "answer");
    BOOST_REQUIRE(answer_slot.has_value());
    const auto decoded =
        eta::runtime::nanbox::ops::decode<int64_t>(runner_fixture.vm().globals()[*answer_slot]);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_TEST(*decoded == 5);
}

BOOST_AUTO_TEST_CASE(run_etac_file_missing_extension_falls_back_to_source) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/needs.eta",
        "(module etac.loader.needs\n"
        "  (export answer)\n"
        "  (define answer 3)\n"
        "  (define (later) (fixture.a)))\n");
    const auto etac_file = source_file.parent_path() / "needs.etac";

    EtacLoaderFixture compiler_fixture;
    compiler_fixture.add_extension("fixture.a", 1);
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    /// The program has no package that registers fixture.a.
    EtacLoaderFixture runner_fixture;
    (void)runner_fixture.run_etac_file(etac_file);
    const auto diagnostics = runner_fixture.diagnostics_text();
    BOOST_TEST(diagnostics.find("uses primitives this program does not have (fixture.a)")
               != std::string::npos);
    BOOST_TEST(diagnostics.find("falling back to source") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(run_etac_file_extension_with_other_arity_is_not_linked) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/arity.eta",
        "(module etac.loader.arity\n"
        "  (export answer)\n"
        "  (define answer (fixture.a)))\n");
    const auto etac_file = source_file.parent_path() / "arity.etac";

    EtacLoaderFixture compiler_fixture;
    compiler_fixture.add_extension("fixture.a", 1);
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);
    std::error_code ec;
    fs::remove(source_file, ec);
    BOOST_REQUIRE(!ec);

    /// Same name, different shape: a different package version.
    EtacLoaderFixture runner_fixture;
    runner_fixture.add_extension_with_arity("fixture.a", 2);
    BOOST_TEST(!runner_fixture.run_etac_file(etac_file));
    const auto diagnostics = runner_fixture.diagnostics_text();
    BOOST_TEST(diagnostics.find("(fixture.a)") != std::string::npos);
    BOOST_TEST(diagnostics.find("no sibling source found for fallback") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(run_etac_file_resolves_import_from_artifact_directory) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "app/main.eta",
        "(module etac.loader.local-import\n"
        "  (import dep)\n"
        "  (export answer)\n"
        "  (define answer dep-value))\n");
    temp.write_file(
        "app/dep.eta",
        "(module dep (export dep-value) (define dep-value 17))\n");
    const auto etac_file = source_file.parent_path() / "main.etac";
    const auto configured_root = temp.path / "configured";
    fs::create_directories(configured_root);
    const auto resolver =
        eta::interpreter::ModulePathResolver({configured_root});

    EtacLoaderFixture compiler_fixture({}, resolver);
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    EtacLoaderFixture runner_fixture({}, resolver);
    BOOST_REQUIRE_MESSAGE(
        runner_fixture.run_etac_file(etac_file),
        runner_fixture.diagnostics_text());
    const auto answer_slot =
        runner_fixture.runtime_export_slot("etac.loader.local-import", "answer");
    BOOST_REQUIRE(answer_slot.has_value());
    const auto decoded =
        eta::runtime::nanbox::ops::decode<int64_t>(
            runner_fixture.vm().globals()[*answer_slot]);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_TEST(*decoded == 17);
}

BOOST_AUTO_TEST_CASE(run_etac_file_invokes_single_argument_main_with_cli_args) {
    TempDir temp;
    const auto source_file = temp.write_file(
        "etac/loader/main_args.eta",
        "(module etac.loader.main-args\n"
        "  (export seen)\n"
        "  (define seen '())\n"
        "  (defun main (args)\n"
        "    (set! seen args)))\n");
    const auto etac_file = source_file.parent_path() / "main_args.etac";

    EtacLoaderFixture compiler_fixture;
    std::string compile_error;
    BOOST_REQUIRE_MESSAGE(
        compiler_fixture.compile_source_to_etac(source_file, etac_file, &compile_error),
        compile_error);

    EtacLoaderFixture runner_fixture({"alpha", "beta"});
    const bool ok = runner_fixture.run_etac_file(etac_file);
    BOOST_REQUIRE(ok);

    const auto seen_slot =
        runner_fixture.runtime_export_slot("etac.loader.main-args", "seen");
    BOOST_REQUIRE(seen_slot.has_value());
    const auto decoded = decode_string_list(
        runner_fixture.heap(),
        runner_fixture.intern_table(),
        runner_fixture.vm().globals()[*seen_slot]);
    BOOST_REQUIRE_EQUAL(decoded.size(), 2u);
    BOOST_TEST(decoded[0] == "alpha");
    BOOST_TEST(decoded[1] == "beta");
}

BOOST_AUTO_TEST_SUITE_END()
