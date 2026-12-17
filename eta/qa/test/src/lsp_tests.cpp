/**
 *
 * Tests exercise the LSP server in-process by injecting std::istringstream /
 * std::ostringstream instead of the real stdin/stdout pipe.  This mirrors
 * the approach used by dap_tests.cpp.
 *
 * Covers Plan items:
 *   2.1  textDocument/documentSymbol
 *   2.2  LSP Keyword Completions Update (raise, catch, logic-var, etc.)
 *   2.3  textDocument/references
 *   2.4  textDocument/rename
 */

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "eta/lsp/lsp_server.h"
#include "eta/runtime/builtin_metadata.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/util/json.h"

namespace json = eta::json;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;

    TempDir() {
        const auto stamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("eta_lsp_s7_" + std::to_string(stamp));
        fs::create_directories(path);
        /// The server canonicalizes paths; TEMP may be an 8.3 short path on Windows.
        path = fs::canonical(path);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    fs::path create_file(const std::string& rel, const std::string& content) const {
        const auto full = path / rel;
        fs::create_directories(full.parent_path());
        std::ofstream out(full, std::ios::out | std::ios::binary | std::ios::trunc);
        out << content;
        return full;
    }
};

struct LspCurrentPathGuard {
    fs::path original = fs::current_path();

    ~LspCurrentPathGuard() {
        std::error_code ec;
        fs::current_path(original, ec);
    }
};

struct LspEnvVarGuard {
    std::string name;
    std::optional<std::string> original;

    explicit LspEnvVarGuard(std::string env_name)
        : name(std::move(env_name)) {
        if (const char* value = std::getenv(name.c_str()); value != nullptr) {
            original = value;
        }
    }

    ~LspEnvVarGuard() {
#ifdef _WIN32
        _putenv_s(name.c_str(), original ? original->c_str() : "");
#else
        if (original) setenv(name.c_str(), original->c_str(), 1);
        else unsetenv(name.c_str());
#endif
    }

    void set(const std::string& value) const {
#ifdef _WIN32
        _putenv_s(name.c_str(), value.c_str());
#else
        setenv(name.c_str(), value.c_str(), 1);
#endif
    }
};

/**
 * Helpers
 */

/// Wrap a JSON body in the Content-Length frame used by the LSP wire protocol.
static std::string frame(const std::string& body) {
    return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

/// Build a minimal LSP request JSON string.
static std::string request(int id, const std::string& method,
                            const std::string& params = "{}") {
    return R"({"jsonrpc":"2.0","id":)" + std::to_string(id)
         + R"(,"method":")" + method + '"'
         + R"(,"params":)" + params + '}';
}

/// Build an LSP notification (no id).
static std::string notification(const std::string& method,
                                 const std::string& params = "{}") {
    return R"({"jsonrpc":"2.0","method":")" + method + '"'
         + R"(,"params":)" + params + '}';
}

/// Parse all Content-Length-framed LSP messages out of the raw output bytes.
static std::vector<json::Value> parse_output(const std::string& raw) {
    std::vector<json::Value> msgs;
    std::istringstream ss(raw);
    while (true) {
        std::size_t len = 0;
        std::string line;
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) break;
            const std::string pfx = "Content-Length: ";
            if (line.substr(0, pfx.size()) == pfx)
                len = std::stoull(line.substr(pfx.size()));
        }
        if (ss.eof() || ss.fail() || len == 0) break;
        std::string body(len, '\0');
        ss.read(body.data(), static_cast<std::streamsize>(len));
        if (ss.fail()) break;
        msgs.push_back(json::parse(body));
    }
    return msgs;
}

/**
 * Find the first response message matching a given method (via "id" matching
 * is fragile, so we match on id == expected_id).
 */
static json::Value find_response(const std::vector<json::Value>& msgs, int id) {
    for (const auto& m : msgs) {
        auto mid = m.get_int("id");
        if (mid && *mid == id && m.has("result")) return m;
    }
    return {};
}

static std::vector<json::Value> find_diagnostics_for_uri(
    const std::vector<json::Value>& msgs,
    const std::string& uri) {
    std::vector<json::Value> out;
    for (const auto& m : msgs) {
        auto method = m.get_string("method");
        if (!method || *method != "textDocument/publishDiagnostics") continue;
        const auto& params = m["params"];
        auto msg_uri = params.get_string("uri");
        if (!msg_uri || *msg_uri != uri) continue;
        out.push_back(params["diagnostics"]);
    }
    return out;
}

/**
 * Run the LSP server synchronously with the given framed input and return
 * all parsed output messages.
 */
static std::vector<json::Value> run_server(const std::string& input) {
    std::istringstream in(input);
    std::ostringstream out;
    eta::lsp::LspServer server(in, out);
    server.run();
    return parse_output(out.str());
}

static bool write_compiled_module_etac(const fs::path& out_path,
                                       const std::string& module_name,
                                       const std::vector<std::string>& exports = {}) {
    using eta::runtime::vm::BytecodeFunction;
    using eta::runtime::vm::BytecodeSerializer;
    using eta::runtime::vm::ModuleEntry;
    using eta::runtime::vm::OpCode;

    eta::runtime::memory::heap::Heap heap(8u * 1024u * 1024u);
    eta::runtime::memory::intern::InternTable intern_table;
    BytecodeSerializer serializer(heap, intern_table);

    eta::semantics::BytecodeFunctionRegistry registry;
    BytecodeFunction init_fn;
    init_fn.name = module_name + ".init";
    init_fn.arity = 0;
    init_fn.stack_size = 1;
    init_fn.code.push_back({OpCode::Return, 0});
    init_fn.source_map.push_back({});
    registry.add(std::move(init_fn));

    ModuleEntry module;
    module.name = module_name;
    module.init_func_index = 0;
    module.total_globals = 0;
    module.first_func_index = 0;
    module.func_count = 1;
    module.export_bindings.reserve(exports.size());
    for (const auto& export_name : exports) {
        ModuleEntry::ExportBinding binding;
        binding.name = export_name;
        binding.slot = 0;
        module.export_bindings.push_back(std::move(binding));
    }

    fs::create_directories(out_path.parent_path());
    std::ofstream out(out_path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out) return false;

    return serializer.serialize(
        {module},
        registry,
        /*source_hash=*/0u,
        /*include_debug=*/false,
        out,
        /*imports=*/{},
        /*num_builtins=*/0u);
}

/**
 * Standard initialization + open document preamble, then appends custom
 * requests and shutdown/exit.
 */
static std::string build_input(const std::string& uri,
                                const std::string& source,
                                const std::vector<std::string>& extra_frames) {
    /// Escape source for JSON string embedding
    std::string escaped;
    for (char c : source) {
        if (c == '"') escaped += "\\\"";
        else if (c == '\\') escaped += "\\\\";
        else if (c == '\n') escaped += "\\n";
        else if (c == '\r') escaped += "\\r";
        else if (c == '\t') escaped += "\\t";
        else escaped += c;
    }

    std::string result;
    result += frame(request(1, "initialize", "{}"));
    result += frame(notification("initialized"));
    result += frame(notification("textDocument/didOpen",
        R"({"textDocument":{"uri":")" + uri
        + R"(","languageId":"eta","version":1,"text":")" + escaped + R"("}})"));

    for (const auto& f : extra_frames) {
        result += f;
    }

    result += frame(request(99, "shutdown"));
    result += frame(notification("exit"));
    return result;
}

/**
 * Test suite
 */

BOOST_AUTO_TEST_SUITE(lsp_protocol)

/**
 * 2.1a  initialize advertises documentSymbolProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_document_symbol) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["documentSymbolProvider"].as_bool() == true);
}

/**
 * 2.1b  initialize advertises referencesProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_references) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["referencesProvider"].as_bool() == true);
}

/**
 * 2.1c  initialize advertises renameProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_rename) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["renameProvider"].as_bool() == true);
}

/**
 * 2.1d  documentSymbol returns symbols for define, defun, module
 */
BOOST_AUTO_TEST_CASE(document_symbol_returns_symbols) {
    const std::string uri = "file:///test/symbols.eta";
    const std::string src =
        "(module m1\n"
        "  (defun foo (x) x)\n"
        "  (define bar 42))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& symbols = resp["result"].as_array();
    BOOST_REQUIRE_GE(symbols.size(), 3u);  ///< m1, foo, bar

    /// Collect symbol names
    std::vector<std::string> names;
    for (const auto& s : symbols) {
        auto n = s.get_string("name");
        if (n) names.push_back(*n);
    }

    BOOST_CHECK(std::find(names.begin(), names.end(), "m1") != names.end());
    BOOST_CHECK(std::find(names.begin(), names.end(), "foo") != names.end());
    BOOST_CHECK(std::find(names.begin(), names.end(), "bar") != names.end());

    /// Verify kinds
    for (const auto& s : symbols) {
        auto n = s.get_string("name");
        auto k = s.get_int("kind");
        if (n && k) {
            if (*n == "m1")  BOOST_TEST(*k == 2);   ///< Module
            if (*n == "foo") BOOST_TEST(*k == 12);   ///< Function
            if (*n == "bar") BOOST_TEST(*k == 13);   ///< Variable
        }
    }
}

