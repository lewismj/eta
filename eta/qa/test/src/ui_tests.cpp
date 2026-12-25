/**
 * @file ui_tests.cpp
 * @brief Tests for the std.ui native layer (stdlib/native/ui).
 *
 *  - FrameWriter: Eta value -> protocol frame (JSON + Float64 buffers)
 *  - framing helpers, app-id sanitising, MIME types
 *  - `%ui-*` primitives registered in a BuiltinEnvironment
 *  - a live UiServer: static files over HTTP, WebSocket frames both ways,
 *    token rejection, retained snapshot replay and the rerun takeover
 */

#include <boost/test/unit_test.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nng/nng.h>
#include <nng/http.h>

#include <eta/runtime/builtin_env.h>
#include <eta/runtime/core_primitives.h>
#include <eta/runtime/factory.h>
#include <eta/runtime/memory/heap.h>
#include <eta/runtime/memory/intern_table.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/string_view.h>
#include <eta/ui/ui_primitives.h>
#include <eta/ui/ui_server.h>
#include <eta/util/json.h>

#include "ui_test_support.h"

using namespace eta::runtime;
using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::intern;
using namespace eta::runtime::memory::factory;
using namespace eta::runtime::error;
namespace fs = std::filesystem;
namespace ui = eta::ui;
using namespace eta_ui_test;

namespace {

struct Values {
    Heap heap{1ull << 22};
    InternTable intern;
    BuiltinEnvironment env;

    Values() { register_core_primitives(env, heap, intern, nullptr); }

    LispVal fix(std::int64_t n) {
        auto v = make_fixnum(heap, n);
        BOOST_REQUIRE(v.has_value());
        return *v;
    }
    LispVal flo(double d) {
        auto v = make_flonum(d);
        BOOST_REQUIRE(v.has_value());
        return *v;
    }
    LispVal str(const std::string& s) {
        auto v = make_string(heap, intern, s);
        BOOST_REQUIRE(v.has_value());
        return *v;
    }
    LispVal sym(const std::string& s) {
        auto v = make_symbol(intern, s);
        BOOST_REQUIRE(v.has_value());
        return *v;
    }
    LispVal vec(std::vector<LispVal> xs) {
        auto v = make_vector(heap, std::move(xs));
        BOOST_REQUIRE(v.has_value());
        return *v;
    }
    LispVal list(const std::vector<LispVal>& xs) {
        LispVal out = Nil;
        for (auto it = xs.rbegin(); it != xs.rend(); ++it) {
            auto c = make_cons(heap, *it, out);
            BOOST_REQUIRE(c.has_value());
            out = *c;
        }
        return out;
    }
    LispVal call(const std::string& name, const std::vector<LispVal>& args) {
        auto idx = env.lookup(name);
        BOOST_REQUIRE_MESSAGE(idx.has_value(), "missing builtin " + name);
        auto r = env.specs()[*idx].func(args);
        BOOST_REQUIRE_MESSAGE(r.has_value(), "call failed: " + name);
        return *r;
    }
};

DecodedFrame write_frame(Values& v, LispVal value) {
    ui::detail::FrameWriter w(v.heap, v.intern);
    auto ok = w.write(value);
    BOOST_REQUIRE_MESSAGE(ok.has_value(), "FrameWriter::write failed");
    return decode(*w.finish());
}

// ---- environment helpers for the live-server tests -----------------------

} // namespace

// ===========================================================================

BOOST_AUTO_TEST_SUITE(ui_frame_writer_tests)

BOOST_AUTO_TEST_CASE(scalars_strings_and_symbols) {
    Values v;
    auto f = write_frame(v, v.list({v.fix(42), v.flo(1.5), True, False, v.str("a\"b\n"), v.sym("sym")}));
    const auto& arr = f.body().as_array();
    BOOST_REQUIRE_EQUAL(arr.size(), 6u);
    BOOST_TEST(arr[0].as_int() == 42);
    BOOST_TEST(arr[1].as_double() == 1.5);
    BOOST_TEST(arr[2].as_bool() == true);
    BOOST_TEST(arr[3].as_bool() == false);
    BOOST_TEST(arr[4].as_string() == "a\"b\n");
    BOOST_TEST(arr[5].as_string() == "sym");
    BOOST_TEST(f.header["buffers"].as_array().empty());
}

BOOST_AUTO_TEST_CASE(empty_list_is_empty_array_and_nonfinite_is_null) {
    Values v;
    auto f = write_frame(v, v.vec({Nil, v.flo(std::numeric_limits<double>::infinity())}));
    const auto& arr = f.body().as_array();
    BOOST_TEST(arr[0].is_array());
    BOOST_TEST(arr[0].as_array().empty());
    BOOST_TEST(arr[1].is_null());
}

BOOST_AUTO_TEST_CASE(hash_maps_become_objects) {
    Values v;
    auto map = v.call("hash-map", {v.str("type"), v.str("render"), v.sym("rev"), v.fix(3)});
    auto f = write_frame(v, map);
    BOOST_TEST(f.body()["type"].as_string() == "render");
    BOOST_TEST(f.body()["rev"].as_int() == 3);
}

