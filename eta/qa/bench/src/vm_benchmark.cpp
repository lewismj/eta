/**
 * @file vm_benchmark.cpp
 * @brief eta_vm_bench: the VM benchmarks in qa/bench/eta/vmbench, measured.
 *
 * Each benchmark is a module `vmbench.<name>` exporting `(run)`, which does a
 * fixed amount of work and returns a checksum. For each one the runner makes
 * a fresh Driver, loads the module, runs it a few times to warm up, then times
 * --runs calls and reports the median and the noise (1.4826 * MAD, as a
 * percentage of the median). Every call must return the same checksum.
 *
 * Each benchmark is also run inside an actor (spawned, then its result
 * received), and the difference is reported as actor overhead.
 *
 * Instructions executed and objects allocated are counted only in a build
 * configured with -DETA_BENCH_COUNTERS=ON; other builds show "-".
 *
 * Usage:
 *   eta_vm_bench [--runs N] [--warmup N] [--optimize] [--no-actor]
 *                [--filter TEXT] [--csv FILE] [--baseline FILE]
 *                [--bench-dir DIR] [--path DIRS]
 *
 * --csv writes one row per benchmark and mode. --baseline reads such a file
 * (from another build) and reports each benchmark's change: a change counts
 * only when it is larger than twice the two runs' combined noise.
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "eta/interpreter/module_path.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/port.h"
#include "eta/runtime/value_formatter.h"
#include "eta/runtime/vm/vm.h"
#include "eta/semantics/optimization_pipeline.h"
#include "eta/semantics/passes/constant_folding.h"
#include "eta/semantics/passes/dead_code_elimination.h"
#include "eta/session/driver.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    int runs{10};
    int warmup{2};
    bool optimize{false};
    bool actor{true};
    std::string filter;
    std::string csv_path;
    std::string baseline_path;
    fs::path bench_dir{ETA_VM_BENCH_DIR};
    std::string extra_path;
};

/// One benchmark in one mode ("direct" or "actor").
struct Row {
    std::string name;
    std::string mode;
    double median_ms{0};
    double noise_pct{0};
    std::optional<std::uint64_t> instructions;
    std::optional<std::uint64_t> allocations;
    std::size_t collections{0};
    std::size_t heap_bytes{0};
    std::string checksum;
};

std::size_t peak_rss() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return 0;
    return counters.PeakWorkingSetSize;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage)) return 0;
#ifdef __APPLE__
    return static_cast<std::size_t>(usage.ru_maxrss);
#else
    return static_cast<std::size_t>(usage.ru_maxrss) * 1024;
#endif
#endif
}

double median_of(std::vector<double> xs) {
    std::sort(xs.begin(), xs.end());
    const auto n = xs.size();
    if (n == 0) return 0;
    return n % 2 ? xs[n / 2] : (xs[n / 2 - 1] + xs[n / 2]) / 2;
}

/// Noise as a percentage of the median: 1.4826 * median absolute deviation.
double noise_pct_of(const std::vector<double>& xs, double median) {
    if (median <= 0) return 0;
    std::vector<double> dev;
    dev.reserve(xs.size());
    for (double x : xs) dev.push_back(std::abs(x - median));
    return 100.0 * 1.4826 * median_of(dev) / median;
}

void print_usage(const char* prog) {
    std::cerr
        << "Usage: " << prog << " [options]\n\n"
        << "Runs the VM benchmarks (modules vmbench.* in the bench directory).\n\n"
        << "Options:\n"
        << "  --runs N         Timed runs per benchmark and mode (default 10).\n"
        << "  --warmup N       Untimed runs first (default 2).\n"
        << "  -O, --optimize   Compile with the IR optimisation passes (as etac -O).\n"
        << "  --no-actor       Skip the runs inside an actor.\n"
        << "  --filter TEXT    Only benchmarks whose name contains TEXT.\n"
        << "  --csv FILE       Write the results as CSV.\n"
        << "  --baseline FILE  Compare with a CSV written by an earlier run.\n"
        << "  --bench-dir DIR  Directory holding vmbench/ (default: the source tree's).\n"
        << "  --path DIRS      More module directories.\n"
        << "  --help           Show this message.\n";
}

std::vector<std::string> discover(const fs::path& bench_dir, const std::string& filter) {
    std::vector<std::string> names;
    const auto dir = bench_dir / "vmbench";
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".eta") continue;
        auto name = entry.path().stem().string();
        if (!filter.empty() && name.find(filter) == std::string::npos) continue;
        names.push_back(std::move(name));
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string diagnostics_text(const eta::session::Driver& driver) {
    std::ostringstream oss;
    driver.diagnostics().print_all(oss, /*use_color=*/false, driver.file_resolver());
    return oss.str();
}

