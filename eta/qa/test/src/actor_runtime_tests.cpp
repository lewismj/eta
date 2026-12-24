#include <boost/test/unit_test.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <optional>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "eta/interpreter/module_path.h"
#include "eta/nng/wire_format.h"
#include "eta/runtime/actor/actor_system.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/nanbox.h"
#include "eta/session/driver.h"

namespace fs = std::filesystem;

#ifndef ETA_STDLIB_DIR
#define ETA_STDLIB_DIR ""
#endif

namespace {

fs::path stdlib_dir() {
    fs::path p(ETA_STDLIB_DIR);
    if (!p.empty() && fs::is_directory(p)) return p;

    const auto cwd = fs::current_path();
    for (const auto& candidate : {
        cwd / "stdlib",
        cwd / ".." / "stdlib",
        cwd / ".." / ".." / "stdlib",
        cwd / ".." / ".." / ".." / "stdlib",
    }) {
        if (fs::is_directory(candidate)) return fs::canonical(candidate);
    }
    return {};
}

eta::interpreter::ModulePathResolver make_resolver() {
    auto stdlib = stdlib_dir();
    if (stdlib.empty()) return eta::interpreter::ModulePathResolver{};
    return eta::interpreter::ModulePathResolver({stdlib});
}

struct ActorHarness {
    eta::session::Driver driver;

    ActorHarness() : driver(make_resolver()) {}

    [[nodiscard]] std::string diagnostics_string() const {
        std::ostringstream oss;
        driver.diagnostics().print_all(oss, /*use_color=*/false, driver.file_resolver());
        return oss.str();
    }

    eta::runtime::nanbox::LispVal run_module(std::string_view source) {
        eta::runtime::nanbox::LispVal result{eta::runtime::nanbox::Nil};
        const bool ok = driver.run_source(source, &result, "result");
        BOOST_REQUIRE_MESSAGE(ok, "run_source failed:\n" + diagnostics_string());
        return result;
    }

    std::int64_t as_int(eta::runtime::nanbox::LispVal value) const {
        auto decoded = eta::runtime::nanbox::ops::decode<std::int64_t>(value);
        BOOST_REQUIRE_MESSAGE(decoded.has_value(), "expected fixnum result");
        return *decoded;
    }
};

struct ScopedEnvVar {
    std::string key;
    std::optional<std::string> original;

    ScopedEnvVar(std::string key_in, std::string value)
        : key(std::move(key_in)) {
        if (const char* existing = std::getenv(key.c_str())) {
            original = std::string(existing);
        }
        set(value);
    }

    ~ScopedEnvVar() {
        if (original.has_value()) {
            set(*original);
        } else {
            clear();
        }
    }

private:
    void set(const std::string& value) const {
#ifdef _WIN32
        _putenv_s(key.c_str(), value.c_str());
#else
        setenv(key.c_str(), value.c_str(), 1);
#endif
    }

    void clear() const {
#ifdef _WIN32
        _putenv_s(key.c_str(), "");
#else
        unsetenv(key.c_str());
#endif
    }
};

/// Nodes run over byte streams (tcp, ipc); port 0 picks a free port, and
/// node_listen reports the real endpoint to dial.
[[nodiscard]] std::string loopback_endpoint() {
    return "tcp://127.0.0.1:0";
}

template <typename Predicate>
[[nodiscard]] bool wait_until(
    Predicate&& predicate,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(1500)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return predicate();
}

std::vector<std::uint8_t> encode_fixnum_payload(
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table,
    std::int64_t value) {
    auto fixnum = eta::runtime::memory::factory::make_fixnum(heap, value);
    BOOST_REQUIRE(fixnum.has_value());
    auto payload = eta::nng::serialize_binary_strict(*fixnum, heap, intern_table);
    BOOST_REQUIRE(payload.has_value());
    return std::move(*payload);
}

std::vector<std::uint8_t> encode_symbol_payload(
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table,
    std::string_view symbol_name) {
    auto symbol = eta::runtime::memory::factory::make_symbol(intern_table, std::string(symbol_name));
    BOOST_REQUIRE(symbol.has_value());
    auto payload = eta::nng::serialize_binary_strict(*symbol, heap, intern_table);
    BOOST_REQUIRE(payload.has_value());
    return std::move(*payload);
}

std::vector<std::uint8_t> encode_pid_payload(
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table,
    const eta::runtime::types::Pid& pid) {
    auto pid_value = eta::runtime::memory::factory::make_pid(heap, pid);
    BOOST_REQUIRE(pid_value.has_value());
    auto payload = eta::nng::serialize_binary_strict(*pid_value, heap, intern_table);
    BOOST_REQUIRE(payload.has_value());
    return std::move(*payload);
}

std::optional<std::int64_t> decode_fixnum_payload(
    std::span<const std::uint8_t> payload,
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table) {
    auto decoded = eta::nng::deserialize_binary(payload, heap, intern_table);
    if (!decoded.has_value()) return std::nullopt;
    auto value = eta::runtime::nanbox::ops::decode<std::int64_t>(*decoded);
    if (!value.has_value()) return std::nullopt;
    return *value;
}

std::optional<std::string> decode_symbol_payload(
    std::span<const std::uint8_t> payload,
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table) {
    auto decoded = eta::nng::deserialize_binary(payload, heap, intern_table);
    if (!decoded.has_value()) return std::nullopt;
    if (!eta::runtime::nanbox::ops::is_boxed(*decoded)
        || eta::runtime::nanbox::ops::tag(*decoded) != eta::runtime::nanbox::Tag::Symbol) {
        return std::nullopt;
    }
    auto text = intern_table.get_string(eta::runtime::nanbox::ops::payload(*decoded));
    if (!text.has_value()) return std::nullopt;
    return std::string(*text);
}

std::optional<eta::runtime::types::Pid> decode_pid_payload(
    std::span<const std::uint8_t> payload,
    eta::runtime::memory::heap::Heap& heap,
    eta::runtime::memory::intern::InternTable& intern_table) {
    auto decoded = eta::nng::deserialize_binary(payload, heap, intern_table);
    if (!decoded.has_value()) return std::nullopt;
    if (!eta::runtime::nanbox::ops::is_boxed(*decoded)
        || eta::runtime::nanbox::ops::tag(*decoded) != eta::runtime::nanbox::Tag::HeapObject) {
        return std::nullopt;
    }
    auto* pid = heap.try_get_as<
        eta::runtime::memory::heap::ObjectKind::Pid,
        eta::runtime::types::Pid>(eta::runtime::nanbox::ops::payload(*decoded));
    if (!pid) return std::nullopt;
    return *pid;
}

void establish_distribution_link(
    eta::runtime::actor::ActorSystem& server,
    eta::runtime::actor::ActorSystem& client,
    const std::string& server_name,
    const std::string& client_name,
    const std::string& cookie,
    const std::string& endpoint) {
    std::string error;
    BOOST_REQUIRE(server.configure_node(server_name, cookie, &error));
    BOOST_REQUIRE(client.configure_node(client_name, cookie, &error));
    std::string bound;
    BOOST_REQUIRE_MESSAGE(server.node_listen(endpoint, &error, &bound), error);
    BOOST_REQUIRE_MESSAGE(client.node_connect(bound, &error), error);

    const bool handshake_complete = wait_until([&]() {
        return server.connected_nodes().size() == 1u
            && client.connected_nodes().size() == 1u;
    });
    BOOST_REQUIRE(handshake_complete);
}

void run_remote_monitor_exit_case(
    bool crash,
    eta::runtime::actor::ActorSystem::ExitReason::Kind expected_reason) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    establish_distribution_link(
        server,
        client,
        "eta@server",
        "eta@client",
        "cookie-remote-monitor",
        loopback_endpoint());

    auto worker = server.spawn([&server, crash](const eta::runtime::types::Pid& pid) {
        (void)server.receive(pid, std::nullopt);
        if (crash) {
            throw std::runtime_error("remote monitor crash path");
        }
    });
    BOOST_REQUIRE(worker.has_value());

