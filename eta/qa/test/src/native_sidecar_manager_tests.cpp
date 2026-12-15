/**
 * @file native_sidecar_manager_tests.cpp
 * @brief Unit tests for native sidecar orchestration through NativeSidecarManager.
 */

#include <boost/test/unit_test.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "eta/native/sidecar_loader.h"
#include "eta/native/sidecar_manager.h"
#include "eta/runtime/builtin_metadata.h"
#include "eta/runtime/error.h"
#include "eta/runtime/nanbox.h"

namespace fs = std::filesystem;

#ifndef ETA_TEST_NATIVE_SIDECAR_PATH
#error ETA_TEST_NATIVE_SIDECAR_PATH must be defined by CMake
#endif

namespace {

/**
 * @brief Temporary directory guard used by sidecar manager integration tests.
 */
struct TempDir {
    fs::path path;

    TempDir() {
        const auto suffix = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path = fs::temp_directory_path() / ("eta_native_sidecar_manager_test_" + suffix);
        fs::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

[[nodiscard]] fs::path sidecar_fixture_path() {
    return fs::path(ETA_TEST_NATIVE_SIDECAR_PATH);
}

struct LockfileFixture {
    fs::path app_root;
    fs::path start_dir;
};

struct ModulePathSidecarFixture {
    fs::path packages_root;
    fs::path package_start_dir;
};

[[nodiscard]] std::string host_target_triple() {
#if defined(_WIN32)
#if defined(_M_X64) || defined(__x86_64__)
    return "x86_64-pc-windows-msvc";
#elif defined(_M_ARM64) || defined(__aarch64__)
    return "aarch64-pc-windows-msvc";
#else
    return "unknown-pc-windows-msvc";
#endif
#elif defined(__APPLE__)
#if defined(__aarch64__)
    return "aarch64-apple-darwin";
#else
    return "x86_64-apple-darwin";
#endif
#elif defined(__linux__)
#if defined(__aarch64__)
    return "aarch64-unknown-linux-gnu";
#else
    return "x86_64-unknown-linux-gnu";
#endif
#else
    return "unknown-unknown-unknown";
#endif
}

/**
 * @brief Build a minimal package + lockfile fixture with one reachable sidecar.
 *
 * The lockfile also contains an unrelated helper package with intentionally
 * broken native metadata so closure selection mistakes fail loudly.
 */
[[nodiscard]] LockfileFixture create_lockfile_fixture(
    const TempDir& temp,
    const fs::path& sidecar_binary,
    const std::string& sidecar_sha) {
    LockfileFixture fixture;
    fixture.app_root = temp.path / "app";
    fixture.start_dir = fixture.app_root / "src";
    fs::create_directories(fixture.start_dir);

    const fs::path helper_root = temp.path / "helper";
    fs::create_directories(helper_root / "src");

    {
        std::ofstream out(
            fixture.app_root / "eta.toml",
            std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "[package]\n"
            << "name = \"app\"\n"
            << "version = \"0.1.0\"\n"
            << "license = \"MIT\"\n\n"
            << "[compatibility]\n"
            << "eta = \">=0.2\"\n\n"
            << "[dependencies]\n"
            << "lib = { path = \"../lib\" }\n";
    }

    {
        std::ofstream out(
            fixture.app_root / "eta.lock",
            std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "version = 1\n\n"
            << "[[package]]\n"
            << "name = \"app\"\n"
            << "version = \"0.1.0\"\n"
            << "source = \"root\"\n"
            << "dependencies = [\"lib@0.1.0\"]\n\n"
            << "[[package]]\n"
            << "name = \"lib\"\n"
            << "version = \"0.1.0\"\n"
            << "source = \"path+" << sidecar_binary.parent_path().generic_string() << "\"\n"
            << "native_id = \"eta.test.sidecar\"\n"
            << "native_abi = \"eta-native-v1\"\n"
            << "native_entry = \"eta_register_extension_v1\"\n"
            << "native_target_triple = \"x86_64-pc-windows-msvc\"\n"
            << "native_artifact_relpath = \"" << sidecar_binary.filename().generic_string() << "\"\n"
            << "native_sha256 = \"" << sidecar_sha << "\"\n"
            << "dependencies = []\n\n"
            << "[[package]]\n"
            << "name = \"helper\"\n"
            << "version = \"0.1.0\"\n"
            << "source = \"path+" << helper_root.generic_string() << "\"\n"
            << "native_id = \"helper.native\"\n"
            << "native_abi = \"eta-native-v1\"\n"
            << "native_entry = \"eta_register_extension_v1\"\n"
            << "native_target_triple = \"x86_64-pc-windows-msvc\"\n"
            << "native_artifact_relpath = \"native/missing/helper.dll\"\n"
            << "native_sha256 = \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"\n"
            << "dependencies = []\n";
    }

    return fixture;
}

/**
 * @brief Build a lockfile fixture that triggers duplicate sidecar extension ids.
 *
 * Both dependency packages declare the same native extension id, so the second
 * loader pass must fail with a registry-conflict diagnostic.
 */
[[nodiscard]] LockfileFixture create_duplicate_sidecar_extension_fixture(
    const TempDir& temp,
    const fs::path& sidecar_binary,
    const std::string& sidecar_sha) {
    LockfileFixture fixture;
    fixture.app_root = temp.path / "app";
    fixture.start_dir = fixture.app_root / "src";
    fs::create_directories(fixture.start_dir);

    {
        std::ofstream out(
            fixture.app_root / "eta.toml",
            std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "[package]\n"
            << "name = \"app\"\n"
            << "version = \"0.1.0\"\n"
            << "license = \"MIT\"\n\n"
            << "[compatibility]\n"
            << "eta = \">=0.2\"\n\n"
            << "[dependencies]\n"
            << "lib_a = { path = \"../lib_a\" }\n"
            << "lib_b = { path = \"../lib_b\" }\n";
    }

    {
        std::ofstream out(
            fixture.app_root / "eta.lock",
            std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "version = 1\n\n"
            << "[[package]]\n"
            << "name = \"app\"\n"
            << "version = \"0.1.0\"\n"
            << "source = \"root\"\n"
            << "dependencies = [\"lib_a@0.1.0\", \"lib_b@0.1.0\"]\n\n"
            << "[[package]]\n"
            << "name = \"lib_a\"\n"
            << "version = \"0.1.0\"\n"
            << "source = \"path+" << sidecar_binary.parent_path().generic_string() << "\"\n"
            << "native_id = \"eta.test.sidecar\"\n"
            << "native_abi = \"eta-native-v1\"\n"
            << "native_entry = \"eta_register_extension_v1\"\n"
            << "native_target_triple = \"x86_64-pc-windows-msvc\"\n"
            << "native_artifact_relpath = \"" << sidecar_binary.filename().generic_string() << "\"\n"
            << "native_sha256 = \"" << sidecar_sha << "\"\n"
            << "dependencies = []\n\n"
            << "[[package]]\n"
            << "name = \"lib_b\"\n"
            << "version = \"0.1.0\"\n"
            << "source = \"path+" << sidecar_binary.parent_path().generic_string() << "\"\n"
            << "native_id = \"eta.test.sidecar\"\n"
            << "native_abi = \"eta-native-v1\"\n"
            << "native_entry = \"eta_register_extension_v1\"\n"
            << "native_target_triple = \"x86_64-pc-windows-msvc\"\n"
            << "native_artifact_relpath = \"" << sidecar_binary.filename().generic_string() << "\"\n"
            << "native_sha256 = \"" << sidecar_sha << "\"\n"
            << "dependencies = []\n";
    }

    return fixture;
}

[[nodiscard]] ModulePathSidecarFixture create_module_path_sidecar_fixture(
    const TempDir& temp,
    const fs::path& sidecar_binary,
    const std::string& sidecar_sha) {
    ModulePathSidecarFixture fixture;
    fixture.packages_root = temp.path / "packages";

    const auto package_root = fixture.packages_root / "acme" / "native" / "widgets";
    fixture.package_start_dir = package_root / "src" / "acme";
    fs::create_directories(fixture.package_start_dir);

    const auto native_dir = package_root / "native";
    fs::create_directories(native_dir);

    const auto staged_binary = native_dir / sidecar_binary.filename();
    std::error_code ec;
    fs::copy_file(sidecar_binary, staged_binary, fs::copy_options::overwrite_existing, ec);
    BOOST_REQUIRE_MESSAGE(
        !ec,
        "failed to copy sidecar fixture binary '" + sidecar_binary.string()
            + "' into module-path fixture: " + ec.message());

    {
        std::ofstream out(
            package_root / "eta.toml",
            std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "[package]\n"
            << "name = \"acme-widgets\"\n"
            << "version = \"0.1.0\"\n"
            << "license = \"MIT\"\n\n"
            << "[compatibility]\n"
            << "eta = \">=0.2\"\n\n"
            << "[native]\n"
            << "kind = \"sidecar\"\n"
            << "abi = \"eta-native-v1\"\n"
            << "id = \"eta.test.sidecar\"\n"
            << "entry = \"eta_register_extension_v1\"\n\n"
            << "[[native.targets]]\n"
            << "triple = \"" << host_target_triple() << "\"\n"
            << "artifact = \"native/" << sidecar_binary.filename().generic_string() << "\"\n"
            << "sha256 = \"" << sidecar_sha << "\"\n";
    }

    {
        std::ofstream out(
            fixture.package_start_dir / "widgets.eta",
            std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "(module acme.widgets)\n";
    }

    return fixture;
}

[[nodiscard]] std::string join_lines(const std::vector<std::string>& lines) {
    std::ostringstream out;
    bool first = true;
    for (const auto& line : lines) {
        if (!first) out << '\n';
        first = false;
        out << line;
    }
    return out.str();
}

/**
 * @brief Test host recorder for NativeSidecarManager callbacks.
 */
class HostRecorder final : public eta::native::NativeSidecarManager::Host {
public:
    struct ExtensionRegistration {
        std::string name;
        uint32_t arity{0};
        bool has_rest{false};
        eta::runtime::types::PrimitiveFunc func;
        bool blocking{false};
    };

    bool allow_extension_registration{true};
    std::unordered_set<std::string> builtin_names;
    std::unordered_map<std::string, eta::runtime::types::PrimitiveFunc> builtin_funcs;
    std::vector<ExtensionRegistration> extension_registrations;
    std::vector<std::string> diagnostics;
    std::size_t invalidate_calls{0};

    void register_builtin_primitive(std::string name,
                                    uint32_t arity,
                                    bool has_rest,
                                    eta::runtime::types::PrimitiveFunc func) override {
        builtin_names.insert(name);
        builtin_funcs[std::move(name)] = std::move(func);
        (void)arity;
        (void)has_rest;
    }

    [[nodiscard]] bool has_builtin_primitive(std::string_view name) const override {
        return builtin_names.contains(std::string(name));
    }

    void overwrite_builtin_primitive(std::string_view name,
                                     eta::runtime::types::PrimitiveFunc func) override {
        builtin_names.insert(std::string(name));
        builtin_funcs[std::string(name)] = std::move(func);
    }

    void register_extension_primitive(std::string name,
                                      uint32_t arity,
                                      bool has_rest,
                                      eta::runtime::types::PrimitiveFunc func,
                                      bool blocking) override {
        extension_registrations.push_back(
            ExtensionRegistration{std::move(name), arity, has_rest, std::move(func), blocking});
    }

    [[nodiscard]] bool can_register_extension_primitives() const noexcept override {
        return allow_extension_registration;
    }

    void invalidate_primitive_installer() override {
        ++invalidate_calls;
    }

    void emit_sidecar_error(std::string message) override {
        diagnostics.push_back(std::move(message));
    }
};

} // namespace

BOOST_AUTO_TEST_SUITE(native_sidecar_manager_tests)

BOOST_AUTO_TEST_CASE(builtin_sidecar_package_mapping_includes_nng_symbols) {
    const auto send_owner = eta::runtime::builtin_native_sidecar_package("send!");
    BOOST_REQUIRE(send_owner.has_value());
    BOOST_TEST(*send_owner == "eta-nng");

    const auto torch_owner = eta::runtime::builtin_native_sidecar_package("torch/tensor");
    BOOST_REQUIRE(torch_owner.has_value());
    BOOST_TEST(*torch_owner == "eta-torch");

    const auto add_owner = eta::runtime::builtin_native_sidecar_package("+");
    BOOST_TEST(!add_owner.has_value());
}

BOOST_AUTO_TEST_CASE(package_sidecar_loading_uses_active_lockfile_closure_only) {
    const auto fixture_path = sidecar_fixture_path();
    BOOST_REQUIRE_MESSAGE(
        fs::is_regular_file(fixture_path), "missing sidecar fixture binary: " + fixture_path.string());
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE_MESSAGE(
        fixture_sha.has_value(), "failed to hash sidecar fixture: " + fixture_path.string());

    TempDir temp;
    const auto lockfile_fixture = create_lockfile_fixture(temp, fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs;

    const bool first_ok = manager.ensure_package_sidecars_loaded(
        lockfile_fixture.start_dir, module_dirs, "");
    BOOST_REQUIRE_MESSAGE(first_ok, join_lines(host.diagnostics));
    BOOST_TEST(host.extension_registrations.size() == 2u);
    BOOST_TEST(host.invalidate_calls == 1u);
    BOOST_TEST(host.diagnostics.empty());

    const bool second_ok = manager.ensure_package_sidecars_loaded(
        lockfile_fixture.start_dir, module_dirs, "");
    BOOST_REQUIRE_MESSAGE(second_ok, join_lines(host.diagnostics));
    BOOST_TEST(host.extension_registrations.size() == 2u);
    BOOST_TEST(host.invalidate_calls == 1u);
}

BOOST_AUTO_TEST_CASE(package_sidecar_loading_rejects_post_start_registration) {
    const auto fixture_path = sidecar_fixture_path();
    BOOST_REQUIRE_MESSAGE(
        fs::is_regular_file(fixture_path), "missing sidecar fixture binary: " + fixture_path.string());
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE_MESSAGE(
        fixture_sha.has_value(), "failed to hash sidecar fixture: " + fixture_path.string());

    TempDir temp;
    const auto lockfile_fixture = create_lockfile_fixture(temp, fixture_path, *fixture_sha);

    HostRecorder host;
    host.allow_extension_registration = false;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs;

    const bool ok = manager.ensure_package_sidecars_loaded(
        lockfile_fixture.start_dir, module_dirs, "");
    BOOST_TEST(!ok);
    BOOST_TEST(host.extension_registrations.empty());

    const auto diagnostics = join_lines(host.diagnostics);
    BOOST_TEST(
        diagnostics.find("native sidecar registration was requested after the session started executing modules")
        != std::string::npos);
}

BOOST_AUTO_TEST_CASE(module_path_sidecars_preload_supports_late_module_imports) {
    const auto fixture_path = sidecar_fixture_path();
    BOOST_REQUIRE_MESSAGE(
        fs::is_regular_file(fixture_path), "missing sidecar fixture binary: " + fixture_path.string());
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE_MESSAGE(
        fixture_sha.has_value(), "failed to hash sidecar fixture: " + fixture_path.string());

    TempDir temp;
    const auto fixture =
        create_module_path_sidecar_fixture(temp, fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{fixture.packages_root};

    const bool preload_ok = manager.ensure_package_sidecars_loaded(
        temp.path, module_dirs, "");
    BOOST_REQUIRE_MESSAGE(preload_ok, join_lines(host.diagnostics));
    BOOST_TEST(host.extension_registrations.size() == 2u);
    BOOST_TEST(host.invalidate_calls == 1u);
    BOOST_TEST(host.diagnostics.empty());

    host.allow_extension_registration = false;
    const bool followup_ok = manager.ensure_package_sidecars_loaded(
        fixture.package_start_dir, module_dirs, "");
    BOOST_REQUIRE_MESSAGE(followup_ok, join_lines(host.diagnostics));
    BOOST_TEST(host.extension_registrations.size() == 2u);
    BOOST_TEST(host.invalidate_calls == 1u);
    BOOST_TEST(host.diagnostics.empty());
}

BOOST_AUTO_TEST_CASE(loaded_sidecars_bind_again_for_another_runtime) {
    const auto fixture_path = sidecar_fixture_path();
    BOOST_REQUIRE_MESSAGE(
        fs::is_regular_file(fixture_path), "missing sidecar fixture binary: " + fixture_path.string());
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE_MESSAGE(
        fixture_sha.has_value(), "failed to hash sidecar fixture: " + fixture_path.string());

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);

    // Nothing loaded: nothing to bind.
    const auto before = manager.bind_loaded_sidecars(nullptr);
    BOOST_REQUIRE(before.has_value());
    BOOST_TEST(before->empty());

    TempDir temp;
    const auto lockfile_fixture = create_lockfile_fixture(temp, fixture_path, *fixture_sha);
    const std::vector<fs::path> module_dirs;
    const bool ok = manager.ensure_package_sidecars_loaded(
        lockfile_fixture.start_dir, module_dirs, "");
    BOOST_REQUIRE_MESSAGE(ok, join_lines(host.diagnostics));
    BOOST_REQUIRE(host.extension_registrations.size() == 2u);

    // Each binding (one per spawned actor VM) gets the same symbols, callable,
    // and registers nothing more with the host.
    for (int round = 0; round < 2; ++round) {
        const auto bound = manager.bind_loaded_sidecars(nullptr);
        if (!bound.has_value()) BOOST_FAIL(bound.error());
        BOOST_REQUIRE(bound->size() == host.extension_registrations.size());
        for (std::size_t i = 0; i < bound->size(); ++i) {
            const auto& primitive = (*bound)[i];
            const auto& registered = host.extension_registrations[i];
            BOOST_TEST(primitive.name == registered.name);
            BOOST_TEST(primitive.arity == registered.arity);
            BOOST_TEST(primitive.has_rest == registered.has_rest);
            BOOST_REQUIRE(static_cast<bool>(primitive.func));
            const auto result = primitive.func({});
            BOOST_TEST(result.has_value());
        }
    }
    BOOST_TEST(host.extension_registrations.size() == 2u);
    BOOST_TEST(host.invalidate_calls == 1u);
}

BOOST_AUTO_TEST_CASE(package_sidecar_loading_reports_duplicate_extension_conflict) {
    const auto fixture_path = sidecar_fixture_path();
    BOOST_REQUIRE_MESSAGE(
        fs::is_regular_file(fixture_path), "missing sidecar fixture binary: " + fixture_path.string());
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE_MESSAGE(
        fixture_sha.has_value(), "failed to hash sidecar fixture: " + fixture_path.string());

    TempDir temp;
    const auto lockfile_fixture = create_duplicate_sidecar_extension_fixture(
        temp, fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs;

    const bool ok = manager.ensure_package_sidecars_loaded(
        lockfile_fixture.start_dir, module_dirs, "");
    BOOST_TEST(!ok);
    BOOST_TEST(host.extension_registrations.empty());
    BOOST_TEST(host.invalidate_calls == 0u);

    const auto diagnostics = join_lines(host.diagnostics);
    BOOST_TEST(
        diagnostics.find("failed to load native sidecar for package 'lib_b'") != std::string::npos);
    BOOST_TEST(
        diagnostics.find("duplicate extension id 'eta.test.sidecar'") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

/**
 * @brief An Eta install laid out as the lazy-sidecar scan expects:
 * `<root>/stdlib`, `<root>/stdlib/native`, and one sidecar package
 * per call to add_package under `<root>/packages/`.
 */
struct InstallFixture {
    fs::path root;
    fs::path stdlib;
    fs::path project_start;

    explicit InstallFixture(const fs::path& base) {
        root = base / "eta-install";
        stdlib = root / "stdlib";
        fs::create_directories(stdlib / "std");
        fs::create_directories(stdlib / "native");

        /// A project with no lockfile: package context, nothing declared.
        const auto app = base / "app";
        project_start = app / "src";
        fs::create_directories(project_start);
        std::ofstream out(app / "eta.toml", std::ios::out | std::ios::binary | std::ios::trunc);
        out << "[package]\nname = \"app\"\nversion = \"0.1.0\"\nlicense = \"MIT\"\n\n"
            << "[compatibility]\neta = \">=0.2\"\n";
    }

    void add_package(const std::string& name,
                     const std::string& extension_id,
                     const std::string& entry,
                     const std::string& primitives,
                     const std::string& triple,
                     const fs::path& sidecar_binary,
                     const std::string& sidecar_sha,
                     const std::string& blocking = {}) const {
        const auto package_root = root / "packages" / "test" / "native" / name;
        fs::create_directories(package_root / "libs");
        fs::create_directories(package_root / "src");
        std::error_code ec;
        fs::copy_file(sidecar_binary, package_root / "libs" / sidecar_binary.filename(),
                      fs::copy_options::overwrite_existing, ec);
        BOOST_REQUIRE_MESSAGE(!ec, "failed to copy sidecar fixture: " + ec.message());

        std::ofstream out(package_root / "eta.toml", std::ios::out | std::ios::binary | std::ios::trunc);
        BOOST_REQUIRE(out.is_open());
        out << "[package]\nname = \"" << name << "\"\nversion = \"0.1.0\"\nlicense = \"MIT\"\n\n"
            << "[compatibility]\neta = \">=0.2\"\n\n"
            << "[native]\nkind = \"sidecar\"\nabi = \"eta-native-v1\"\n"
            << "id = \"" << extension_id << "\"\nentry = \"" << entry << "\"\n"
            << "primitives = [\n" << primitives << "]\n"
            << (blocking.empty() ? std::string{} : "blocking = [" + blocking + "]\n") << "\n"
            << "[[native.targets]]\ntriple = \"" << triple << "\"\n"
            << "artifact = \"libs/" << sidecar_binary.filename().generic_string() << "\"\n"
            << "sha256 = \"" << sidecar_sha << "\"\n";
    }
};

constexpr const char* kTestPrimitives = "  \"native.test.add/2\",\n  \"native.test.rest/1+\",\n";

[[nodiscard]] const HostRecorder::ExtensionRegistration* find_registration(const HostRecorder& host,
                                                                          std::string_view name) {
    for (const auto& r : host.extension_registrations) {
        if (r.name == name) return &r;
    }
    return nullptr;
}

[[nodiscard]] const eta::runtime::error::VMError* vm_error_of(const eta::runtime::error::RuntimeError& error) {
    return std::get_if<eta::runtime::error::VMError>(&error);
}

} // namespace

BOOST_AUTO_TEST_SUITE(lazy_native_sidecar_tests)

BOOST_AUTO_TEST_CASE(installed_sidecar_is_reserved_at_startup_and_loaded_on_first_call) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-lazy", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE_MESSAGE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""),
                          join_lines(host.diagnostics));

    /// Reserved, as the manifest declares them, but not loaded.
    BOOST_REQUIRE_EQUAL(host.extension_registrations.size(), 2u);
    const auto* add = find_registration(host, "native.test.add");
    const auto* rest = find_registration(host, "native.test.rest");
    BOOST_REQUIRE(add != nullptr);
    BOOST_REQUIRE(rest != nullptr);
    BOOST_TEST(add->arity == 2u);
    BOOST_TEST(!add->has_rest);
    BOOST_TEST(rest->arity == 1u);
    BOOST_TEST(rest->has_rest);
    BOOST_TEST(manager.lazy_primitive_count() == 2u);
    BOOST_TEST(manager.loaded_sidecar_count() == 0u);

    /// A second startup call (another module file) reserves nothing more.
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    BOOST_TEST(host.extension_registrations.size() == 2u);

    /// The first call loads the library once; later calls, to either primitive, reuse it.
    const auto first = add->func({});
    BOOST_TEST(first.has_value());
    BOOST_TEST(manager.loaded_sidecar_count() == 1u);
    BOOST_TEST(rest->func({}).has_value());
    BOOST_TEST(add->func({}).has_value());
    BOOST_TEST(manager.loaded_sidecar_count() == 1u);
}

BOOST_AUTO_TEST_CASE(another_runtime_binds_a_lazy_sidecar_on_its_own_first_call) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-lazy", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));

    /// An actor's VM gets its own stubs, in the same order, before anything loads.
    int child_runtime = 0;
    auto child = manager.make_lazy_primitives(&child_runtime);
    BOOST_REQUIRE_EQUAL(child.size(), 2u);
    BOOST_TEST(child[0].name == host.extension_registrations[0].name);
    BOOST_TEST(child[1].name == host.extension_registrations[1].name);
    BOOST_TEST(manager.loaded_sidecar_count() == 0u);

    /// The child's first call loads the library; the main runtime's binds it, without loading again.
    BOOST_TEST(child[0].func({}).has_value());
    BOOST_TEST(manager.loaded_sidecar_count() == 1u);
    BOOST_TEST(host.extension_registrations[0].func({}).has_value());
    BOOST_TEST(manager.loaded_sidecar_count() == 1u);

    /// Eagerly bound sidecars, which actors get up front, do not include it.
    const auto eager = manager.bind_loaded_sidecars(&child_runtime);
    BOOST_REQUIRE(eager.has_value());
    BOOST_TEST(eager->empty());
}

BOOST_AUTO_TEST_CASE(a_sidecar_that_fails_to_load_fails_each_call_with_the_reason) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-broken", "eta.test.sidecar", "eta_register_extension_fail", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    /// Startup does not load it, so startup succeeds.
    BOOST_REQUIRE_MESSAGE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""),
                          join_lines(host.diagnostics));
    const auto* add = find_registration(host, "native.test.add");
    const auto* rest = find_registration(host, "native.test.rest");
    BOOST_REQUIRE(add != nullptr && rest != nullptr);

    for (int round = 0; round < 2; ++round) {
        const auto result = (round == 0 ? add : rest)->func({});
        BOOST_REQUIRE(!result.has_value());
        const auto* error = vm_error_of(result.error());
        BOOST_REQUIRE(error != nullptr);
        BOOST_TEST(error->tag_override == "runtime.native-unavailable");
        BOOST_TEST(error->message.find("native package 'eta-broken' could not be loaded for "
                                       + std::string(round == 0 ? "native.test.add" : "native.test.rest"))
                   != std::string::npos);
        BOOST_TEST(error->message.find("intentional sidecar failure") != std::string::npos);
        BOOST_REQUIRE_EQUAL(error->fields.size(), 1u);
        BOOST_TEST(error->fields[0].key == "package");
    }
    BOOST_TEST(manager.loaded_sidecar_count() == 0u);
}

BOOST_AUTO_TEST_CASE(a_library_that_disagrees_with_its_manifest_is_refused) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    /// The library registers native.test.add/2 and native.test.rest/1+.
    install.add_package("eta-mismatch", "eta.test.sidecar", "eta_register_extension_v1",
                        "  \"native.test.add/3\",\n  \"native.test.gone/0\",\n",
                        host_target_triple(), fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    const auto* add = find_registration(host, "native.test.add");
    BOOST_REQUIRE(add != nullptr);

    const auto result = add->func({});
    BOOST_REQUIRE(!result.has_value());
    const auto* error = vm_error_of(result.error());
    BOOST_REQUIRE(error != nullptr);
    BOOST_TEST(error->message.find("does not match [native].primitives") != std::string::npos);
    BOOST_TEST(error->message.find("declared but not registered: native.test.gone") != std::string::npos);
    BOOST_TEST(error->message.find("registered but not declared: native.test.rest") != std::string::npos);
    BOOST_TEST(error->message.find("native.test.add (declared native.test.add/3, registered native.test.add/2)")
               != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_sidecar_with_no_build_for_this_host_says_so_at_the_call) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-elsewhere", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        "riscv64-unknown-elsewhere", fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    const auto* add = find_registration(host, "native.test.add");
    BOOST_REQUIRE(add != nullptr);

    const auto result = add->func({});
    BOOST_REQUIRE(!result.has_value());
    const auto* error = vm_error_of(result.error());
    BOOST_REQUIRE(error != nullptr);
    BOOST_TEST(error->message.find("no build for " + host_target_triple()) != std::string::npos);
    BOOST_TEST(error->message.find("riscv64-unknown-elsewhere") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_wrong_checksum_is_reported_at_the_call) {
    const auto fixture_path = sidecar_fixture_path();

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-tampered", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path,
                        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    const auto* add = find_registration(host, "native.test.add");
    BOOST_REQUIRE(add != nullptr);

    const auto result = add->func({});
    BOOST_REQUIRE(!result.has_value());
    const auto* error = vm_error_of(result.error());
    BOOST_REQUIRE(error != nullptr);
    BOOST_TEST(error->message.find("checksum mismatch") != std::string::npos);
    BOOST_TEST(manager.loaded_sidecar_count() == 0u);
}

BOOST_AUTO_TEST_CASE(two_packages_declaring_one_primitive_stop_startup) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-first", "eta.test.first", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);
    install.add_package("eta-second", "eta.test.second", "eta_register_extension_v1",
                        "  \"native.test.add/2\",\n", host_target_triple(), fixture_path, *fixture_sha);

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_TEST(!manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    BOOST_TEST(host.extension_registrations.empty());
    const auto diagnostics = join_lines(host.diagnostics);
    BOOST_TEST(diagnostics.find("native primitive 'native.test.add' is declared by both 'eta-first' and 'eta-second'")
               != std::string::npos);
}

BOOST_AUTO_TEST_CASE(primitives_named_blocking_are_registered_as_blocking) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-lazy", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha, "\"native.test.add\"");

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE_MESSAGE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""),
                          join_lines(host.diagnostics));

    const auto* add = find_registration(host, "native.test.add");
    const auto* rest = find_registration(host, "native.test.rest");
    BOOST_REQUIRE(add != nullptr);
    BOOST_REQUIRE(rest != nullptr);
    BOOST_TEST(add->blocking);
    BOOST_TEST(!rest->blocking);

    /// Spawned actors' stubs carry the flag too.
    for (const auto& primitive : manager.make_lazy_primitives(nullptr)) {
        BOOST_TEST_CONTEXT("primitive " << primitive.name) {
            BOOST_TEST(primitive.blocking == (primitive.name == "native.test.add"));
        }
    }
}

BOOST_AUTO_TEST_CASE(a_package_primitive_that_is_a_builtin_stops_startup) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-lazy", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);

