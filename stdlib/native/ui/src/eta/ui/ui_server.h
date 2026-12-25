#pragma once

/**
 * @file ui_server.h
 * @brief HTTP + WebSocket server for the Eta visual environment.
 *
 * Binds to 127.0.0.1 unless $ETA_UI_HOST (`etai --ui-host`) names another
 * host name or address of this machine.
 *
 * The Eta process serves its own front end:
 *   - HTTP  GET /...        static files of the front-end bundle (web root)
 *   - HTTP  GET /widgets/<package>/<name>/...  a package's own element
 *   - WS    /ws?t=<token>   the Eta UI protocol
 *
 * Built on the NNG already linked into the runtime: an `nng_stream_listener`
 * on a `ws://` URL gives plain WebSocket streams, and the HTTP server that
 * NNG creates for that listener is reused (same host:port) for the static
 * file handler.
 *
 * NNG's stream mode sends every message as a binary frame and does not keep
 * frame boundaries on receive, so the protocol carries its own framing:
 *
 *   server -> client:  [u32 total][u32 json_len][json (space padded)][buffers]
 *   client -> server:  [u32 json_len][json]
 *
 * All integers are little-endian. `total` counts every byte after itself.
 * The JSON header is padded so that buffers start on an 8-byte boundary
 * (relative to the start of the frame), letting the browser view them as
 * Float64Array without copying.
 *
 * Two ways to serve:
 *   - shared (ui:run): one inbox, and every frame goes to every client.
 *   - sessions (ui:serve): each browser tab sends a random key (`&s=<32 hex>`)
 *     and gets a session with its own events and its own page. The key finds
 *     the session again after a reload. An actor owns each session.
 *
 * The server is a process-wide singleton that is deliberately never
 * destroyed: NNG callbacks may still be running during static destruction.
 */

#include <nng/nng.h>
#include <nng/http.h>

#include <eta/runtime/nng_init.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace eta::ui {

namespace fs = std::filesystem;

using Frame = std::shared_ptr<const std::string>;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

inline void put_u32_le(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>(v & 0xFFu));
    out.push_back(static_cast<char>((v >> 8) & 0xFFu));
    out.push_back(static_cast<char>((v >> 16) & 0xFFu));
    out.push_back(static_cast<char>((v >> 24) & 0xFFu));
}

inline std::uint32_t get_u32_le(const char* p) {
    const auto* u = reinterpret_cast<const unsigned char*>(p);
    return static_cast<std::uint32_t>(u[0])
         | (static_cast<std::uint32_t>(u[1]) << 8)
         | (static_cast<std::uint32_t>(u[2]) << 16)
         | (static_cast<std::uint32_t>(u[3]) << 24);
}

/// Build a server->client frame from a JSON header and concatenated buffers.
/// `buffers` must already be laid out with 8-byte aligned offsets.
inline Frame make_frame(std::string json, const std::string& buffers) {
    // Header bytes before buffers: 4 (total) + 4 (json_len) + json.
    while ((8 + json.size()) % 8 != 0) json.push_back(' ');
    std::string out;
    out.reserve(8 + json.size() + buffers.size());
    put_u32_le(out, static_cast<std::uint32_t>(4 + json.size() + buffers.size()));
    put_u32_le(out, static_cast<std::uint32_t>(json.size()));
    out.append(json);
    out.append(buffers);
    return std::make_shared<const std::string>(std::move(out));
}

inline std::string json_quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(ch);
                }
        }
    }
    out.push_back('"');
    return out;
}

inline std::string random_hex(std::size_t bytes) {
    std::random_device rd;
    std::string out;
    out.reserve(bytes * 2);
    static constexpr char kHex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes; ++i) {
        const auto b = static_cast<unsigned>(rd() & 0xFFu);
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

/// Per-user configuration directory for the UI: %APPDATA%\eta\ui or
/// $XDG_CONFIG_HOME/eta/ui (falling back to ~/.config/eta/ui).
inline fs::path ui_config_dir() {
#ifdef _WIN32
    if (const char* appdata = std::getenv("APPDATA"); appdata && *appdata) {
        return fs::path(appdata) / "eta" / "ui";
    }
#endif
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return fs::path(xdg) / "eta" / "ui";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return fs::path(home) / ".config" / "eta" / "ui";
    }
    return fs::temp_directory_path() / "eta" / "ui";
}

/// Restrict an app id to characters that are safe in a file name.
inline std::string sanitize_app_id(std::string_view id) {
    std::string out;
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                     || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        out.push_back(ok ? c : '_');
    }
    if (out.empty()) out = "app";
    return out;
}

/// Default address the UI server binds to.
inline constexpr std::string_view kLoopbackHost = "127.0.0.1";

/**
 * @brief Validate a host name or IP literal for the UI server.
 *
 * Accepts a DNS name (letters, digits, '-' and '.'), an IPv4 literal, or an
 * IPv6 literal (optionally in brackets). Wildcard addresses are rejected:
 * the server must advertise a URL a browser can open, and `0.0.0.0` is not
 * one. The character set is deliberately narrow because the host ends up in
 * a URL that is passed to the platform's browser launcher (a shell).
 *
 * @return the host without brackets, or an error message.
 */
inline std::expected<std::string, std::string> validate_ui_host(std::string_view host) {
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    if (host.empty()) return std::unexpected(std::string("ui host is empty"));
    if (host.size() > 253) return std::unexpected(std::string("ui host is too long"));

    const bool ipv6 = host.find(':') != std::string_view::npos;
    for (const char c : host) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        const bool ok = ipv6
            ? (hex || c == ':' || c == '.')
            : ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
               || c == '-' || c == '.');
        if (!ok) {
            return std::unexpected("ui host '" + std::string(host)
                                   + "' contains characters not allowed in a host name or IP address");
        }
    }
    if (!ipv6 && (host.front() == '-' || host.front() == '.' || host.back() == '-')) {
        return std::unexpected("ui host '" + std::string(host) + "' is not a valid host name");
    }
    if (host == "0.0.0.0" || host == "::" || host == "0:0:0:0:0:0:0:0") {
        return std::unexpected("ui host '" + std::string(host)
                               + "' is a wildcard address; give this machine's host name or IP instead");
    }
    return std::string(host);
}