BOOST_AUTO_TEST_CASE(short_numeric_vectors_stay_json) {
    Values v;
    std::vector<LispVal> xs;
    for (int i = 0; i < 15; ++i) xs.push_back(v.flo(i * 0.5));
    auto f = write_frame(v, v.vec(xs));
    BOOST_TEST(f.body().is_array());
    BOOST_TEST(f.body().as_array().size() == 15u);
    BOOST_TEST(f.header["buffers"].as_array().empty());
}

BOOST_AUTO_TEST_CASE(long_numeric_vectors_become_aligned_f64_buffers) {
    Values v;
    std::vector<LispVal> xs, ys;
    for (int i = 0; i < 40; ++i) xs.push_back(v.flo(i * 0.25));
    for (int i = 0; i < 17; ++i) ys.push_back(v.fix(i * 3));  // fixnums widen to f64
    auto map = v.call("hash-map", {v.str("xs"), v.vec(xs), v.str("ys"), v.vec(ys)});
    auto f = write_frame(v, map);

    // Header is padded so the buffer section starts 8-byte aligned.
    BOOST_TEST((8 + f.json_len) % 8 == 0u);
    const auto& bufs = f.header["buffers"].as_array();
    BOOST_REQUIRE_EQUAL(bufs.size(), 2u);
    for (const auto& b : bufs) {
        BOOST_TEST(b["offset"].as_int() % 8 == 0);
        BOOST_TEST(b["dtype"].as_string() == "f64");
    }

    const auto xi = f.body()["xs"]["$buf"].as_int();
    const auto yi = f.body()["ys"]["$buf"].as_int();
    const auto xb = f.buffer(static_cast<std::size_t>(xi));
    const auto yb = f.buffer(static_cast<std::size_t>(yi));
    BOOST_REQUIRE_EQUAL(xb.size(), 40u);
    BOOST_REQUIRE_EQUAL(yb.size(), 17u);
    BOOST_TEST(xb[39] == 9.75);
    BOOST_TEST(yb[16] == 48.0);
}

BOOST_AUTO_TEST_CASE(mixed_vectors_are_not_buffered) {
    Values v;
    std::vector<LispVal> xs;
    for (int i = 0; i < 20; ++i) xs.push_back(v.flo(i));
    xs[7] = v.str("seven");
    auto f = write_frame(v, v.vec(xs));
    BOOST_TEST(f.body().is_array());
    BOOST_TEST(f.body().as_array()[7].as_string() == "seven");
}

BOOST_AUTO_TEST_CASE(unsupported_values_are_rejected) {
    Values v;
    ui::detail::FrameWriter w(v.heap, v.intern);
    BOOST_TEST(!w.write(ops::box(Tag::Char, 'x')).has_value());
}

BOOST_AUTO_TEST_SUITE_END()

// ===========================================================================

BOOST_AUTO_TEST_SUITE(ui_helper_tests)

BOOST_AUTO_TEST_CASE(u32_round_trip_little_endian) {
    std::string s;
    ui::put_u32_le(s, 0x01020304u);
    BOOST_REQUIRE_EQUAL(s.size(), 4u);
    BOOST_TEST(static_cast<unsigned char>(s[0]) == 0x04u);
    BOOST_TEST(ui::get_u32_le(s.data()) == 0x01020304u);
}

BOOST_AUTO_TEST_CASE(make_frame_layout) {
    auto f = ui::make_frame("{\"a\":1}", std::string(16, '\x01'));
    const auto total = ui::get_u32_le(f->data());
    const auto json_len = ui::get_u32_le(f->data() + 4);
    BOOST_TEST(total + 4u == f->size());
    BOOST_TEST((8 + json_len) % 8 == 0u);
    BOOST_TEST(f->substr(8 + json_len).size() == 16u);
}

BOOST_AUTO_TEST_CASE(json_quote_escapes_control_characters) {
    BOOST_TEST(ui::json_quote("a\tb") == "\"a\\tb\"");
    BOOST_TEST(ui::json_quote(std::string("\x01", 1)) == "\"\\u0001\"");
}

BOOST_AUTO_TEST_CASE(app_ids_are_file_safe) {
    BOOST_TEST(ui::sanitize_app_id("eta.cookbook/frontier") == "eta.cookbook_frontier");
    BOOST_TEST(ui::sanitize_app_id("Portfolio explorer") == "Portfolio_explorer");
    BOOST_TEST(ui::sanitize_app_id("") == "app");
}

BOOST_AUTO_TEST_CASE(mime_types) {
    BOOST_TEST(ui::mime_type_for("index.html").starts_with("text/html"));
    BOOST_TEST(ui::mime_type_for("a/b.js").starts_with("text/javascript"));
    BOOST_TEST(ui::mime_type_for("f.woff2") == "font/woff2");
    BOOST_TEST(ui::mime_type_for("x.unknown") == "application/octet-stream");
}