    auto monitor_ref = client.monitor(*client_pid, *worker);
    BOOST_REQUIRE(monitor_ref.has_value());

    /// Trigger over the same link, so it is ordered after the monitor request.
    /// A local server.send could wake the worker before the request arrives,
    /// and a monitor on an already-dead pid is answered with a NoProc DOWN.
    eta::runtime::actor::ActorSystem::BinaryMessage trigger{0x01u};
    BOOST_TEST(client.send(*worker, std::move(trigger)));

    auto down = client.receive(*client_pid, std::chrono::milliseconds(5000));
    BOOST_REQUIRE(down.has_value());
    BOOST_TEST(
        static_cast<int>(down->kind)
        == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
    BOOST_TEST(down->monitor_ref == *monitor_ref);
    BOOST_TEST(down->pid.node_id == worker->node_id);
    BOOST_TEST(down->pid.actor_id == worker->actor_id);
    BOOST_TEST(down->pid.incarnation == worker->incarnation);
    BOOST_TEST(
        static_cast<int>(down->reason.kind)
        == static_cast<int>(expected_reason));
    /// A failure says why on the other node too.
    if (crash) BOOST_TEST(down->reason.message == "remote monitor crash path");

    auto extra = client.receive(*client_pid, std::chrono::milliseconds(0));
    BOOST_TEST(!extra.has_value());
}

} // namespace

BOOST_AUTO_TEST_SUITE(actor_runtime_tests)

