/**
 * @file vm_difftest.cpp
 * @brief eta_vm_difftest: random Eta programs, run several ways, compared.
 *
 * A grammar-aware generator writes small, terminating programs that use
 * bindings and shadowing, nested closures, set! (local, captured and global),
 * tail and non-tail calls, rest arguments, named-let loops, call/cc, catch
 * and raise, and runtime errors caught or left to stop the program.
 *
 * Each program is run
 *   - from source,
 *   - from source with the IR optimisation passes (as etac -O), and
 *   - compiled to .etac, written to disk and loaded back,
 * and every run must print the same output, succeed or fail together, and
 * report the same error messages (locations are not compared).
 *
 * Programs are made from a seed, so a failure is reproduced with
 *   eta_vm_difftest --seed N --count 1 --keep DIR
 * which also leaves the program in DIR.
 *
 * Usage:
 *   eta_vm_difftest [--seed N] [--count N] [--keep DIR] [--print] [--quiet]
 *
 * The generator draws numbers with its own arithmetic on std::mt19937_64,
 * not std::uniform_int_distribution, so a seed makes the same program with
 * every standard library.
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "eta/interpreter/module_path.h"
#include "eta/runtime/port.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/semantics/optimization_pipeline.h"
#include "eta/semantics/passes/constant_folding.h"
#include "eta/semantics/passes/dead_code_elimination.h"
#include "eta/session/driver.h"

namespace fs = std::filesystem;

namespace {

/// Generator

class ProgramGenerator {
public:
    explicit ProgramGenerator(std::uint64_t seed) : rng_(seed) {}

    std::string program() {
        std::ostringstream out;
        out << "(module fuzz.prog\n  (begin\n";
        out << "    (defun %out (x) (display x) (newline))\n";
        /// %guard runs a thunk; on an error it prints the error's tag and
        /// message (not its location) or the raised payload, and gives -1.
        out << "    (defun %guard (thunk)\n"
            << "      (let ((r (catch (cons '%ok (thunk)))))\n"
            << "        (if (and (pair? r) (eq? (car r) '%ok))\n"
            << "            (cdr r)\n"
            << "            (begin\n"
            << "              (if (and (pair? r) (eq? (car r) 'runtime-error))\n"
            << "                  (%out (list 'error (car (cdr r)) (car (cdr (cdr r)))))\n"
            << "                  (%out (list 'raised r)))\n"
            << "              -1))))\n";
        out << "    (define %cell 0)\n";

        const int globals = 1 + below(3);
        for (int i = 0; i < globals; ++i) {
            const auto name = "g" + std::to_string(i);
            out << "    (define " << name << " " << expr(2) << ")\n";
            globals_.push_back(name);
        }

        const int functions = 1 + below(4);
        for (int i = 0; i < functions; ++i) out << "    " << function(i) << "\n";

        const int prints = 3 + below(5);
        for (int i = 0; i < prints; ++i) {
            out << "    (%out (%guard (lambda () " << expr(4) << ")))\n";
        }
        out << "    (%out %cell)\n";
        /// Sometimes an unguarded risky expression last: an error here stops
        /// the program, and every run must stop with the same message.
        if (chance(30)) out << "    (%out " << risky(2) << ")\n";
        out << "))\n";
        return out.str();
    }

private:
    struct Function {
        std::string name;
        int fixed{0};
        bool rest{false};
    };

    std::mt19937_64 rng_;
    std::vector<std::string> globals_;
    std::vector<std::string> scope_;  // integer-valued locals in scope, innermost last
    std::vector<Function> functions_;
    int fresh_{0};
    int tags_{0};

    int below(int n) { return n <= 0 ? 0 : static_cast<int>(rng_() % static_cast<std::uint64_t>(n)); }
    bool chance(int percent) { return below(100) < percent; }

    std::string fresh(const char* prefix) { return prefix + std::to_string(fresh_++); }

    /// A new local's name: usually fresh, sometimes shadowing one in scope.
    std::string binder() {
        if (!scope_.empty() && chance(25)) return scope_[static_cast<std::size_t>(below(static_cast<int>(scope_.size())))];
        return fresh("v");
    }

    std::string literal() {
        switch (below(10)) {
            case 0: return std::to_string(below(2000000) - 1000000);
            case 1: return std::to_string(below(9)) + "." + std::to_string(below(10));
            case 2: return "123456789012";
            default: return std::to_string(below(41) - 20);
        }
    }

    std::string variable() {
        const auto locals = static_cast<int>(scope_.size());
        const auto all = locals + static_cast<int>(globals_.size()) + 1;
        const int pick = below(all);
        if (pick < locals) return scope_[static_cast<std::size_t>(pick)];
        if (pick < all - 1) return globals_[static_cast<std::size_t>(pick - locals)];
        return "%cell";
    }

    std::string atom() {
        if ((!scope_.empty() || !globals_.empty()) && chance(60)) return variable();
        return literal();
    }

    std::string condition(int depth) {
        static const char* ops[] = {"<", "=", ">", "<=", ">="};
        return std::string("(") + ops[below(5)] + " " + expr(depth) + " " + expr(depth) + ")";
    }

    /// Evaluate body with names pushed onto the scope, then pop them.
    template <class F>
    std::string with_scope(const std::vector<std::string>& names, F body) {
        for (const auto& n : names) scope_.push_back(n);
        auto s = body();
        for (std::size_t i = 0; i < names.size(); ++i) scope_.pop_back();
        return s;
    }

    std::string call(int depth) {
        const auto& f = functions_[static_cast<std::size_t>(below(static_cast<int>(functions_.size())))];
        std::string s = "(" + f.name;
        const int argc = f.fixed + (f.rest ? below(4) : 0);
        for (int i = 0; i < argc; ++i) s += " " + expr(depth);
        return s + ")";
    }

    /// An expression that can raise a runtime error.
    std::string risky(int depth) {
        switch (below(4)) {
            case 0: return "(modulo " + expr(depth) + " " + (chance(50) ? "0" : expr(depth)) + ")";
            case 1: return "(vector-ref (make-vector 3 " + expr(depth) + ") " + expr(depth) + ")";
            case 2: return "(car " + expr(depth) + ")";
            default: return "(+ " + expr(depth) + " 'not-a-number)";
        }
    }

    /// An integer-valued expression (or flonum: arithmetic may overflow to one).
    std::string expr(int depth) {
        if (depth <= 0) return atom();
        const int d = depth - 1;
        switch (below(19)) {
            case 0: case 1: return atom();
            case 2: case 3: {
                static const char* ops[] = {"+", "-", "*"};
                return std::string("(") + ops[below(3)] + " " + expr(d) + " " + expr(d) + ")";
            }
            case 4: return "(if " + condition(d) + " " + expr(d) + " " + expr(d) + ")";
            case 5: {
                /// let: the inits see the outer scope only.
                const int n = 1 + below(3);
                std::vector<std::string> names;
                std::string binds;
                for (int i = 0; i < n; ++i) {
                    auto name = binder();
                    binds += "(" + name + " " + expr(d) + ")";
                    names.push_back(std::move(name));
                }
                return "(let (" + binds + ") " + with_scope(names, [&] { return expr(d); }) + ")";
            }
            case 6: {
                /// let*: each init sees the bindings before it.
                const int n = 1 + below(3);
                std::string binds;
                std::vector<std::string> names;
                for (int i = 0; i < n; ++i) {
                    auto init = with_scope(names, [&] { return expr(d); });
                    auto name = binder();
                    binds += "(" + name + " " + init + ")";
                    names.push_back(std::move(name));
                }
                return "(let* (" + binds + ") " + with_scope(names, [&] { return expr(d); }) + ")";
            }
            case 7: {
                auto v = binder();
                return "((lambda (" + v + ") " + with_scope({v}, [&] { return expr(d); }) + ") "
                    + expr(d) + ")";
            }
            case 8: return functions_.empty() ? atom() : call(d);
            case 9: {
                /// A bounded named-let loop.
                const auto loop = fresh("loop");
                const auto i = fresh("i");
                const auto acc = fresh("acc");
                const auto init = expr(d);
                const auto step = with_scope({i, acc}, [&] { return expr(d); });
                return "(let " + loop + " ((" + i + " 0) (" + acc + " " + init + ")) (if (>= " + i
                    + " " + std::to_string(1 + below(6)) + ") " + acc + " (" + loop + " (+ " + i
                    + " 1) " + step + ")))";
            }
            case 10: {
                /// A closure capturing a local, called twice.
                const auto v = binder();
                const auto h = fresh("h");
                const auto w = fresh("w");
                const auto init = expr(d);
                const auto body = with_scope({v, w}, [&] { return expr(d); });
                const auto a1 = with_scope({v}, [&] { return expr(d); });
                const auto a2 = with_scope({v}, [&] { return expr(d); });
                return "(let ((" + v + " " + init + ")) (let ((" + h + " (lambda (" + w + ") "
                    + body + "))) (+ (" + h + " " + a1 + ") (" + h + " " + a2 + "))))";
            }
            case 11: {
                /// set! on a local nobody captures.
                const auto v = binder();
                const auto init = expr(d);
                const auto update = with_scope({v}, [&] { return expr(d); });
                return "(let ((" + v + " " + init + ")) (begin (set! " + v + " " + update + ") "
                    + v + "))";
            }
            case 12: {
                /// set! on a local a closure captures; read after each call.
                const auto v = binder();
                const auto h = fresh("h");
                const auto init = expr(d);
                const auto tail = with_scope({v}, [&] { return expr(d); });
                return "(let ((" + v + " " + init + ")) (let ((" + h + " (lambda () (set! " + v
                    + " (+ " + v + " 1)) " + v + "))) (" + h + ") (+ (" + h + ") " + tail + ")))";
            }
            case 13: {
                const auto k = fresh("k");
                return "(call/cc (lambda (" + k + ") (+ " + expr(d) + " (if " + condition(d)
                    + " (" + k + " " + expr(d) + ") " + expr(d) + "))))";
            }
            case 14: {
                const auto tag = "t" + std::to_string(tags_++);
                return "(catch '" + tag + " (+ " + expr(d) + " (if " + condition(d) + " (raise '"
                    + tag + " " + expr(d) + ") " + expr(d) + ")))";
            }
            case 15: return "(%guard (lambda () " + risky(d) + "))";
            case 16: return "(begin (set! %cell (+ %cell " + expr(d) + ")) %cell)";
            case 17: return "(length (list " + expr(d) + " " + expr(d) + " " + expr(d) + "))";
            default: {
                /// A raise inside a guard: the payload is printed, -1 returned.
                return "(%guard (lambda () (if " + condition(d) + " (raise 'up " + expr(d) + ") "
                    + expr(d) + ")))";
            }
        }
    }

    std::string function(int index) {
        Function f;
        f.name = "f" + std::to_string(index);
        std::vector<std::string> params;
        std::string header;
        switch (below(4)) {
            case 0: {
                /// Tail-recursive, at most 8 steps: (fN n acc).
                f.fixed = 2;
                const auto n = fresh("n");
                const auto acc = fresh("acc");
                const auto step = with_scope({n, acc}, [&] { return expr(2); });
                functions_.push_back(f);
                return "(defun " + f.name + " (" + n + " " + acc + ") (if (<= " + n + " 0) " + acc
                    + " (" + f.name + " (- (if (> " + n + " 8) 8 " + n + ") 1) " + step + ")))";
            }
            case 1: {
                /// Non-tail recursion, depth bounded by the first argument.
                f.fixed = 2;
                const auto n = fresh("n");
                const auto x = fresh("x");
                const auto base = with_scope({x}, [&] { return expr(2); });
                functions_.push_back(f);
                return "(defun " + f.name + " (" + n + " " + x + ") (if (<= " + n + " 0) " + base
                    + " (+ " + x + " (" + f.name + " (- (if (> " + n + " 8) 8 " + n + ") 1) " + x
                    + "))))";
            }
            case 2: {
                /// Rest arguments.
                f.fixed = 1;
                f.rest = true;
                const auto a = fresh("a");
                const auto rest = fresh("rest");
                const auto body = with_scope({a}, [&] { return expr(3); });
                functions_.push_back(f);
                return "(defun " + f.name + " (" + a + " . " + rest + ") (+ (length " + rest
                    + ") " + body + "))";
            }
            default: {
                /// Ordinary: may call the functions defined before it.
                f.fixed = 1 + below(3);
                for (int i = 0; i < f.fixed; ++i) params.push_back(fresh("p"));
                for (const auto& p : params) header += " " + p;
                const auto body = with_scope(params, [&] { return expr(3); });
                functions_.push_back(f);
                return "(defun " + f.name + " (" + header.substr(1) + ") " + body + ")";
            }
        }
    }
};

/// Running

struct Outcome {
    bool ok{false};
    std::string output;
    std::vector<std::string> errors;  // messages, locations removed
    std::string harness_problem;      // the run itself could not be made
};

/// The message of each diagnostic line, without its "[file:line:col]: " prefix.
std::vector<std::string> error_messages(const eta::session::Driver& driver) {
    std::ostringstream oss;
    driver.diagnostics().print_all(oss, /*use_color=*/false, driver.file_resolver());
    std::vector<std::string> out;
    std::istringstream lines(oss.str());
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("error", 0) != 0 && line.rfind("warning", 0) != 0) continue;
        const auto cut = line.find("]: ");
        out.push_back(cut == std::string::npos ? line : line.substr(cut + 3));
    }
    return out;
}