BOOST_AUTO_TEST_CASE(primitives_are_registered_in_seed_order) {
    Values v;
    BuiltinEnvironment env;
    ui::register_ui_primitives(env, v.heap, v.intern);
    const std::vector<std::string> expected{
        "%ui-start", "%ui-send", "%ui-recv", "%ui-open", "%ui-stop", "%ui-client-count", "%ui-window",
        "%ui-add-widget", "%ui-serve-start", "%ui-serve-next", "%ui-session-recv", "%ui-session-send",
        "%ui-session-away-ms", "%ui-session-user", "%ui-session-end"};
    BOOST_REQUIRE_EQUAL(env.specs().size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        BOOST_TEST(env.specs()[i].name == expected[i]);
    }
}

BOOST_AUTO_TEST_CASE(request_paths_stay_inside_their_folder) {
    BOOST_TEST(ui::contained_path("assets/app.js").has_value());
    BOOST_TEST(ui::contained_path("").has_value());
    for (const char* bad : {"../x", "a/../../x", "/etc/passwd", "C:/Windows/win.ini", "C:x",
                            "a\\..\\b", "\\\\host\\share", "a/b.js:stream"}) {
        BOOST_TEST(!ui::contained_path(bad).has_value(), bad);
    }
}

BOOST_AUTO_TEST_CASE(query_values_and_session_keys) {
    BOOST_TEST(ui::query_value("/ws?t=abc&s=def", "s") == "def");
    BOOST_TEST(ui::query_value("/ws?t=abc&s=def", "t") == "abc");
    BOOST_TEST(ui::query_value("/ws?ts=abc", "s").empty());
    BOOST_TEST(ui::query_value("/ws", "s").empty());
    BOOST_TEST(ui::is_session_key(std::string(32, 'a')));
    BOOST_TEST(!ui::is_session_key(std::string(31, 'a')));
    BOOST_TEST(!ui::is_session_key(std::string(32, 'A')));
    BOOST_TEST(!ui::is_session_key(""));
    BOOST_TEST(ui::is_header_name("X-Forwarded-User"));
    BOOST_TEST(!ui::is_header_name("X User"));
    BOOST_TEST(!ui::is_header_name(""));
}

BOOST_AUTO_TEST_CASE(widget_names_have_a_package_prefix) {
    BOOST_TEST(ui::is_widget_name("maui/board"));
    BOOST_TEST(ui::is_widget_name("my-pkg/data_grid2"));
    for (const char* bad : {"board", "/board", "maui/", "a/b/c", "maui/../x", "maui/bo ard", ""}) {
        BOOST_TEST(!ui::is_widget_name(bad), bad);
    }
}

BOOST_AUTO_TEST_CASE(open_rejects_non_local_urls) {
    Values v;
    BuiltinEnvironment env;
    ui::register_ui_primitives(env, v.heap, v.intern);
    auto idx = env.lookup("%ui-open");
    BOOST_REQUIRE(idx.has_value());
    const std::vector<LispVal> args{v.str("https://example.com/")};
    auto r = env.specs()[*idx].func(args);
    BOOST_TEST(!r.has_value());

    // A loopback prefix is not enough: nothing that could escape the
    // browser launcher's shell quoting gets through.
    const std::vector<LispVal> injected{v.str("http://127.0.0.1:1/\"&calc&\"")};
    BOOST_TEST(!env.specs()[*idx].func(injected).has_value());
}

BOOST_AUTO_TEST_CASE(ui_host_validation) {
    BOOST_TEST(ui::validate_ui_host("127.0.0.1").value() == "127.0.0.1");
    BOOST_TEST(ui::validate_ui_host("my-machine.local").value() == "my-machine.local");
    BOOST_TEST(ui::validate_ui_host("192.168.1.20").value() == "192.168.1.20");
    BOOST_TEST(ui::validate_ui_host("[fe80::1]").value() == "fe80::1");
    BOOST_TEST(ui::validate_ui_host("::1").value() == "::1");

    BOOST_TEST(!ui::validate_ui_host("").has_value());
    BOOST_TEST(!ui::validate_ui_host("0.0.0.0").has_value());
    BOOST_TEST(!ui::validate_ui_host("::").has_value());
    BOOST_TEST(!ui::validate_ui_host("host name").has_value());
    BOOST_TEST(!ui::validate_ui_host("host'$(x)").has_value());
    BOOST_TEST(!ui::validate_ui_host("-x").has_value());
    BOOST_TEST(!ui::validate_ui_host(std::string(300, 'a')).has_value());

    BOOST_TEST(ui::is_loopback_host("127.0.0.1"));
    BOOST_TEST(ui::is_loopback_host("localhost"));
    BOOST_TEST(ui::is_loopback_host("::1"));
    BOOST_TEST(!ui::is_loopback_host("192.168.1.20"));
    BOOST_TEST(!ui::is_loopback_host("my-machine"));

    BOOST_TEST(ui::url_host("my-machine") == "my-machine");
    BOOST_TEST(ui::url_host("fe80::1") == "[fe80::1]");
}

