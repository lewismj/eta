/**
 *
 * Discovers test files (recursively), runs each one, captures output,
 * and aggregates TAP 13 or JUnit XML.
 *
 * Usage:
 *   eta-test [options] [<path> ...]
 *
 * Options:
 *   --path <dirs>          Module search path (colon/semicolon-separated)
 *   --format tap|junit     Output format (default: tap)
 *   --quiet                No per-file progress on stderr
 *   --optimize, -O         Compile with the IR optimisation passes (as etac -O)
 *   --compare-optimize     Run each file without and with the passes; a file
 *                          fails unless both report the same tests and verdicts
 *   --help                 Show this message
 *
 * Any argument beginning with `--` that isn't in this list is a hard error
 * silently swallowed mistyped options (e.g. `--profile`) and produced
 * confusing "path does not exist" / "duplicate module" cascades.
 *
 * Test discovery rules:
 *   - If a path is a regular file, it is always accepted (any extension).
 *   - If a path is a directory, only files matching `*.test.eta` or
 *     `*_smoke.eta` are picked up.  Other `*.eta` files (e.g. stdlib
 *     that passing a stdlib-shaped directory does not try to run module
 *     sources as tests.
 *
 * Each test file must report its results as TAP: (print-tap (run ...)) or
 * (print-checks ...) at top level. eta-test captures that output, re-emits it
 * aggregated, and reports a combined summary. A file that reports no
 * results, or not as many as its plan says, is a failure: its tests did not
 * all run.
 *
 * While it runs, each file is reported on stderr as it starts and as it
 * finishes (passed / failed counts and time), so a long suite is not
 * silent; stdout carries only the aggregated report.
 */

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "eta/session/driver.h"
#include "eta/interpreter/module_path.h"
#include "eta/runtime/port.h"
#include "eta/semantics/optimization_pipeline.h"
#include "eta/semantics/passes/constant_folding.h"
#include "eta/semantics/passes/dead_code_elimination.h"

namespace fs = std::filesystem;

/**
 * TAP result counters
 */

struct TapSummary {
    int total{0};
    int passed{0};
    int failed{0};
};

/**
 * Why a file's TAP output can't be trusted, or an empty string when its plan
 * ("1..N") matches its N results.
 */
static std::string incomplete_results(const std::string& tap_output)
{
    std::istringstream ss(tap_output);
    std::string line;
    std::optional<long> planned;
    long reported = 0;
    while (std::getline(ss, line)) {
        if (line.rfind("1..", 0) == 0) {
            char* end = nullptr;
            const long count = std::strtol(line.c_str() + 3, &end, 10);
            if (end != line.c_str() + 3) planned = planned.value_or(0) + count;
        } else if (line.rfind("ok ", 0) == 0 || line.rfind("not ok ", 0) == 0) {
            ++reported;
        }
    }
    if (reported == 0) return "no test results: is (print-tap (run suite)) missing?";
    if (!planned) return "no TAP plan";
    if (*planned != reported) {
        return "planned " + std::to_string(*planned) + " tests, reported "
            + std::to_string(reported);
    }
    return {};
}

/**
 * The result lines of a file's TAP output, without their numbers: "ok - name"
 * or "not ok - name". Two runs of the same file report the same tests with the
 * same verdicts exactly when these lists are equal.
 */
static std::vector<std::string> tap_verdicts(const std::string& tap_output)
{
    std::vector<std::string> out;
    std::istringstream ss(tap_output);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string verdict;
        std::size_t rest = 0;
        if (line.rfind("not ok ", 0) == 0) { verdict = "not ok"; rest = 7; }
        else if (line.rfind("ok ", 0) == 0) { verdict = "ok"; rest = 3; }
        else continue;
        while (rest < line.size() && std::isdigit(static_cast<unsigned char>(line[rest]))) ++rest;
        out.push_back(verdict + line.substr(rest));
    }
    return out;
}

/**
 * Why two runs of a file disagree, or an empty string when they report the
 * same load result and the same tests with the same verdicts.
 */