/**
 * The source of a module that calls the benchmark once and binds the result
 * to %result. Each call gets its own module name.
 */
std::string call_source(const std::string& name, int serial, bool in_actor) {
    std::ostringstream src;
    src << "(module %vmbench-call-" << serial << "\n"
        << "  (import vmbench." << name << (in_actor ? " std.actor" : "") << ")\n"
        << "  (begin\n";
    if (in_actor) {
        src << "    (define %result\n"
            << "      (let ((me (self)))\n"
            << "        (spawn (lambda () (send me (list '%vmbench-done (run)))))\n"
            << "        (car (cdr (receive-match\n"
            << "                    (lambda (m) (and (pair? m) (eq? (car m) '%vmbench-done)))\n"
            << "                    600000)))))))\n";
    } else {
        src << "    (define %result (run))))\n";
    }
    return src.str();
}

std::optional<Row> run_benchmark(const Options& opt,
                                 const eta::interpreter::ModulePathResolver& base_resolver,
                                 const std::string& name, bool in_actor) {
    auto resolver = base_resolver;
    eta::session::Driver driver(resolver);
    if (opt.optimize) {
        auto& pipeline = driver.optimization_pipeline();
        pipeline.add_pass(std::make_unique<eta::semantics::passes::ConstantFolding>());
        pipeline.add_pass(std::make_unique<eta::semantics::passes::DeadCodeElimination>());
    }
    /// Discard anything a benchmark prints.
    driver.set_output_port(std::make_shared<eta::runtime::StringPort>(
        eta::runtime::StringPort::Mode::Output));

    int serial = 0;
    std::string checksum;
    auto call = [&]() -> std::optional<double> {
        const auto src = call_source(name, serial++, in_actor);
        eta::runtime::nanbox::LispVal result{eta::runtime::nanbox::Nil};
        const auto start = Clock::now();
        const bool ok = driver.run_source(src, &result, "%result");
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        if (!ok) {
            std::cerr << "eta_vm_bench: " << name << " failed:\n" << diagnostics_text(driver);
            return std::nullopt;
        }
        auto text = eta::runtime::format_value(result, eta::runtime::FormatMode::Write,
                                               driver.heap(), driver.intern_table());
        if (checksum.empty()) {
            checksum = std::move(text);
        } else if (text != checksum) {
            std::cerr << "eta_vm_bench: " << name << " returned " << text << ", earlier "
                      << checksum << "\n";
            return std::nullopt;
        }
        return ms;
    };

    for (int i = 0; i < opt.warmup; ++i) {
        if (!call()) return std::nullopt;
    }

    auto& vm = driver.vm();
    const auto instructions_before = vm.instructions_executed();
    const auto allocations_before = driver.heap().allocations();
    const auto collections_before = vm.gc_collections();

    std::vector<double> times;
    times.reserve(static_cast<std::size_t>(opt.runs));
    for (int i = 0; i < opt.runs; ++i) {
        auto ms = call();
        if (!ms) return std::nullopt;
        times.push_back(*ms);
    }

    Row row;
    row.name = name;
    row.mode = in_actor ? "actor" : "direct";
    row.median_ms = median_of(times);
    row.noise_pct = noise_pct_of(times, row.median_ms);
    const auto runs = static_cast<std::uint64_t>(std::max(opt.runs, 1));
    if (eta::runtime::vm::VM::bench_counters_enabled() && !in_actor) {
        row.instructions = (vm.instructions_executed() - instructions_before) / runs;
        row.allocations = (driver.heap().allocations() - allocations_before) / runs;
    }
    row.collections = vm.gc_collections() - collections_before;
    row.heap_bytes = driver.heap().total_bytes();
    row.checksum = checksum;
    return row;
}

std::string count_text(const std::optional<std::uint64_t>& n) {
    return n ? std::to_string(*n) : std::string("-");
}

std::string csv_quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += '"';
        out += c;
    }
    return out + "\"";
}