BOOST_AUTO_TEST_CASE(window_reports_unavailable_without_window_support) {
    Values v;
    BuiltinEnvironment env;
    ui::register_ui_primitives(env, v.heap, v.intern);
    auto idx = env.lookup("%ui-window");
    BOOST_REQUIRE(idx.has_value());
    // eta_core_test does not link the native window (ui_window.cpp), so the
    // hook is empty and std.ui falls back to the browser.
    const auto saved = ui::window_hooks();
    ui::window_hooks() = {};
    const std::vector<LispVal> ok_args{v.str("http://127.0.0.1:1234/?t=x"), v.str("App"), v.fix(800), v.fix(600)};
    auto r = env.specs()[*idx].func(ok_args);
    BOOST_REQUIRE(r.has_value());
    BOOST_TEST(*r == False);

    // With a hook installed the primitive delegates to it.
    static std::string seen_url;
    static int seen_w = 0;
    ui::window_hooks().open = [](const std::string& url, const std::string&, int w, int) {
        seen_url = url;
        seen_w = w;
        return true;
    };
    auto r2 = env.specs()[*idx].func(ok_args);
    BOOST_REQUIRE(r2.has_value());
    BOOST_TEST(*r2 == True);
    BOOST_TEST(seen_url == "http://127.0.0.1:1234/?t=x");
    BOOST_TEST(seen_w == 800);

    const std::vector<LispVal> bad_args{v.str("https://example.com"), v.str("App"), v.fix(800), v.fix(600)};
    BOOST_TEST(!env.specs()[*idx].func(bad_args).has_value());
    ui::window_hooks() = saved;
}

BOOST_AUTO_TEST_SUITE_END()

// ===========================================================================

BOOST_AUTO_TEST_SUITE(ui_server_tests)

BOOST_AUTO_TEST_CASE(serves_files_and_speaks_the_protocol) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();

    auto url = server.start("eta.tests.ui", home.web);
    BOOST_REQUIRE_MESSAGE(url.has_value(), (url ? std::string{} : url.error()));
    const auto parsed = parse_url(*url);
    BOOST_TEST(parsed.token.size() == 32u);
    BOOST_TEST(fs::exists(home.root / "config" / "eta" / "ui" / "eta.tests.ui.url"));

    // Static files, SPA fallback and 404s.
    int status = 0;
    auto index = http_get(parsed.port, "/?t=" + parsed.token, &status);
    BOOST_REQUIRE(index.has_value());
    BOOST_TEST(status == 200);
    BOOST_TEST(index->find("eta-ui-test") != std::string::npos);
    auto js = http_get(parsed.port, "/assets/app.js", &status);
    BOOST_REQUIRE(js.has_value());
    BOOST_TEST(status == 200);
    http_get(parsed.port, "/assets/missing.js", &status);
    BOOST_TEST(status == 404);
    http_get(parsed.port, "/some/route", &status);
    BOOST_TEST(status == 200);  // falls back to index.html

    // Retained snapshot before any client connects.
    Values v;
    ui::detail::FrameWriter w(v.heap, v.intern);
    BOOST_REQUIRE(w.write(v.call("hash-map", {v.str("type"), v.str("render"), v.str("rev"), v.fix(1)})).has_value());
    BOOST_TEST(server.broadcast(w.finish(), true) == 0u);

    // Wrong token: closed without delivering anything.
    {
        WsClient bad(parsed.port, "?t=deadbeef");
        if (bad.connected()) BOOST_TEST(!bad.read_frame().has_value());
    }

    WsClient client(parsed.port, "?t=" + parsed.token);
    BOOST_REQUIRE(client.connected());
    BOOST_TEST(recv_until("\"type\":\"connected\"").has_value());
    BOOST_TEST(server.client_count() == 1u);

    // The retained frame is replayed on connect.
    auto first = client.read_frame();
    BOOST_REQUIRE(first.has_value());
    BOOST_TEST(decode(*first).body()["type"].as_string() == "render");

    // Broadcast with a binary buffer reaches the client intact.
    std::vector<LispVal> xs;
    for (int i = 0; i < 1000; ++i) xs.push_back(v.flo(i * 0.001));
    ui::detail::FrameWriter w2(v.heap, v.intern);
    BOOST_REQUIRE(w2.write(v.call("hash-map", {v.str("xs"), v.vec(xs)})).has_value());
    BOOST_TEST(server.broadcast(w2.finish(), false) == 1u);
    auto second = client.read_frame();
    BOOST_REQUIRE(second.has_value());
    auto f2 = decode(*second);
    auto buf = f2.buffer(static_cast<std::size_t>(f2.body()["xs"]["$buf"].as_int()));
    BOOST_REQUIRE_EQUAL(buf.size(), 1000u);
    BOOST_TEST(buf[999] == 0.999);

    // Client -> server messages arrive in the inbox.
    BOOST_REQUIRE(client.send_json("{\"type\":\"event\",\"h\":\"r/0#on-click\",\"data\":{}}"));
    auto event = recv_until("\"type\":\"event\"");
    BOOST_REQUIRE(event.has_value());
    BOOST_TEST(event->find("r/0#on-click") != std::string::npos);

    server.stop();
    BOOST_TEST(!server.running());
}

