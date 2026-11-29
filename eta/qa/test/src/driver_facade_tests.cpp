/**
 * @file driver_facade_tests.cpp
 * @brief Smoke tests for the public eta::session::Driver facade.
 */

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#include "eta/interpreter/module_path.h"
#include "eta/runtime/builtin_catalog.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/types/primitive.h"
#include "eta/runtime/vm/bytecode.h"
#include "eta/session/driver.h"
#include "eta/session/runtime_config.h"

namespace fs = std::filesystem;

#ifndef ETA_STDLIB_DIR
#define ETA_STDLIB_DIR ""
#endif

namespace {

/**
 * @brief Temporary directory guard used by facade tests.
 */
struct TempDir {
    fs::path path;

    TempDir() {
        const auto suffix = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path = fs::temp_directory_path() / ("eta_driver_facade_test_" + suffix);
        fs::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    fs::path write_file(const std::string& rel, const std::string& contents) const {
        const auto full = path / rel;
        fs::create_directories(full.parent_path());
        std::ofstream out(full, std::ios::out | std::ios::binary | std::ios::trunc);
        out << contents;
        return full;
    }
};

/**
 * @brief Environment variable guard restoring original values on teardown.
 */
struct EnvVarGuard {
    std::string name;
    std::optional<std::string> original;

    explicit EnvVarGuard(std::string env_name)
        : name(std::move(env_name)) {
        if (const char* value = std::getenv(name.c_str()); value != nullptr) {
            original = value;
        }
    }

    ~EnvVarGuard() {
#ifdef _WIN32
        if (original.has_value()) {
            _putenv_s(name.c_str(), original->c_str());
        } else {
            _putenv_s(name.c_str(), "");
        }
#else
        if (original.has_value()) {
            setenv(name.c_str(), original->c_str(), 1);
        } else {
            unsetenv(name.c_str());
        }
#endif
    }
};

void set_env_var(const std::string& name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name.c_str(), value.c_str());
#else
    setenv(name.c_str(), value.c_str(), 1);
#endif
}

fs::path find_stdlib_dir() {
    fs::path configured(ETA_STDLIB_DIR);
    if (!configured.empty() && fs::is_directory(configured)) {
        return fs::canonical(configured);
    }

    const auto cwd = fs::current_path();
    for (const auto& candidate : {
        cwd / "stdlib",
        cwd / ".." / "stdlib",
        cwd / ".." / ".." / "stdlib",
        cwd / ".." / ".." / ".." / "stdlib",
    }) {
        if (fs::is_directory(candidate)) {
            return fs::canonical(candidate);
        }
    }

    return {};
}

} // namespace

BOOST_AUTO_TEST_SUITE(driver_facade_tests)

BOOST_AUTO_TEST_CASE(parse_heap_env_var_wrapper_matches_runtime_config_helper) {
    constexpr const char* kEnvName = "ETA_DRIVER_FACADE_HEAP_LIMIT";
    constexpr std::size_t kDefault = 1024u;
    EnvVarGuard guard(kEnvName);

    set_env_var(kEnvName, "16M");
    BOOST_TEST(
        eta::session::Driver::parse_heap_env_var(kEnvName, kDefault) ==
        eta::session::parse_heap_env_var(kEnvName, kDefault));
}

BOOST_AUTO_TEST_CASE(file_id_and_resolver_are_forwarded_through_driver) {
    TempDir temp;
    const auto file = temp.write_file("src/example.eta", "(module example)\n");

    eta::session::Driver driver(
        eta::interpreter::ModulePathResolver({temp.path}),
        8u * 1024u * 1024u);

    const auto file_id = driver.ensure_file_id(file);
    BOOST_REQUIRE(file_id != 0u);
    BOOST_TEST(driver.file_id_for_path(file.string()) == file_id);

    const auto* resolved = driver.path_for_file_id(file_id);
    BOOST_REQUIRE(resolved != nullptr);
    BOOST_TEST(resolved->filename() == fs::path("example.eta"));

    const auto resolver = driver.file_resolver();
    BOOST_TEST(resolver(file_id) == "example.eta");
}

BOOST_AUTO_TEST_CASE(run_source_smoke_evaluates_expression) {
    eta::session::Driver driver;

    std::string out;
    const bool ok = driver.eval_string("(+ 40 2)", out);
    BOOST_REQUIRE(ok);
    BOOST_TEST(out == "42");
}