/**
 * 2.1e  documentSymbol returns record types with Class kind
 */
BOOST_AUTO_TEST_CASE(document_symbol_record_type) {
    const std::string uri = "file:///test/record.eta";
    const std::string src =
        "(module m1\n"
        "  (define-record-type point (make-point x y) point? (x point-x) (y point-y)))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& symbols = resp["result"].as_array();
    bool found_record = false;
    for (const auto& s : symbols) {
        auto n = s.get_string("name");
        auto k = s.get_int("kind");
        if (n && *n == "point" && k && *k == 5) {
            found_record = true;
            break;
        }
    }
    BOOST_TEST(found_record);
}

/**
 * 2.2a  completion includes raise keyword
 */
BOOST_AUTO_TEST_CASE(completion_includes_raise) {
    const std::string uri = "file:///test/comp.eta";
    const std::string src = "(module m1 (define x 1))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/completion",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":1}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& items = resp["result"]["items"].as_array();
    bool found_raise = false;
    bool found_catch = false;
    bool found_logic_var = false;
    bool found_unify = false;
    bool found_copy_term = false;
    for (const auto& item : items) {
        auto label = item.get_string("label");
        if (!label) continue;
        if (*label == "raise") found_raise = true;
        if (*label == "catch") found_catch = true;
        if (*label == "logic-var") found_logic_var = true;
        if (*label == "unify") found_unify = true;
        if (*label == "copy-term") found_copy_term = true;
    }
    BOOST_TEST(found_raise);
    BOOST_TEST(found_catch);
    BOOST_TEST(found_logic_var);
    BOOST_TEST(found_unify);
    BOOST_TEST(found_copy_term);
}

BOOST_AUTO_TEST_CASE(diagnostics_report_semantic_arity_error_for_if) {
    const std::string uri = "file:///test/diag_if_arity.eta";
    const std::string src =
        "(module m1\n"
        "  (define x (if 1 2 3 4)))\n";

    auto input = build_input(uri, src, {});
    auto msgs = run_server(input);

    const auto batches = find_diagnostics_for_uri(msgs, uri);
    BOOST_REQUIRE(!batches.empty());

    bool found_arity_diag = false;
    std::string diagnostic_messages;
    for (const auto& batch : batches) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            const auto message = diag.get_string("message").value_or("");
            if (!message.empty()) {
                if (!diagnostic_messages.empty()) diagnostic_messages += " | ";
                diagnostic_messages += message;
            }
            if (message.find("if: invalid syntax") != std::string::npos
                || message.find("if requires 3 args") != std::string::npos) {
                found_arity_diag = true;
                break;
            }
        }
        if (found_arity_diag) break;
    }

    BOOST_TEST_CONTEXT("diagnostics: " << diagnostic_messages) {
        BOOST_TEST(found_arity_diag);
    }
}

