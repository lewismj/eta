/**
 * @file etac_fixture_tests.cpp
 * @brief Old .etac files, committed once, must load and run in every later VM.
 *
 * qa/test/fixtures/etac/v<N>/ holds a program compiled by the etac of the
 * release that introduced format N, with the output it printed then. These
 * files are never recompiled: a VM change that breaks them breaks every .etac
 * already shipped in that format.
 *
 * The loader rejects an .etac made by a different compiler build or with a
 * different number of builtins as stale, and falls back to the source (see
 * EtacLoader::run_etac_file). That policy is not what is tested here, so the
 * test stamps today's compiler id, builtin count and extension hash into a copy
 * of the header first. What it tests is the rest: the format still reads, the
 * opcodes still mean what they meant, and builtins keep their slots (new ones
 * are added at the end).
 */

#include <boost/test/unit_test.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "eta/interpreter/module_path.h"
#include "eta/runtime/port.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/session/driver.h"

namespace fs = std::filesystem;

namespace {

std::vector<char> read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    std::string text = s.str();
    std::erase(text, '\r');
    return text;
}

template <class T>
void put_le(std::vector<char>& bytes, std::size_t offset, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes[offset + i] = static_cast<char>((static_cast<std::uint64_t>(value) >> (8 * i)) & 0xff);
    }
}

std::uint16_t get_u16_le(const std::vector<char>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset])
                                      | (static_cast<unsigned char>(bytes[offset + 1]) << 8));
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path()
            / ("eta_etac_fixture_" + std::to_string(
                   std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

/**
 * Header layout of formats 6 to 9: magic (4), version (2), flags (2),
 * source hash (8), builtin count (4), extension hash (8), compiler id (16).
 */
constexpr std::size_t kVersionOffset = 4;
constexpr std::size_t kBuiltinCountOffset = 16;
constexpr std::size_t kExtensionHashOffset = 20;
constexpr std::size_t kCompilerIdOffset = 28;
constexpr std::size_t kHeaderEnd = 44;

void check_fixture(const std::string& version_dir, std::uint16_t format) {
    const fs::path dir = fs::path(ETA_TEST_FIXTURES_DIR) / "etac" / version_dir;
    auto bytes = read_bytes(dir / "vm_fixture.etac");
    BOOST_REQUIRE_MESSAGE(bytes.size() > kHeaderEnd, "missing fixture " + (dir / "vm_fixture.etac").string());
    BOOST_REQUIRE(std::string(bytes.data(), 4) == "ETAC");
    BOOST_REQUIRE_EQUAL(get_u16_le(bytes, kVersionOffset), format);

    eta::session::Driver driver(eta::interpreter::ModulePathResolver{});
    auto port = std::make_shared<eta::runtime::StringPort>(eta::runtime::StringPort::Mode::Output);
    driver.set_output_port(port);

    put_le(bytes, kBuiltinCountOffset, static_cast<std::uint32_t>(driver.builtin_count()));
    put_le(bytes, kExtensionHashOffset, driver.extension_env_hash());
    const auto compiler_id = eta::runtime::vm::BytecodeSerializer::default_compiler_id();
    for (std::size_t i = 0; i < compiler_id.size(); ++i) {
        bytes[kCompilerIdOffset + i] = static_cast<char>(compiler_id[i]);
    }

    /// Only the .etac is copied: with no sibling source there is no fallback.
    TempDir tmp;
    const auto artifact = tmp.path / "vm_fixture.etac";
    {
        std::ofstream out(artifact, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    const bool ok = driver.run_etac_file(artifact);
    std::ostringstream diagnostics;
    driver.diagnostics().print_all(diagnostics, /*use_color=*/false, driver.file_resolver());
    BOOST_REQUIRE_MESSAGE(ok, "the format " + std::to_string(format) + " fixture failed:\n"
                                  + diagnostics.str());
    BOOST_TEST(diagnostics.str().find("stale") == std::string::npos, diagnostics.str());

    std::string output = port->get_string();
    std::erase(output, '\r');
    BOOST_TEST(output == read_text(dir / "vm_fixture.expected"));

    /// Code from an older compiler passes today's bytecode verifier too.
    for (const auto& func : driver.registry().all()) {
        BOOST_CHECK_MESSAGE(func.verified, func.name << " was not verified");
    }
}

}  // namespace

BOOST_AUTO_TEST_SUITE(etac_fixture_tests)

/// Written by etac 0.4.7.
BOOST_AUTO_TEST_CASE(format_9_fixture_loads_and_runs) {
    check_fixture("v9", 9);
}

BOOST_AUTO_TEST_SUITE_END()