/// True for 127.0.0.0/8, ::1 and "localhost".
inline bool is_loopback_host(std::string_view host) {
    if (host == "localhost" || host == "::1" || host == "0:0:0:0:0:0:0:1") return true;
    return host.starts_with("127.");
}

/// The host as it appears in a URL (IPv6 literals in brackets).
inline std::string url_host(std::string_view host) {
    if (host.find(':') != std::string_view::npos) return "[" + std::string(host) + "]";
    return std::string(host);
}

/// The host the UI server should bind to: $ETA_UI_HOST if set (and valid),
/// else 127.0.0.1. Set by `etai --ui-host`.
inline std::expected<std::string, std::string> configured_ui_host() {
    const char* v = std::getenv("ETA_UI_HOST");
    if (v == nullptr || *v == '\0') return std::string(kLoopbackHost);
    return validate_ui_host(v);
}

inline std::optional<std::string> read_text_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

inline bool write_text_file(const fs::path& p, std::string_view text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(out);
}

inline std::string_view mime_type_for(const fs::path& p) {
    const auto ext = p.extension().string();
    if (ext == ".html") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".json" || ext == ".map") return "application/json";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".woff2") return "font/woff2";
    if (ext == ".woff") return "font/woff";
    if (ext == ".ttf") return "font/ttf";
    if (ext == ".wasm") return "application/wasm";
    if (ext == ".txt") return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

/**
 * The part of a request path after its leading '/', as a path that stays
 * inside whatever folder it is appended to; nullopt if it would not. A drive
 * or root ("C:/x", "/x") must be refused, not just "..": appending one to a
 * folder replaces the folder.
 */
inline std::optional<fs::path> contained_path(std::string_view request) {
    if (request.find_first_of(":\\") != std::string_view::npos) return std::nullopt;
    if (request.find("..") != std::string_view::npos) return std::nullopt;
    fs::path rel = fs::path(request).lexically_normal();
    if (rel.has_root_path()) return std::nullopt;
    return rel;
}

/// "package/name": the type of an element that a package draws itself.
inline bool is_widget_name(std::string_view name) {
    const auto slash = name.find('/');
    if (slash == std::string_view::npos) return false;
    const auto part_ok = [](std::string_view part) {
        if (part.empty() || part.size() > 64) return false;
        return std::ranges::all_of(part, [](const char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                || c == '-' || c == '_';
        });
    };
    return part_ok(name.substr(0, slash)) && part_ok(name.substr(slash + 1));
}

/// Files a widget may load from its folder: scripts, styles, images, fonts.
/// Not data or text files, which a folder may hold for other reasons.
inline bool is_widget_asset(const fs::path& p) {
    const auto mime = mime_type_for(p);
    return mime.starts_with("text/javascript") || mime.starts_with("text/css")
        || mime.starts_with("image/") || mime.starts_with("font/") || mime == "application/wasm";
}

/// True if `url` uses only characters that can appear in a URL this server
/// produces (host, port, path, `?t=<hex>` and a `&theme=` style query). Used
/// to keep anything that could break out of the launcher's quoting away from
/// the shell.
inline bool is_shell_safe_url(std::string_view url) {
    for (const char c : url) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                     || c == ':' || c == '/' || c == '.' || c == '-' || c == '_' || c == '?'
                     || c == '=' || c == '&' || c == '[' || c == ']';
        if (!ok) return false;
    }
    return !url.empty();
}

/// The value of `name` in the query of `uri`, or an empty view.
inline std::string_view query_value(std::string_view uri, std::string_view name) {
    const auto q = uri.find('?');
    if (q == std::string_view::npos) return {};
    uri.remove_prefix(q + 1);
    while (!uri.empty()) {
        const auto amp = uri.find('&');
        const auto part = uri.substr(0, amp);
        if (part.size() > name.size() && part.starts_with(name) && part[name.size()] == '=') {
            return part.substr(name.size() + 1);
        }
        if (amp == std::string_view::npos) break;
        uri.remove_prefix(amp + 1);
    }
    return {};
}