void write_csv(const std::string& path, const std::vector<Row>& rows) {
    std::ofstream out(path, std::ios::binary);
    out << "name,mode,median_ms,noise_pct,instructions,allocations,collections,heap_bytes,checksum\n";
    for (const auto& r : rows) {
        out << r.name << ',' << r.mode << ',' << r.median_ms << ',' << r.noise_pct << ','
            << (r.instructions ? std::to_string(*r.instructions) : "") << ','
            << (r.allocations ? std::to_string(*r.allocations) : "") << ','
            << r.collections << ',' << r.heap_bytes << ',' << csv_quote(r.checksum) << '\n';
    }
}

/// Fields of one CSV row; the checksum (last, quoted) may contain commas.
std::vector<std::string> split_csv_row(const std::string& line) {
    std::vector<std::string> fields;
    std::string cur;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') { cur += '"'; ++i; }
            else if (c == '"') quoted = false;
            else cur += c;
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            fields.push_back(std::move(cur));
            cur.clear();
        } else if (c != '\r') {
            cur += c;
        }
    }
    fields.push_back(std::move(cur));
    return fields;
}

std::map<std::string, Row> read_baseline(const std::string& path) {
    std::map<std::string, Row> rows;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        const auto f = split_csv_row(line);
        if (f.size() < 9) continue;
        Row r;
        r.name = f[0];
        r.mode = f[1];
        r.median_ms = std::strtod(f[2].c_str(), nullptr);
        r.noise_pct = std::strtod(f[3].c_str(), nullptr);
        if (!f[4].empty()) r.instructions = std::strtoull(f[4].c_str(), nullptr, 10);
        if (!f[5].empty()) r.allocations = std::strtoull(f[5].c_str(), nullptr, 10);
        r.collections = std::strtoull(f[6].c_str(), nullptr, 10);
        r.heap_bytes = std::strtoull(f[7].c_str(), nullptr, 10);
        r.checksum = f[8];
        rows[r.name + "/" + r.mode] = r;
    }
    return rows;
}

double geomean(const std::vector<double>& xs) {
    if (xs.empty()) return 0;
    double log_sum = 0;
    for (double x : xs) log_sum += std::log(x);
    return std::exp(log_sum / static_cast<double>(xs.size()));
}

}  // namespace

int main(int argc, char* argv[]) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << arg << " requires " << what << "\n";
                std::exit(1);
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
        else if (arg == "--runs") opt.runs = std::max(1, std::atoi(value("a count").c_str()));
        else if (arg == "--warmup") opt.warmup = std::max(0, std::atoi(value("a count").c_str()));
        else if (arg == "--optimize" || arg == "-O") opt.optimize = true;
        else if (arg == "--no-actor") opt.actor = false;
        else if (arg == "--filter") opt.filter = value("text");
        else if (arg == "--csv") opt.csv_path = value("a file");
        else if (arg == "--baseline") opt.baseline_path = value("a file");
        else if (arg == "--bench-dir") opt.bench_dir = value("a directory");
        else if (arg == "--path") opt.extra_path = value("directories");
        else {
            std::cerr << "error: invalid argument: " << arg << "\n\n";
            print_usage(argv[0]);
            return 1;
        }
    }

#ifdef _WIN32
    constexpr char SEP = ';';
#else
    constexpr char SEP = ':';