BOOST_AUTO_TEST_CASE(hover_known_special_form_returns_markdown) {
    const std::string uri = "file:///test/hover_special.eta";
    const std::string src = "(if #t 1 0)\n";

    auto input = build_input(uri, src, {
        frame(request(11, "textDocument/hover",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":1}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 11);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_REQUIRE(!resp["result"].is_null());

    auto markdown = resp["result"]["contents"].get_string("value").value_or("");
    BOOST_TEST(markdown.find("**if**") != std::string::npos);
    BOOST_TEST(markdown.find("(if test consequent alternate)") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(hover_known_builtin_returns_markdown) {
    const std::string uri = "file:///test/hover_builtin.eta";
    const std::string src = "(map f xs)\n";

    auto input = build_input(uri, src, {
        frame(request(12, "textDocument/hover",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":1}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 12);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_REQUIRE(!resp["result"].is_null());

    auto markdown = resp["result"]["contents"].get_string("value").value_or("");
    BOOST_TEST(markdown.find("**map**") != std::string::npos);
    BOOST_TEST(markdown.find("(map proc list ...)") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(hover_known_stdlib_binding_returns_markdown) {
    const std::string uri = "file:///test/hover_stdlib.eta";
    const std::string src = "(assert-equal 1 1)\n";

    auto input = build_input(uri, src, {
        frame(request(18, "textDocument/hover",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":2}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 18);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_REQUIRE(!resp["result"].is_null());

    auto markdown = resp["result"]["contents"].get_string("value").value_or("");
    BOOST_TEST(markdown.find("**assert-equal**") != std::string::npos);
    BOOST_TEST(markdown.find("(assert-equal expected actual . rest)") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(hover_unknown_symbol_returns_null) {
    const std::string uri = "file:///test/hover_unknown.eta";
    const std::string src = "(not-a-real-symbol 1)\n";

    auto input = build_input(uri, src, {
        frame(request(13, "textDocument/hover",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":1}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 13);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"].is_null());
}

BOOST_AUTO_TEST_CASE(completion_uses_builtin_metadata) {
    const std::string uri = "file:///test/comp_meta.eta";
    const std::string src = "(module m1 (begin 1))\n";

    auto input = build_input(uri, src, {
        frame(request(14, "textDocument/completion",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":1}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 14);
    BOOST_REQUIRE(!resp.is_null());

    auto expected_map = eta::runtime::lookup_builtin_metadata("map");
    BOOST_REQUIRE(expected_map.has_value());

    const auto& items = resp["result"]["items"].as_array();
    bool found = false;
    for (const auto& item : items) {
        const auto label = item.get_string("label").value_or("");
        if (label != "map") continue;

        const auto detail = item.get_string("detail").value_or("");
        BOOST_TEST(detail.find(expected_map->category) != std::string::npos);

        const auto docs = item["documentation"];
        BOOST_TEST(docs.get_string("kind").value_or("") == "markdown");
        BOOST_TEST(docs.get_string("value").value_or("").find("**map**") != std::string::npos);
        found = true;
        break;
    }
    BOOST_TEST(found);
}

BOOST_AUTO_TEST_CASE(signature_help_known_special_form_uses_metadata) {
    const std::string uri = "file:///test/sig_special.eta";
    const std::string src = "(if #t 1 0)\n";

    auto input = build_input(uri, src, {
        frame(request(15, "textDocument/signatureHelp",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":5}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 15);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_REQUIRE(!resp["result"].is_null());

    const auto& signatures = resp["result"]["signatures"].as_array();
    BOOST_REQUIRE(!signatures.empty());
    auto label = signatures.front().get_string("label").value_or("");
    BOOST_TEST(label == "(if test consequent alternate)");
}

BOOST_AUTO_TEST_CASE(signature_help_known_builtin_uses_metadata) {
    const std::string uri = "file:///test/sig_builtin.eta";
    const std::string src = "(map f xs)\n";

    auto input = build_input(uri, src, {
        frame(request(16, "textDocument/signatureHelp",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":6}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 16);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_REQUIRE(!resp["result"].is_null());

    const auto& signatures = resp["result"]["signatures"].as_array();
    BOOST_REQUIRE(!signatures.empty());
    auto label = signatures.front().get_string("label").value_or("");
    BOOST_TEST(label == "(map proc list ...)");
}

BOOST_AUTO_TEST_CASE(signature_help_known_stdlib_binding_uses_metadata) {
    const std::string uri = "file:///test/sig_stdlib.eta";
    const std::string src = "(assert-equal 1 1)\n";

    auto input = build_input(uri, src, {
        frame(request(19, "textDocument/signatureHelp",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":15}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 19);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_REQUIRE(!resp["result"].is_null());

    const auto& signatures = resp["result"]["signatures"].as_array();
    BOOST_REQUIRE(!signatures.empty());
    auto label = signatures.front().get_string("label").value_or("");
    BOOST_TEST(label == "(assert-equal expected actual . rest)");
}

BOOST_AUTO_TEST_CASE(signature_help_unknown_symbol_returns_null) {
    const std::string uri = "file:///test/sig_unknown.eta";
    const std::string src = "(not-a-real-fn 1)\n";

    auto input = build_input(uri, src, {
        frame(request(17, "textDocument/signatureHelp",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":14}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 17);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"].is_null());
}

/**
 * 2.3a  references finds all usages of a symbol
 */
BOOST_AUTO_TEST_CASE(references_finds_all_usages) {
    const std::string uri = "file:///test/refs.eta";
    const std::string src =
        "(module m1\n"
        "  (define x 1)\n"
        "  (define y x)\n"
        "  (define z (+ x y)))\n";

    /// Position on 'x' at line 1, character 10 (inside "(define x 1)")
    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/references",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":1,"character":10},"context":{"includeDeclaration":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& refs = resp["result"].as_array();

    /**
     * x appears in: (define x 1), (define y x), (+ x y) = 3 occurrences in
     * this document. References are matched by name, so module-path files
     * that also define an x (which depends on the directory the test runs
     * from) may add more; only this document's are checked.
     */
    std::size_t in_document = 0;
    for (const auto& r : refs) {
        auto ref_uri = r.get_string("uri");
        BOOST_REQUIRE(ref_uri.has_value());
        if (*ref_uri == uri) ++in_document;
    }
    BOOST_TEST(in_document == 3u);
}

/**
 * 2.3b  references on unknown position returns empty
 */
BOOST_AUTO_TEST_CASE(references_on_whitespace_returns_empty) {
    const std::string uri = "file:///test/refs2.eta";
    const std::string src = "(module m1 (define x 1))\n";

    /// Position on whitespace (past end of content on line 1)
    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/references",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":1,"character":0},"context":{"includeDeclaration":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& refs = resp["result"].as_array();
    BOOST_TEST(refs.empty());
}

/**
 * 2.4a  rename produces correct workspace edit
 */
BOOST_AUTO_TEST_CASE(rename_produces_workspace_edit) {
    const std::string uri = "file:///test/rename.eta";
    const std::string src =
        "(module m1\n"
        "  (define x 1)\n"
        "  (define y x))\n";

    /// Rename 'x' to 'new-x' at line 1, character 10
    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/rename",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":1,"character":10},"newName":"new-x"})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    /// Result should be a WorkspaceEdit with changes
    const auto& changes = resp["result"]["changes"];
    BOOST_TEST(!changes.is_null());

    /// The changes should include the file URI
    const auto& file_edits = changes[uri];
    BOOST_TEST(file_edits.is_array());

    const auto& edits = file_edits.as_array();
    /// x appears at: (define x 1) and (define y x)
    BOOST_TEST(edits.size() >= 2u);

    /// All edits should have newText = "new-x"
    for (const auto& edit : edits) {
        auto new_text = edit.get_string("newText");
        BOOST_REQUIRE(new_text.has_value());
        BOOST_TEST(*new_text == "new-x");
    }
}

/**
 * 2.4b  rename with empty newName returns null
 */
BOOST_AUTO_TEST_CASE(rename_empty_name_returns_null) {
    const std::string uri = "file:///test/rename2.eta";
    const std::string src = "(module m1 (define x 1))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/rename",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":0,"character":19},"newName":""})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"].is_null());
}

/**
 * Unit test: collect_symbols detects all definition forms
 */
BOOST_AUTO_TEST_CASE(collect_symbols_all_forms) {
    /// Test collect_symbols directly (it's a static method)
    const std::string src =
        "(module my-mod\n"
        "  (defun my-func (a b) (+ a b))\n"
        "  (define my-var 42)\n"
        "  (define-syntax my-macro (syntax-rules () ((my-macro x) x)))\n"
        "  (define-record-type my-rec (make-my-rec f) my-rec? (f my-rec-f)))\n";

    auto symbols = eta::lsp::LspServer::collect_symbols(src, true);

    std::vector<std::string> names;
    std::vector<std::string> kinds;
    for (const auto& s : symbols) {
        names.push_back(s.name);
        kinds.push_back(s.kind);
    }

    /// Should contain: my-mod, my-func, my-var, my-macro, my-rec
    BOOST_CHECK(std::find(names.begin(), names.end(), "my-mod") != names.end());
    BOOST_CHECK(std::find(names.begin(), names.end(), "my-func") != names.end());
    BOOST_CHECK(std::find(names.begin(), names.end(), "my-var") != names.end());
    BOOST_CHECK(std::find(names.begin(), names.end(), "my-macro") != names.end());
    BOOST_CHECK(std::find(names.begin(), names.end(), "my-rec") != names.end());
}

/**
 * Unit test: find_all_occurrences with word boundaries
 */
BOOST_AUTO_TEST_CASE(find_all_occurrences_word_boundaries) {
    const std::string src =
        "(define x 1)\n"
        "(define xx 2)\n"
        "(+ x xx)\n";

    auto occ = eta::lsp::LspServer::find_all_occurrences(src, "x");

    /**
     * "x" should match the standalone x only, not the x inside "xx"
     * "xx" should NOT match
     */
    BOOST_REQUIRE_EQUAL(occ.size(), 2u);

    BOOST_TEST(occ[0].start.line == 0);
    BOOST_TEST(occ[0].start.character == 8);
    BOOST_TEST(occ[1].start.line == 2);
    BOOST_TEST(occ[1].start.character == 3);
}

/**
 * 3.1  initialize advertises foldingRangeProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_folding_range) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["foldingRangeProvider"].as_bool() == true);
}

/**
 * 3.2  initialize advertises selectionRangeProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_selection_range) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["selectionRangeProvider"].as_bool() == true);
}

/**
 * 3.3  initialize advertises workspaceSymbolProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_workspace_symbol) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["workspaceSymbolProvider"].as_bool() == true);
}

/**
 * 3.4  foldingRange returns ranges for multi-line S-expressions
 */
BOOST_AUTO_TEST_CASE(folding_range_multi_line_sexp) {
    const std::string uri = "file:///test/fold.eta";
    const std::string src =
        "(module m1\n"
        "  (defun foo (x)\n"
        "    (+ x 1))\n"
        "  (define bar 42))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/foldingRange",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& ranges = resp["result"].as_array();
    /// At minimum, the outer (module ...) form spans lines 0..3
    BOOST_TEST(!ranges.empty());

    /// Find the outermost fold (starts at line 0)
    bool found_outer = false;
    for (const auto& r : ranges) {
        auto sl = r.get_int("startLine");
        auto el = r.get_int("endLine");
        if (sl && el && *sl == 0 && *el == 3) {
            found_outer = true;
            break;
        }
    }
    BOOST_TEST(found_outer);
}

/**
 * 3.5  foldingRange folds consecutive comment lines
 */
BOOST_AUTO_TEST_CASE(folding_range_comment_block) {
    const std::string uri = "file:///test/fold_comment.eta";
    const std::string src =
        "; This is a\n"
        "; multi-line comment\n"
        "; block\n"
        "(define x 1)\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/foldingRange",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& ranges = resp["result"].as_array();
    bool found_comment_fold = false;
    for (const auto& r : ranges) {
        auto kind = r.get_string("kind");
        if (kind && *kind == "comment") {
            auto sl = r.get_int("startLine");
            auto el = r.get_int("endLine");
            if (sl && el && *sl == 0 && *el == 2) {
                found_comment_fold = true;
                break;
            }
        }
    }
    BOOST_TEST(found_comment_fold);
}

/**
 * 3.6  workspace/symbol returns symbols from open documents
 */
BOOST_AUTO_TEST_CASE(workspace_symbol_finds_open_doc_symbols) {
    const std::string uri = "file:///test/ws.eta";
    const std::string src =
        "(module ws-test\n"
        "  (defun my-func (x) x)\n"
        "  (define my-var 42))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "workspace/symbol",
            R"({"query":"my-"})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& symbols = resp["result"].as_array();

    /**
     * Both of this document's symbols are found, located in this document.
     * Module-path files (which depend on the directory the test runs from)
     * may contribute other matches for the query; those are not checked.
     */
    bool my_func = false;
    bool my_var = false;
    for (const auto& s : symbols) {
        auto n = s.get_string("name");
        auto loc_uri = s["location"].get_string("uri");
        if (!n || !loc_uri || *loc_uri != uri) continue;
        if (*n == "my-func") my_func = true;
        if (*n == "my-var") my_var = true;
    }
    BOOST_CHECK(my_func);
    BOOST_CHECK(my_var);
}

/**
 * 3.7  workspace/symbol with empty query returns symbols
 */
BOOST_AUTO_TEST_CASE(workspace_symbol_empty_query) {
    const std::string uri = "file:///test/ws2.eta";
    const std::string src = "(module m1 (define x 1))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "workspace/symbol", R"({"query":""})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    /// With empty query, should return at least the document-local symbols
    const auto& symbols = resp["result"].as_array();
    BOOST_TEST(!symbols.empty());
}

BOOST_AUTO_TEST_CASE(module_path_symbols_exclude_ignored_cwd_directories) {
    TempDir tmp;
    const auto source = tmp.create_file(
        "src/visible.eta", "(module visible (define scanregression-visible 1))\n");
    const std::vector<std::string> ignored_dirs = {
        ".git", ".eta", ".cache", "build", "build-release", "out",
        "node_modules", "target", "_deps", "dist",
        "cmake-build-debug", "cmake-build-release",
    };
    for (const auto& dir : ignored_dirs) {
        tmp.create_file(
            dir + "/nested/hidden.eta",
            "(module hidden (define scanregression-hidden 2))\n");
    }
    LspCurrentPathGuard cwd_guard;
    fs::current_path(tmp.path);

    auto msgs = run_server(
        frame(request(1, "initialize", R"({"capabilities":{}})")) +
        frame(request(10, "workspace/symbol", R"({"query":"scanregression-"})")) +
        frame(request(2, "shutdown")) +
        frame(notification("exit")));
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());
    const auto& symbols = resp["result"].as_array();
    BOOST_REQUIRE_EQUAL(symbols.size(), 1u);
    BOOST_TEST(symbols[0].get_string("name").value_or("") == "scanregression-visible");
    BOOST_TEST(symbols[0]["location"].get_string("uri").value_or("") ==
               eta::lsp::LspServer::path_to_uri(source.string()));
}

#ifndef _WIN32
BOOST_AUTO_TEST_CASE(module_path_symbols_survive_unreadable_symlink_status) {
    TempDir tmp;
    tmp.create_file("visible.eta", "(module visible (define scanregression-visible 1))\n");
    const auto link = tmp.path / "loop.eta";
    fs::create_symlink(link.filename(), link);
    std::error_code ec;
    fs::is_regular_file(link, ec);
    BOOST_REQUIRE(ec);
    LspCurrentPathGuard cwd_guard;
    fs::current_path(tmp.path);

    auto msgs = run_server(
        frame(request(1, "initialize", R"({"capabilities":{}})")) +
        frame(request(10, "workspace/symbol", R"({"query":"scanregression-"})")) +
        frame(request(2, "shutdown")) +
        frame(notification("exit")));
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());
    const auto& symbols = resp["result"].as_array();
    BOOST_REQUIRE_EQUAL(symbols.size(), 1u);
    BOOST_TEST(symbols[0].get_string("name").value_or("") == "scanregression-visible");
    BOOST_REQUIRE(!find_response(msgs, 2).is_null());
}
#endif

/**
 * 3.8  selectionRange returns nested S-expression ranges
 */
BOOST_AUTO_TEST_CASE(selection_range_nested_sexp) {
    const std::string uri = "file:///test/sel.eta";
    const std::string src =
        "(module m1\n"
        "  (define x (+ 1 2)))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/selectionRange",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"positions":[{"line":1,"character":15}]})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& sel_ranges = resp["result"].as_array();
    BOOST_REQUIRE_EQUAL(sel_ranges.size(), 1u);

    /// The innermost range should exist
    const auto& inner = sel_ranges[0];
    BOOST_TEST(inner.has("range"));

    /// There should be a parent (the define form) and a grandparent (the module form)
    BOOST_TEST(inner.has("parent"));
}

/**
 * 3.9  selectionRange on whitespace returns a range without parent
 */
BOOST_AUTO_TEST_CASE(selection_range_on_whitespace) {
    const std::string uri = "file:///test/sel2.eta";
    const std::string src = "(define x 1)\n\n";

    /// Position on the blank line
    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/selectionRange",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"positions":[{"line":1,"character":0}]})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& sel_ranges = resp["result"].as_array();
    BOOST_REQUIRE_EQUAL(sel_ranges.size(), 1u);
    /// Should have a range but no enclosing S-expression parent
    BOOST_TEST(sel_ranges[0].has("range"));
}

/**
 * Unit test: path_to_uri produces valid file:// URIs
 */
BOOST_AUTO_TEST_CASE(path_to_uri_basic) {
    /// Unix-style path
    auto uri = eta::lsp::LspServer::path_to_uri("/tmp/test.eta");
    BOOST_TEST(uri.find("file:///") == 0u);
    BOOST_TEST(uri.find("test.eta") != std::string::npos);
}

/**
 * 4.1  initialize advertises semanticTokensProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_semantic_tokens) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    const auto& stp = resp["result"]["capabilities"]["semanticTokensProvider"];
    BOOST_TEST(!stp.is_null());
    /// Check legend has tokenTypes
    const auto& legend = stp["legend"];
    BOOST_TEST(!legend.is_null());
    const auto& token_types = legend["tokenTypes"];
    BOOST_TEST(token_types.is_array());
    BOOST_TEST(!token_types.as_array().empty());
}

/**
 * 4.2  initialize advertises documentFormattingProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_formatting) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["documentFormattingProvider"].as_bool() == true);
}

/**
 * 4.3  semanticTokens/full returns data array
 */
BOOST_AUTO_TEST_CASE(semantic_tokens_returns_data) {
    const std::string uri = "file:///test/semtok.eta";
    const std::string src =
        "(module m1\n"
        "  (defun foo (x) x)\n"
        "  (define bar 42))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/semanticTokens/full",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& data = resp["result"]["data"];
    BOOST_TEST(data.is_array());
    /// Data should contain token entries (each 5 ints)
    BOOST_TEST(data.as_array().size() >= 5u);
    /// Data length must be a multiple of 5
    BOOST_TEST(data.as_array().size() % 5 == 0u);
}

/**
 * 4.4  semanticTokens classifies keywords correctly
 */
BOOST_AUTO_TEST_CASE(semantic_tokens_classifies_keywords) {
    const std::string uri = "file:///test/semtok2.eta";
    const std::string src = "(define x 42)\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/semanticTokens/full",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& data = resp["result"]["data"].as_array();
    BOOST_REQUIRE(data.size() >= 5u);
    /**
     * First token should be "define" which is keyword (type 0)
     * Token format: deltaLine, deltaCol, length, tokenType, tokenModifiers
     */
    auto first_type = data[3].as_int();
    BOOST_TEST(first_type == 0);  ///< 0 = keyword
}

/**
 * 4.5  semanticTokens on empty document returns empty data
 */
BOOST_AUTO_TEST_CASE(semantic_tokens_empty_doc) {
    const std::string uri = "file:///test/semtok_empty.eta";
    const std::string src = "";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/semanticTokens/full",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& data = resp["result"]["data"];
    BOOST_TEST(data.is_array());
    BOOST_TEST(data.as_array().empty());
}

/**
 * 4.6  formatting routes through the shared formatter library (eta_format_lib)
 */
BOOST_AUTO_TEST_CASE(formatting_indents_nested) {
    const std::string uri = "file:///test/fmt.eta";
    /// Badly spaced source that fits on one line once canonicalised.
    const std::string src =
        "(module m1\n"
        "(defun foo (x)\n"
        "(+ x 1))\n"
        "(define bar 42))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/formatting",
            R"({"textDocument":{"uri":")" + uri + R"("},"options":{"tabSize":2,"insertSpaces":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_REQUIRE(!edits.empty());

    auto new_text = edits[0].get_string("newText");
    BOOST_REQUIRE(new_text.has_value());

    /// The real formatter collapses the whole module onto one canonical line.
    BOOST_TEST(*new_text == "(module m1 (defun foo (x) (+ x 1)) (define bar 42))\n");
}

/**
 * 4.7  formatting preserves empty document
 */
BOOST_AUTO_TEST_CASE(formatting_empty_doc) {
    const std::string uri = "file:///test/fmt_empty.eta";
    const std::string src = "";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/formatting",
            R"({"textDocument":{"uri":")" + uri + R"("},"options":{"tabSize":2,"insertSpaces":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_TEST(edits.empty());
}

/**
 * 4.8  formatting maps the editor tabSize to the canonical indent
 */
BOOST_AUTO_TEST_CASE(formatting_custom_tab_size) {
    const std::string uri = "file:///test/fmt4.eta";
    /// A list long enough to break across lines so indentation is observable.
    std::string src = "(define xs (list";
    for (int i = 0; i < 30; ++i) src += " " + std::to_string(1000 + i);
    src += "))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/formatting",
            R"({"textDocument":{"uri":")" + uri + R"("},"options":{"tabSize":4,"insertSpaces":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_REQUIRE(!edits.empty());

    auto new_text = edits[0].get_string("newText");
    BOOST_REQUIRE(new_text.has_value());

    /// With tabSize 4, the list elements nest two levels deep: 4 + 4 = 8 spaces.
    BOOST_TEST(new_text->find("        1000") != std::string::npos);
    /// A space-only style never emits tabs.
    BOOST_TEST(new_text->find('\t') == std::string::npos);
}

/**
 * 4.8b  a space-rejecting client receives no edits (canonical style is spaces)
 */
BOOST_AUTO_TEST_CASE(formatting_rejects_tabs) {
    const std::string uri = "file:///test/fmt_tabs.eta";
    const std::string src = "(module m1\n(define x 1))\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/formatting",
            R"({"textDocument":{"uri":")" + uri + R"("},"options":{"tabSize":4,"insertSpaces":false}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_TEST(edits.empty());
}

/**
 * 4.8c  strict range formatting rewrites only whole units inside the range
 */
BOOST_AUTO_TEST_CASE(range_formatting_strict_boundary) {
    const std::string uri = "file:///test/fmt_range.eta";
    /// Two top-level forms; only the first is selected.
    const std::string src =
        "(define   a   1)\n"
        "(define   b   2)\n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/rangeFormatting",
            R"({"textDocument":{"uri":")" + uri + R"("},)"
            R"("range":{"start":{"line":0,"character":0},"end":{"line":0,"character":16}},)"
            R"("options":{"tabSize":2,"insertSpaces":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_REQUIRE_EQUAL(edits.size(), 1u);

    /// Only the first form is rewritten, to its own canonical spelling.
    auto new_text = edits[0].get_string("newText");
    BOOST_REQUIRE(new_text.has_value());
    BOOST_TEST(*new_text == "(define a 1)");

    /// The edit stays on line 0; the second form (line 1) is never touched.
    const auto& range = edits[0]["range"];
    BOOST_TEST(range["start"].get_int("line").value_or(-1) == 0);
    BOOST_TEST(range["end"].get_int("line").value_or(-1) == 0);
}

/**
 * 4.8d  a selection that only partially covers a form yields no edits
 */
BOOST_AUTO_TEST_CASE(range_formatting_partial_selection) {
    const std::string uri = "file:///test/fmt_range_partial.eta";
    const std::string src = "(define   a   1)\n";

    /// The range ends before the form's closing delimiter.
    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/rangeFormatting",
            R"({"textDocument":{"uri":")" + uri + R"("},)"
            R"("range":{"start":{"line":0,"character":0},"end":{"line":0,"character":10}},)"
            R"("options":{"tabSize":2,"insertSpaces":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_TEST(edits.empty());
}

/**
 * 4.9  references across open documents
 */
BOOST_AUTO_TEST_CASE(references_cross_file) {
    /**
     * We test that references in one doc find occurrences
     * by verifying the result includes the current document matches
     */
    const std::string uri = "file:///test/refs_cross.eta";
    const std::string src =
        "(module m1\n"
        "  (define x 1)\n"
        "  (define y x)\n"
        "  (define z (+ x y)))\n";

    /// Position on 'x' at line 1, character 10
    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/references",
            R"({"textDocument":{"uri":")" + uri
            + R"("},"position":{"line":1,"character":10},"context":{"includeDeclaration":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& refs = resp["result"].as_array();
    /// x appears 3 times in the current document
    BOOST_TEST(refs.size() >= 3u);
}

/**
 * 4.10  semanticTokens classifies strings and numbers
 */
BOOST_AUTO_TEST_CASE(semantic_tokens_strings_and_numbers) {
    const std::string uri = "file:///test/semtok3.eta";
    const std::string src = R"((define msg "hello") (define n 42))";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/semanticTokens/full",
            R"({"textDocument":{"uri":")" + uri + R"("}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& data = resp["result"]["data"].as_array();
    /// Should have multiple tokens including string (type 3) and number (type 4)
    bool found_string = false;
    bool found_number = false;
    for (std::size_t i = 3; i < data.size(); i += 5) {
        auto type = data[i].as_int();
        if (type == 3) found_string = true;
        if (type == 4) found_number = true;
    }
    BOOST_TEST(found_string);
    BOOST_TEST(found_number);
}

/**
 * 4.11  formatting trims trailing whitespace
 */
BOOST_AUTO_TEST_CASE(formatting_trims_trailing) {
    const std::string uri = "file:///test/fmt_trail.eta";
    const std::string src = "(define x 1)   \n";

    auto input = build_input(uri, src, {
        frame(request(10, "textDocument/formatting",
            R"({"textDocument":{"uri":")" + uri + R"("},"options":{"tabSize":2,"insertSpaces":true}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 10);
    BOOST_REQUIRE(!resp.is_null());

    const auto& edits = resp["result"].as_array();
    BOOST_REQUIRE(!edits.empty());

    auto new_text = edits[0].get_string("newText");
    BOOST_REQUIRE(new_text.has_value());

    /// Should not have trailing spaces
    auto first_newline = new_text->find('\n');
    BOOST_REQUIRE(first_newline != std::string::npos);
    if (first_newline > 0) {
        BOOST_TEST((*new_text)[first_newline - 1] != ' ');
    }
}

/**
 * Unit test: enclosing_sexp_ranges finds nested ranges
 */
BOOST_AUTO_TEST_CASE(enclosing_sexp_ranges_nested) {
    const std::string src = "(a (b (c)))";
    /// Position on 'c' at line 0, col 7
    auto ranges = eta::lsp::LspServer::enclosing_sexp_ranges(src, 0, 7);

    /// Should find 3 ranges: (c), (b (c)), (a (b (c)))
    BOOST_REQUIRE_EQUAL(ranges.size(), 3u);

    /// Innermost should be the smallest
    BOOST_TEST(ranges[0].start.character == 6);  ///< '(' of (c) at index 6
    BOOST_TEST(ranges[0].end.character == 9);     ///< ')' of (c) at index 8, +1 = 9
}

/**
 * B6.a  initialize advertises documentHighlightProvider
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_document_highlight) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"]["capabilities"]["documentHighlightProvider"].as_bool() == true);
}

/**
 * B6.b  initialize advertises inlayHintProvider (object form, resolveProvider:false)
 */
BOOST_AUTO_TEST_CASE(initialize_advertises_inlay_hint) {
    std::string input =
        frame(request(1, "initialize", "{}"))
      + frame(request(2, "shutdown"))
      + frame(notification("exit"));

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 1);
    BOOST_REQUIRE(!resp.is_null());
    const auto& cap = resp["result"]["capabilities"]["inlayHintProvider"];
    BOOST_REQUIRE(!cap.is_null());
    BOOST_TEST(cap["resolveProvider"].as_bool() == false);
}

/**
 * B6.c  documentHighlight returns one range per occurrence of the symbol
 *       under the cursor (kind == 1, Text).
 */
BOOST_AUTO_TEST_CASE(document_highlight_returns_occurrences) {
    const std::string uri = "file:///test/highlight.eta";
    /// `foo` appears 3 times, `bar` appears once.
    const std::string src =
        "(defun foo (x) (+ x foo))\n"
        "(define bar (foo 1))\n";

    /// Cursor on the `foo` in `(foo 1)` (line 1, char 13)
    auto input = build_input(uri, src, {
        frame(request(20, "textDocument/documentHighlight",
            R"({"textDocument":{"uri":")" + uri +
            R"("},"position":{"line":1,"character":13}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 20);
    BOOST_REQUIRE(!resp.is_null());

    const auto& hi = resp["result"].as_array();
    BOOST_REQUIRE_EQUAL(hi.size(), 3u);
    for (const auto& h : hi) {
        BOOST_TEST(h["kind"].as_int() == 1);
        BOOST_REQUIRE(!h["range"].is_null());
    }
}

/**
 * B6.d  documentHighlight returns an empty array when the cursor is on
 *       whitespace / outside any symbol.
 */
BOOST_AUTO_TEST_CASE(document_highlight_empty_on_whitespace) {
    const std::string uri = "file:///test/highlight_empty.eta";
    const std::string src = "(defun foo (x) x)\n";

    /// Position 6 is the space between `defun` and `foo`.
    auto input = build_input(uri, src, {
        frame(request(21, "textDocument/documentHighlight",
            R"({"textDocument":{"uri":")" + uri +
            R"("},"position":{"line":0,"character":6}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 21);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"].as_array().empty());
}

/**
 * B6.e  inlayHint emits one "name:" parameter hint per positional argument
 *       at a call site whose callee is a document-local defun.
 */
BOOST_AUTO_TEST_CASE(inlay_hint_local_defun_call) {
    const std::string uri = "file:///test/inlay_local.eta";
    /// `add` defined with two named params on line 0; called with two args on line 1.
    const std::string src =
        "(defun add (x y) (+ x y))\n"
        "(add 10 20)\n";

    auto input = build_input(uri, src, {
        frame(request(30, "textDocument/inlayHint",
            R"({"textDocument":{"uri":")" + uri +
            R"("},"range":{"start":{"line":0,"character":0},)"
            R"("end":{"line":2,"character":0}}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 30);
    BOOST_REQUIRE(!resp.is_null());

    const auto& hints = resp["result"].as_array();
    /// We expect exactly two hints  -  one per argument of (add 10 20).
    /// Other call sites in the source either have no positional args (e.g. (+ x y)
    /// uses builtin operator) or are the defun signature itself which is not a call.
    int n_add_hints = 0;
    for (const auto& h : hints) {
        BOOST_TEST(h["kind"].as_int() == 2); ///< Parameter
        auto label = h.get_string("label").value_or("");
        if (label == "x:" || label == "y:") {
            int line = static_cast<int>(h["position"].get_int("line").value_or(-1));
            if (line == 1) ++n_add_hints;
        }
    }
    BOOST_TEST(n_add_hints == 2);
}

/**
 * B6.f  inlayHint range filter: only hints whose position lies inside the
 *       requested range are returned.
 */
BOOST_AUTO_TEST_CASE(inlay_hint_range_filters_results) {
    const std::string uri = "file:///test/inlay_range.eta";
    const std::string src =
        "(defun add (x y) (+ x y))\n"
        "(add 1 2)\n"
        "(add 3 4)\n";

    /// Restrict the range to line 2 only  -  only the second (add 3 4) call
    /// should produce hints.
    auto input = build_input(uri, src, {
        frame(request(31, "textDocument/inlayHint",
            R"({"textDocument":{"uri":")" + uri +
            R"("},"range":{"start":{"line":2,"character":0},)"
            R"("end":{"line":3,"character":0}}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 31);
    BOOST_REQUIRE(!resp.is_null());

    const auto& hints = resp["result"].as_array();
    int line2_hints = 0;
    int other_hints = 0;
    for (const auto& h : hints) {
        int line = static_cast<int>(h["position"].get_int("line").value_or(-1));
        if (line == 2) ++line2_hints;
        else           ++other_hints;
    }
    BOOST_TEST(other_hints == 0);
    BOOST_TEST(line2_hints == 2);
}

/**
 * B6.g  inlayHint returns no hints for an unknown callee.
 */
BOOST_AUTO_TEST_CASE(inlay_hint_unknown_callee_no_hints) {
    const std::string uri = "file:///test/inlay_unknown.eta";
    const std::string src = "(no-such-function 1 2 3)\n";

    auto input = build_input(uri, src, {
        frame(request(32, "textDocument/inlayHint",
            R"({"textDocument":{"uri":")" + uri +
            R"("},"range":{"start":{"line":0,"character":0},)"
            R"("end":{"line":1,"character":0}}})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 32);
    BOOST_REQUIRE(!resp.is_null());
    BOOST_TEST(resp["result"].as_array().empty());
}

BOOST_AUTO_TEST_CASE(lockfile_explain_returns_workspace_resolution) {
    TempDir tmp;
    tmp.create_file("app/src/app.eta",
                    "(module app\n"
                    "  (import dep)\n"
                    "  (begin (define answer dep-value)))\n");
    tmp.create_file("app/.eta/modules/dep-0.1.0/src/dep.eta",
                    "(module dep\n"
                    "  (export dep-value)\n"
                    "  (begin (define dep-value 42)))\n");
    tmp.create_file("app/eta.toml", R"toml(
[package]
name = "app"
version = "1.0.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
dep = { path = "../dep" }
)toml");
    tmp.create_file("app/eta.lock", R"toml(
version = 1

[[package]]
name = "app"
version = "1.0.0"
source = "root"
dependencies = ["dep@0.1.0"]

[[package]]
name = "dep"
version = "0.1.0"
source = "path+../dep"
dependencies = []
)toml");

    const auto src_path = tmp.path / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());
    const std::string src =
        "(module app\n"
        "  (import dep)\n"
        "  (begin (define answer dep-value)))\n";

    auto input = build_input(src_uri, src, {
        frame(request(
            44, "eta/lockfile/explain",
            R"({"textDocument":{"uri":")" + src_uri + R"("},"module":"dep"})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 44);
    BOOST_REQUIRE(!resp.is_null());

    auto selected = resp["result"].get_string("selected");
    BOOST_REQUIRE(selected.has_value());
    BOOST_TEST(selected->find("dep.eta") != std::string::npos);

    auto manifest_path = resp["result"].get_string("manifestPath");
    BOOST_REQUIRE(manifest_path.has_value());
    BOOST_TEST(manifest_path->find("eta.toml") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(lockfile_explain_workspace_member_reports_workspace_context) {
    TempDir tmp;
    tmp.create_file("ws/eta.toml", R"toml(
[workspace]
members = ["packages/*"]
)toml");
    tmp.create_file("ws/packages/app/eta.toml", R"toml(
[package]
name = "app"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
lib = { path = "../lib" }
)toml");
    tmp.create_file("ws/packages/lib/eta.toml", R"toml(
[package]
name = "lib"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
)toml");
    tmp.create_file("ws/packages/app/src/app.eta",
                    "(module app\n"
                    "  (import lib)\n"
                    "  (begin (define app-value lib-value)))\n");
    tmp.create_file("ws/packages/lib/src/lib.eta",
                    "(module lib\n"
                    "  (export lib-value)\n"
                    "  (begin (define lib-value 7)))\n");
    tmp.create_file("ws/eta.lock", R"toml(
version = 1

[[package]]
name = "app"
version = "0.1.0"
source = "workspace+packages/app"
dependencies = ["lib@0.1.0"]

[[package]]
name = "lib"
version = "0.1.0"
source = "workspace+packages/lib"
dependencies = []
)toml");

    const auto src_path = tmp.path / "ws" / "packages" / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());

    auto input = build_input(src_uri,
                             "(module app\n"
                             "  (import lib)\n"
                             "  (begin (define app-value lib-value)))\n",
                             {
        frame(request(
            45, "eta/lockfile/explain",
            R"({"textDocument":{"uri":")" + src_uri + R"("},"module":"lib"})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 45);
    BOOST_REQUIRE(!resp.is_null());

    auto selected = resp["result"].get_string("selected");
    BOOST_REQUIRE(selected.has_value());
    BOOST_TEST(selected->find("lib.eta") != std::string::npos);

    auto context = resp["result"].get_string("context");
    BOOST_REQUIRE(context.has_value());
    BOOST_TEST(*context == "workspace-member");

    auto workspace_manifest = resp["result"].get_string("workspaceManifestPath");
    BOOST_REQUIRE(workspace_manifest.has_value());
    BOOST_TEST(workspace_manifest->find("ws") != std::string::npos);
    BOOST_TEST(workspace_manifest->find("eta.toml") != std::string::npos);

    auto package_manifest = resp["result"].get_string("packageManifestPath");
    BOOST_REQUIRE(package_manifest.has_value());
    BOOST_TEST(package_manifest->find("packages") != std::string::npos);
    BOOST_TEST(package_manifest->find("app") != std::string::npos);

    auto lockfile_path = resp["result"].get_string("lockfilePath");
    BOOST_REQUIRE(lockfile_path.has_value());
    BOOST_TEST(lockfile_path->find("eta.lock") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(
    lockfile_explain_workspace_member_with_mock_native_metadata_reports_workspace_context) {
    TempDir tmp;
    tmp.create_file("ws/eta.toml", R"toml(
[workspace]
members = ["packages/*"]
)toml");
    tmp.create_file("ws/packages/app/eta.toml", R"toml(
[package]
name = "app"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
lib = { path = "../lib" }

[native]
kind = "sidecar"
abi = "eta-native-v1"
id = "app_native"
entry = "eta_register_extension_v1"

[[native.targets]]
triple = "x86_64-pc-windows-msvc"
artifact = "native/windows-x64/eta_app_native.dll"
sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
)toml");
    tmp.create_file("ws/packages/lib/eta.toml", R"toml(
[package]
name = "lib"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
)toml");
    tmp.create_file("ws/packages/app/src/app.eta",
                    "(module app\n"
                    "  (import lib)\n"
                    "  (begin (define app-value lib-value)))\n");
    tmp.create_file("ws/packages/lib/src/lib.eta",
                    "(module lib\n"
                    "  (export lib-value)\n"
                    "  (begin (define lib-value 7)))\n");
    tmp.create_file("ws/eta.lock", R"toml(
version = 1

[[package]]
name = "app"
version = "0.1.0"
source = "workspace+packages/app"
dependencies = ["lib@0.1.0"]

[[package]]
name = "lib"
version = "0.1.0"
source = "workspace+packages/lib"
dependencies = []
)toml");

    const auto src_path = tmp.path / "ws" / "packages" / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());

    auto input = build_input(src_uri,
                             "(module app\n"
                             "  (import lib)\n"
                             "  (begin (define app-value lib-value)))\n",
                             {
        frame(request(
            46, "eta/lockfile/explain",
            R"({"textDocument":{"uri":")" + src_uri + R"("},"module":"lib"})"))
    });

    auto msgs = run_server(input);
    auto resp = find_response(msgs, 46);
    BOOST_REQUIRE(!resp.is_null());

    auto selected = resp["result"].get_string("selected");
    BOOST_REQUIRE(selected.has_value());
    BOOST_TEST(selected->find("lib.eta") != std::string::npos);

    auto context = resp["result"].get_string("context");
    BOOST_REQUIRE(context.has_value());
    BOOST_TEST(*context == "workspace-member");

    auto workspace_manifest = resp["result"].get_string("workspaceManifestPath");
    BOOST_REQUIRE(workspace_manifest.has_value());
    BOOST_TEST(workspace_manifest->find("ws") != std::string::npos);
    BOOST_TEST(workspace_manifest->find("eta.toml") != std::string::npos);

    auto package_manifest = resp["result"].get_string("packageManifestPath");
    BOOST_REQUIRE(package_manifest.has_value());
    BOOST_TEST(package_manifest->find("packages") != std::string::npos);
    BOOST_TEST(package_manifest->find("app") != std::string::npos);

    auto lockfile_path = resp["result"].get_string("lockfilePath");
    BOOST_REQUIRE(lockfile_path.has_value());
    BOOST_TEST(lockfile_path->find("eta.lock") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(workspace_virtual_root_manifest_diagnostics_do_not_report_missing_package) {
    TempDir tmp;
    tmp.create_file("ws/eta.toml", R"toml(
[workspace]
members = ["packages/*"]
)toml");
    tmp.create_file("ws/packages/app/eta.toml", R"toml(
[package]
name = "app"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
)toml");
    tmp.create_file("ws/packages/app/src/app.eta", "(module app (begin 1))\n");

    const auto src_path = tmp.path / "ws" / "packages" / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());
    const auto manifest_uri =
        eta::lsp::LspServer::path_to_uri((tmp.path / "ws" / "eta.toml").string());

    auto input = build_input(src_uri, "(module app (begin 1))\n", {});
    auto msgs = run_server(input);

    const auto manifest_diags = find_diagnostics_for_uri(msgs, manifest_uri);
    BOOST_REQUIRE(!manifest_diags.empty());

    bool found_manifest_error = false;
    for (const auto& batch : manifest_diags) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            auto source = diag.get_string("source");
            if (source && *source == "eta-manifest") {
                found_manifest_error = true;
                break;
            }
        }
    }
    BOOST_TEST(!found_manifest_error);
}

BOOST_AUTO_TEST_CASE(workspace_lockfile_diagnostics_are_published_for_member_documents) {
    TempDir tmp;
    tmp.create_file("ws/eta.toml", R"toml(
[workspace]
members = ["packages/*"]
)toml");
    tmp.create_file("ws/packages/app/eta.toml", R"toml(
[package]
name = "app"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
)toml");
    tmp.create_file("ws/packages/app/src/app.eta", "(module app (begin 1))\n");
    tmp.create_file("ws/eta.lock", R"toml(
version = "oops"
)toml");

    const auto src_path = tmp.path / "ws" / "packages" / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());
    const auto lockfile_uri =
        eta::lsp::LspServer::path_to_uri((tmp.path / "ws" / "eta.lock").string());

    auto input = build_input(src_uri, "(module app (begin 1))\n", {});
    auto msgs = run_server(input);

    const auto lockfile_diags = find_diagnostics_for_uri(msgs, lockfile_uri);
    BOOST_REQUIRE(!lockfile_diags.empty());

    bool found_lock_error = false;
    for (const auto& batch : lockfile_diags) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            auto source = diag.get_string("source");
            if (source && *source == "eta-lockfile") {
                found_lock_error = true;
                break;
            }
        }
    }
    BOOST_TEST(found_lock_error);
}

BOOST_AUTO_TEST_CASE(workspace_manifest_diagnostics_are_published) {
    TempDir tmp;
    tmp.create_file("app/src/app.eta", "(module app (begin 1))\n");
    tmp.create_file("app/eta.toml", R"toml(
[package]
name = "app"
version = "1.0.0"
license = "MIT"

[dependencies]
)toml");

    const auto src_path = tmp.path / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());
    const auto manifest_uri =
        eta::lsp::LspServer::path_to_uri((tmp.path / "app" / "eta.toml").string());

    auto input = build_input(src_uri, "(module app (begin 1))\n", {});
    auto msgs = run_server(input);

    const auto manifest_diags = find_diagnostics_for_uri(msgs, manifest_uri);
    BOOST_REQUIRE(!manifest_diags.empty());

    bool found_manifest_error = false;
    for (const auto& batch : manifest_diags) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            auto source = diag.get_string("source");
            if (source && *source == "eta-manifest") {
                found_manifest_error = true;
                break;
            }
        }
    }
    BOOST_TEST(found_manifest_error);
}

BOOST_AUTO_TEST_CASE(workspace_lockfile_diagnostics_are_published) {
    TempDir tmp;
    tmp.create_file("app/src/app.eta", "(module app (begin 1))\n");
    tmp.create_file("app/eta.toml", R"toml(
[package]
name = "app"
version = "1.0.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
)toml");
    tmp.create_file("app/eta.lock", R"toml(
version = "oops"
)toml");

    const auto src_path = tmp.path / "app" / "src" / "app.eta";
    const auto src_uri = eta::lsp::LspServer::path_to_uri(src_path.string());
    const auto lockfile_uri =
        eta::lsp::LspServer::path_to_uri((tmp.path / "app" / "eta.lock").string());

    auto input = build_input(src_uri, "(module app (begin 1))\n", {});
    auto msgs = run_server(input);

    const auto lockfile_diags = find_diagnostics_for_uri(msgs, lockfile_uri);
    BOOST_REQUIRE(!lockfile_diags.empty());

    bool found_lock_error = false;
    for (const auto& batch : lockfile_diags) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            auto source = diag.get_string("source");
            if (source && *source == "eta-lockfile") {
                found_lock_error = true;
                break;
            }
        }
    }
    BOOST_TEST(found_lock_error);
}

BOOST_AUTO_TEST_CASE(diagnostics_accept_compiled_only_import_without_sibling_source) {
    TempDir tmp;
    tmp.create_file("pkg/eta.toml", R"toml(
[package]
name = "pkg"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
)toml");
    const auto source_path = tmp.create_file(
        "pkg/src/app.eta",
        "(module app\n"
        "  (import std.core)\n"
        "  (begin (define x 1)))\n");

    const auto core_etac_path = tmp.path / "pkg" / "src" / "std" / "core.etac";
    BOOST_REQUIRE(write_compiled_module_etac(core_etac_path, "std.core"));

    const auto src_uri = eta::lsp::LspServer::path_to_uri(source_path.string());
    const std::string src =
        "(module app\n"
        "  (import std.core)\n"
        "  (begin (define x 1)))\n";

    auto input = build_input(src_uri, src, {});
    auto msgs = run_server(input);

    const auto batches = find_diagnostics_for_uri(msgs, src_uri);
    BOOST_REQUIRE(!batches.empty());

    bool found_unknown_module = false;
    for (const auto& batch : batches) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            const auto message = diag.get_string("message").value_or("");
            if (message.find("unknown module in import: std.core") != std::string::npos) {
                found_unknown_module = true;
            }
        }
    }
    BOOST_TEST(!found_unknown_module);
}

BOOST_AUTO_TEST_CASE(import_resolution_uses_each_document_and_transitive_source_directory) {
    TempDir tmp;
    LspCurrentPathGuard cwd_guard;
    LspEnvVarGuard env_guard("ETA_MODULE_PATH");
    const auto cwd = tmp.path / "cwd";
    const auto configured = tmp.path / "stdlib";
    fs::create_directories(cwd);
    fs::create_directories(configured);
    fs::current_path(cwd);
    env_guard.set(configured.string());

    const auto first_source = tmp.create_file(
        "first/main.eta",
        "(module first (import shared nested.bridge) (begin 1))\n");
    tmp.create_file("first/shared.eta",
                    "(module shared (export shared-value) (define shared-value 1))\n");
    tmp.create_file("first/nested/bridge.eta",
                    "(module nested.bridge (import leaf) (begin leaf-value))\n");
    tmp.create_file("first/nested/leaf.eta",
                    "(module leaf (export leaf-value) (define leaf-value 2))\n");
    const auto second_source = tmp.create_file(
        "second/main.eta",
        "(module second (import shared) (begin 2))\n");
    const auto first_uri = eta::lsp::LspServer::path_to_uri(first_source.string());
    const auto second_uri = eta::lsp::LspServer::path_to_uri(second_source.string());
    const auto second_open = frame(notification(
        "textDocument/didOpen",
        R"({"textDocument":{"uri":")" + second_uri
        + R"(","languageId":"eta","version":1,"text":"(module second (import shared) (begin 2))\n"}})"));
    const auto msgs = run_server(build_input(
        first_uri,
        "(module first (import shared nested.bridge) (begin 1))\n",
        {second_open}));

    const auto first_batches = find_diagnostics_for_uri(msgs, first_uri);
    const auto second_batches = find_diagnostics_for_uri(msgs, second_uri);
    BOOST_REQUIRE(!first_batches.empty());
    BOOST_REQUIRE(!second_batches.empty());

    bool first_has_unknown_import = false;
    for (const auto& batch : first_batches) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            const auto message = diag.get_string("message").value_or("");
            if (message.find("unknown module in import:") != std::string::npos) {
                first_has_unknown_import = true;
            }
        }
    }
    BOOST_TEST(!first_has_unknown_import);

    bool second_reports_missing_import = false;
    for (const auto& batch : second_batches) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            const auto message = diag.get_string("message").value_or("");
            if (message.find("unknown module in import: shared") != std::string::npos) {
                second_reports_missing_import = true;
            }
        }
    }
    BOOST_TEST(second_reports_missing_import);
}

/// VS Code sends Windows URIs as file:///c%3A/...; sibling imports must
/// still resolve against the decoded document directory.
BOOST_AUTO_TEST_CASE(import_resolution_accepts_vscode_encoded_drive_uri) {
    TempDir tmp;
    LspCurrentPathGuard cwd_guard;
    LspEnvVarGuard env_guard("ETA_MODULE_PATH");
    const auto cwd = tmp.path / "cwd";
    const auto configured = tmp.path / "stdlib";
    fs::create_directories(cwd);
    fs::create_directories(configured);
    fs::current_path(cwd);
    env_guard.set(configured.string());

    const std::string text = "(module xva (import market) (begin market-value))\n";
    const auto source = tmp.create_file("cookbook/xva-wwr/xva.eta", text);
    tmp.create_file("cookbook/xva-wwr/market.eta",
                    "(module market (export market-value) (define market-value 1))\n");

    std::string uri = eta::lsp::LspServer::path_to_uri(source.string());
    constexpr std::string_view kPrefix = "file:///";
    if (uri.size() > kPrefix.size() + 1u && uri[kPrefix.size() + 1u] == ':') {
        uri[kPrefix.size()] = static_cast<char>(
            std::tolower(static_cast<unsigned char>(uri[kPrefix.size()])));
        uri.replace(kPrefix.size() + 1u, 1u, "%3A");
    }

    const auto msgs = run_server(build_input(uri, text, {}));
    const auto batches = find_diagnostics_for_uri(msgs, uri);
    BOOST_REQUIRE(!batches.empty());

    bool has_unknown_import = false;
    for (const auto& batch : batches) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            const auto message = diag.get_string("message").value_or("");
            if (message.find("unknown module in import:") != std::string::npos) {
                has_unknown_import = true;
            }
        }
    }
    BOOST_TEST(!has_unknown_import);
}

/// A global ETA_MODULE_PATH (which the editor passes to the server) must not
/// hide workspace members: a root-package file imports a member's module.
BOOST_AUTO_TEST_CASE(import_resolution_finds_workspace_member_with_explicit_module_path) {
    TempDir tmp;
    LspCurrentPathGuard cwd_guard;
    LspEnvVarGuard env_guard("ETA_MODULE_PATH");
    const auto cwd = tmp.path / "cwd";
    const auto configured = tmp.path / "stdlib";
    fs::create_directories(cwd);
    fs::create_directories(configured);
    fs::current_path(cwd);
    env_guard.set(configured.string());

    tmp.create_file("lab/eta.toml", R"toml(
[package]
name = "lab"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[workspace]
members = ["packages/*"]
)toml");
    tmp.create_file("lab/packages/core/eta.toml", R"toml(
[package]
name = "core"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"
)toml");
    tmp.create_file("lab/packages/core/src/app/main.eta",
                    "(module app.main (export run-lab) (define (run-lab) 1))\n");
    const std::string text = "(module lab (import app.main) (begin (run-lab)))\n";
    const auto source = tmp.create_file("lab/src/lab.eta", text);
    const auto uri = eta::lsp::LspServer::path_to_uri(source.string());

    const auto msgs = run_server(build_input(uri, text, {}));
    const auto batches = find_diagnostics_for_uri(msgs, uri);
    BOOST_REQUIRE(!batches.empty());

    bool has_unknown_import = false;
    for (const auto& batch : batches) {
        if (!batch.is_array()) continue;
        for (const auto& diag : batch.as_array()) {
            const auto message = diag.get_string("message").value_or("");
            if (message.find("unknown module in import:") != std::string::npos) {
                has_unknown_import = true;
            }
        }
    }
    BOOST_TEST(!has_unknown_import);
}

/// An app that depends on a package with declared native primitives, laid out
/// as `eta` installs it. There is no library: the server must not need one.
struct NativePackageProject {
    TempDir tmp;
    LspCurrentPathGuard cwd_guard;
    LspEnvVarGuard env_guard{"ETA_MODULE_PATH"};

    NativePackageProject() {
        fs::create_directories(tmp.path / "cwd");
        fs::create_directories(tmp.path / "stdlib");
        fs::current_path(tmp.path / "cwd");
        env_guard.set((tmp.path / "stdlib").string());
        tmp.create_file("app/eta.toml", R"toml(
[package]
name = "app"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[dependencies]
board = { path = "../board" }
)toml");
        tmp.create_file("app/eta.lock", R"toml(
version = 2

[[package]]
name = "app"
version = "0.1.0"
source = "root"
dependencies = ["board@0.1.0"]

[[package]]
name = "board"
version = "0.1.0"
source = "path+../board"
dependencies = []
)toml");
        tmp.create_file(kBoard + "/eta.toml", R"toml(
[package]
name = "board"
version = "0.1.0"
license = "MIT"

[compatibility]
eta = ">=0.2"

[native]
kind = "sidecar"
abi = "eta-native-v1"
id = "test.board.sidecar"
entry = "register_board_v1"
primitives = ["%test-board/1", "%test-moves/1+"]

[[native.targets]]
triple = "x86_64-pc-windows-msvc"
artifact = "libs/board.dll"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
)toml");
    }

    void write_board(const std::string& text) const { tmp.create_file(kBoard + "/src/board/rules.eta", text); }

    /// The compiler's errors for a document, as last published.
    [[nodiscard]] std::vector<json::Value> errors(const std::string& rel, const std::string& text) const {
        const auto uri = eta::lsp::LspServer::path_to_uri(tmp.create_file(rel, text).string());
        const auto batches = find_diagnostics_for_uri(run_server(build_input(uri, text, {})), uri);
        BOOST_REQUIRE(!batches.empty());
        std::vector<json::Value> out;
        for (const auto& diag : batches.back().as_array()) {
            if (diag.get_string("source").value_or("") == "eta") out.push_back(diag);
        }
        return out;
    }

    static inline const std::string kBoard = "app/.eta/modules/board-0.1.0";
    static inline const std::string kRules =
        "(module board.rules\n"
        "  (export board moves)\n"
        "  (begin\n"
        "    (defun board (fen) (%test-board fen))\n"
        "    (defun moves (b) (%test-moves b))))\n";
};

BOOST_AUTO_TEST_CASE(primitives_declared_by_packages_are_known) {
    const NativePackageProject project;
    project.write_board(NativePackageProject::kRules);

    for (const auto& [rel, text] : std::vector<std::pair<std::string, std::string>>{
             {"app/src/app.eta", "(module app (import board.rules) (begin (moves (board \"x\"))))\n"},
             {"app/tests/app.eta", "(module app.test (import board.rules) (begin (board \"x\")))\n"},
             {"app/src/direct.eta", "(module direct (begin (%test-board \"x\")))\n"},
             {NativePackageProject::kBoard + "/src/board/rules.eta", NativePackageProject::kRules},
         }) {
        BOOST_TEST_CONTEXT(rel) {
            for (const auto& error : project.errors(rel, text)) {
                BOOST_ERROR(error.get_string("message").value_or(""));
            }
        }
    }

    const auto errors = project.errors("app/src/app.eta", "(module app (begin (%test-missing 1)))\n");
    BOOST_REQUIRE(errors.size() == 1u);
    BOOST_TEST(errors[0].get_string("message").value_or("").find("%test-missing") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(an_error_in_an_imported_file_is_shown_on_the_import) {
    const NativePackageProject project;
    project.tmp.create_file("app/src/middle.eta",
                            "(module middle (export m) (import board.rules) (begin (define m board)))\n");
    project.write_board(
        "(module board.rules\n"
        "  (export board)\n"
        "  (begin\n"
        "\n"
        "\n"
        "    (defun board (fen) (test-misspelt fen))))\n");

    for (const std::string import : {"board.rules", "middle"}) {
        BOOST_TEST_CONTEXT(import) {
            const auto errors = project.errors(
                "app/src/app.eta", "(module app\n  (import " + import + ")\n  (begin 1))\n");
            BOOST_REQUIRE(errors.size() == 1u);
            const auto message = errors[0].get_string("message").value_or("");
            BOOST_TEST(message.find("in imported module board.rules") != std::string::npos, message);
            BOOST_TEST(message.find("rules.eta:6)") != std::string::npos, message);
            BOOST_TEST(message.find("test-misspelt") != std::string::npos, message);
            BOOST_TEST(errors[0]["range"]["start"].get_int("line").value_or(-1) == 1);
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()


BOOST_AUTO_TEST_SUITE(lsp_framing_robustness)

/// A non-numeric Content-Length must not throw; server exits cleanly.
BOOST_AUTO_TEST_CASE(malformed_content_length_does_not_throw) {
    std::string input = "Content-Length: not-a-number\r\n\r\n{}";
    BOOST_CHECK_NO_THROW(run_server(input));
}

/// An empty Content-Length value must not throw.
BOOST_AUTO_TEST_CASE(empty_content_length_does_not_throw) {
    std::string input = "Content-Length: \r\n\r\n{}";
    BOOST_CHECK_NO_THROW(run_server(input));
}

/**
 * A Content-Length that exceeds MAX_MESSAGE_SIZE must not allocate / crash.
 * We use 4 GiB (well above the 64 MiB cap) with no actual body bytes following.
 */
BOOST_AUTO_TEST_CASE(overlimit_content_length_does_not_crash) {
    std::string input = "Content-Length: 4294967295\r\n\r\n";
    BOOST_CHECK_NO_THROW(run_server(input));
}

/// Zero Content-Length silently returns nullopt (existing behaviour, regression guard).
BOOST_AUTO_TEST_CASE(zero_content_length_no_throw) {
    std::string input = "Content-Length: 0\r\n\r\n";
    BOOST_CHECK_NO_THROW(run_server(input));
}

/**
 * A frame with a malformed Content-Length is skipped and the server keeps
 * reading, so a valid message after it is still answered.
 */
BOOST_AUTO_TEST_CASE(malformed_then_valid_is_answered) {
    std::string body = R"({"jsonrpc":"2.0","id":1,"method":"shutdown","params":{}})";
    std::string input = "Content-Length: bad\r\n\r\n"
                      + frame(body);
    std::vector<json::Value> msgs;
    BOOST_CHECK_NO_THROW(msgs = run_server(input));
    BOOST_TEST(find_response(msgs, 1).has("result"));
}

BOOST_AUTO_TEST_SUITE_END() ///< lsp_framing_robustness