BOOST_AUTO_TEST_CASE(files_outside_the_web_folder_are_not_served) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();
    const auto outside = home.root / "private.txt";
    std::ofstream(outside) << "private-marker";

    auto url = server.start("eta.tests.outside", home.web);
    BOOST_REQUIRE(url.has_value());
    const int port = parse_url(*url).port;
    for (const std::string& path : {"/" + outside.generic_string(),
                                    "//" + outside.generic_string(),
                                    std::string("/../private.txt"),
                                    std::string("/assets/../../private.txt")}) {
        int status = 0;
        const auto body = http_get(port, path, &status);
        BOOST_TEST((!body || body->find("private-marker") == std::string::npos), path);
    }
    server.stop();
}

BOOST_AUTO_TEST_CASE(a_registered_widget_is_served_with_its_assets_only) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();
    const auto folder = home.root / "board";
    fs::create_directories(folder / "img");
    std::ofstream(folder / "board.js") << "export default () => {};";
    std::ofstream(folder / "img" / "king.svg") << "<svg/>";
    std::ofstream(folder / "settings.json") << "{\"key\":\"private-marker\"}";
    std::ofstream(home.root / "other.js") << "private-marker";

    BOOST_REQUIRE(server.add_widget("demo/board", folder / "board.js").has_value());
    BOOST_TEST(!server.add_widget("board", folder / "board.js").has_value());
    BOOST_TEST(!server.add_widget("demo/board", folder / "missing.js").has_value());
    BOOST_TEST(!server.add_widget("demo/board", folder / "settings.json").has_value());

    auto url = server.start("eta.tests.widget", home.web);
    BOOST_REQUIRE(url.has_value());
    const int port = parse_url(*url).port;
    int status = 0;
    const auto script = http_get(port, "/widgets/demo/board/", &status);
    BOOST_TEST(status == 200);
    BOOST_REQUIRE(script.has_value());
    BOOST_TEST(script->find("export default") != std::string::npos);
    const auto image = http_get(port, "/widgets/demo/board/img/king.svg", &status);
    BOOST_TEST(status == 200);
    BOOST_REQUIRE(image.has_value());
    BOOST_TEST(*image == "<svg/>");

    for (const std::string& path : {std::string("/widgets/demo/board/settings.json"),
                                    std::string("/widgets/demo/board/../other.js"),
                                    "/widgets/demo/board/" + (home.root / "other.js").generic_string(),
                                    std::string("/widgets/demo/clock/"),
                                    std::string("/widgets/demo")}) {
        const auto body = http_get(port, path, &status);
        BOOST_TEST((!body || body->find("private-marker") == std::string::npos), path);
        BOOST_TEST(status != 200, path);
    }
    server.stop();
}

// A browser asks for /favicon.ico, which is not there, and then for the
// page's scripts over the same connection. With nng 2.1.0's error page, every
// response after the 404 was a status page instead of the file
// (https://github.com/nanomsg/nng/issues/2463).
BOOST_AUTO_TEST_CASE(a_missing_file_does_not_spoil_the_files_after_it) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();
    const auto folder = home.root / "board";
    fs::create_directories(folder);
    std::ofstream(folder / "board.js") << "export default () => {};";
    BOOST_REQUIRE(server.add_widget("demo/board", folder / "board.js").has_value());

    auto url = server.start("eta.tests.missing", home.web);
    BOOST_REQUIRE(url.has_value());
    const auto replies = http_get_each(parse_url(*url).port,
        {"/favicon.ico", "/widgets/demo/board/", "/assets/missing.js", "/assets/app.js"});
    BOOST_TEST(replies[0].status == 404);
    BOOST_TEST(replies[1].status == 200);
    BOOST_REQUIRE(replies[1].body.has_value());
    BOOST_TEST(replies[1].body->find("export default") != std::string::npos);
    BOOST_TEST(replies[2].status == 404);
    BOOST_TEST(replies[3].status == 200);
    BOOST_REQUIRE(replies[3].body.has_value());
    BOOST_TEST(replies[3].body->find("<h1>") == std::string::npos);
    server.stop();
}

BOOST_AUTO_TEST_CASE(rerun_reuses_port_and_token) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();

    auto first = server.start("eta.tests.rerun", home.web);
    BOOST_REQUIRE(first.has_value());
    server.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    auto second = server.start("eta.tests.rerun", home.web);
    BOOST_REQUIRE(second.has_value());
    BOOST_TEST(*first == *second);
    server.stop();
}

BOOST_AUTO_TEST_CASE(takeover_request_reaches_previous_run) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();

    auto url = server.start("eta.tests.takeover", home.web);
    BOOST_REQUIRE(url.has_value());
    const auto parsed = parse_url(*url);
    BOOST_TEST(ui::request_previous_run_quit("127.0.0.1", parsed.port, parsed.token));
    BOOST_TEST(recv_until("\"type\":\"quit\"").has_value());
    server.stop();
}