BOOST_AUTO_TEST_CASE(actor_self_is_pid_and_mailbox_starts_empty) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.self
  (import std.actor)
  (define result (and (pid? (self))
                      (= (mailbox-length) 0))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_alive_reports_pid_lifecycle) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.alive
  (import std.actor)
  (define child (spawn (lambda () (receive-after 10000))))
  (define ref (monitor child))
  (define before (alive? child))
  (define stopped (exit child 'shutdown))
  (define down (receive-after 1000))
  (define after (alive? child))
  (define result
    (and before
         stopped
         (pair? down)
         (eq? (car down) 'DOWN)
         (= (car (cdr down)) ref)
         (eq? (car (cdr (cdr down))) 'process)
         (pid? (car (cdr (cdr (cdr down)))))
         (eq? (car (cdr (cdr (cdr (cdr down))))) 'shutdown)
         (not after))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_send_receive_fifo_and_mailbox_length) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.fifo
  (import std.actor)
  (define me (self))
  (send me 10)
  (send me 20)
  (define before (mailbox-length))
  (define a (receive-after 0))
  (define mid (mailbox-length))
  (define b (receive-after 0))
  (define after (mailbox-length))
  (define result (and (= before 2)
                      (= a 10)
                      (= mid 1)
                      (= b 20)
                      (= after 0))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_spawn_send_and_receive_round_trip) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.spawn
  (import std.actor)
  (define me (self))
  (define child
    (spawn
      (lambda ()
        (display "child-self-pid? ")
        (display (pid? (self)))
        (newline)
        (let* ((msg (receive-after 1000))
               (target (if msg (car (cdr msg)) #f))
               (sent (if target (send target (list 'pong (self))) #f)))
          (display "child-msg ")
          (display msg)
          (newline)
          (display "child-target-pid? ")
          (display (and target (pid? target)))
          (newline)
          (display "child-send ")
          (display sent)
          (newline)))))
  (define sent (send child (list 'ping me)))
  (display "parent-send ")
  (display sent)
  (newline)
  (define reply (receive-after 1000))
  (display "parent-reply ")
  (display reply)
  (newline)
  (define result
    (and (pid? child)
         sent
         (pair? reply)
         (eq? (car reply) 'pong)
         (pid? (car (cdr reply))))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_repeated_spawn_reuses_bytecode_but_not_captures) {
    /// Every spawn shares one thunk body (served from the registry's serialized
    /// bytecode memo after the first) but captures a different `i`; the reply
    /// sum proves each child saw its own capture. Also a spawn micro-benchmark.
    ActorHarness harness;
    const auto start = std::chrono::steady_clock::now();
    auto result = harness.run_module(R"eta(
(module actor.runtime.repeated_spawn
  (import std.actor)
  (define me (self))
  (define (spawn-all i n)
    (if (< i n)
        (begin
          (spawn (lambda () (send me (* i i))))
          (spawn-all (+ i 1) n))
        #t))
  (define (collect k acc)
    (if (= k 0)
        acc
        (let ((msg (receive-after 5000)))
          (if msg (collect (- k 1) (+ acc msg)) -1))))
  (spawn-all 0 200)
  (define result (collect 200 0)))
)eta");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    BOOST_TEST_MESSAGE("200 spawns + replies: " << elapsed << " ms");
    /// sum of i^2 for i in [0, 200)
    BOOST_TEST(harness.as_int(result) == 2646700);
}

BOOST_AUTO_TEST_CASE(actor_spawn_captures_closures_nested_in_closure_upvalues) {
    /// The thunk reaches `holder`, whose upvalues are lists of closures the
    /// capture writer has not seen yet. Encoding them grows the writer's
    /// closure table while it walks holder's upvalues; the walk must not keep
    /// a reference into that table (it once did: a use-after-free that
    /// crashed the parent or sent children corrupt captures). Each child
    /// calls every nested closure and replies with the sum, so a damaged
    /// capture shows as a wrong total, not only as a crash.
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.nested_closure_captures
  (import std.actor)
  (define me (self))
  (define (make-fns i n)
    (if (< i n) (cons (lambda () i) (make-fns (+ i 1) n)) '()))
  (define (sum-calls fns)
    (if (null? fns) 0 (+ ((car fns)) (sum-calls (cdr fns)))))
  (define fns-a (make-fns 0 64))
  (define fns-b (make-fns 64 128))
  (define fns-c (make-fns 128 192))
  (define holder
    (let ((a fns-a) (b fns-b) (c fns-c))
      (lambda () (+ (sum-calls a) (sum-calls b) (sum-calls c)))))
  (define (spawn-all k n)
    (if (< k n)
        (begin
          (spawn (lambda () (send me (holder))))
          (spawn-all (+ k 1) n))
        #t))
  (define (collect k acc)
    (if (= k 0)
        acc
        (let ((msg (receive-after 10000)))
          (if msg (collect (- k 1) (+ acc msg)) -1))))
  (spawn-all 0 40)
  (define result (collect 40 0)))
)eta");
    /// 40 children, each summing 0..191 = 18336.
    BOOST_TEST(harness.as_int(result) == 40 * 18336);
}

BOOST_AUTO_TEST_CASE(actor_spawn_copies_assigned_captures_and_keeps_them_shared) {
    /// inc and get share the variable n. The child starts from the parent's
    /// 11, its inc and get still share one n, and the parent's n is untouched.
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.cell_captures
  (import std.actor)
  (define me (self))
  (define (make)
    (let ((n 10))
      (cons (lambda () (set! n (+ n 1)) n) (lambda () n))))
  (define counter (make))
  ((car counter))
  (let ((inc (car counter)) (get (cdr counter)))
    (spawn (lambda () (inc) (inc) (send me (get)))))
  (define got (receive-after 10000))
  (define result (+ (* 100 (if got got 0)) ((cdr counter)))))
)eta");
    BOOST_TEST(harness.as_int(result) == 1311);
}

BOOST_AUTO_TEST_CASE(actor_spawn_captures_a_variable_holding_its_own_closure) {
    /// f's variable holds a closure that captured the same variable: a cycle.
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.cell_cycle
  (import std.actor)
  (define me (self))
  (define (start)
    (let ((f #f) (base 5))
      (set! f (lambda (n) -1))
      (set! f (lambda (n) (if (= n 0) base (f (- n 1)))))
      (set! base 7)
      (spawn (lambda () (send me (f 3))))))
  (start)
  (define got (receive-after 10000))
  (define result (if got got 0)))
)eta");
    BOOST_TEST(harness.as_int(result) == 7);
}

BOOST_AUTO_TEST_CASE(actor_receive_timeout_returns_false) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.timeout
  (import std.actor)
  (define result (receive-after 5)))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::False);
}

BOOST_AUTO_TEST_CASE(actor_process_info_reports_reductions_and_state) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.process_info
  (import std.actor)

  (defun spin (n acc)
    (if (= n 0)
        acc
        (spin (- n 1) (+ acc 1))))

  (define me (self))
  (define before (process-info me 'reductions))
  (define work (spin 64 0))
  (define after (process-info me 'reductions))
  (define info (process-info me))
  (define reductions-entry (assq 'reductions info))
  (define state-entry (assq 'state info))
  (define reason-entry (assq 'last-yield-reason info))
  (define queue-entry (assq 'message-queue-len info))
  (define result
    (and (= work 64)
         (number? before)
         (number? after)
         (> after before)
         (pair? reductions-entry)
         (>= (cdr reductions-entry) after)
         (pair? state-entry)
         (eq? (cdr state-entry) 'running)
         (pair? reason-entry)
         (eq? (cdr reason-entry) 'none)
         (pair? queue-entry)
         (= (cdr queue-entry) 0))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_semantics_parity_under_tiny_reduction_budgets) {
    constexpr std::array<int, 3> kBudgets{1, 5, 20};
    constexpr std::array<std::string_view, 2> kSchedulerModes{
        "thread-per-actor",
        "pool-shadow"};

    for (const auto mode : kSchedulerModes) {
        for (const auto budget : kBudgets) {
            ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", std::string(mode));
            ScopedEnvVar reduction_budget(
                "ETA_ACTOR_REDUCTION_BUDGET",
                std::to_string(budget));

            ActorHarness harness;
            auto result = harness.run_module(R"eta(
(module actor.runtime.tiny_budget.parity
  (import std.actor)

  (define self-pid (self))
  (send self-pid (list 'a 1))
  (send self-pid (list 'b 2))
  (send self-pid (list 'a 3))

  (define picked (receive-match (match-list 'b 1) 0))
  (define left-1 (receive-after 0))
  (define left-2 (receive-after 0))
  (define left-3 (receive-after 0))

  (trap-exit! #t)
  (define child (spawn (lambda () (receive-after 10000))))
  (link child)
  (define ref (monitor child))
  (exit child 'boom)

  (define down-msg (receive-match (match-list 'DOWN 4) 1000))
  (define exit-msg (receive-match (match-list 'EXIT 2) 1000))

  (define result
    (and (pair? picked)
         (eq? (car picked) 'b)
         (= (car (cdr picked)) 2)
         (pair? left-1)
         (eq? (car left-1) 'a)
         (= (car (cdr left-1)) 1)
         (pair? left-2)
         (eq? (car left-2) 'a)
         (= (car (cdr left-2)) 3)
         (not left-3)
         (pair? down-msg)
         (eq? (car down-msg) 'DOWN)
         (= (car (cdr down-msg)) ref)
         (eq? (car (cdr (cdr down-msg))) 'process)
         (pid? (car (cdr (cdr (cdr down-msg)))))
         (eq? (car (cdr (cdr (cdr (cdr down-msg))))) 'boom)
         (pair? exit-msg)
         (eq? (car exit-msg) 'EXIT)
         (pid? (car (cdr exit-msg)))
         (eq? (car (cdr (cdr exit-msg))) 'boom)
         (not (receive-after 0)))))
)eta");

            BOOST_TEST_CONTEXT(
                "ETA_ACTOR_SCHEDULER=" << mode
                << ", ETA_ACTOR_REDUCTION_BUDGET=" << budget) {
                BOOST_TEST(result == eta::runtime::nanbox::True);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(actor_spawned_closure_resumes_across_budget_slices) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar reduction_budget("ETA_ACTOR_REDUCTION_BUDGET", "1000000");

    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.spawn.resume.budget
  (import std.actor)

  (defun make-list (n)
    (let loop ((i 0) (acc '()))
      (if (= i n)
          acc
          (loop (+ i 1) (cons i acc)))))

  (defun heavy-step ()
    (let* ((xs (make-list 5000))
           (ys (reverse xs)))
      (length ys)))

  (defun run-steps (count)
    (let loop ((i 0) (acc 0))
      (if (= i count)
          acc
          (loop (+ i 1) (+ acc (heavy-step))))))

  (define me (self))
  (spawn (lambda () (send me (run-steps 16))))
  (define result (receive-after 5000)))
)eta");

    BOOST_REQUIRE_MESSAGE(
        result != eta::runtime::nanbox::False,
        "timed out waiting for spawned actor result under budget slicing");
    BOOST_TEST(harness.as_int(result) == 80000);
}

/**
 * Regression: when an actor's budget ran out just before a builtin that
 * calls back into Eta (for-each, map), the pending yield leaked into the
 * nested execution and failed it with "call_value: yielded during nested
 * VM execution". A tiny budget makes that boundary certain to be hit.
 */
BOOST_AUTO_TEST_CASE(actor_budget_exhausted_before_builtin_callback_does_not_fail) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar reduction_budget("ETA_ACTOR_REDUCTION_BUDGET", "50");

    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.spawn.budget.callback
  (import std.actor)

  (defun step ()
    (let ((acc (vector 0)))
      (for-each (lambda (x) (vector-set! acc 0 (+ (vector-ref acc 0) x))) (list 1 2 3))
      (vector-ref acc 0)))

  (defun run-steps (count)
    (let loop ((i 0) (total 0))
      (if (= i count)
          total
          (loop (+ i 1) (+ total (step))))))

  (define me (self))
  (spawn
    (lambda ()
      (let ((r (catch (cons 'ok (run-steps 2000)))))
        (send me (if (and (pair? r) (eq? (car r) 'ok)) (cdr r) -1)))))
  (define result (receive-after 10000)))
)eta");

    BOOST_REQUIRE_MESSAGE(
        result != eta::runtime::nanbox::False,
        "timed out waiting for the actor running builtin callbacks under a tiny budget");
    BOOST_TEST(harness.as_int(result) == 12000);
}

/**
 * Regression (0.4.0): calls named "blocking" ran on a separate dirty thread
 * while their actor was parked. With several actors making such calls and
 * messages arriving, workers failed with "Callee is not a function" and
 * invalid native objects (seen with LightGBM training in a std.actor.pool).
 * Every native call now runs on the calling actor's own thread. CLP(R)
 * optimisation was one of the core builtins sent to dirty threads: eight
 * actors each solve many small LPs, allocating a result each time, while
 * the main actor keeps sending them messages they never read.
 */
BOOST_AUTO_TEST_CASE(actor_native_calls_stay_correct_with_many_actors_and_messages) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");

    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.native.inline
  (import std.actor std.logic std.clpr)

  (defun solve-floor (k)
    (let ((m (trail-mark)))
      (let ((x (logic-var)))
        (clp:r>= x k)
        (let ((r (%clp-r-minimize x)))
          (unwind-trail m)
          (if (pair? r) (car r) -1000)))))

  (defun worker (parent n)
    (let loop ((i 0) (bad 0))
      (if (= i n)
          (send parent bad)
          (let ((v (solve-floor i)))
            (loop (+ i 1)
                  (if (and (> v (- i 0.000001)) (< v (+ i 0.000001))) bad (+ bad 1)))))))

  (defun spawn-workers (parent count acc)
    (if (= count 0)
        acc
        (spawn-workers parent (- count 1)
                       (cons (spawn (lambda () (worker parent 150))) acc))))

  (defun pester (pids rounds)
    (if (> rounds 0)
        (begin
          (for-each (lambda (p) (send p 'noise)) pids)
          (pester pids (- rounds 1)))
        #t))

  (defun collect (count total)
    (if (= count 0)
        total
        (let ((r (receive-after 30000)))
          (if (eq? r #f) -1 (collect (- count 1) (+ total r))))))

  (define me (self))
  (define pids (spawn-workers me 8 '()))
  (pester pids 50)
  ;; -1: a worker never replied (it failed); otherwise the count of wrong answers.
  (define result (collect 8 0)))
)eta");

    BOOST_TEST(harness.as_int(result) == 0);
}

/**
 * A long native call holds its scheduler thread, and nothing marks it as
 * long. With one scheduler, an actor that sleeps would stall every other
 * actor; the scheduler hands its slot to a new thread instead, so a second
 * actor answers while the first is still asleep.
 */
BOOST_AUTO_TEST_CASE(actor_long_native_call_does_not_hold_up_other_actors) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ScopedEnvVar stall_threshold("ETA_ACTOR_STALL_THRESHOLD_MS", "10");

    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.stall.handoff
  (import std.actor std.time)
  (define me (self))
  (spawn (lambda () (time:sleep-ms 1500) (send me 'sleeper)))
  ;; Give the sleeper time to take the only scheduler thread.
  (time:sleep-ms 100)
  (spawn (lambda () (send me 'quick)))
  (define result (if (eq? (receive-after 1000) 'quick) 1 0)))
)eta");

    BOOST_TEST(harness.as_int(result) == 1);
}

// ---------------------------------------------------------------------------
// Guards for the VM plan: budget and kill checks happen only at safepoints
// (calls, returns, backward jumps), so these keep them honest.
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(actor_in_a_tight_loop_is_killed_promptly) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.guard.kill_loop
  (import std.actor std.time)
  (define spinner (spawn (lambda () (let loop ((i 0)) (loop (+ i 1))))))
  (define ref (monitor spinner))
  (time:sleep-ms 50)
  (kill spinner)
  (define msg (receive-after 1000))
  (define result
    (if (and (pair? msg) (eq? (car msg) 'DOWN) (eq? (car (cdr (cdr (cdr (cdr msg))))) 'killed)) 1 0)))
)eta");
    BOOST_TEST(harness.as_int(result) == 1);
}

BOOST_AUTO_TEST_CASE(actors_in_tight_loops_share_one_scheduler_thread) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    // Only the budget may move a spinner off the thread, not stall handoff.
    ScopedEnvVar stall_threshold("ETA_ACTOR_STALL_THRESHOLD_MS", "60000");
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.guard.fair_loops
  (import std.actor std.time)
  (define me (self))
  (define a (spawn (lambda () (let loop ((i 0)) (loop (+ i 1))))))
  (define b (spawn (lambda () (let loop ((i 0)) (loop (+ i 1))))))
  (time:sleep-ms 50)
  (spawn (lambda () (send me 'quick)))
  (define answer (receive-after 1000))
  (kill a)
  (kill b)
  (define result (if (eq? answer 'quick) 1 0)))
)eta");
    BOOST_TEST(harness.as_int(result) == 1);
}

BOOST_AUTO_TEST_CASE(long_straight_line_code_is_charged_per_instruction_and_yields) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ScopedEnvVar stall_threshold("ETA_ACTOR_STALL_THRESHOLD_MS", "60000");

    // One loop body of 2000 straight-line statements: a single safepoint
    // (the backward jump) per 2000 of them.
    constexpr int kStatements = 2000;
    constexpr int kIterations = 50;
    std::string body;
    for (int i = 0; i < kStatements; ++i) body += "(set! x (+ x 1))\n";
    const std::string source = R"eta(
(module actor.runtime.guard.straight_line
  (import std.actor std.time)
  (define me (self))
  (defun run (n)
    (let ((x 0))
      (let loop ((k 0))
        (if (< k n)
          (begin
)eta" + body + R"eta(
            (loop (+ k 1)))
          x))))
  ;; Reductions count each instruction, not each safepoint.
  (spawn (lambda ()
           (let ((before (process-info (self) 'reductions)))
             (run )eta" + std::to_string(kIterations) + R"eta()
             (send me (- (process-info (self) 'reductions) before)))))
  (define charged (receive-after 5000))
  ;; A spinner of the same code still lets a quick actor in.
  (define spinner (spawn (lambda () (let loop () (run 1000000) (loop)))))
  (time:sleep-ms 50)
  (spawn (lambda () (send me 'quick)))
  (define answer (receive-after 1000))
  (kill spinner)
  (define result
    (if (and (number? charged) (>= charged )eta" + std::to_string(kStatements * kIterations) + R"eta() (eq? answer 'quick)) 1 0)))
)eta";
    ActorHarness harness;
    auto result = harness.run_module(source);
    BOOST_TEST(harness.as_int(result) == 1);
}

BOOST_AUTO_TEST_CASE(actor_killed_in_a_slow_native_call_is_reported_at_once) {
    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "pool");
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ScopedEnvVar stall_threshold("ETA_ACTOR_STALL_THRESHOLD_MS", "10");
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.guard.kill_native
  (import std.actor std.time)
  (define sleeper (spawn (lambda () (time:sleep-ms 3000) 'woke)))
  (define ref (monitor sleeper))
  (time:sleep-ms 100)
  (define start (time:monotonic-ms))
  (kill sleeper)
  ;; DOWN comes now, not when the native call returns.
  (define msg (receive-after 1000))
  (define waited (- (time:monotonic-ms) start))
  (define result
    (if (and (pair? msg) (eq? (car msg) 'DOWN) (< waited 1000)) 1 0)))
)eta");
    BOOST_TEST(harness.as_int(result) == 1);
}

BOOST_AUTO_TEST_CASE(actor_spawned_closure_blackjack_like_round_kernel_runs_across_schedulers) {
    constexpr std::array<std::string_view, 3> kSchedulerModes{
        "thread-per-actor",
        "pool",
        "pool-shadow"};

    for (const auto mode : kSchedulerModes) {
        ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", std::string(mode));
        ScopedEnvVar reduction_budget("ETA_ACTOR_REDUCTION_BUDGET", "2000");

        ActorHarness harness;
        auto result = harness.run_module(R"eta(
(module actor.runtime.spawn.blackjack.like
  (import std.actor)

  (define hi-lo-weights (vector -1 1 1 1 1 1 0 0 0 -1 -1 -1 -1))

  (defun normalize-seed (seed)
    (let ((s (modulo (+ (abs seed) 1) 2147483647)))
      (if (= s 0) 1 s)))

  (defun lcg-next (seed)
    (let ((s (if (<= seed 0) 1 seed)))
      (modulo (* 48271 s) 2147483647)))

  (defun mix-seed (seed round-index)
    (normalize-seed
      (+ (* 1103515245 (+ seed 1))
         (* 12345 (+ round-index 1)))))

  (defun fresh-counts ()
    (vector 24 24 24 24 24 24 24 24 24 24 24 24 24))

  (defun fresh-shoe (seed)
    (vector (fresh-counts) 312 0 (normalize-seed seed)))

  (defun draw-index (counts pick)
    (let loop ((i 0) (acc 0))
      (if (= i 13)
          12
          (let ((next (+ acc (vector-ref counts i))))
            (if (<= pick next)
                i
                (loop (+ i 1) next))))))

  (defun draw-card! (shoe)
    (let ((remaining (vector-ref shoe 1)))
      (if (= remaining 0)
          0
          (let* ((seed2 (lcg-next (vector-ref shoe 3)))
                 (pick (+ 1 (modulo seed2 remaining)))
                 (counts (vector-ref shoe 0))
                 (idx (draw-index counts pick))
                 (bucket (vector-ref counts idx))
                 (rank (+ idx 1)))
            (if (<= bucket 0)
                0
                (begin
                  (vector-set! counts idx (- bucket 1))
                  (vector-set! shoe 1 (- remaining 1))
                  (vector-set! shoe 2 (+ (vector-ref shoe 2)
                                         (vector-ref hi-lo-weights idx)))
                  (vector-set! shoe 3 seed2)
                  rank))))))

  (defun play-until-17 (shoe total)
    (let loop ((t total) (steps 0))
      (if (or (>= t 17) (>= steps 16))
          t
          (loop (+ t (draw-card! shoe)) (+ steps 1)))))

  (defun simulate-round! (shoe)
    (let* ((dealer-up (draw-card! shoe))
           (player-a (draw-card! shoe))
           (dealer-hole (draw-card! shoe))
           (player-b (draw-card! shoe))
           (player-final (play-until-17 shoe (+ player-a player-b)))
           (dealer-final (play-until-17 shoe (+ dealer-up dealer-hole))))
      (- player-final dealer-final)))

  (defun simulate-many (seed rounds)
    (let loop ((i 0) (acc 0))
      (if (= i rounds)
          acc
          (let* ((shoe (fresh-shoe (mix-seed seed i)))
                 (score (simulate-round! shoe)))
            (loop (+ i 1) (+ acc score))))))

  (define me (self))
  (spawn
    (lambda ()
      (send me (simulate-many 42 128))))
  (define result (receive-after 5000)))
)eta");

        BOOST_TEST_CONTEXT("ETA_ACTOR_SCHEDULER=" << mode) {
            BOOST_REQUIRE_MESSAGE(
                result != eta::runtime::nanbox::False,
                "timed out waiting for blackjack-like spawned actor result");
            BOOST_TEST(harness.as_int(result) != 0);
        }
    }
}

BOOST_AUTO_TEST_CASE(actor_scheduler_env_thread_per_actor_is_honored) {
    using eta::runtime::actor::ActorSystem;

    ScopedEnvVar scheduler_mode("ETA_ACTOR_SCHEDULER", "thread-per-actor");
    ActorHarness harness;
    auto actor_system = harness.driver.vm().actor_system();
    BOOST_REQUIRE(actor_system);

    BOOST_TEST(
        static_cast<int>(actor_system->scheduler_mode())
        == static_cast<int>(ActorSystem::SchedulerMode::ThreadPerActor));
}

BOOST_AUTO_TEST_CASE(actor_waiting_actors_do_not_hold_scheduler_threads) {
    /// Eight actors wait in receive on one scheduler thread. A receive with
    /// no message must suspend the actor, not block the thread: once it
    /// blocked, the first waiting actor held the only thread and the other
    /// seven never ran (a worker pool larger than the scheduler hung).
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.waiting_actors
  (import std.actor)
  (define me (self))
  (define (spawn-waiters k n acc)
    (if (< k n)
        (spawn-waiters (+ k 1) n
          (cons (spawn (lambda ()
                         (let ((msg (receive-after 'wait)))
                           (send me (* 2 msg)))))
                acc))
        acc))
  (define waiters (spawn-waiters 0 8 '()))
  (define (send-all ws i)
    (if (null? ws) #t (begin (send (car ws) i) (send-all (cdr ws) (+ i 1)))))
  (send-all waiters 1)
  (define (collect k acc)
    (if (= k 0)
        acc
        (let ((msg (receive-after 10000)))
          (if msg (collect (- k 1) (+ acc msg)) -1))))
  (define result (collect 8 0)))
)eta");
    /// 2 * (1 + ... + 8)
    BOOST_TEST(harness.as_int(result) == 72);
}

BOOST_AUTO_TEST_CASE(actor_suspended_receive_times_out_on_deadline) {
    /// A finite receive-after in a suspended actor still times out, at its
    /// deadline counted from the first attempt, while another actor on the
    /// same single scheduler thread waits with no deadline at all.
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ActorHarness harness;
    const auto start = std::chrono::steady_clock::now();
    auto result = harness.run_module(R"eta(
(module actor.runtime.suspended_timeout
  (import std.actor)
  (define me (self))
  (define sleeper (spawn (lambda () (send me (list 'sleeper (receive-after 'wait))))))
  (spawn (lambda () (send me (list 'timer (receive-after 150)))))
  (define first (receive-after 10000))
  (send sleeper 'wake)
  (define second (receive-after 10000))
  (define result
    (and (equal? first '(timer #f))
         (equal? second '(sleeper wake)))))
)eta");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    BOOST_TEST(result == eta::runtime::nanbox::True);
    BOOST_TEST(elapsed >= 150);
    BOOST_TEST(elapsed < 5000);
}

BOOST_AUTO_TEST_CASE(actor_suspended_selective_receive_waits_past_unwanted_messages) {
    /// receive-match suspends while only unwanted messages are queued, and
    /// wakes for the wanted one sent later; the unwanted ones stay queued
    /// in order.
    ScopedEnvVar schedulers("ETA_ACTOR_SCHEDULERS", "1");
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.suspended_selective
  (import std.actor)
  (define me (self))
  (define picky
    (spawn
      (lambda ()
        (let* ((wanted (receive-match (lambda (m) (eq? (car m) 'wanted)) 10000))
               (rest1 (receive-after 0))
               (rest2 (receive-after 0)))
          (send me (list wanted rest1 rest2))))))
  (send picky '(noise 1))
  (send picky '(noise 2))
  (receive-after 100)
  (send picky '(wanted 3))
  (define reply (receive-after 10000))
  (define result (equal? reply '((wanted 3) (noise 1) (noise 2)))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_selective_receive_preserves_unmatched_order) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.selective
  (import std.actor)
  (define me (self))
  (send me (list 'a 1))
  (send me (list 'b 2))
  (send me (list 'a 3))
  (define matched (receive-match (match-list 'b 1) 0))
  (define left-1 (receive-after 0))
  (define left-2 (receive-after 0))
  (define left-3 (receive-after 0))
  (define result
    (and (pair? matched)
         (eq? (car matched) 'b)
         (= (car (cdr matched)) 2)
         (pair? left-1)
         (eq? (car left-1) 'a)
         (= (car (cdr left-1)) 1)
         (pair? left-2)
         (eq? (car left-2) 'a)
         (= (car (cdr left-2)) 3)
         (not left-3))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_receive_match_clause_order_prefers_first_match) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.clause.order
  (import std.actor)
  (define me (self))
  (send me 'tick)
  (define selected
    (receive-match
      (list
        (match-case (match-predicate (lambda (msg) #t))
                    (lambda (msg) 'first))
        (match-case (match-symbol 'tick)
                    (lambda (msg) 'second)))
      0
      (lambda () 'timeout)))
  (define result (eq? selected 'first)))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_link_exit_turns_into_exit_message_when_trapping) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.link.trap
  (import std.actor)
  (trap-exit! #t)
  (define child (spawn (lambda () (receive-after 10000))))
  (define linked (link child))
  (define exited (exit child 'shutdown))
  (define msg (receive-after 1000))
  (trap-exit! #f)
  (define result
    (and linked
         exited
         (pair? msg)
         (eq? (car msg) 'EXIT)
         (pid? (car (cdr msg)))
         (eq? (car (cdr (cdr msg))) 'shutdown))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_monitor_down_delivered_exactly_once) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.monitor.down
  (import std.actor)
  (define child (spawn (lambda () (receive-after 10000))))
  (define ref (monitor child))
  (define exited (exit child 'shutdown))
  (define msg (receive-after 1000))
  (define next (receive-after 0))
  (define result
    (and exited
         (pair? msg)
         (eq? (car msg) 'DOWN)
         (= (car (cdr msg)) ref)
         (eq? (car (cdr (cdr msg))) 'process)
         (pid? (car (cdr (cdr (cdr msg)))))
         (eq? (car (cdr (cdr (cdr (cdr msg))))) 'shutdown)
         (not next))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_demonitor_flush_removes_queued_down) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.demonitor.flush
  (import std.actor)
  (define child (spawn (lambda () (receive-after 10000))))
  (define ref (monitor child))
  (define exited (exit child 'shutdown))
  (define queued (mailbox-length))
  (demonitor ref #t)
  (define msg (receive-after 0))
  (define result
    (and exited
         (> queued 0)
         (not msg))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_registry_round_trip_and_send_by_name) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.registry
  (import std.actor)
  (define me (self))
  (define registered-ok (register 'main me))
  (define found (whereis 'main))
  (define sent (send 'main 77))
  (define got (receive-after 100))
  (define names (registered))
  (define unregistered-ok (unregister 'main))
  (define gone (whereis 'main))
  (define result
    (and registered-ok
         (pid? found)
         (member 'main names)
         (= sent 77)
         (= got 77)
         unregistered-ok
         (not gone))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_registry_rejects_name_collision_and_clears_dead_pid) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.registry.collision
  (import std.actor)
  (define child-a (spawn (lambda () (receive-after 10000))))
  (define child-b (spawn (lambda () (receive-after 10000))))
  (define first (register 'worker child-a))
  (define second (register 'worker child-b))
  (define killed-a (exit child-a 'shutdown))
  (define gone (whereis 'worker))
  (define killed-b (exit child-b 'shutdown))
  (define result
    (and first
         (not second)
         killed-a
         (not gone)
         killed-b)))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_supervisor_one_for_one_restarts_only_failed_child) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.supervisor.one_for_one
  (import std.actor std.actor.supervisor)

  (defun started? (msg)
    (and (pair? msg)
         (eq? (car msg) 'started)
         (pair? (cdr msg))
         (pair? (cdr (cdr msg)))))

  (defun started-id (msg)
    (car (cdr msg)))

  (defun started-pid (msg)
    (car (cdr (cdr msg))))

  (defun pid-for (id a b c)
    (cond
      ((and (started? a) (eq? (started-id a) id)) (started-pid a))
      ((and (started? b) (eq? (started-id b) id)) (started-pid b))
      ((and (started? c) (eq? (started-id c) id)) (started-pid c))
      (else #f)))

  (define parent (self))
  (define specs
    (list
      (make-child-spec 'a (lambda () (send parent (list 'started 'a (self))) (receive-after 5000)))
      (make-child-spec 'b (lambda () (send parent (list 'started 'b (self))) (receive-after 5000)))
      (make-child-spec 'c (lambda () (send parent (list 'started 'c (self))) (receive-after 5000)))))

  (define supervisor
    (one-for-one specs 'max-restarts 10 'max-seconds 5))

  (define m1 (receive-after 1000))
  (define m2 (receive-after 1000))
  (define m3 (receive-after 1000))

  (define pid-a (pid-for 'a m1 m2 m3))
  (define pid-b (pid-for 'b m1 m2 m3))
  (define pid-c (pid-for 'c m1 m2 m3))

  (define crashed (and pid-b (exit pid-b 'shutdown)))
  (define restarted (receive-after 2000))
  (define extra (receive-after 250))
  (define restarted-pid (if (started? restarted) (started-pid restarted) #f))
  (define _cleanup-supervisor (kill supervisor))
  (define _cleanup-a (and pid-a (exit pid-a 'shutdown)))
  (define _cleanup-b (and restarted-pid (exit restarted-pid 'shutdown)))
  (define _cleanup-c (and pid-c (exit pid-c 'shutdown)))

  (define result
    (and (pid? supervisor)
         (started? m1)
         (started? m2)
         (started? m3)
         (pid? pid-a)
         (pid? pid-b)
         (pid? pid-c)
         crashed
         (started? restarted)
         (eq? (started-id restarted) 'b)
         (pid? (started-pid restarted))
         (not (equal? (started-pid restarted) pid-b))
         (not extra))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_supervisor_one_for_all_restarts_entire_group) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.supervisor.one_for_all
  (import std.actor std.actor.supervisor)

  (defun started? (msg)
    (and (pair? msg)
         (eq? (car msg) 'started)
         (pair? (cdr msg))
         (pair? (cdr (cdr msg)))))

  (defun started-id (msg)
    (car (cdr msg)))

  (defun started-pid (msg)
    (car (cdr (cdr msg))))

  (defun pid-for (id a b c)
    (cond
      ((and (started? a) (eq? (started-id a) id)) (started-pid a))
      ((and (started? b) (eq? (started-id b) id)) (started-pid b))
      ((and (started? c) (eq? (started-id c) id)) (started-pid c))
      (else #f)))

  (defun member-id? (id a b c)
    (or (and (started? a) (eq? (started-id a) id))
        (and (started? b) (eq? (started-id b) id))
        (and (started? c) (eq? (started-id c) id))))

  (define parent (self))
  (define specs
    (list
      (make-child-spec 'a (lambda () (send parent (list 'started 'a (self))) (receive-after 5000)))
      (make-child-spec 'b (lambda () (send parent (list 'started 'b (self))) (receive-after 5000)))
      (make-child-spec 'c (lambda () (send parent (list 'started 'c (self))) (receive-after 5000)))))

  (define supervisor
    (one-for-all specs 'max-restarts 10 'max-seconds 5))

  (define i1 (receive-after 1000))
  (define i2 (receive-after 1000))
  (define i3 (receive-after 1000))
  (define pid-a (pid-for 'a i1 i2 i3))
  (define pid-b (pid-for 'b i1 i2 i3))
  (define pid-c (pid-for 'c i1 i2 i3))

  (define crashed (and pid-b (exit pid-b 'shutdown)))

  (define r1 (receive-after 2000))
  (define r2 (receive-after 2000))
  (define r3 (receive-after 2000))
  (define r4 (receive-after 250))

  (define rpid-a (pid-for 'a r1 r2 r3))
  (define rpid-b (pid-for 'b r1 r2 r3))
  (define rpid-c (pid-for 'c r1 r2 r3))
  (define _cleanup-supervisor (kill supervisor))
  (define _cleanup-a (and rpid-a (exit rpid-a 'shutdown)))
  (define _cleanup-b (and rpid-b (exit rpid-b 'shutdown)))
  (define _cleanup-c (and rpid-c (exit rpid-c 'shutdown)))

  (define result
    (and (pid? supervisor)
         crashed
         (member-id? 'a r1 r2 r3)
         (member-id? 'b r1 r2 r3)
         (member-id? 'c r1 r2 r3)
         (pid? rpid-a)
         (pid? rpid-b)
         (pid? rpid-c)
         (not (equal? rpid-a pid-a))
         (not (equal? rpid-b pid-b))
         (not (equal? rpid-c pid-c))
         (not r4))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_supervisor_rest_for_one_restarts_suffix_only) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.supervisor.rest_for_one
  (import std.actor std.actor.supervisor)

  (defun started? (msg)
    (and (pair? msg)
         (eq? (car msg) 'started)
         (pair? (cdr msg))
         (pair? (cdr (cdr msg)))))

  (defun started-id (msg)
    (car (cdr msg)))

  (defun started-pid (msg)
    (car (cdr (cdr msg))))

  (defun pid-for (id a b c)
    (cond
      ((and (started? a) (eq? (started-id a) id)) (started-pid a))
      ((and (started? b) (eq? (started-id b) id)) (started-pid b))
      ((and (started? c) (eq? (started-id c) id)) (started-pid c))
      (else #f)))

  (define parent (self))
  (define specs
    (list
      (make-child-spec 'a (lambda () (send parent (list 'started 'a (self))) (receive-after 5000)))
      (make-child-spec 'b (lambda () (send parent (list 'started 'b (self))) (receive-after 5000)))
      (make-child-spec 'c (lambda () (send parent (list 'started 'c (self))) (receive-after 5000)))))

  (define supervisor
    (rest-for-one specs 'max-restarts 10 'max-seconds 5))

  (define i1 (receive-after 1000))
  (define i2 (receive-after 1000))
  (define i3 (receive-after 1000))
  (define pid-a (pid-for 'a i1 i2 i3))
  (define pid-b (pid-for 'b i1 i2 i3))
  (define pid-c (pid-for 'c i1 i2 i3))

  (define crashed (and pid-b (exit pid-b 'shutdown)))

  (define r1 (receive-after 2000))
  (define r2 (receive-after 2000))
  (define r3 (receive-after 250))

  (define rpid-b (pid-for 'b r1 r2 #f))
  (define rpid-c (pid-for 'c r1 r2 #f))
  (define _cleanup-supervisor (kill supervisor))
  (define _cleanup-a (and pid-a (exit pid-a 'shutdown)))
  (define _cleanup-b (and rpid-b (exit rpid-b 'shutdown)))
  (define _cleanup-c (and rpid-c (exit rpid-c 'shutdown)))

  (define result
    (and (pid? supervisor)
         (pid? pid-a)
         crashed
         (pid? rpid-b)
         (pid? rpid-c)
         (not (equal? rpid-b pid-b))
         (not (equal? rpid-c pid-c))
         (not r3))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_supervisor_restart_intensity_exits_with_shutdown_reason) {
    ActorHarness harness;
    auto result = harness.run_module(R"eta(
(module actor.runtime.supervisor.restart_intensity
  (import std.actor std.actor.supervisor)

  (defun started? (msg)
    (and (pair? msg)
         (eq? (car msg) 'started)
         (pair? (cdr msg))
         (pair? (cdr (cdr msg)))))

  (defun down? (msg)
    (and (pair? msg)
         (eq? (car msg) 'DOWN)
         (pair? (cdr msg))
         (pair? (cdr (cdr msg)))
         (pair? (cdr (cdr (cdr msg))))
         (pair? (cdr (cdr (cdr (cdr msg)))))))

  (define parent (self))
  (define spec
    (make-child-spec 'worker
                     (lambda ()
                       (send parent (list 'started 'worker (self)))
                       (receive-after 5000))))

  (define supervisor
    (one-for-one (list spec) 'max-restarts 1 'max-seconds 5))
  (define sup-ref (monitor supervisor))

  (define s1 (receive-after 1000))
  (define pid-1 (if (started? s1) (car (cdr (cdr s1))) #f))
  (define k1 (and pid-1 (exit pid-1 'shutdown)))

  (define s2 (receive-after 2000))
  (define pid-2 (if (started? s2) (car (cdr (cdr s2))) #f))
  (define k2 (and pid-2 (exit pid-2 'shutdown)))

  (define down (receive-after 2000))
  (define maybe-third (receive-after 250))
  (define reason
    (if (down? down)
        (car (cdr (cdr (cdr (cdr down)))))
        #f))

  (define result
    (and (pid? supervisor)
         sup-ref
         (started? s1)
         (started? s2)
         k1
         k2
         (down? down)
         (= (car (cdr down)) sup-ref)
         (pair? reason)
         (eq? (car reason) 'shutdown)
         (eq? (car (cdr reason)) 'restart-intensity-exceeded)
         (not maybe-third))))
)eta");
    BOOST_TEST(result == eta::runtime::nanbox::True);
}

BOOST_AUTO_TEST_CASE(actor_distribution_transport_handshake_and_remote_send_round_trip) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::memory::heap::Heap;
    using eta::runtime::memory::intern::InternTable;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    std::string error;
    BOOST_REQUIRE(server.configure_node("eta@server", "cookie-123", &error));
    BOOST_REQUIRE(client.configure_node("eta@client", "cookie-123", &error));

    std::string endpoint;
    BOOST_REQUIRE_MESSAGE(server.node_listen(loopback_endpoint(), &error, &endpoint), error);
    BOOST_REQUIRE_MESSAGE(client.node_connect(endpoint, &error), error);

    const bool handshake_complete = wait_until([&]() {
        return server.connected_nodes().size() == 1u
            && client.connected_nodes().size() == 1u;
    });
    BOOST_REQUIRE(handshake_complete);

    Heap send_heap(4u * 1024u * 1024u);
    InternTable send_intern;
    auto to_server = encode_fixnum_payload(send_heap, send_intern, 42);

    const auto first_status = client.send_checked(*server_pid, std::move(to_server));
    BOOST_TEST(
        static_cast<int>(first_status)
        == static_cast<int>(ActorSystem::SendStatus::Delivered));

    auto received_server = server.receive(*server_pid, std::chrono::milliseconds(1000));
    BOOST_REQUIRE(received_server.has_value());
    BOOST_TEST(
        static_cast<int>(received_server->kind)
        == static_cast<int>(ActorSystem::Message::Kind::Payload));

    Heap recv_heap(4u * 1024u * 1024u);
    InternTable recv_intern;
    auto decoded_server = decode_fixnum_payload(
        std::span<const std::uint8_t>(received_server->payload),
        recv_heap,
        recv_intern);
    BOOST_REQUIRE(decoded_server.has_value());
    BOOST_TEST(*decoded_server == 42);

    auto pid_payload = encode_pid_payload(send_heap, send_intern, *client_pid);
    const auto second_status = client.send_checked(*server_pid, std::move(pid_payload));
    BOOST_TEST(
        static_cast<int>(second_status)
        == static_cast<int>(ActorSystem::SendStatus::Delivered));

    auto pid_message = server.receive(*server_pid, std::chrono::milliseconds(1000));
    BOOST_REQUIRE(pid_message.has_value());
    auto reply_target = decode_pid_payload(
        std::span<const std::uint8_t>(pid_message->payload),
        recv_heap,
        recv_intern);
    BOOST_REQUIRE(reply_target.has_value());
    BOOST_TEST(reply_target->node_id == client_pid->node_id);
    BOOST_TEST(reply_target->actor_id == client_pid->actor_id);
    BOOST_TEST(reply_target->incarnation == client_pid->incarnation);

    auto ack_payload = encode_symbol_payload(send_heap, send_intern, "pong");
    BOOST_TEST(server.bind_current_thread_pid(*server_pid));
    const auto reply_status = server.send_checked(*reply_target, std::move(ack_payload));
    BOOST_TEST(
        static_cast<int>(reply_status)
        == static_cast<int>(ActorSystem::SendStatus::Delivered));
    server.unbind_current_thread_pid();

    auto received_client = client.receive(*client_pid, std::chrono::milliseconds(1000));
    BOOST_REQUIRE(received_client.has_value());
    auto decoded_client = decode_symbol_payload(
        std::span<const std::uint8_t>(received_client->payload),
        recv_heap,
        recv_intern);
    BOOST_REQUIRE(decoded_client.has_value());
    BOOST_TEST(*decoded_client == "pong");
}

BOOST_AUTO_TEST_CASE(actor_distribution_transport_rejects_bad_cookie) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    std::string error;
    BOOST_REQUIRE(server.configure_node("eta@server", "cookie-good", &error));
    BOOST_REQUIRE(client.configure_node("eta@client", "cookie-bad", &error));

    std::string endpoint;
    BOOST_REQUIRE_MESSAGE(server.node_listen(loopback_endpoint(), &error, &endpoint), error);
    const bool connected = client.node_connect(endpoint, &error);
    BOOST_TEST(!connected);

    const bool no_nodes = wait_until([&]() {
        return server.connected_nodes().empty() && client.connected_nodes().empty();
    });
    BOOST_TEST(no_nodes);
}

BOOST_AUTO_TEST_CASE(actor_distribution_node_monitor_reports_nodeup_and_disconnect_nodedown_once) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    auto node_ref = server.monitor_node(*server_pid, "eta@client");
    BOOST_REQUIRE(node_ref.has_value());

    establish_distribution_link(
        server,
        client,
        "eta@server",
        "eta@client",
        "cookie-node-monitor",
        loopback_endpoint());

    auto node_up = server.receive(*server_pid, std::chrono::milliseconds(1000));
    BOOST_REQUIRE(node_up.has_value());
    BOOST_TEST(
        static_cast<int>(node_up->kind)
        == static_cast<int>(ActorSystem::Message::Kind::NodeUp));
    BOOST_TEST(node_up->monitor_ref == *node_ref);
    BOOST_TEST(node_up->node_name == "eta@client");
    BOOST_TEST(node_up->node_id != 0u);

    auto no_extra_up = server.receive(*server_pid, std::chrono::milliseconds(0));
    BOOST_TEST(!no_extra_up.has_value());

    BOOST_TEST(server.disconnect_node("eta@client"));
    auto node_down = server.receive(*server_pid, std::chrono::milliseconds(1500));
    BOOST_REQUIRE(node_down.has_value());
    BOOST_TEST(
        static_cast<int>(node_down->kind)
        == static_cast<int>(ActorSystem::Message::Kind::NodeDown));
    BOOST_TEST(node_down->monitor_ref == *node_ref);
    BOOST_TEST(node_down->node_name == "eta@client");
    BOOST_TEST(
        static_cast<int>(node_down->reason.kind)
        == static_cast<int>(ActorSystem::ExitReason::Kind::NoConnection));

    auto no_extra_down = server.receive(*server_pid, std::chrono::milliseconds(0));
    BOOST_TEST(!no_extra_down.has_value());
}

BOOST_AUTO_TEST_CASE(actor_distribution_node_monitor_reports_bad_cookie_reconnect_attempt) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem bad_client;

    auto server_pid = server.register_current_thread_actor();
    auto bad_client_pid = bad_client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(bad_client_pid.has_value());

    auto node_ref = server.monitor_node(*server_pid, "eta@client");
    BOOST_REQUIRE(node_ref.has_value());

    std::string error;
    BOOST_REQUIRE(server.configure_node("eta@server", "cookie-good", &error));
    BOOST_REQUIRE(bad_client.configure_node("eta@client", "cookie-bad", &error));

    std::string endpoint;
    BOOST_REQUIRE_MESSAGE(server.node_listen(loopback_endpoint(), &error, &endpoint), error);
    const bool connected = bad_client.node_connect(endpoint, &error);
    BOOST_TEST(!connected);

    auto node_down = server.receive(*server_pid, std::chrono::milliseconds(1500));
    BOOST_REQUIRE(node_down.has_value());
    BOOST_TEST(
        static_cast<int>(node_down->kind)
        == static_cast<int>(ActorSystem::Message::Kind::NodeDown));
    BOOST_TEST(node_down->monitor_ref == *node_ref);
    BOOST_TEST(node_down->node_name == "eta@client");
    BOOST_TEST(
        static_cast<int>(node_down->reason.kind)
        == static_cast<int>(ActorSystem::ExitReason::Kind::BadCookie));
}

BOOST_AUTO_TEST_CASE(actor_distribution_remote_monitor_down_normal_exit_exactly_once) {
    run_remote_monitor_exit_case(
        /*crash=*/false,
        eta::runtime::actor::ActorSystem::ExitReason::Kind::Normal);
}

BOOST_AUTO_TEST_CASE(actor_distribution_remote_monitor_down_error_exit_exactly_once) {
    run_remote_monitor_exit_case(
        /*crash=*/true,
        eta::runtime::actor::ActorSystem::ExitReason::Kind::Error);
}

/// An actor stopped by a full mailbox ('stop) is reported as mailbox-full on another node.
BOOST_AUTO_TEST_CASE(actor_distribution_remote_monitor_down_mailbox_full) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::actor::MailboxFullAction;
    using eta::runtime::actor::SpawnOptions;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    establish_distribution_link(
        server,
        client,
        "eta@server",
        "eta@client",
        "cookie-remote-mailbox-full",
        loopback_endpoint());

    std::promise<void> gate;
    auto opened = gate.get_future().share();
    /// Opens the gate on every way out, so a failed check cannot leave the worker blocked.
    struct OpenGate {
        std::promise<void>& gate;
        ~OpenGate() {
            try { gate.set_value(); } catch (const std::future_error&) {}
        }
    } open_gate{gate};
    SpawnOptions options;
    options.mailbox_limit = 2;
    options.on_full = MailboxFullAction::Stop;
    /// Never reads its mailbox.
    auto worker = server.spawn(
        [opened](const eta::runtime::types::Pid&) { opened.wait(); },
        options);
    BOOST_REQUIRE(worker.has_value());

    auto monitor_ref = client.monitor(*client_pid, *worker);
    BOOST_REQUIRE(monitor_ref.has_value());

    /// Over the same link as the monitor request, so ordered after it.
    for (std::uint8_t i = 1; i <= 3; ++i) {
        BOOST_TEST(client.send(*worker, ActorSystem::BinaryMessage{i}));
    }

    auto down = client.receive(*client_pid, std::chrono::milliseconds(5000));
    BOOST_REQUIRE(down.has_value());
    BOOST_TEST(
        static_cast<int>(down->kind)
        == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
    BOOST_TEST(down->monitor_ref == *monitor_ref);
    BOOST_TEST(
        static_cast<int>(down->reason.kind)
        == static_cast<int>(ActorSystem::ExitReason::Kind::MailboxFull));
}

/// A remote monitor on a process that has already gone gets DOWN noproc.
BOOST_AUTO_TEST_CASE(actor_distribution_remote_monitor_of_exited_process_gives_noproc) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    establish_distribution_link(
        server,
        client,
        "eta@server",
        "eta@client",
        "cookie-remote-noproc",
        loopback_endpoint());

    auto worker = server.spawn([](const eta::runtime::types::Pid&) {});
    BOOST_REQUIRE(worker.has_value());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    while (server.pid_exists(*worker) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    BOOST_REQUIRE(!server.pid_exists(*worker));

    auto monitor_ref = client.monitor(*client_pid, *worker);
    BOOST_REQUIRE(monitor_ref.has_value());

    auto down = client.receive(*client_pid, std::chrono::milliseconds(5000));
    BOOST_REQUIRE(down.has_value());
    BOOST_TEST(
        static_cast<int>(down->kind)
        == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
    BOOST_TEST(down->monitor_ref == *monitor_ref);
    BOOST_TEST(
        static_cast<int>(down->reason.kind)
        == static_cast<int>(ActorSystem::ExitReason::Kind::NoProc));
}

BOOST_AUTO_TEST_CASE(actor_distribution_remote_monitor_down_on_node_loss) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    establish_distribution_link(
        server,
        client,
        "eta@server",
        "eta@client",
        "cookie-node-loss",
        loopback_endpoint());

    auto worker = server.spawn([&server](const eta::runtime::types::Pid& pid) {
        (void)server.receive(pid, std::nullopt);
    });
    BOOST_REQUIRE(worker.has_value());

    auto monitor_ref = client.monitor(*client_pid, *worker);
    BOOST_REQUIRE(monitor_ref.has_value());

    BOOST_TEST(client.disconnect_node("eta@server"));

    auto down = client.receive(*client_pid, std::chrono::milliseconds(5000));
    BOOST_REQUIRE(down.has_value());
    BOOST_TEST(
        static_cast<int>(down->kind)
        == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
    BOOST_TEST(down->monitor_ref == *monitor_ref);
    BOOST_TEST(down->pid.node_id == worker->node_id);
    BOOST_TEST(down->pid.actor_id == worker->actor_id);
    BOOST_TEST(down->pid.incarnation == worker->incarnation);
    BOOST_TEST(
        static_cast<int>(down->reason.kind)
        == static_cast<int>(ActorSystem::ExitReason::Kind::NoConnection));

    auto extra = client.receive(*client_pid, std::chrono::milliseconds(0));
    BOOST_TEST(!extra.has_value());
}

BOOST_AUTO_TEST_CASE(actor_distribution_remote_demonitor_flush_suppresses_stale_down) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem server;
    ActorSystem client;

    auto server_pid = server.register_current_thread_actor();
    auto client_pid = client.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    BOOST_REQUIRE(client_pid.has_value());

    establish_distribution_link(
        server,
        client,
        "eta@server",
        "eta@client",
        "cookie-demonitor",
        loopback_endpoint());

    auto worker = server.spawn([&server](const eta::runtime::types::Pid& pid) {
        (void)server.receive(pid, std::nullopt);
    });
    BOOST_REQUIRE(worker.has_value());

    auto monitor_ref = client.monitor(*client_pid, *worker);
    BOOST_REQUIRE(monitor_ref.has_value());

    BOOST_TEST(client.demonitor(*client_pid, *monitor_ref, true));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    eta::runtime::actor::ActorSystem::BinaryMessage trigger{0x01u};
    BOOST_TEST(server.send(*worker, std::move(trigger)));

    auto down = client.receive(*client_pid, std::chrono::milliseconds(400));
    BOOST_TEST(!down.has_value());
}

BOOST_AUTO_TEST_SUITE_END()