/// A session key as the front end makes it: 32 lower-case hex digits.
inline bool is_session_key(std::string_view key) {
    return key.size() == 32 && std::ranges::all_of(key, [](const char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

/// An HTTP header name: letters, digits and '-'.
inline bool is_header_name(std::string_view name) {
    return !name.empty() && name.size() <= 64 && std::ranges::all_of(name, [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
    });
}

/// A message frame without buffers: {"type": type, "message": message}.
inline Frame make_notice(std::string_view type, std::string_view message) {
    return make_frame("{\"buffers\":[],\"body\":{\"type\":" + json_quote(type)
                      + ",\"message\":" + json_quote(message) + "}}", std::string{});
}

/// Open `url` with the platform's default browser. Returns false if the
/// launcher command could not be run.
inline bool open_in_browser(const std::string& url) {
    // Callers only pass URLs this server produced (validated host, port, hex
    // token; see is_shell_safe_url), so there are no shell metacharacters;
    // quote it anyway.
#ifdef _WIN32
    const std::string cmd = "start \"\" \"" + url + "\"";
#elif defined(__APPLE__)
    const std::string cmd = "open '" + url + "' >/dev/null 2>&1 &";
#else
    const std::string cmd = "xdg-open '" + url + "' >/dev/null 2>&1 &";
#endif
    return std::system(cmd.c_str()) == 0;
}

/// nng 2 returns both int and nng_err; the codes are the same.
inline const char* nng_text(int rv) { return nng_strerror(static_cast<nng_err>(rv)); }

/// Ask a previous run of the same app (listening on `host`:`port`, same
/// token) to quit, so this process can take over the port and the open page
/// reconnects. Returns true if the request was delivered.
inline bool request_previous_run_quit(std::string_view host, int port, const std::string& token) {
    const std::string url =
        "ws://" + url_host(host) + ":" + std::to_string(port) + "/ws?t=" + token;
    nng_stream_dialer* dialer = nullptr;
    if (nng_stream_dialer_alloc(&dialer, url.c_str()) != 0) return false;
    nng_aio* aio = nullptr;
    if (nng_aio_alloc(&aio, nullptr, nullptr) != 0) {
        nng_stream_dialer_free(dialer);
        return false;
    }
    nng_aio_set_timeout(aio, 1000);
    nng_stream_dialer_dial(dialer, aio);
    nng_aio_wait(aio);
    bool delivered = false;
    if (nng_aio_result(aio) == 0) {
        auto* stream = static_cast<nng_stream*>(nng_aio_get_output(aio, 0));
        const std::string body = "{\"type\":\"quit\"}";
        std::string msg;
        put_u32_le(msg, static_cast<std::uint32_t>(body.size()));
        msg += body;
        nng_iov iov{msg.data(), msg.size()};
        nng_aio_set_iov(aio, 1, &iov);
        nng_stream_send(stream, aio);
        nng_aio_wait(aio);
        delivered = nng_aio_result(aio) == 0;
        nng_stream_close(stream);
        nng_stream_free(stream);
    }
    nng_aio_free(aio);
    nng_stream_dialer_free(dialer);
    return delivered;
}

// ---------------------------------------------------------------------------
// Standalone window hooks
// ---------------------------------------------------------------------------

/**
 * Native window support is optional (WebView2 on Windows, built only into the
 * eta-ui sidecar on Windows). ui_window.cpp fills these hooks
 * at load time; when they are empty, `--ui window` falls back to a browser.
 */
struct WindowHooks {
    /// Open a window on `url` (non-blocking). Returns false if unavailable.
    bool (*open)(const std::string& url, const std::string& title, int width, int height) = nullptr;
    /// Close the window if one is open (safe from any thread).
    void (*close)() = nullptr;
};

inline WindowHooks& window_hooks() {
    static WindowHooks hooks;
    return hooks;
}

// ---------------------------------------------------------------------------
// UiServer
// ---------------------------------------------------------------------------

/// How ui:serve runs the server.
struct ServeOptions {
    /// 0: the port remembered for the app, or a random one.
    int port{0};
    std::size_t max_sessions{200};
    /// Request header that names the signed-in person, set by the proxy in
    /// front; empty for none.
    std::string user_header;
};

/// One browser tab of ui:serve.
struct Session {
    std::string key;
    std::string user;
    /// Its connection; 0 while the browser is away.
    std::uint64_t client{0};
    std::chrono::steady_clock::time_point away_since{};
    std::deque<std::string> events;
    std::size_t event_bytes{0};
    /// The newest page, for a browser that reconnects.
    Frame page;
};

/// A frame waiting to be sent to one client.
struct OutgoingFrame {
    Frame frame;
    bool page{false};
};

class UiServer {
public:
    /// A browser that says nothing for this long is sent a "ping" message,
    /// which the page ignores. NNG never completes a receive that starts just
    /// after the connection closed, but sending on it does fail, so this is
    /// what notices that the browser has gone.
    static constexpr nng_duration kQuietMs = 10000;

    /// Limits for each session, so that one browser cannot use up memory.
    static constexpr std::size_t kMaxSessionMessage = std::size_t{4} << 20;
    static constexpr std::size_t kMaxQueuedEvents = 512;
    static constexpr std::size_t kMaxQueuedEventBytes = std::size_t{8} << 20;
    static constexpr std::size_t kMaxQueuedFrames = 64;
    static constexpr nng_duration kSessionSendTimeoutMs = 60000;

    /// What next_ready() returns besides a session id.
    static constexpr std::int64_t kStopped = 0;
    static constexpr std::int64_t kNothingReady = -1;

    static UiServer& instance() {
        static UiServer* server = new UiServer();  // intentionally leaked
        return *server;
    }

    UiServer(const UiServer&) = delete;
    UiServer& operator=(const UiServer&) = delete;

    /**
     * @brief Start the server for `app_id` (idempotent while running).
     *
     * The port and token are remembered per app id in the UI config
     * directory, so a page left open from a previous run of the same app
     * reconnects to the new process. If the remembered port is busy, a
     * random one is used instead.
     *
     * With `serve`, each browser gets a session of its own. Then a previous
     * run is never asked to quit, and a busy fixed port is an error.
     *
     * @return the page URL (including the token).
     */
    std::expected<std::string, std::string> start(std::string_view app_id,
                                                  const fs::path& web_root,
                                                  std::optional<ServeOptions> serve = std::nullopt) {
        std::lock_guard lock(mu_);
        if (listener_ != nullptr) {
            if (serve || serve_) return std::unexpected(std::string("ui: an app is already running"));
            return url_;
        }
        if (serve) {
            if (serve->port < 0 || serve->port > 65535) {
                return std::unexpected(std::string("ui: the port must be between 1 and 65535"));
            }
            if (serve->max_sessions == 0) {
                return std::unexpected(std::string("ui: max-sessions must be at least 1"));
            }
            if (!serve->user_header.empty() && !is_header_name(serve->user_header)) {
                return std::unexpected("ui: not a header name: " + serve->user_header);
            }
        }

        auto host = configured_ui_host();
        if (!host) return std::unexpected("ui: " + host.error());
        const bool loopback = is_loopback_host(*host);

        web_root_ = web_root;
        app_id_ = sanitize_app_id(app_id);

        const auto session_path = ui_config_dir() / (app_id_ + ".session");
        int preferred_port = 0;
        std::string previous_token;
        if (auto text = read_text_file(session_path)) {
            // Format: "<port> <token> [<host>]"; files written before the host
            // was recorded are loopback sessions.
            std::istringstream ss(*text);
            int port = 0;
            std::string token;
            std::string previous_host;
            ss >> port >> token >> previous_host;
            if (previous_host.empty()) previous_host = std::string(kLoopbackHost);
            // Only take over a previous run that listened on the same host.
            if (previous_host == *host && token.size() == 32) {
                preferred_port = port;
                previous_token = token;
            }
        }
        if (loopback) {
            // Reuse the token so a page left open reconnects to this run.
            if (!previous_token.empty()) token_ = previous_token;
            if (token_.empty()) token_ = random_hex(16);
        } else {
            // Off loopback the token travels over plain HTTP on the network,
            // so never let one outlive the run that issued it. An open page
            // must be reloaded from the newly printed URL.
            token_ = random_hex(16);
        }

        std::mt19937 rng(std::random_device{}());
        std::uniform_int_distribution<int> dist(20000, 59999);

        if (const int r = eta::runtime::ensure_nng_initialized(); r != 0) {
            return std::unexpected(std::string("ui: nng: ") + nng_text(r));
        }
        const std::string listen_host = url_host(*host);
        int rv = NNG_EADDRINUSE;
        const auto try_listen = [this, &listen_host](int port) -> int {
            const std::string ws_url = "ws://" + listen_host + ":" + std::to_string(port) + "/ws";
            nng_stream_listener* l = nullptr;
            int r = nng_stream_listener_alloc(&l, ws_url.c_str());
            if (r != 0) return r;
            // Client messages are small; allow up to 16 MiB just in case.
            nng_stream_listener_set_size(l, NNG_OPT_WS_RECVMAXFRAME, static_cast<std::size_t>(16) << 20);
            r = nng_stream_listener_listen(l);
            if (r == 0) {
                listener_ = l;
            } else {
                nng_stream_listener_free(l);
            }
            return r;
        };

        int port = 0;
        if (serve && serve->port > 0) {
            port = serve->port;
            rv = try_listen(port);
            if (rv != 0) {
                return std::unexpected("ui: cannot listen on " + *host + " port "
                                       + std::to_string(port) + ": " + nng_text(rv));
            }
        } else if (preferred_port > 0) {
            port = preferred_port;
            rv = try_listen(port);
            if (rv == NNG_EADDRINUSE && !serve && request_previous_run_quit(*host, port, previous_token)) {
                // Give the previous run time to shut down and release the port.
                for (int i = 0; i < 30 && rv == NNG_EADDRINUSE; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    rv = try_listen(port);
                }
            }
        }
        for (int attempt = 0; listener_ == nullptr && attempt < 40; ++attempt) {
            port = dist(rng);
            rv = try_listen(port);
            if (rv != 0 && rv != NNG_EADDRINUSE && rv != NNG_EPERM) break;
        }
        if (listener_ == nullptr) {
            return std::unexpected("ui: cannot listen on " + *host + ": " + nng_text(rv));
        }
        port_ = port;

        // The ws listener created and started an HTTP server for this
        // host:port; holding the same URL returns that server.
        const std::string http_url = "http://" + listen_host + ":" + std::to_string(port_);
        nng_url* parsed = nullptr;
        if ((rv = nng_url_parse(&parsed, http_url.c_str())) != 0) {
            return fail_start(std::string("ui: bad url: ") + nng_text(rv));
        }
        rv = nng_http_server_hold(&http_, parsed);
        nng_url_free(parsed);
        if (rv != 0) return fail_start(std::string("ui: http server: ") + nng_text(rv));

        nng_http_handler* files = nullptr;
        if ((rv = nng_http_handler_alloc(&files, "/", &UiServer::on_http_file)) != 0) {
            return fail_start(std::string("ui: http handler: ") + nng_text(rv));
        }
        nng_http_handler_set_tree(files);
        nng_http_handler_set_data(files, this, nullptr);
        if ((rv = nng_http_server_add_handler(http_, files)) != 0) {
            nng_http_handler_free(files);
            return fail_start(std::string("ui: add handler: ") + nng_text(rv));
        }
        if ((rv = nng_http_server_start(http_)) != 0) {
            return fail_start(std::string("ui: http start: ") + nng_text(rv));
        }

        if ((rv = nng_aio_alloc(&accept_aio_, &UiServer::on_accept, this)) != 0) {
            return fail_start(std::string("ui: aio: ") + nng_text(rv));
        }
        // Before the first browser can be accepted.
        serve_ = std::move(serve);
        {
            std::lock_guard inbox_lock(inbox_mu_);
            ready_.clear();
            ready_ids_.clear();
            serving_ = serve_.has_value();
        }
        nng_stream_listener_accept(listener_, accept_aio_);

        url_ = http_url + "/?t=" + token_;
        write_text_file(session_path, std::to_string(port_) + " " + token_ + " " + *host + "\n");
        if (!loopback) {
            std::fprintf(stderr,
                         "eta-ui: listening on %s, not loopback. HTTP and WebSocket traffic is "
                         "unencrypted; use only on a trusted network.\n",
                         host->c_str());
        }
        // Discovery file for hosts such as the VS Code extension.
        write_text_file(ui_config_dir() / (app_id_ + ".url"), url_ + "\n");
        return url_;
    }

    [[nodiscard]] bool running() const {
        std::lock_guard lock(mu_);
        return listener_ != nullptr;
    }

    [[nodiscard]] std::string url() const {
        std::lock_guard lock(mu_);
        return url_;
    }

    [[nodiscard]] std::size_t client_count() const {
        std::lock_guard lock(mu_);
        return clients_.size();
    }

    /**
     * @brief Serve `script`, and the assets in its folder, as the element
     * type `name` ("package/name"). May be called before start(); the same
     * name again replaces the script.
     */
    std::expected<void, std::string> add_widget(const std::string& name, const fs::path& script) {
        if (!is_widget_name(name)) {
            return std::unexpected("widget name must be package/name (letters, digits, - and _): " + name);
        }
        /// path::string() throws on Windows for names outside the code page.
        const auto shown = [&script] {
            const auto utf8 = script.u8string();
            return std::string(utf8.begin(), utf8.end());
        };
        const auto ext = script.extension();
        if (ext != ".js" && ext != ".mjs") {
            return std::unexpected("widget script must be a .js or .mjs file: " + shown());
        }
        std::error_code ec;
        auto full = fs::absolute(script, ec);
        if (ec || !fs::is_regular_file(full, ec)) {
            return std::unexpected("widget script not found: " + shown());
        }
        std::lock_guard lock(mu_);
        widgets_.insert_or_assign(name, std::move(full));
        return {};
    }

    /// Whether each browser has a session of its own (ui:serve).
    [[nodiscard]] bool serving() const {
        std::lock_guard lock(mu_);
        return serve_.has_value();
    }

    [[nodiscard]] std::size_t session_count() const {
        std::lock_guard lock(mu_);
        return sessions_.size();
    }

    /// Wait up to `timeout_ms` for a session with something new: a browser
    /// that came or went, or an event. Returns its id, kNothingReady, or
    /// kStopped once the server has stopped.
    std::int64_t next_ready(std::int64_t timeout_ms) {
        std::unique_lock lock(inbox_mu_);
        inbox_cv_.wait_for(lock, std::chrono::milliseconds(std::max<std::int64_t>(0, timeout_ms)),
                           [this] { return !serving_ || !ready_.empty(); });
        if (!serving_) return kStopped;
        if (ready_.empty()) return kNothingReady;
        const auto id = ready_.front();
        ready_.pop_front();
        ready_ids_.erase(id);
        return static_cast<std::int64_t>(id);
    }

    /// The session's oldest event (JSON text), without waiting.
    std::optional<std::string> session_recv(std::uint64_t id) {
        std::lock_guard lock(mu_);
        const auto it = sessions_.find(id);
        if (it == sessions_.end() || it->second.events.empty()) return std::nullopt;
        std::string event = std::move(it->second.events.front());
        it->second.events.pop_front();
        it->second.event_bytes -= event.size();
        return event;
    }

    /// Send to the session's browser alone. A page is also kept, for when the
    /// browser reconnects; anything else is lost while it is away.
    /// Returns false if the session has ended.
    bool session_send(std::uint64_t id, const Frame& frame, bool page) {
        std::lock_guard lock(mu_);
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return false;
        if (page) it->second.page = frame;
        // Under mu_, so that a reconnecting browser cannot get pages out of order.
        if (const auto c = clients_.find(it->second.client); c != clients_.end()) {
            c->second->enqueue(frame, page);
        }
        return true;
    }

    /// How long the session has had no browser: 0 if it has one, otherwise at
    /// least 1 ms; nullopt if the session has ended.
    [[nodiscard]] std::optional<std::int64_t> session_away_ms(std::uint64_t id) const {
        std::lock_guard lock(mu_);
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return std::nullopt;
        return away_ms(it->second);
    }

    /// The person named by the user header, empty if none was sent; nullopt
    /// if the session has ended.
    [[nodiscard]] std::optional<std::string> session_user(std::uint64_t id) const {
        std::lock_guard lock(mu_);
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return std::nullopt;
        return it->second.user;
    }

    /// End a session, showing `reason` in its browser if it has one. With
    /// `min_away_ms` above 0, only if it has had no browser for that long:
    /// one that has just come back keeps its session. Returns whether it ended.
    bool session_end(std::uint64_t id, std::string_view reason, std::int64_t min_away_ms) {
        std::shared_ptr<Client> client;
        {
            std::lock_guard lock(mu_);
            const auto it = sessions_.find(id);
            if (it == sessions_.end()) return false;
            if (min_away_ms > 0 && away_ms(it->second) < min_away_ms) return false;
            client = remove_session_locked(it);
        }
        if (client) client->finish_with(make_notice("ended", reason));
        return true;
    }

    /// Queue `frame` for every connected client. When `retain` is set the
    /// frame also becomes the snapshot replayed to clients that connect later.
    std::size_t broadcast(const Frame& frame, bool retain) {
        std::vector<std::shared_ptr<Client>> targets;
        {
            std::lock_guard lock(mu_);
            if (retain) retained_ = frame;
            targets.reserve(clients_.size());
            for (auto& [id, c] : clients_) targets.push_back(c);
        }
        for (auto& c : targets) c->enqueue(frame);
        return targets.size();
    }

    /// Wait up to `timeout_ms` (negative = forever) for the next client
    /// message. Returns the JSON text, or nullopt on timeout.
    std::optional<std::string> recv(std::int64_t timeout_ms) {
        std::unique_lock lock(inbox_mu_);
        const auto ready = [this] { return !inbox_.empty(); };
        if (timeout_ms < 0) {
            inbox_cv_.wait(lock, ready);
        } else if (!inbox_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), ready)) {
            return std::nullopt;
        }
        std::string msg = std::move(inbox_.front());
        inbox_.pop_front();
        return msg;
    }

    /// Queue a message for the Eta event loop as if a page had sent it
    /// (used by the native window to report that it was closed).
    void post(std::string json) { push_inbox(std::move(json)); }

    /// Close every client and stop listening. The HTTP server is released.
    void stop() {
        std::vector<std::shared_ptr<Client>> victims;
        nng_stream_listener* listener = nullptr;
        nng_aio* accept_aio = nullptr;
        nng_http_server* http = nullptr;
        {
            std::lock_guard lock(mu_);
            listener = listener_;
            accept_aio = accept_aio_;
            http = http_;
            listener_ = nullptr;
            accept_aio_ = nullptr;
            http_ = nullptr;
            retained_.reset();
            url_.clear();
            for (auto& [id, c] : clients_) victims.push_back(c);
            clients_.clear();
            sessions_.clear();
            session_by_key_.clear();
            serve_.reset();
        }
        {
            std::lock_guard lock(inbox_mu_);
            serving_ = false;
            ready_.clear();
            ready_ids_.clear();
        }
        inbox_cv_.notify_all();
        for (auto& c : victims) c->close();
        if (listener) nng_stream_listener_close(listener);
        if (accept_aio) nng_aio_stop(accept_aio);
        if (accept_aio) nng_aio_free(accept_aio);
        if (listener) nng_stream_listener_free(listener);
        if (http) nng_http_server_release(http);
    }

private:
    // -----------------------------------------------------------------------
    // Client connection
    // -----------------------------------------------------------------------
    struct Client : std::enable_shared_from_this<Client> {
        UiServer* server{nullptr};
        std::uint64_t id{0};
        /// The session it belongs to; 0 when all clients share one page.
        std::uint64_t session{0};
        std::size_t max_message{std::size_t{16} << 20};
        nng_stream* stream{nullptr};
        nng_aio* rx_aio{nullptr};
        nng_aio* tx_aio{nullptr};
        std::vector<char> rx_buf = std::vector<char>(64 * 1024);
        std::string rx_acc;

        std::mutex mu;
        std::deque<OutgoingFrame> txq;
        std::size_t tx_off{0};
        bool tx_busy{false};
        /// Close once everything queued has been sent.
        bool finishing{false};
        bool closed{false};

        // Self references held while an asynchronous operation is pending.
        std::shared_ptr<Client> rx_hold;
        std::shared_ptr<Client> tx_hold;

        ~Client() {
            // Destruction can happen inside an NNG callback, where freeing
            // the stream or aio directly is not allowed. Hand them to a
            // short-lived thread instead.
            nng_stream* s = stream;
            nng_aio* r = rx_aio;
            nng_aio* t = tx_aio;
            std::thread([s, r, t] {
                if (r) nng_aio_free(r);
                if (t) nng_aio_free(t);
                if (s) nng_stream_free(s);
            }).detach();
        }

        void start_recv() {
            rx_hold = shared_from_this();
            nng_iov iov{rx_buf.data(), rx_buf.size()};
            nng_aio_set_iov(rx_aio, 1, &iov);
            nng_stream_recv(stream, rx_aio);
        }

        /// Queue a frame. In a session a new `page` replaces one still
        /// waiting, so a slow browser skips pages instead of falling behind
        /// and using ever more memory.
        void enqueue(const Frame& frame, bool page = false) {
            std::lock_guard lock(mu);
            if (closed || finishing) return;
            if (page) {
                drop_waiting_pages_locked();
            } else if (session != 0 && txq.size() >= kMaxQueuedFrames) {
                return;
            }
            txq.push_back(OutgoingFrame{frame, page});
            if (!tx_busy) send_next_locked();
        }

        /// Send a last frame, then close.
        void finish_with(const Frame& frame) {
            std::lock_guard lock(mu);
            if (closed || finishing) return;
            drop_waiting_pages_locked();
            finishing = true;
            txq.push_back(OutgoingFrame{frame, false});
            if (!tx_busy) send_next_locked();
        }

        /// The first frame stays if it is being sent.
        void drop_waiting_pages_locked() {
            const auto first = txq.begin() + ((tx_busy && !txq.empty()) ? 1 : 0);
            txq.erase(std::remove_if(first, txq.end(), [](const OutgoingFrame& o) { return o.page; }),
                      txq.end());
        }

        void send_next_locked() {
            if (closed || txq.empty()) {
                tx_busy = false;
                return;
            }
            tx_busy = true;
            tx_hold = shared_from_this();
            const Frame& f = txq.front().frame;
            nng_iov iov{const_cast<char*>(f->data()) + tx_off, f->size() - tx_off};
            nng_aio_set_iov(tx_aio, 1, &iov);
            nng_stream_send(stream, tx_aio);
        }

        void close() {
            {
                std::lock_guard lock(mu);
                if (closed) return;
                closed = true;
                txq.clear();
            }
            nng_stream_close(stream);
        }

        static void on_recv(void* arg) {
            auto* self = static_cast<Client*>(arg);
            auto hold = std::move(self->rx_hold);
            const int rv = nng_aio_result(self->rx_aio);
            if (rv == NNG_ETIMEDOUT) {
                {
                    std::lock_guard lock(self->mu);
                    if (self->closed) return;
                }
                self->enqueue(make_notice("ping", ""));
                self->start_recv();
                return;
            }
            if (rv != 0) {
                self->server->drop_client(self->id);
                return;
            }
            const std::size_t n = nng_aio_count(self->rx_aio);
            self->rx_acc.append(self->rx_buf.data(), n);
            // Parse [u32 len][json] messages.
            std::size_t pos = 0;
            while (self->rx_acc.size() - pos >= 4) {
                const std::uint32_t len = get_u32_le(self->rx_acc.data() + pos);
                if (len > self->max_message) {  // protocol violation
                    self->server->drop_client(self->id);
                    return;
                }
                if (self->rx_acc.size() - pos - 4 < len) break;
                self->server->receive_from(*self, self->rx_acc.substr(pos + 4, len));
                pos += 4 + len;
            }
            self->rx_acc.erase(0, pos);
            {
                std::lock_guard lock(self->mu);
                if (self->closed) return;
            }
            self->start_recv();
        }

        static void on_send(void* arg) {
            auto* self = static_cast<Client*>(arg);
            auto hold = std::move(self->tx_hold);
            const int rv = nng_aio_result(self->tx_aio);
            bool finished = rv != 0;
            if (!finished) {
                std::lock_guard lock(self->mu);
                if (self->closed || self->txq.empty()) {
                    self->tx_busy = false;
                    return;
                }
                self->tx_off += nng_aio_count(self->tx_aio);
                if (self->tx_off >= self->txq.front().frame->size()) {
                    self->txq.pop_front();
                    self->tx_off = 0;
                }
                finished = self->finishing && self->txq.empty();
                self->send_next_locked();
            }
            if (finished) {
                // A finishing client is no longer in clients_, so dropping it
                // would not close it.
                self->close();
                self->server->drop_client(self->id);
            }
        }
    };

    using Sessions = std::unordered_map<std::uint64_t, Session>;

    static std::int64_t away_ms(const Session& session) {
        if (session.client != 0) return 0;
        const auto away = std::chrono::steady_clock::now() - session.away_since;
        return std::max<std::int64_t>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(away).count());
    }

    /// Forget a session; returns its client, if connected, for the caller to
    /// close after releasing mu_.
    std::shared_ptr<Client> remove_session_locked(Sessions::const_iterator it) {
        std::shared_ptr<Client> client;
        if (const auto c = clients_.find(it->second.client); c != clients_.end()) {
            client = c->second;
            clients_.erase(c);
        }
        if (const auto k = session_by_key_.find(it->second.key);
            k != session_by_key_.end() && k->second == it->first) {
            session_by_key_.erase(k);
        }
        sessions_.erase(it);
        return client;
    }

    /// Tell next_ready() about a session, once until it is taken.
    void mark_ready(std::uint64_t session) {
        {
            std::lock_guard lock(inbox_mu_);
            if (!serving_ || !ready_ids_.insert(session).second) return;
            ready_.push_back(session);
        }
        inbox_cv_.notify_one();
    }

    /// A message from a page: to its session, or to the shared inbox.
    void receive_from(const Client& client, std::string msg) {
        if (client.session == 0) {
            push_inbox(std::move(msg));
            return;
        }
        {
            std::lock_guard lock(mu_);
            const auto it = sessions_.find(client.session);
            if (it == sessions_.end() || it->second.client != client.id) return;
            auto& session = it->second;
            session.event_bytes += msg.size();
            session.events.push_back(std::move(msg));
            // An app that is busy for long loses the oldest events, not the newest.
            while (session.events.size() > kMaxQueuedEvents
                   || (session.event_bytes > kMaxQueuedEventBytes && session.events.size() > 1)) {
                session.event_bytes -= session.events.front().size();
                session.events.pop_front();
            }
        }
        mark_ready(client.session);
    }

    /// Give a new connection its session: the one its key names, or a new one.
    void admit_to_session(const std::shared_ptr<Client>& client,
                          const std::string& key,
                          const std::string& user) {
        std::shared_ptr<Client> replaced;
        std::uint64_t ended = 0;
        bool full = false;
        {
            std::lock_guard lock(mu_);
            if (!serve_) return;  // stopping
            client->max_message = kMaxSessionMessage;
            client->id = ++next_client_id_;
            auto it = sessions_.end();
            if (const auto k = session_by_key_.find(key); k != session_by_key_.end()) {
                it = sessions_.find(k->second);
            }
            if (it != sessions_.end() && it->second.user != user) {
                // Someone else has signed in: nothing of the last person's stays.
                ended = it->first;
                replaced = remove_session_locked(it);
                it = sessions_.end();
            }
            if (it == sessions_.end() && sessions_.size() >= serve_->max_sessions) {
                full = true;
            } else {
                if (it == sessions_.end()) {
                    const auto id = ++next_session_id_;
                    it = sessions_.emplace(id, Session{}).first;
                    it->second.key = key;
                    it->second.user = user;
                    session_by_key_.emplace(key, id);
                } else if (const auto old = clients_.find(it->second.client); old != clients_.end()) {
                    // A connection that died without saying so.
                    replaced = old->second;
                    clients_.erase(old);
                }
                client->session = it->first;
                it->second.client = client->id;
                clients_.emplace(client->id, client);
                if (it->second.page) client->enqueue(it->second.page, true);
            }
        }
        if (replaced) replaced->close();
        if (ended != 0) mark_ready(ended);
        if (full) {
            client->finish_with(make_notice("busy", "Too many people are using this at the moment."));
            return;
        }
        client->start_recv();
        mark_ready(client->session);
    }

    UiServer() = default;

    std::unexpected<std::string> fail_start(std::string message) {
        // Called with mu_ held.
        serve_.reset();
        if (http_) {
            nng_http_server_release(http_);
            http_ = nullptr;
        }
        if (listener_) {
            nng_stream_listener_close(listener_);
            nng_stream_listener_free(listener_);
            listener_ = nullptr;
        }
        return std::unexpected(std::move(message));
    }

    void push_inbox(std::string msg) {
        {
            std::lock_guard lock(inbox_mu_);
            inbox_.push_back(std::move(msg));
        }
        inbox_cv_.notify_one();
    }

    void drop_client(std::uint64_t id) {
        std::shared_ptr<Client> victim;
        std::size_t remaining = 0;
        {
            std::lock_guard lock(mu_);
            auto it = clients_.find(id);
            if (it == clients_.end()) return;
            victim = it->second;
            clients_.erase(it);
            remaining = clients_.size();
            if (const auto s = sessions_.find(victim->session);
                s != sessions_.end() && s->second.client == id) {
                s->second.client = 0;
                s->second.away_since = std::chrono::steady_clock::now();
            }
        }
        victim->close();
        if (victim->session != 0) {
            mark_ready(victim->session);
            return;
        }
        push_inbox("{\"type\":\"disconnected\",\"client\":" + std::to_string(id)
                   + ",\"clients\":" + std::to_string(remaining) + "}");
    }

    static void on_accept(void* arg) {
        auto* self = static_cast<UiServer*>(arg);
        nng_aio* aio = nullptr;
        nng_stream_listener* listener = nullptr;
        {
            std::lock_guard lock(self->mu_);
            aio = self->accept_aio_;
            listener = self->listener_;
        }
        if (aio == nullptr || listener == nullptr) return;  // stopping

        const int rv = nng_aio_result(aio);
        if (rv == NNG_ECLOSED || rv == NNG_ECANCELED || rv == NNG_ESTOPPED) return;
        if (rv == 0) {
            auto* stream = static_cast<nng_stream*>(nng_aio_get_output(aio, 0));
            self->admit(stream);
        }
        nng_stream_listener_accept(listener, aio);
    }

    void admit(nng_stream* stream) {
        // Check the session token in the request URI.
        bool authorised = false;
        std::string session_key;
        std::optional<ServeOptions> serve;
        {
            std::lock_guard lock(mu_);
            serve = serve_;
        }
        // nng owns the strings it returns here; they live as long as the stream.
        const char* uri = nullptr;
        if (nng_stream_get_string(stream, NNG_OPT_WS_REQUEST_URI, &uri) == 0 && uri != nullptr) {
            const std::string_view u(uri);
            authorised = u.find("t=" + token_) != std::string_view::npos;
            if (serve) {
                session_key = std::string(query_value(u, "s"));
                authorised = authorised && is_session_key(session_key);
            }
        }
        if (!authorised) {
            nng_stream_close(stream);
            std::thread([stream] { nng_stream_free(stream); }).detach();
            return;
        }

        auto client = std::make_shared<Client>();
        client->server = this;
        client->stream = stream;
        if (nng_aio_alloc(&client->rx_aio, &Client::on_recv, client.get()) != 0
            || nng_aio_alloc(&client->tx_aio, &Client::on_send, client.get()) != 0) {
            nng_stream_close(stream);
            return;  // ~Client frees what was allocated
        }
        nng_aio_set_timeout(client->rx_aio, kQuietMs);

        if (serve) {
            std::string user;
            const char* value = nullptr;
            if (!serve->user_header.empty()
                && nng_stream_get_string(stream, (NNG_OPT_WS_HEADER + serve->user_header).c_str(),
                                         &value) == 0 && value != nullptr) {
                user = value;
            }
            nng_aio_set_timeout(client->tx_aio, kSessionSendTimeoutMs);
            admit_to_session(client, session_key, user);
            return;
        }

        Frame retained;
        std::size_t count = 0;
        {
            std::lock_guard lock(mu_);
            client->id = ++next_client_id_;
            clients_.emplace(client->id, client);
            retained = retained_;
            count = clients_.size();
        }
        if (retained) client->enqueue(retained);
        client->start_recv();
        push_inbox("{\"type\":\"connected\",\"client\":" + std::to_string(client->id)
                   + ",\"clients\":" + std::to_string(count) + "}");
    }

    static void on_http_file(nng_http* conn, void* data, nng_aio* aio) {
        auto* self = static_cast<UiServer*>(data);

        std::string path(nng_http_get_uri(conn));
        if (const auto q = path.find_first_of("?#"); q != std::string::npos) path.erase(q);

        const auto body = self->load_file(path);
        if (!body) {
            // Not nng_http_server_error: in nng 2.1.0 an error page marks the
            // connection, and every later response on it is replaced by a
            // status page, so one missing file (a browser's /favicon.ico)
            // breaks the scripts fetched after it.
            // https://github.com/nanomsg/nng/issues/2463
            static constexpr std::string_view kNotFound = "Not found\n";
            respond(conn, aio, NNG_HTTP_STATUS_NOT_FOUND, "text/plain; charset=utf-8", kNotFound);
            return;
        }
        respond(conn, aio, NNG_HTTP_STATUS_OK, body->second, body->first);
    }

    static void respond(nng_http* conn, nng_aio* aio, nng_http_status status,
                        std::string_view content_type, std::string_view content) {
        nng_err rv = nng_http_set_header(conn, "Content-Type", std::string(content_type).c_str());
        if (rv == 0) rv = nng_http_set_header(conn, "Cache-Control", "no-cache");
        if (rv == 0) rv = nng_http_copy_body(conn, content.data(), content.size());
        if (rv == 0) nng_http_set_status(conn, status, nullptr);
        nng_aio_finish(aio, rv);
    }

    /// Resolve a request path against the web root. Unknown paths without an
    /// extension fall back to index.html.
    std::optional<std::pair<std::string, std::string_view>> load_file(std::string path) {
        fs::path root;
        {
            std::lock_guard lock(mu_);
            root = web_root_;
        }
        if (root.empty()) return std::nullopt;
        if (path.empty() || path == "/") path = "/index.html";
        if (path.starts_with(kWidgetRoute)) {
            return load_widget_file(std::string_view(path).substr(kWidgetRoute.size()));
        }
        const auto rel = contained_path(std::string_view(path).substr(1));
        if (!rel) return std::nullopt;
        fs::path full = root / *rel;
        std::error_code ec;
        if (!fs::is_regular_file(full, ec)) {
            if (rel->has_extension()) return std::nullopt;
            full = root / "index.html";
        }
        auto text = read_text_file(full);
        if (!text) return std::nullopt;
        return std::make_pair(std::move(*text), mime_type_for(full));
    }

    /// `request` is "<package>/<name>/" for the widget's script, or that
    /// followed by the path of another file in the script's folder.
    std::optional<std::pair<std::string, std::string_view>> load_widget_file(std::string_view request) {
        const auto package_end = request.find('/');
        if (package_end == std::string_view::npos) return std::nullopt;
        const auto name_end = request.find('/', package_end + 1);
        const std::string name(request.substr(0, name_end));
        const auto file = name_end == std::string_view::npos
            ? std::string_view{}
            : request.substr(name_end + 1);
        fs::path full;
        {
            std::lock_guard lock(mu_);
            const auto it = widgets_.find(name);
            if (it == widgets_.end()) return std::nullopt;
            full = it->second;
        }
        if (!file.empty()) {
            const auto rel = contained_path(file);
            if (!rel || !is_widget_asset(*rel)) return std::nullopt;
            full = full.parent_path() / *rel;
        }
        auto text = read_text_file(full);
        if (!text) return std::nullopt;
        return std::make_pair(std::move(*text), mime_type_for(full));
    }

    static constexpr std::string_view kWidgetRoute = "/widgets/";

    mutable std::mutex mu_;
    nng_stream_listener* listener_{nullptr};
    nng_aio* accept_aio_{nullptr};
    nng_http_server* http_{nullptr};
    fs::path web_root_;
    /// Script of each registered widget, by "package/name".
    std::unordered_map<std::string, fs::path> widgets_;
    std::string app_id_;
    std::string token_;
    std::string url_;
    int port_{0};
    std::uint64_t next_client_id_{0};
    std::unordered_map<std::uint64_t, std::shared_ptr<Client>> clients_;
    Frame retained_;

    /// Set while ui:serve runs; the sessions below are used only then.
    std::optional<ServeOptions> serve_;
    std::uint64_t next_session_id_{0};
    Sessions sessions_;
    std::unordered_map<std::string, std::uint64_t> session_by_key_;

    /// Taken after mu_ when both are needed, never before it.
    std::mutex inbox_mu_;
    std::condition_variable inbox_cv_;
    std::deque<std::string> inbox_;
    bool serving_{false};
    std::deque<std::uint64_t> ready_;
    std::unordered_set<std::uint64_t> ready_ids_;
};

} // namespace eta::ui