static std::string compare_runs(bool plain_ok, const std::string& plain_tap,
                                 bool opt_ok, const std::string& opt_tap)
{
    if (plain_ok != opt_ok) {
        return plain_ok ? "loads without -O but not with it" : "loads with -O but not without it";
    }
    const auto a = tap_verdicts(plain_tap);
    const auto b = tap_verdicts(opt_tap);
    if (a.size() != b.size()) {
        return std::to_string(a.size()) + " results without -O, " + std::to_string(b.size())
            + " with it";
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            return "result " + std::to_string(i + 1) + " differs: \"" + a[i]
                + "\" without -O, \"" + b[i] + "\" with it";
        }
    }
    return {};
}

/**
 * Parse TAP 13 output from a single test file and return a summary.
 * Re-emits individual test lines to `out`, re-numbered from (base+1).
 */
static TapSummary parse_tap(const std::string& tap_output,
                              const std::string& file_label,
                              int base_test_num,
                              std::ostream& out,
                              const std::string& format)
{
    TapSummary sum;
    std::istringstream ss(tap_output);
    std::string line;
    int local_n = 0;

    while (std::getline(ss, line)) {
        if (line.empty()) continue;
        if (line.rfind("TAP version", 0) == 0) continue;
        if (line.rfind("1..", 0) == 0) continue;

        if (line.rfind("ok ", 0) == 0) {
            ++sum.total; ++sum.passed; ++local_n;
            if (format == "tap") {
                auto dash = line.find(" - ");
                std::string desc = (dash != std::string::npos) ? line.substr(dash + 3) : line.substr(3);
                out << "ok " << (base_test_num + local_n) << " - " << desc << "\n";
            }
        } else if (line.rfind("not ok ", 0) == 0) {
            ++sum.total; ++sum.failed; ++local_n;
            if (format == "tap") {
                auto dash = line.find(" - ");
                std::string desc = (dash != std::string::npos) ? line.substr(dash + 3) : line.substr(7);
                out << "not ok " << (base_test_num + local_n) << " - " << desc << "\n";
            }
        } else if (line.rfind("  ", 0) == 0 && format == "tap") {
            out << line << "\n";
        }
    }

    if (const std::string problem = incomplete_results(tap_output); !problem.empty()) {
        ++sum.total; ++sum.failed; ++local_n;
        if (format == "tap") {
            out << "not ok " << (base_test_num + local_n)
                << " - " << file_label << " (" << problem << ")\n";
        }
    }

    return sum;
}

/**
 * File discovery
 */

/**
 * True iff `name` looks like a test file suitable for directory auto-discovery.
 * Accepts `*.test.eta` (canonical TAP tests) and `*_smoke.eta` (end-to-end
 * smoke drivers).  Rejects everything else so stdlib module sources like
 * `core.eta`, `supervisor.eta` are not accidentally run as
 * tests when a user points eta-test at the stdlib root.
 */
static bool is_discoverable_test_filename(const std::string& name) {
    auto ends_with = [&](std::string_view suffix) {
        return name.size() >= suffix.size() &&
               std::equal(suffix.rbegin(), suffix.rend(), name.rbegin());
    };
    return ends_with(".test.eta") || ends_with("_smoke.eta");
}

static void collect_test_files(const fs::path& p, std::vector<fs::path>& out) {
    if (!fs::exists(p)) {
        std::cerr << "eta-test: path does not exist: " << p << "\n";
        return;
    }
    if (fs::is_regular_file(p)) {
        /// Explicit files: accept any `.eta` extension.
        if (p.extension() == ".eta") out.push_back(p);
        return;
    }
    if (fs::is_directory(p)) {
        std::vector<fs::path> entries;
        for (const auto& entry : fs::recursive_directory_iterator(p)) {
            if (!entry.is_regular_file())              continue;
            if (entry.path().extension() != ".eta")    continue;
            if (!is_discoverable_test_filename(entry.path().filename().string()))
                continue;
            entries.push_back(entry.path());
        }
        std::sort(entries.begin(), entries.end());
        for (auto& e : entries) out.push_back(std::move(e));
    }
}