BOOST_AUTO_TEST_CASE(default_host_is_loopback) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();

    auto url = server.start("eta.tests.host", home.web);
    BOOST_REQUIRE(url.has_value());
    BOOST_TEST(url->starts_with("http://127.0.0.1:"));
    auto session = ui::read_text_file(home.root / "config" / "eta" / "ui" / "eta.tests.host.session");
    BOOST_REQUIRE(session.has_value());
    BOOST_TEST(session->find(" 127.0.0.1") != std::string::npos);
    server.stop();
}

BOOST_AUTO_TEST_CASE(explicit_host_is_used_in_the_url) {
    TempUiHome home;
    ScopedEnv host("ETA_UI_HOST", "127.0.0.1");
    auto& server = ui::UiServer::instance();
    server.stop();

    auto url = server.start("eta.tests.host-explicit", home.web);
    BOOST_REQUIRE_MESSAGE(url.has_value(), (url ? std::string{} : url.error()));
    BOOST_TEST(url->starts_with("http://127.0.0.1:"));
    const auto parsed = parse_url(*url);
    int status = 0;
    BOOST_TEST(http_get(parsed.port, "/?t=" + parsed.token, &status).has_value());
    BOOST_TEST(status == 200);
    server.stop();
}

BOOST_AUTO_TEST_CASE(invalid_host_fails_to_start) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();
    for (const char* bad : {"evil\"&calc", "0.0.0.0", "::", "-host", "a b"}) {
        ScopedEnv host("ETA_UI_HOST", bad);
        auto url = server.start("eta.tests.host-bad", home.web);
        BOOST_TEST(!url.has_value(), "accepted ETA_UI_HOST=" << bad);
        BOOST_TEST(!server.running());
    }
}

BOOST_AUTO_TEST_CASE(session_from_another_host_is_not_taken_over) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();
    const auto dir = home.root / "config" / "eta" / "ui";
    const std::string stale_token(32, 'a');

    // A session written by a run on another host: neither its port nor its
    // token is reused.
    BOOST_REQUIRE(ui::write_text_file(dir / "eta.tests.host-other.session",
                                      "45678 " + stale_token + " 10.0.0.1\n"));
    auto url = server.start("eta.tests.host-other", home.web);
    BOOST_REQUIRE(url.has_value());
    BOOST_TEST(parse_url(*url).token != stale_token);
    server.stop();
}

BOOST_AUTO_TEST_CASE(legacy_session_without_host_is_loopback) {
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    server.stop();
    const auto dir = home.root / "config" / "eta" / "ui";
    const std::string old_token(32, 'b');

    // Files written before the host was recorded ("<port> <token>") still
    // hand over to a loopback run.
    BOOST_REQUIRE(ui::write_text_file(dir / "eta.tests.host-legacy.session",
                                      "0 " + old_token + "\n"));
    auto url = server.start("eta.tests.host-legacy", home.web);
    BOOST_REQUIRE(url.has_value());
    BOOST_TEST(parse_url(*url).token == old_token);
    server.stop();
}

BOOST_AUTO_TEST_CASE(recv_times_out_with_nothing_queued) {
    auto& server = ui::UiServer::instance();
    while (server.recv(0)) {}
    const auto t0 = std::chrono::steady_clock::now();
    BOOST_TEST(!server.recv(50).has_value());
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    BOOST_TEST(waited >= 40);
}

BOOST_AUTO_TEST_SUITE_END()

// ===========================================================================

/// ui:serve: each browser has a session of its own.
BOOST_AUTO_TEST_SUITE(ui_session_tests)

namespace {

const std::string kKeyA(32, 'a');
const std::string kKeyB(32, 'b');

struct SessionServer {
    TempUiHome home;
    ui::UiServer& server = ui::UiServer::instance();
    ParsedUrl at;

    explicit SessionServer(ui::ServeOptions options = {}) {
        server.stop();
        auto url = server.start("eta.tests.sessions", home.web, std::move(options));
        BOOST_REQUIRE_MESSAGE(url.has_value(), (url ? std::string{} : url.error()));
        at = parse_url(*url);
    }
    ~SessionServer() { server.stop(); }

    [[nodiscard]] std::string query(const std::string& key) const {
        return "?t=" + at.token + "&s=" + key;
    }

    /// The next session with something new.
    std::uint64_t next() {
        const auto id = server.next_ready(5000);
        BOOST_REQUIRE_GT(id, 0);
        return static_cast<std::uint64_t>(id);
    }

    bool wait(const std::function<bool()>& done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done()) {
            if (std::chrono::steady_clock::now() > end) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }

    std::string event(std::uint64_t id) {
        std::optional<std::string> got;
        BOOST_REQUIRE(wait([&] { got = server.session_recv(id); return got.has_value(); }));
        return *got;
    }
};

std::string type_of(const std::optional<std::string>& frame) {
    BOOST_REQUIRE(frame.has_value());
    return decode(*frame).body()["type"].as_string();
}

std::string text_of(const std::optional<std::string>& frame) {
    BOOST_REQUIRE(frame.has_value());
    return decode(*frame).body()["message"].as_string();
}

}  // namespace