BOOST_AUTO_TEST_CASE(driver_specialises_builtin_calls_by_default) {
    eta::session::Driver driver;

    const auto names = driver.optimization_pipeline().pass_names();
    BOOST_TEST((std::find(names.begin(), names.end(), "primitive-specialisation") != names.end()));

    std::string out;
    BOOST_REQUIRE(driver.eval_string("(define (f a b c) (if (< a b) (+ a b c) (car (cons a b))))", out));
    BOOST_REQUIRE(driver.eval_string("(f 1 2 3)", out));
    BOOST_TEST(out == "6");

    bool saw_add = false;
    bool saw_numcmp = false;
    for (const auto& func : driver.registry().all()) {
        for (const auto& instr : func.code) {
            saw_add = saw_add || instr.opcode == eta::runtime::vm::OpCode::Add;
            saw_numcmp = saw_numcmp || instr.opcode == eta::runtime::vm::OpCode::NumCmp;
        }
    }
    BOOST_TEST(saw_add);
    BOOST_TEST(saw_numcmp);
}

BOOST_AUTO_TEST_CASE(driver_specialised_errors_are_catchable) {
    eta::session::Driver driver;

    std::string out;
    BOOST_REQUIRE(driver.eval_string("(define x 1)", out));
    BOOST_REQUIRE(driver.eval_string(
        "(if (pair? (catch 'runtime.type-error (car x))) "
        "  (if (pair? (catch 'runtime.type-error (+ x 'a))) "
        "    (if (pair? (catch 'runtime.type-error (< x 'a))) 1 0) 0) 0)",
        out));
    BOOST_TEST(out == "1");
}

BOOST_AUTO_TEST_CASE(driver_installs_builtin_primitives_once) {
    eta::session::Driver driver;
    const auto catalog = eta::runtime::builtin_catalog();
    auto slot_of = [&](std::string_view name) {
        for (std::size_t i = 0; i < catalog.size(); ++i) {
            if (catalog[i].name == name) return i;
        }
        BOOST_FAIL("builtin not in catalog: " << name);
        return std::size_t{0};
    };
    const auto car_slot = slot_of("car");
    const auto join_slot = slot_of("thread-join");

    std::string out;
    BOOST_REQUIRE(driver.eval_string("(+ 1 2)", out));
    const auto car_first = driver.vm().globals()[car_slot];

    /// Later submissions reuse the installed Primitive objects
    for (int i = 0; i < 5; ++i) {
        BOOST_REQUIRE(driver.eval_string("(car (list 1 2))", out));
        BOOST_TEST(out == "1");
    }
    BOOST_TEST(driver.vm().globals()[car_slot] == car_first);

    /// Installed through the Driver, blocking builtins keep their flag for dirty dispatch
    using eta::runtime::memory::heap::ObjectKind;
    namespace ops = eta::runtime::nanbox::ops;
    const auto* car_prim = driver.heap().try_get_as<ObjectKind::Primitive, eta::runtime::types::Primitive>(
        ops::payload(driver.vm().globals()[car_slot]));
    const auto* join_prim = driver.heap().try_get_as<ObjectKind::Primitive, eta::runtime::types::Primitive>(
        ops::payload(driver.vm().globals()[join_slot]));
    BOOST_REQUIRE(car_prim != nullptr);
    BOOST_REQUIRE(join_prim != nullptr);
    BOOST_TEST(!car_prim->is_blocking);
    BOOST_TEST(join_prim->is_blocking);
}

BOOST_AUTO_TEST_CASE(driver_bootstrap_builtin_slots_match_catalog_order) {
    eta::session::Driver driver;
    std::string out;
    BOOST_REQUIRE(driver.eval_string("(+ 1 2)", out));

    const auto catalog = eta::runtime::builtin_catalog();
    BOOST_TEST(driver.builtin_count() == catalog.size());

    const auto& global_names = driver.global_names();
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        const auto it = global_names.find(static_cast<std::uint32_t>(i));
        BOOST_TEST_CONTEXT("slot " << i << " builtin=" << catalog[i].name) {
            BOOST_REQUIRE(it != global_names.end());
            BOOST_TEST(it->second == catalog[i].name);
        }
    }
}

BOOST_AUTO_TEST_CASE(run_file_actor_primitives_work_when_executed_on_non_constructor_thread) {
    TempDir temp;
    const auto script = temp.write_file(
        "src/actor_thread_identity.eta",
        R"eta((module actor.thread.identity
  (import std.actor)
  (define _self (self)))
)eta");

    const auto stdlib = find_stdlib_dir();
    BOOST_REQUIRE_MESSAGE(
        !stdlib.empty(),
        "stdlib directory not found; set ETA_STDLIB_DIR for this test configuration");

    eta::session::Driver driver(
        eta::interpreter::ModulePathResolver({stdlib, temp.path}),
        8u * 1024u * 1024u);

    bool run_ok = false;
    std::thread worker([&]() {
        run_ok = driver.run_file(script);
    });
    worker.join();

    if (!run_ok) {
        std::ostringstream diagnostics;
        driver.diagnostics().print_all(diagnostics, /*use_color=*/false, driver.file_resolver());
        BOOST_FAIL("run_file failed on worker thread:\n" + diagnostics.str());
    }
}