/**
 * JUnit helpers
 */

struct JUnitTestCase {
    std::string name;
    bool passed{true};
    std::string failure_msg;
};

static std::string xml_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;";  break;
            case '<': out += "&lt;";   break;
            case '>': out += "&gt;";   break;
            case '"': out += "&quot;"; break;
            default:  out += c;        break;
        }
    }
    return out;
}

static std::vector<JUnitTestCase> parse_tap_for_junit(const std::string& tap_output,
                                                       const std::string& file_label,
                                                       bool file_failed)
{
    std::vector<JUnitTestCase> cases;
    if (file_failed) {
        cases.push_back({ file_label, false, "File failed to load/execute" });
        return cases;
    }

    std::istringstream ss(tap_output);
    std::string line;
    JUnitTestCase* current = nullptr;

    while (std::getline(ss, line)) {
        if (line.empty() || line.rfind("TAP version", 0) == 0 || line.rfind("1..", 0) == 0)
            continue;
        if (line.rfind("ok ", 0) == 0) {
            auto dash = line.find(" - ");
            std::string desc = (dash != std::string::npos) ? line.substr(dash + 3) : line.substr(3);
            cases.push_back({ desc, true, {} });
            current = &cases.back();
        } else if (line.rfind("not ok ", 0) == 0) {
            auto dash = line.find(" - ");
            std::string desc = (dash != std::string::npos) ? line.substr(dash + 3) : line.substr(7);
            cases.push_back({ desc, false, {} });
            current = &cases.back();
        } else if (line.rfind("  message: ", 0) == 0 && current) {
            current->failure_msg = line.substr(11);
        }
    }

    if (std::string problem = incomplete_results(tap_output); !problem.empty())
        cases.push_back({ file_label, false, std::move(problem) });
    return cases;
}

/**
 * main
 */

static void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog << " [options] [<path> ...]\n\n"
              << "Discover and run test files.  Directory scans pick up\n"
              << "`*.test.eta` and `*_smoke.eta` files only; explicit paths to\n"
              << "regular `.eta` files are always accepted.\n\n"
              << "Options:\n"
              << "  --path <dirs>     Module search path (";
#ifdef _WIN32
    std::cerr << "semicolon";
#else
    std::cerr << "colon";
#endif
    std::cerr << "-separated).  Current working directory is searched first; falls back to ETA_MODULE_PATH.\n"
              << "  --format tap      Output TAP 13 (default).\n"
              << "  --format junit    Output JUnit XML.\n"
              << "  --quiet           No per-file progress on stderr.\n"
              << "  -O, --optimize    Compile with the IR optimisation passes (as etac -O).\n"
              << "  --compare-optimize\n"
              << "                    Run each file without and with the passes; a file fails\n"
              << "                    unless both runs report the same tests and verdicts.\n"
              << "  --help            Show this message.\n\n"
              << "If no paths are given, searches the current directory for tests.\n";
}