#endif
    std::string search = opt.bench_dir.string() + SEP + ETA_STDLIB_DIR;
    if (!opt.extra_path.empty()) search += std::string(1, SEP) + opt.extra_path;
    const auto base_resolver = eta::interpreter::ModulePathResolver::from_args_or_env(search);

    const auto names = discover(opt.bench_dir, opt.filter);
    if (names.empty()) {
        std::cerr << "eta_vm_bench: no benchmarks in " << (opt.bench_dir / "vmbench").string() << "\n";
        return 1;
    }

    std::printf("eta_vm_bench: %zu benchmarks, %d runs each after %d warm-up%s%s; counters %s\n\n",
                names.size(), opt.runs, opt.warmup, opt.optimize ? ", -O" : "",
                opt.actor ? "" : ", no actor runs",
                eta::runtime::vm::VM::bench_counters_enabled() ? "on" : "off (ETA_BENCH_COUNTERS)");
    std::printf("%-20s %10s %7s %14s %12s %5s %10s %10s %8s\n", "benchmark", "median ms", "noise",
                "instructions", "allocations", "GCs", "heap KiB", "actor ms", "overhead");

    std::vector<Row> rows;
    std::vector<double> direct_ms, actor_ms;
    bool failed = false;
    for (const auto& name : names) {
        auto direct = run_benchmark(opt, base_resolver, name, false);
        if (!direct) { failed = true; continue; }
        std::optional<Row> actor;
        if (opt.actor) {
            actor = run_benchmark(opt, base_resolver, name, true);
            if (!actor) failed = true;
            else if (actor->checksum != direct->checksum) {
                std::cerr << "eta_vm_bench: " << name << " returns " << actor->checksum
                          << " in an actor, " << direct->checksum << " outside one\n";
                failed = true;
            }
        }
        std::string actor_col = "-", overhead_col = "-";
        if (actor) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.1f", actor->median_ms);
            actor_col = buf;
            std::snprintf(buf, sizeof buf, "%+.1f%%",
                          100.0 * (actor->median_ms / direct->median_ms - 1.0));
            overhead_col = buf;
            actor_ms.push_back(actor->median_ms);
        }
        std::printf("%-20s %10.1f %6.1f%% %14s %12s %5zu %10zu %10s %8s\n", name.c_str(),
                    direct->median_ms, direct->noise_pct, count_text(direct->instructions).c_str(),
                    count_text(direct->allocations).c_str(), direct->collections,
                    direct->heap_bytes / 1024, actor_col.c_str(), overhead_col.c_str());
        std::fflush(stdout);
        direct_ms.push_back(direct->median_ms);
        rows.push_back(std::move(*direct));
        if (actor) rows.push_back(std::move(*actor));
    }

    std::printf("\ngeometric mean: %.1f ms direct", geomean(direct_ms));
    if (!actor_ms.empty() && actor_ms.size() == direct_ms.size()) {
        std::printf(", %.1f ms in an actor (%+.1f%%)", geomean(actor_ms),
                    100.0 * (geomean(actor_ms) / geomean(direct_ms) - 1.0));
    }
    std::printf("\npeak memory: %.1f MiB\n", static_cast<double>(peak_rss()) / (1024.0 * 1024.0));

    if (!opt.csv_path.empty()) {
        write_csv(opt.csv_path, rows);
        std::printf("wrote %s\n", opt.csv_path.c_str());
    }

    if (!opt.baseline_path.empty()) {
        const auto base = read_baseline(opt.baseline_path);
        if (base.empty()) {
            std::cerr << "eta_vm_bench: no rows in " << opt.baseline_path << "\n";
            return 1;
        }
        std::printf("\nagainst %s:\n", opt.baseline_path.c_str());
        std::printf("%-20s %-7s %10s %10s %8s %-8s %14s\n", "benchmark", "mode", "before ms",
                    "after ms", "change", "verdict", "instructions");
        std::vector<double> ratios;
        for (const auto& r : rows) {
            auto it = base.find(r.name + "/" + r.mode);
            if (it == base.end()) continue;
            const auto& b = it->second;
            if (b.checksum != r.checksum) {
                std::printf("%-20s %-7s checksum changed: %s before, %s now\n", r.name.c_str(),
                            r.mode.c_str(), b.checksum.c_str(), r.checksum.c_str());
                failed = true;
                continue;
            }
            const double ratio = r.median_ms / b.median_ms;
            const double change = 100.0 * (ratio - 1.0);
            const double noise = std::sqrt(r.noise_pct * r.noise_pct + b.noise_pct * b.noise_pct);
            const char* verdict = std::abs(change) <= 2.0 * noise ? "noise"
                                  : change < 0                    ? "faster"
                                                                  : "slower";
            std::string instr = "-";
            if (r.instructions && b.instructions && *b.instructions > 0) {
                char buf[32];
                std::snprintf(buf, sizeof buf, "%+.1f%%",
                              100.0 * (static_cast<double>(*r.instructions)
                                       / static_cast<double>(*b.instructions) - 1.0));
                instr = buf;
            }
            std::printf("%-20s %-7s %10.1f %10.1f %+7.1f%% %-8s %14s\n", r.name.c_str(),
                        r.mode.c_str(), b.median_ms, r.median_ms, change, verdict, instr.c_str());
            if (r.mode == "direct") ratios.push_back(ratio);
        }
        if (!ratios.empty()) {
            std::printf("geometric mean change (direct): %+.1f%%\n",
                        100.0 * (geomean(ratios) - 1.0));
        }
    }

    return failed ? 1 : 0;
}