eta::interpreter::ModulePathResolver resolver_for(const fs::path& dir) {
    return eta::interpreter::ModulePathResolver({dir});
}

Outcome run_source(const fs::path& file, bool optimize) {
    eta::session::Driver driver(resolver_for(file.parent_path()));
    if (optimize) {
        auto& pipeline = driver.optimization_pipeline();
        pipeline.add_pass(std::make_unique<eta::semantics::passes::ConstantFolding>());
        pipeline.add_pass(std::make_unique<eta::semantics::passes::DeadCodeElimination>());
    }
    auto port = std::make_shared<eta::runtime::StringPort>(eta::runtime::StringPort::Mode::Output);
    driver.set_output_port(port);
    Outcome o;
    o.ok = driver.run_file(file);
    o.output = port->get_string();
    o.errors = error_messages(driver);
    return o;
}

/// Compile as etac does, write the .etac beside the source, load and run it.
Outcome run_etac(const fs::path& file) {
    Outcome o;
    const auto etac_path = fs::path(file).replace_extension(".etac");
    {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        const auto source_hash = eta::runtime::vm::BytecodeSerializer::hash_source(text.str());

        eta::session::Driver compiler(resolver_for(file.parent_path()));
        auto compiled = compiler.compile_file(file);
        if (!compiled) {
            /// A program that does not compile must fail the same way from source.
            o.ok = false;
            o.errors = error_messages(compiler);
            return o;
        }
        auto& cr = *compiled;
        eta::semantics::BytecodeFunctionRegistry registry;
        const auto& all = compiler.registry().all();
        for (uint32_t i = cr.base_func_idx; i < cr.end_func_idx; ++i) {
            auto func = eta::runtime::vm::BytecodeFunction(all[i]);
            func.rebase_func_indices(-static_cast<int32_t>(cr.base_func_idx));
            registry.add(std::move(func));
        }
        std::vector<eta::runtime::vm::ModuleEntry> modules;
        for (const auto& cme : cr.modules) {
            eta::runtime::vm::ModuleEntry entry;
            entry.name = cme.name;
            entry.init_func_index = cme.init_func_index;
            entry.total_globals = cme.total_globals;
            entry.main_func_slot = cme.main_func_slot;
            entry.first_func_index = cme.first_func_index;
            entry.func_count = cme.func_count;
            entry.owned_global_slots = cme.owned_global_slots;
            for (const auto& imp : cme.import_bindings) {
                entry.import_bindings.push_back({imp.local_slot, imp.from_module, imp.remote_name});
            }
            for (const auto& ex : cme.export_bindings) {
                entry.export_bindings.push_back({ex.name, ex.slot});
            }
            for (const auto& ext : cme.extension_bindings) {
                entry.extension_bindings.push_back({ext.slot, ext.name, ext.arity, ext.has_rest});
            }
            modules.push_back(std::move(entry));
        }
        std::ofstream out(etac_path, std::ios::binary);
        eta::runtime::vm::BytecodeSerializer serializer(compiler.heap(), compiler.intern_table());
        if (!out || !serializer.serialize(modules, registry, source_hash, /*include_debug=*/true,
                                          out, cr.imports,
                                          static_cast<uint32_t>(compiler.builtin_count()),
                                          std::nullopt, {}, nullptr,
                                          compiler.extension_env_hash())) {
            o.harness_problem = "could not write " + etac_path.string();
            return o;
        }
    }

    eta::session::Driver driver(resolver_for(file.parent_path()));
    auto port = std::make_shared<eta::runtime::StringPort>(eta::runtime::StringPort::Mode::Output);
    driver.set_output_port(port);
    o.ok = driver.run_etac_file(etac_path);
    o.output = port->get_string();
    o.errors = error_messages(driver);
    for (const auto& e : o.errors) {
        if (e.find("stale .etac") != std::string::npos) {
            o.harness_problem = "the .etac was rejected as stale: " + e;
        }
    }
    std::error_code ec;
    fs::remove(etac_path, ec);
    return o;
}