int main(int argc, char* argv[]) {
    std::string cli_path;
    std::string format = "tap";
    bool quiet = false;
    bool optimize = false;
    bool compare_optimize = false;
    std::vector<std::string> raw_paths;

    /// Helper: append a dir to cli_path using the platform-native separator.
    auto append_to_cli_path = [&](const std::string& dir) {
#ifdef _WIN32
        constexpr char SEP = ';';
#else
        constexpr char SEP = ':';
#endif
        if (cli_path.empty()) cli_path = dir;
        else                  cli_path += std::string(1, SEP) + dir;
    };

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
        if (arg == "--path") {
            if (i + 1 >= argc) { std::cerr << "error: --path requires a value\n"; return 1; }
            append_to_cli_path(argv[++i]); continue;
        }
        if (arg == "--quiet" || arg == "-q") { quiet = true; continue; }
        if (arg == "--optimize" || arg == "-O") { optimize = true; continue; }
        if (arg == "--compare-optimize") { compare_optimize = true; continue; }
        if (arg == "--format") {
            if (i + 1 >= argc) { std::cerr << "error: --format requires a value\n"; return 1; }
            format = argv[++i];
            if (format != "tap" && format != "junit") {
                std::cerr << "error: --format must be 'tap' or 'junit'\n"; return 1;
            }
            continue;
        }
        /**
         * Anything else that LOOKS like an option (starts with '-') is rejected
         * outright.  Previously unknown options were silently treated as
         * positional paths, producing confusing cascades like
         * "path does not exist: \"--profile\"" followed by duplicate-module
         * errors when the next positional was a whole stdlib directory.
         */
        if (!arg.empty() && arg[0] == '-') {
            std::cerr << "error: invalid argument: " << arg << "\n\n";
            print_usage(argv[0]);
            return 1;
        }
        raw_paths.push_back(arg);
    }

    if (raw_paths.empty()) raw_paths.push_back(".");

    /// Discover test files
    std::vector<fs::path> test_files;
    for (const auto& p : raw_paths) collect_test_files(fs::path(p), test_files);

    if (test_files.empty()) {
        std::cerr << "eta-test: no *.test.eta files found\n";
        return 0;
    }

    auto base_resolver = eta::interpreter::ModulePathResolver::from_args_or_env(cli_path);

    /// Per-file results
    struct FileResult {
        fs::path path;
        std::string tap_output;
        bool file_ok{false};
    };
    std::vector<FileResult> file_results;
    file_results.reserve(test_files.size());

    const auto suite_begin = std::chrono::steady_clock::now();
    const std::size_t file_count = test_files.size();
    std::size_t file_index = 0;
    for (const auto& test_file : test_files) {
        ++file_index;
        const auto file_begin = std::chrono::steady_clock::now();
        if (!quiet) {
            std::fprintf(stderr, "[%3zu/%zu] %s ...\n", file_index, file_count,
                         test_file.filename().string().c_str());
            std::fflush(stderr);
        }
        const std::size_t heap_bytes =
            eta::session::Driver::parse_heap_env_var("ETA_HEAP_SOFT_LIMIT");

        /// Run the file in a fresh driver; returns its TAP output and load result.
        auto run_once = [&](bool with_passes) -> std::pair<std::string, bool> {
            auto resolver = base_resolver;
            eta::session::Driver driver(resolver, heap_bytes);
            if (with_passes) {
                /// The passes etac -O adds; the Driver already specialises primitives.
                auto& pipeline = driver.optimization_pipeline();
                pipeline.add_pass(std::make_unique<eta::semantics::passes::ConstantFolding>());
                pipeline.add_pass(std::make_unique<eta::semantics::passes::DeadCodeElimination>());
            }
            /// Redirect VM output to a StringPort
            auto sp = std::make_shared<eta::runtime::StringPort>(
                eta::runtime::StringPort::Mode::Output);
            driver.set_output_port(sp);

            const bool loaded = driver.run_file(fs::absolute(test_file));
            if (!loaded) {
                std::cerr << "eta-test: error in " << test_file.filename()
                          << (with_passes ? " (with -O)" : "") << ":\n";
                driver.diagnostics().print_all(std::cerr, false, driver.file_resolver());
            }
            return { sp->get_string(), loaded };
        };

        auto [tap, ok] = run_once(optimize && !compare_optimize);
        if (compare_optimize) {
            auto [opt_tap, opt_ok] = run_once(true);
            if (const std::string diff = compare_runs(ok, tap, opt_ok, opt_tap); !diff.empty()) {
                std::cerr << "eta-test: " << test_file.filename() << ": -O changes the results: "
                          << diff << "\n";
                /// Report the file as failed: one result line naming the difference.
                tap = "1..1\nnot ok 1 - optimised run differs: " + diff + "\n";
            }
        }

        file_results.push_back({ test_file, std::move(tap), ok });

        if (!quiet) {
            /// Count the file's own TAP lines: "ok N" and "not ok N".
            int passed = 0, failed = 0;
            std::istringstream lines(file_results.back().tap_output);
            std::string line;
            while (std::getline(lines, line)) {
                if (line.rfind("not ok ", 0) == 0) ++failed;
                else if (line.rfind("ok ", 0) == 0) ++passed;
            }
            using secs = std::chrono::duration<double>;
            const double took = secs(std::chrono::steady_clock::now() - file_begin).count();
            const double total = secs(std::chrono::steady_clock::now() - suite_begin).count();
            const std::string problem = ok ? incomplete_results(file_results.back().tap_output)
                                           : std::string{};
            if (!ok) {
                std::fprintf(stderr, "[%3zu/%zu] %s: LOAD ERROR (%.1f s)\n", file_index, file_count,
                             test_file.filename().string().c_str(), took);
            } else if (!problem.empty()) {
                std::fprintf(stderr, "[%3zu/%zu] %s: FAILED, %s (%.1f s)\n", file_index, file_count,
                             test_file.filename().string().c_str(), problem.c_str(), took);
            } else {
                std::fprintf(stderr, "[%3zu/%zu] %s: %d passed%s%s (%.1f s; %.0f s so far)\n",
                             file_index, file_count, test_file.filename().string().c_str(), passed,
                             failed > 0 ? ", FAILED " : "",
                             failed > 0 ? std::to_string(failed).c_str() : "",
                             took, total);
            }
            std::fflush(stderr);
        }
    }


    if (format == "tap") {
        std::ostringstream body;
        int base = 0;
        int grand_total = 0;

        for (const auto& fr : file_results) {
            std::string label = fr.path.filename().string();
            if (!fr.file_ok) {
                ++grand_total;
                body << "not ok " << (base + 1) << " - " << label << " (load error)\n";
                ++base;
            } else {
                TapSummary s = parse_tap(fr.tap_output, label, base, body, "tap");
                grand_total += s.total;
                base += s.total;
            }
        }

        std::cout << "TAP version 13\n1.." << grand_total << "\n" << body.str();

        /// Exit non-zero on any failure
        for (const auto& fr : file_results) {
            if (!fr.file_ok || !incomplete_results(fr.tap_output).empty()) return 1;
            std::istringstream ss(fr.tap_output);
            std::string line;
            while (std::getline(ss, line)) {
                if (line.rfind("not ok ", 0) == 0) return 1;
            }
        }
        return 0;

    } else {
        /// JUnit XML
        int total_tests = 0, total_failures = 0;
        std::vector<std::pair<std::string, std::vector<JUnitTestCase>>> suites;

        for (const auto& fr : file_results) {
            std::string label = fr.path.stem().string();
            auto cases = parse_tap_for_junit(fr.tap_output, label, !fr.file_ok);
            for (const auto& c : cases) {
                ++total_tests;
                if (!c.passed) ++total_failures;
            }
            suites.push_back({ label, std::move(cases) });
        }

        std::cout << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                  << "<testsuites tests=\"" << total_tests
                  << "\" failures=\"" << total_failures << "\">\n";

        for (const auto& [sname, cases] : suites) {
            int sf = 0;
            for (const auto& c : cases) if (!c.passed) ++sf;
            std::cout << "  <testsuite name=\"" << xml_escape(sname)
                      << "\" tests=\"" << cases.size()
                      << "\" failures=\"" << sf << "\">\n";
            for (const auto& c : cases) {
                if (c.passed) {
                    std::cout << "    <testcase name=\"" << xml_escape(c.name) << "\"/>\n";
                } else {
                    std::cout << "    <testcase name=\"" << xml_escape(c.name) << "\">\n"
                              << "      <failure message=\"" << xml_escape(c.failure_msg) << "\"/>\n"
                              << "    </testcase>\n";
                }
            }
            std::cout << "  </testsuite>\n";
        }
        std::cout << "</testsuites>\n";

        return total_failures > 0 ? 1 : 0;
    }
}