BOOST_AUTO_TEST_CASE(file_imports_use_cwd_and_configured_roots_before_importer_siblings) {
    TempDir temp;
    const auto cwd = temp.path / "cwd";
    const auto configured = temp.path / "configured";
    fs::create_directories(cwd);
    fs::create_directories(configured);

    temp.write_file("cwd/preferred.eta",
                    "(module preferred (export preferred-value)"
                    " (define preferred-value 1))\n");
    temp.write_file("configured/preferred.eta",
                    "(module preferred (export preferred-value)"
                    " (define preferred-value 2))\n");
    temp.write_file("configured/configured-only.eta",
                    "(module configured-only (export configured-value)"
                    " (define configured-value 3))\n");
    temp.write_file("scripts/configured-only.eta",
                    "(module configured-only (export configured-value)"
                    " (define configured-value 30))\n");
    temp.write_file("scripts/sibling-only.eta",
                    "(module sibling-only (export sibling-value)"
                    " (define sibling-value 4))\n");
    temp.write_file("scripts/nested/bridge.eta",
                    "(module nested.bridge (import leaf) (export nested-value)"
                    " (define nested-value leaf-value))\n");
    temp.write_file("scripts/nested/leaf.eta",
                    "(module leaf (export leaf-value) (define leaf-value 5))\n");
    const auto main = temp.write_file(
        "scripts/main.eta",
        "(module main"
        " (import preferred configured-only sibling-only nested.bridge)"
        " (begin (display (+ preferred-value configured-value"
        " sibling-value nested-value))))\n");

    eta::session::Driver driver(
        eta::interpreter::ModulePathResolver({cwd, configured}),
        8u * 1024u * 1024u);
    std::string output;
    driver.set_stream_sinks(
        [&](std::string_view text) { output.append(text); }, {});
    if (!driver.run_file(main)) {
        std::ostringstream diagnostics;
        driver.diagnostics().print_all(
            diagnostics, /*use_color=*/false, driver.file_resolver());
        BOOST_FAIL("run_file failed:\n" + diagnostics.str());
    }
    BOOST_TEST(output == "13");

    eta::session::Driver compiler(
        eta::interpreter::ModulePathResolver({cwd, configured}),
        8u * 1024u * 1024u);
    const auto compiled = compiler.compile_file(main);
    if (!compiled) {
        std::ostringstream diagnostics;
        compiler.diagnostics().print_all(
            diagnostics, /*use_color=*/false, compiler.file_resolver());
        BOOST_FAIL("compile_file failed:\n" + diagnostics.str());
    }
}

BOOST_AUTO_TEST_CASE(nested_modules_import_by_dotted_name_from_the_program_root) {
    /// A program split into subfolders: wwr/app.eta imports wwr.model and
    /// shared.book by dotted name, which only resolve from the folder of the
    /// file being run (the program root), not from wwr/ itself.
    TempDir temp;
    temp.write_file("prog/wwr/model.eta",
                    "(module wwr.model (export model-value) (define model-value 40))\n");
    temp.write_file("prog/shared/book.eta",
                    "(module shared.book (export book-value) (define book-value 1))\n");
    temp.write_file("prog/wwr/app.eta",
                    "(module wwr.app (import wwr.model shared.book) (export app-value)"
                    " (define app-value (+ model-value book-value)))\n");
    const auto main = temp.write_file(
        "prog/main.eta",
        "(module main (import wwr.app) (begin (display app-value)))\n");
    const auto elsewhere = temp.path / "elsewhere";
    fs::create_directories(elsewhere);

    eta::session::Driver driver(
        eta::interpreter::ModulePathResolver({elsewhere}), 8u * 1024u * 1024u);
    std::string output;
    driver.set_stream_sinks([&](std::string_view text) { output.append(text); }, {});
    if (!driver.run_file(main)) {
        std::ostringstream diagnostics;
        driver.diagnostics().print_all(diagnostics, /*use_color=*/false, driver.file_resolver());
        BOOST_FAIL("run_file failed:\n" + diagnostics.str());
    }
    BOOST_TEST(output == "41");
    /// The root belongs to the run: cleared afterwards.
    BOOST_TEST(driver.resolver().program_root().empty());

    eta::session::Driver compiler(
        eta::interpreter::ModulePathResolver({elsewhere}), 8u * 1024u * 1024u);
    if (!compiler.compile_file(main)) {
        std::ostringstream diagnostics;
        compiler.diagnostics().print_all(diagnostics, /*use_color=*/false, compiler.file_resolver());
        BOOST_FAIL("compile_file failed:\n" + diagnostics.str());
    }
}

BOOST_AUTO_TEST_SUITE_END()