    /// Packages may not take over builtins: their primitives are extensions only.
    HostRecorder host;
    host.builtin_names.insert("native.test.add");
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_TEST(!manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    BOOST_TEST(host.extension_registrations.empty());
    BOOST_TEST(join_lines(host.diagnostics).find(
                   "native primitive 'native.test.add' declared by 'eta-lazy' is already a builtin")
               != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_folder_that_is_not_an_eta_install_is_not_scanned) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-lazy", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);
    /// Without stdlib/native it is just a folder with a packages/ in it.
    fs::remove_all(install.stdlib / "native");

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    BOOST_TEST(host.extension_registrations.empty());
    BOOST_TEST(manager.lazy_primitive_count() == 0u);
}

BOOST_AUTO_TEST_CASE(an_install_from_before_0_4_is_still_recognised) {
    const auto fixture_path = sidecar_fixture_path();
    const auto fixture_sha = eta::native::compute_sidecar_sha256(fixture_path);
    BOOST_REQUIRE(fixture_sha.has_value());

    TempDir temp;
    InstallFixture install(temp.path);
    install.add_package("eta-lazy", "eta.test.sidecar", "eta_register_extension_v1", kTestPrimitives,
                        host_target_triple(), fixture_path, *fixture_sha);
    /// Older installs kept the stdlib sidecars in packages/stdlib/native.
    fs::remove_all(install.stdlib / "native");
    fs::create_directories(install.root / "packages" / "stdlib" / "native");

    HostRecorder host;
    eta::native::NativeSidecarManager manager(host);
    const std::vector<fs::path> module_dirs{install.stdlib};
    BOOST_REQUIRE(manager.ensure_package_sidecars_loaded(install.project_start, module_dirs, ""));
    BOOST_TEST(manager.lazy_primitive_count() == 2u);
}

BOOST_AUTO_TEST_SUITE_END()