BOOST_AUTO_TEST_CASE(each_browser_has_its_own_events_and_pages) {
    SessionServer s;
    WsClient a(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(a.connected());
    const auto sa = s.next();
    WsClient b(s.at.port, s.query(kKeyB));
    BOOST_REQUIRE(b.connected());
    const auto sb = s.next();
    BOOST_TEST(sa != sb);
    BOOST_TEST(s.server.session_count() == 2u);

    // "quit" is only another message here: nothing stops.
    BOOST_REQUIRE(a.send_json("{\"type\":\"quit\"}"));
    BOOST_REQUIRE(b.send_json("{\"type\":\"event\",\"h\":\"b\"}"));
    BOOST_TEST(s.event(sa).find("quit") != std::string::npos);
    BOOST_TEST(s.event(sb).find("\"b\"") != std::string::npos);
    BOOST_TEST(!s.server.session_recv(sa).has_value());
    BOOST_TEST(s.server.running());

    BOOST_TEST(s.server.session_send(sa, ui::make_notice("page", "for a"), true));
    BOOST_TEST(s.server.session_send(sb, ui::make_notice("page", "for b"), true));
    BOOST_TEST(text_of(a.read_frame()) == "for a");
    BOOST_TEST(text_of(b.read_frame()) == "for b");
}

BOOST_AUTO_TEST_CASE(a_session_needs_a_token_and_a_key) {
    SessionServer s;
    for (const std::string& query : {"?t=" + s.at.token, "?t=" + s.at.token + "&s=short",
                                     "?t=deadbeef&s=" + kKeyA}) {
        WsClient client(s.at.port, query);
        if (client.connected()) BOOST_TEST(!client.read_frame().has_value(), query);
    }
    BOOST_TEST(s.server.session_count() == 0u);
}

BOOST_AUTO_TEST_CASE(a_reload_finds_its_session_and_page) {
    SessionServer s;
    std::uint64_t id = 0;
    {
        WsClient first(s.at.port, s.query(kKeyA));
        BOOST_REQUIRE(first.connected());
        id = s.next();
        BOOST_TEST(s.server.session_away_ms(id).value() == 0);
        BOOST_TEST(s.server.session_send(id, ui::make_notice("page", "old"), true));
        BOOST_TEST(text_of(first.read_frame()) == "old");
        // While it has a browser it does not end as one that was left.
        BOOST_TEST(!s.server.session_end(id, "", 1));
    }
    BOOST_REQUIRE(s.wait([&] { return s.server.session_away_ms(id).value() > 0; }));
    BOOST_TEST(s.server.session_send(id, ui::make_notice("page", "new"), true));

    WsClient again(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(again.connected());
    BOOST_TEST(text_of(again.read_frame()) == "new");
    BOOST_TEST(s.server.session_count() == 1u);
    BOOST_TEST(s.server.session_away_ms(id).value() == 0);
}

BOOST_AUTO_TEST_CASE(browsers_that_leave_at_once_are_noticed) {
    SessionServer s;
    constexpr int kBrowsers = 60;
    for (int i = 0; i < kBrowsers; ++i) {
        std::string key(32, '0');
        key[0] = static_cast<char>('a' + i / 10);
        key[1] = static_cast<char>('0' + i % 10);
        WsClient client(s.at.port, s.query(key));
        BOOST_REQUIRE(client.connected());
        // The close comes right behind a message, while the server handles it.
        BOOST_REQUIRE(client.send_json("{\"type\":\"event\"}"));
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while (s.server.client_count() != 0 && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    BOOST_TEST(s.server.client_count() == 0u);
}

BOOST_AUTO_TEST_CASE(a_quiet_browser_stays_connected) {
    SessionServer s;
    WsClient client(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(client.connected());
    const auto id = s.next();
    std::this_thread::sleep_for(std::chrono::milliseconds(ui::UiServer::kQuietMs + 1000));
    BOOST_TEST(type_of(client.read_frame()) == "ping");
    BOOST_TEST(s.server.session_away_ms(id).value() == 0);
    BOOST_REQUIRE(client.send_json("{\"type\":\"event\"}"));
    BOOST_TEST(s.event(id).find("event") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(an_ended_session_tells_its_browser_and_closes) {
    SessionServer s;
    WsClient client(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(client.connected());
    const auto id = s.next();
    BOOST_TEST(s.server.session_end(id, "because", 0));
    const auto frame = client.read_frame();
    BOOST_TEST(type_of(frame) == "ended");
    BOOST_TEST(text_of(frame) == "because");
    BOOST_TEST(!client.read_frame().has_value());
    BOOST_TEST(!s.server.session_away_ms(id).has_value());
    BOOST_TEST(!s.server.session_send(id, ui::make_notice("page", "x"), true));
    BOOST_TEST(!s.server.session_end(id, "", 0));
}

BOOST_AUTO_TEST_CASE(a_full_app_turns_browsers_away) {
    ui::ServeOptions options;
    options.max_sessions = 1;
    SessionServer s(options);
    WsClient first(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(first.connected());
    const auto id = s.next();
    {
        WsClient second(s.at.port, s.query(kKeyB));
        BOOST_REQUIRE(second.connected());
        BOOST_TEST(type_of(second.read_frame()) == "busy");
        BOOST_TEST(!second.read_frame().has_value());
    }
    BOOST_TEST(s.server.session_end(id, "", 0));
    WsClient third(s.at.port, s.query(kKeyB));
    BOOST_REQUIRE(third.connected());
    BOOST_TEST(s.next() != id);
    BOOST_TEST(s.server.session_count() == 1u);
}

BOOST_AUTO_TEST_CASE(a_slow_browser_skips_pages) {
    SessionServer s;
    WsClient client(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(client.connected());
    const auto id = s.next();
    constexpr int kPages = 200;
    const std::string padding(1 << 19, 'x');
    for (int i = 1; i <= kPages; ++i) {
        const auto type = i == kPages ? std::string("last") : std::string("page");
        BOOST_REQUIRE(s.server.session_send(id, ui::make_notice(type, padding), true));
    }
    // It has read nothing yet. Most pages were replaced before they were sent.
    int received = 0;
    std::string type;
    while (type != "last" && received <= kPages) {
        type = type_of(client.read_frame());
        ++received;
    }
    BOOST_TEST(type == "last");
    BOOST_TEST(received < kPages / 2);
}

BOOST_AUTO_TEST_CASE(waiting_events_are_limited) {
    SessionServer s;
    WsClient client(s.at.port, s.query(kKeyA));
    BOOST_REQUIRE(client.connected());
    const auto id = s.next();
    const int sent = static_cast<int>(ui::UiServer::kMaxQueuedEvents) + 100;
    for (int i = 0; i < sent; ++i) BOOST_REQUIRE(client.send_json("{\"n\":" + std::to_string(i) + "}"));
    // All of them have arrived when the last one has; it is the one kept.
    std::string last;
    int kept = 0;
    const std::string want = "{\"n\":" + std::to_string(sent - 1) + "}";
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    while (last != want) {
        last = s.event(id);
        ++kept;
    }
    BOOST_TEST(kept <= static_cast<int>(ui::UiServer::kMaxQueuedEvents));
}

BOOST_AUTO_TEST_CASE(another_person_never_gets_the_session) {
    ui::ServeOptions options;
    options.user_header = "X-Test-User";
    SessionServer s(options);
    std::uint64_t ann = 0;
    {
        WsClient client(s.at.port, s.query(kKeyA), {{"X-Test-User", "ann"}});
        BOOST_REQUIRE(client.connected());
        ann = s.next();
        BOOST_TEST(s.server.session_user(ann).value() == "ann");
        BOOST_TEST(s.server.session_send(ann, ui::make_notice("page", "ann's"), true));
        BOOST_TEST(text_of(client.read_frame()) == "ann's");
    }
    WsClient bob(s.at.port, s.query(kKeyA), {{"X-Test-User", "bob"}});
    BOOST_REQUIRE(bob.connected());
    BOOST_REQUIRE(s.wait([&] { return !s.server.session_away_ms(ann).has_value(); }));
    std::uint64_t id = ann;
    while (id == ann) id = s.next();
    BOOST_TEST(s.server.session_user(id).value() == "bob");
    BOOST_TEST(s.server.session_send(id, ui::make_notice("page", "bob's"), true));
    BOOST_TEST(text_of(bob.read_frame()) == "bob's");
}

BOOST_AUTO_TEST_CASE(a_fixed_port_is_used_or_refused) {
    int port = 0;
    {
        SessionServer s;
        port = s.at.port;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ui::ServeOptions options;
    options.port = port;
    {
        SessionServer s(options);
        BOOST_TEST(s.at.port == port);
        // One app at a time.
        BOOST_TEST(!s.server.start("eta.tests.second", s.home.web, options).has_value());
        BOOST_TEST(!s.server.start("eta.tests.second", s.home.web).has_value());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    nng_stream_listener* taken = nullptr;
    const std::string url = "tcp://127.0.0.1:" + std::to_string(port);
    BOOST_REQUIRE_EQUAL(nng_stream_listener_alloc(&taken, url.c_str()), 0);
    BOOST_REQUIRE_EQUAL(nng_stream_listener_listen(taken), 0);
    TempUiHome home;
    auto& server = ui::UiServer::instance();
    BOOST_TEST(!server.start("eta.tests.sessions", home.web, options).has_value());
    BOOST_TEST(!server.running());
    BOOST_TEST(!server.serving());
    nng_stream_listener_close(taken);
    nng_stream_listener_free(taken);
}

BOOST_AUTO_TEST_CASE(stopping_releases_whoever_waits) {
    SessionServer s;
    std::int64_t got = -2;
    std::thread waiting([&] { got = s.server.next_ready(30000); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    s.server.stop();
    waiting.join();
    BOOST_TEST(got == ui::UiServer::kStopped);
}

BOOST_AUTO_TEST_SUITE_END()