/// Why two outcomes differ, or an empty string.
std::string difference(const Outcome& a, const Outcome& b) {
    if (a.ok != b.ok) return a.ok ? "succeeds / fails" : "fails / succeeds";
    if (a.output != b.output) {
        std::size_t i = 0;
        while (i < a.output.size() && i < b.output.size() && a.output[i] == b.output[i]) ++i;
        const auto line_start = a.output.rfind('\n', i == 0 ? 0 : i - 1);
        const auto from = line_start == std::string::npos ? 0 : line_start + 1;
        auto line_of = [&](const std::string& s) {
            const auto end = s.find('\n', from);
            return s.substr(from, end == std::string::npos ? std::string::npos : end - from);
        };
        return "output differs at \"" + line_of(a.output) + "\" / \"" + line_of(b.output) + "\"";
    }
    if (a.errors != b.errors) {
        auto first = [](const Outcome& o) { return o.errors.empty() ? std::string("(none)") : o.errors.front(); };
        return "errors differ: \"" + first(a) + "\" / \"" + first(b) + "\"";
    }
    return {};
}

void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog << " [options]\n\n"
              << "Generates random Eta programs and runs each from source, from source with\n"
              << "-O, and as a compiled .etac; all three must agree.\n\n"
              << "Options:\n"
              << "  --seed N     First seed (default: from the clock; printed).\n"
              << "  --count N    Programs to try (default 200).\n"
              << "  --keep DIR   Keep every failing program in DIR (default: the temp dir).\n"
              << "  --print      Print each program before running it.\n"
              << "  --quiet      Report failures and the summary only.\n"
              << "  --help       Show this message.\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::uint64_t seed = static_cast<std::uint64_t>(
        std::chrono::system_clock::now().time_since_epoch().count()) % 1000000000ULL;
    long count = 200;
    bool print = false;
    bool quiet = false;
    fs::path keep_dir;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << arg << " requires a value\n";
                std::exit(1);
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
        else if (arg == "--seed") seed = std::strtoull(value().c_str(), nullptr, 10);
        else if (arg == "--count") count = std::max(1L, std::strtol(value().c_str(), nullptr, 10));
        else if (arg == "--keep") keep_dir = value();
        else if (arg == "--print") print = true;
        else if (arg == "--quiet") quiet = true;
        else {
            std::cerr << "error: invalid argument: " << arg << "\n\n";
            print_usage(argv[0]);
            return 1;
        }
    }

    const auto work_dir = fs::temp_directory_path()
        / ("eta_vm_difftest_" + std::to_string(seed));
    fs::create_directories(work_dir);
    if (keep_dir.empty()) keep_dir = work_dir / "failures";

    std::printf("eta_vm_difftest: seeds %llu..%llu\n", static_cast<unsigned long long>(seed),
                static_cast<unsigned long long>(seed + static_cast<std::uint64_t>(count) - 1));

    long failures = 0, errors_seen = 0;
    for (long n = 0; n < count; ++n) {
        const std::uint64_t s = seed + static_cast<std::uint64_t>(n);
        ProgramGenerator gen(s);
        const auto text = gen.program();
        const auto file = work_dir / ("prog_" + std::to_string(s) + ".eta");
        {
            std::ofstream out(file, std::ios::binary);
            out << text;
        }
        if (print) std::printf(";; seed %llu\n%s\n", static_cast<unsigned long long>(s), text.c_str());

        const auto plain = run_source(file, false);
        const auto opt = run_source(file, true);
        const auto etac = run_etac(file);
        if (!plain.ok) ++errors_seen;

        std::string problem;
        if (!etac.harness_problem.empty()) problem = "etac: " + etac.harness_problem;
        else if (auto d = difference(plain, opt); !d.empty()) problem = "source / -O: " + d;
        else if (auto d2 = difference(plain, etac); !d2.empty()) problem = "source / etac: " + d2;

        if (!problem.empty()) {
            ++failures;
            fs::create_directories(keep_dir);
            const auto kept = keep_dir / file.filename();
            std::error_code ec;
            fs::copy_file(file, kept, fs::copy_options::overwrite_existing, ec);
            std::printf("FAIL seed %llu: %s\n     program: %s\n", static_cast<unsigned long long>(s),
                        problem.c_str(), kept.string().c_str());
        } else if (!quiet) {
            std::printf("ok   seed %llu%s\n", static_cast<unsigned long long>(s),
                        plain.ok ? "" : " (stops with an error in every run)");
        }
        std::fflush(stdout);
        std::error_code ec;
        fs::remove(file, ec);
    }

    std::printf("\n%ld programs, %ld differ, %ld stop with an error in every run\n", count,
                failures, errors_seen);
    std::error_code ec;
    if (failures == 0) fs::remove_all(work_dir, ec);
    return failures == 0 ? 0 : 1;
}
