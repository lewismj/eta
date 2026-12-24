#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "eta/runtime/actor/actor_system.h"
#include "eta/runtime/core_primitives_internal.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/numeric_value.h"
#include "eta/nng/wire_format.h"

namespace eta::runtime {

namespace {

struct DecodedExitSignal {
    actor::ActorSystem::ExitReason reason{};
    bool untrappable{false};
};

std::expected<types::Pid, RuntimeError> expect_pid(
    Heap& heap,
    LispVal value,
    const std::string& op_name) {
    if (!ops::is_boxed(value) || ops::tag(value) != Tag::HeapObject) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            op_name + ": expected pid"}});
    }

    auto* pid = heap.try_get_as<ObjectKind::Pid, types::Pid>(ops::payload(value));
    if (!pid) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            op_name + ": expected pid"}});
    }

    return *pid;
}

std::optional<types::Pid> try_decode_pid(
    Heap& heap,
    LispVal value) {
    if (!ops::is_boxed(value) || ops::tag(value) != Tag::HeapObject) {
        return std::nullopt;
    }

    auto* pid = heap.try_get_as<ObjectKind::Pid, types::Pid>(ops::payload(value));
    if (!pid) return std::nullopt;
    return *pid;
}

/**
 * @brief A remote registered-name target: (name . node), name a symbol or
 *        string, node a string or symbol.
 */
std::optional<std::pair<std::string, std::string>> try_decode_named_target(
    Heap& heap,
    InternTable& intern_table,
    LispVal value) {
    if (!ops::is_boxed(value) || ops::tag(value) != Tag::HeapObject) return std::nullopt;
    auto* cell = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(value));
    if (!cell) return std::nullopt;

    auto text_of = [&intern_table](LispVal v) -> std::optional<std::string> {
        if (!ops::is_boxed(v)) return std::nullopt;
        const auto tag = ops::tag(v);
        if (tag != Tag::Symbol && tag != Tag::String) return std::nullopt;
        auto text = intern_table.get_string(ops::payload(v));
        if (!text.has_value()) return std::nullopt;
        return std::string(*text);
    };

    auto name = text_of(cell->car);
    auto node = text_of(cell->cdr);
    if (!name || !node) return std::nullopt;
    return std::make_pair(std::move(*name), std::move(*node));
}

std::expected<types::Pid, RuntimeError> expect_current_pid(
    vm::VM* vm,
    std::string_view op_name) {
    if (!vm || !vm->actor_system()) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::InternalError,
            std::string(op_name) + ": actor system is not available"}});
    }

    auto current = vm->actor_system()->current_pid();
    if (!current.has_value()) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::InternalError,
            std::string(op_name) + ": current thread has no actor identity"}});
    }

    return *current;
}

[[nodiscard]] bool symbol_eq(
    LispVal value,
    InternTable& intern_table,
    std::string_view expected) {
    if (!ops::is_boxed(value) || ops::tag(value) != Tag::Symbol) return false;
    auto name = intern_table.get_string(ops::payload(value));
    return name.has_value() && *name == expected;
}

std::expected<std::string, RuntimeError> decode_registry_name(
    InternTable& intern_table,
    LispVal value,
    std::string_view op_name) {
    if (!ops::is_boxed(value)) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": expected symbol or string name"}});
    }

    const auto tag = ops::tag(value);
    if (tag != Tag::Symbol && tag != Tag::String) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": expected symbol or string name"}});
    }

    auto name = intern_table.get_string(ops::payload(value));
    if (!name.has_value()) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": invalid symbol/string name"}});
    }
    return std::string(*name);
}

std::expected<std::string, RuntimeError> decode_text_value(
    InternTable& intern_table,
    LispVal value,
    std::string_view op_name,
    std::string_view value_name) {
    if (!ops::is_boxed(value)) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": expected symbol or string for "
                + std::string(value_name)}});
    }

    const auto tag = ops::tag(value);
    if (tag != Tag::Symbol && tag != Tag::String) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": expected symbol or string for "
                + std::string(value_name)}});
    }

    auto text = intern_table.get_string(ops::payload(value));
    if (!text.has_value()) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": invalid " + std::string(value_name)}});
    }
    return std::string(*text);
}

struct NodeOptions {
    std::optional<std::string> node_name{};
    std::optional<std::string> cookie{};
    actor::NodeTransport::Settings settings{};
    /// node-connect only.
    bool reconnect{false};
};

std::expected<bool, RuntimeError> decode_bool_option(
    LispVal value,
    std::string_view op_name,
    std::string_view key) {
    if (value == nanbox::True) return true;
    if (value == nanbox::False) return false;
    return std::unexpected(RuntimeError{VMError{
        RuntimeErrorCode::TypeError,
        std::string(op_name) + ": option '" + std::string(key) + "' expects #t or #f"}});
}

std::expected<std::int64_t, RuntimeError> decode_positive_int_option(
    Heap& heap,
    LispVal value,
    std::string_view op_name,
    std::string_view key) {
    auto numeric = classify_numeric(value, heap);
    if (!numeric.is_valid() || !numeric.is_fixnum() || numeric.int_val <= 0) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": option '" + std::string(key) + "' expects a positive integer"}});
    }
    return numeric.int_val;
}

/**
 * Options of node-listen / node-connect:
 *   'name (or 'node-name) and 'cookie  node identity (given together)
 *   'fingerprint string                must equal the peer's (e.g. a lock hash)
 *   'tick-ms n                         liveness tick; silent for 4 ticks = down
 *   'insecure #t                       allow plain tcp to non-loopback hosts
 *   'allow-version-mismatch #t         accept peers of another runtime release
 *   'max-frame-bytes n                 largest frame accepted from a peer
 *   'send-queue-bytes n                queued bytes to a peer before sends are refused
 *   'reconnect #t                      node-connect only: dial again when the connection is lost
 *   'tls-cert path / 'tls-key path     this node's certificate and key (PEM), for tls+tcp://
 *   'tls-ca path                       CA that peers' certificates must chain to (PEM)
 */
std::expected<NodeOptions, RuntimeError> decode_node_options(
    Heap& heap,
    InternTable& intern_table,
    std::span<const LispVal> args,
    std::size_t start_index,
    std::string_view op_name) {
    NodeOptions options;
    if (args.size() <= start_index) return options;

    if (((args.size() - start_index) % 2u) != 0u) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": expected key/value option pairs"}});
    }

    for (std::size_t index = start_index; index < args.size(); index += 2u) {
        auto key = decode_registry_name(intern_table, args[index], op_name);
        if (!key.has_value()) return std::unexpected(key.error());
        const LispVal raw_value = args[index + 1u];

        if (*key == "insecure" || *key == "allow-version-mismatch" || *key == "reconnect") {
            auto flag = decode_bool_option(raw_value, op_name, *key);
            if (!flag.has_value()) return std::unexpected(flag.error());
            if (*key == "insecure") {
                options.settings.allow_insecure_remote = *flag;
            } else if (*key == "reconnect") {
                if (op_name != "%actor-node-connect") {
                    return std::unexpected(RuntimeError{VMError{
                        RuntimeErrorCode::TypeError,
                        std::string(op_name) + ": 'reconnect is an option of node-connect"}});
                }
                options.reconnect = *flag;
            } else {
                options.settings.allow_version_mismatch = *flag;
            }
            continue;
        }
        if (*key == "tick-ms" || *key == "max-frame-bytes" || *key == "send-queue-bytes") {
            auto number = decode_positive_int_option(heap, raw_value, op_name, *key);
            if (!number.has_value()) return std::unexpected(number.error());
            if (*key == "tick-ms") {
                options.settings.tick_interval = std::chrono::milliseconds(*number);
            } else if (*key == "max-frame-bytes") {
                options.settings.max_frame_bytes = static_cast<std::size_t>(*number);
            } else {
                options.settings.max_send_queue_bytes = static_cast<std::size_t>(*number);
            }
            continue;
        }

        auto value = decode_text_value(
            intern_table,
            raw_value,
            op_name,
            "option value");
        if (!value.has_value()) return std::unexpected(value.error());

        if (*key == "name" || *key == "node-name") {
            options.node_name = std::move(*value);
            continue;
        }
        if (*key == "cookie") {
            options.cookie = std::move(*value);
            continue;
        }
        if (*key == "fingerprint") {
            options.settings.fingerprint = std::move(*value);
            continue;
        }
        if (*key == "tls-cert") {
            options.settings.tls_cert_file = std::move(*value);
            continue;
        }
        if (*key == "tls-key") {
            options.settings.tls_key_file = std::move(*value);
            continue;
        }
        if (*key == "tls-ca") {
            options.settings.tls_ca_file = std::move(*value);
            continue;
        }

        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": unsupported option '" + *key + "'"}});
    }

    if (options.node_name.has_value() != options.cookie.has_value()) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name)
                + ": provide both 'node-name (or 'name) and 'cookie when overriding node identity"}});
    }

    return options;
}

std::expected<std::optional<std::chrono::milliseconds>, RuntimeError> decode_receive_timeout(
    Heap& heap,
    InternTable& intern_table,
    LispVal timeout_value) {
    if (timeout_value == nanbox::False) {
        return std::chrono::milliseconds(0);
    }

    if (symbol_eq(timeout_value, intern_table, "wait")) {
        return std::nullopt;
    }

    auto numeric = classify_numeric(timeout_value, heap);
    if (!numeric.is_valid() || !numeric.is_fixnum() || numeric.int_val < 0) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            "%actor-receive: timeout must be a non-negative integer, #f, or 'wait"}});
    }

    return std::chrono::milliseconds(numeric.int_val);
}

/// A mailbox limit: a positive integer, or #f or 0 for none (0 returned).
std::expected<std::size_t, RuntimeError> decode_mailbox_limit(
    Heap& heap,
    LispVal value,
    std::string_view op_name) {
    if (value == nanbox::False) return std::size_t{0};
    auto numeric = classify_numeric(value, heap);
    if (!numeric.is_valid() || !numeric.is_fixnum() || numeric.int_val < 0) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": a mailbox limit is a non-negative integer or #f"}});
    }
    return static_cast<std::size_t>(numeric.int_val);
}

/// 'refuse or 'stop.
std::expected<actor::MailboxFullAction, RuntimeError> decode_on_full(
    InternTable& intern_table,
    LispVal value,
    std::string_view op_name) {
    if (symbol_eq(value, intern_table, "refuse")) return actor::MailboxFullAction::Refuse;
    if (symbol_eq(value, intern_table, "stop")) return actor::MailboxFullAction::Stop;
    return std::unexpected(RuntimeError{VMError{
        RuntimeErrorCode::TypeError,
        std::string(op_name) + ": on full is 'refuse or 'stop"}});
}

std::expected<actor::ActorSystem::MonitorRef, RuntimeError> decode_monitor_ref(
    Heap& heap,
    LispVal value,
    std::string_view op_name) {
    auto numeric = classify_numeric(value, heap);
    if (!numeric.is_valid() || !numeric.is_fixnum() || numeric.int_val < 0) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": expected non-negative monitor ref"}});
    }
    return static_cast<actor::ActorSystem::MonitorRef>(numeric.int_val);
}

std::expected<LispVal, RuntimeError> make_list(
    Heap& heap,
    std::span<const LispVal> values) {
    auto roots = heap.make_external_root_frame();
    for (const auto value : values) {
        roots.push(value);
    }

    LispVal out = nanbox::Nil;
    roots.push(out);
    for (auto it = values.rbegin(); it != values.rend(); ++it) {
        auto node = memory::factory::make_cons(heap, *it, out);
        if (!node.has_value()) return std::unexpected(node.error());
        out = *node;
        roots.push(out);
    }
    return out;
}

std::expected<LispVal, RuntimeError> decode_binary_payload(
    const actor::ActorSystem::BinaryMessage& payload,
    Heap& heap,
    InternTable& intern_table) {
    auto decoded = eta::nng::deserialize_binary(
        std::span<const std::uint8_t>(payload),
        heap,
        intern_table);
    if (!decoded.has_value()) return std::unexpected(decoded.error());
    return *decoded;
}

std::expected<LispVal, RuntimeError> decode_exit_reason(
    const actor::ActorSystem::ExitReason& reason,
    Heap& heap,
    InternTable& intern_table) {
    using ExitKind = actor::ActorSystem::ExitReason::Kind;
    switch (reason.kind) {
        case ExitKind::Normal:
            return memory::factory::make_symbol(intern_table, "normal");
        case ExitKind::Shutdown:
            return memory::factory::make_symbol(intern_table, "shutdown");
        case ExitKind::Killed:
            return memory::factory::make_symbol(intern_table, "killed");
        case ExitKind::Error: {
            auto sym_error = memory::factory::make_symbol(intern_table, "error");
            if (!sym_error.has_value()) return std::unexpected(sym_error.error());
            /// Nothing known about the failure: the bare symbol, as before.
            if (reason.message.empty() && reason.location.empty()) return *sym_error;
            /// (error "message"), or (error "message" "file:line:col").
            auto roots = heap.make_external_root_frame();
            auto message = memory::factory::make_string(heap, intern_table, reason.message);
            if (!message.has_value()) return std::unexpected(message.error());
            roots.push(*message);
            if (reason.location.empty()) {
                std::array<LispVal, 2> values{*sym_error, *message};
                return make_list(heap, values);
            }
            auto location = memory::factory::make_string(heap, intern_table, reason.location);
            if (!location.has_value()) return std::unexpected(location.error());
            std::array<LispVal, 3> values{*sym_error, *message, *location};
            return make_list(heap, values);
        }
        case ExitKind::NoConnection:
            return memory::factory::make_symbol(intern_table, "noconnection");
        case ExitKind::BadCookie:
            return memory::factory::make_symbol(intern_table, "bad-cookie");
        case ExitKind::NoProc:
            return memory::factory::make_symbol(intern_table, "noproc");
        case ExitKind::MailboxFull:
            return memory::factory::make_symbol(intern_table, "mailbox-full");
        case ExitKind::Custom:
            return decode_binary_payload(reason.payload, heap, intern_table);
    }

    return std::unexpected(RuntimeError{VMError{
        RuntimeErrorCode::InternalError,
        "actor exit reason decode failed"}});
}

std::expected<LispVal, RuntimeError> decode_actor_message(
    const actor::ActorSystem::Message& message,
    Heap& heap,
    InternTable& intern_table) {
    using MessageKind = actor::ActorSystem::Message::Kind;
    switch (message.kind) {
        case MessageKind::Payload:
            return decode_binary_payload(message.payload, heap, intern_table);

        case MessageKind::ExitSignal: {
            auto sym_exit = memory::factory::make_symbol(intern_table, "EXIT");
            if (!sym_exit.has_value()) return std::unexpected(sym_exit.error());
            auto from_pid = memory::factory::make_pid(heap, message.from);
            if (!from_pid.has_value()) return std::unexpected(from_pid.error());
            auto reason = decode_exit_reason(message.reason, heap, intern_table);
            if (!reason.has_value()) return std::unexpected(reason.error());
            std::array<LispVal, 3> values{*sym_exit, *from_pid, *reason};
            return make_list(heap, values);
        }

        case MessageKind::DownSignal: {
            auto sym_down = memory::factory::make_symbol(intern_table, "DOWN");
            if (!sym_down.has_value()) return std::unexpected(sym_down.error());
            auto ref = memory::factory::make_fixnum(
                heap,
                static_cast<std::int64_t>(message.monitor_ref));
            if (!ref.has_value()) return std::unexpected(ref.error());
            auto sym_process = memory::factory::make_symbol(intern_table, "process");
            if (!sym_process.has_value()) return std::unexpected(sym_process.error());
            auto pid = memory::factory::make_pid(heap, message.pid);
            if (!pid.has_value()) return std::unexpected(pid.error());
            auto reason = decode_exit_reason(message.reason, heap, intern_table);
            if (!reason.has_value()) return std::unexpected(reason.error());
            std::array<LispVal, 5> values{
                *sym_down,
                *ref,
                *sym_process,
                *pid,
                *reason};
            return make_list(heap, values);
        }

        case MessageKind::NodeUp: {
            auto sym_nodeup = memory::factory::make_symbol(intern_table, "nodeup");
            if (!sym_nodeup.has_value()) return std::unexpected(sym_nodeup.error());
            auto ref = memory::factory::make_fixnum(
                heap,
                static_cast<std::int64_t>(message.monitor_ref));
            if (!ref.has_value()) return std::unexpected(ref.error());
            auto node_name = memory::factory::make_string(
                heap,
                intern_table,
                message.node_name);
            if (!node_name.has_value()) return std::unexpected(node_name.error());
            auto node_id = memory::factory::make_fixnum(
                heap,
                static_cast<std::int64_t>(message.node_id));
            if (!node_id.has_value()) return std::unexpected(node_id.error());
            std::array<LispVal, 4> values{
                *sym_nodeup,
                *ref,
                *node_name,
                *node_id};
            return make_list(heap, values);
        }

        case MessageKind::CrashReport: {
            auto sym_report = memory::factory::make_symbol(intern_table, "crash-report");
            if (!sym_report.has_value()) return std::unexpected(sym_report.error());
            auto failed_pid = memory::factory::make_pid(heap, message.pid);
            if (!failed_pid.has_value()) return std::unexpected(failed_pid.error());
            auto roots = heap.make_external_root_frame();
            roots.push(*failed_pid);
            auto reason = decode_exit_reason(message.reason, heap, intern_table);
            if (!reason.has_value()) return std::unexpected(reason.error());
            std::array<LispVal, 3> values{*sym_report, *failed_pid, *reason};
            return make_list(heap, values);
        }

        case MessageKind::NodeDown: {
            auto sym_nodedown = memory::factory::make_symbol(intern_table, "nodedown");
            if (!sym_nodedown.has_value()) return std::unexpected(sym_nodedown.error());
            auto ref = memory::factory::make_fixnum(
                heap,
                static_cast<std::int64_t>(message.monitor_ref));
            if (!ref.has_value()) return std::unexpected(ref.error());
            auto node_name = memory::factory::make_string(
                heap,
                intern_table,
                message.node_name);
            if (!node_name.has_value()) return std::unexpected(node_name.error());
            auto reason = decode_exit_reason(message.reason, heap, intern_table);
            if (!reason.has_value()) return std::unexpected(reason.error());
            std::array<LispVal, 4> values{
                *sym_nodedown,
                *ref,
                *node_name,
                *reason};
            return make_list(heap, values);
        }
    }

    return std::unexpected(RuntimeError{VMError{
        RuntimeErrorCode::InternalError,
        "actor message decode failed"}});
}

std::expected<LispVal, RuntimeError> encode_send_status(
    actor::ActorSystem::SendStatus status,
    InternTable& intern_table) {
    switch (status) {
        case actor::ActorSystem::SendStatus::Delivered:
            return memory::factory::make_symbol(intern_table, "ok");
        case actor::ActorSystem::SendStatus::NoSuchPid:
        case actor::ActorSystem::SendStatus::DeadPid:
            return memory::factory::make_symbol(intern_table, "no-process");
        case actor::ActorSystem::SendStatus::NoRoute:
            return memory::factory::make_symbol(intern_table, "no-route");
        case actor::ActorSystem::SendStatus::TransportError:
            return memory::factory::make_symbol(intern_table, "transport-error");
        case actor::ActorSystem::SendStatus::MailboxFull:
            return memory::factory::make_symbol(intern_table, "mailbox-full");
        case actor::ActorSystem::SendStatus::PeerBusy:
            return memory::factory::make_symbol(intern_table, "peer-busy");
    }

    return std::unexpected(RuntimeError{VMError{
        RuntimeErrorCode::InternalError,
        "actor send status encode failed"}});
}

std::expected<DecodedExitSignal, RuntimeError> decode_exit_signal_reason(
    Heap& heap,
    InternTable& intern_table,
    LispVal reason_value,
    std::string_view op_name) {
    DecodedExitSignal out;

    if (symbol_eq(reason_value, intern_table, "normal")) {
        out.reason.kind = actor::ActorSystem::ExitReason::Kind::Normal;
        return out;
    }
    if (symbol_eq(reason_value, intern_table, "shutdown")) {
        out.reason.kind = actor::ActorSystem::ExitReason::Kind::Shutdown;
        return out;
    }
    if (symbol_eq(reason_value, intern_table, "killed")) {
        out.reason.kind = actor::ActorSystem::ExitReason::Kind::Killed;
        return out;
    }
    if (symbol_eq(reason_value, intern_table, "kill")) {
        out.reason.kind = actor::ActorSystem::ExitReason::Kind::Killed;
        out.untrappable = true;
        return out;
    }

    auto payload = eta::nng::serialize_binary_strict(reason_value, heap, intern_table);
    if (!payload.has_value()) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": reason is not serializable: " + payload.error()}});
    }

    out.reason.kind = actor::ActorSystem::ExitReason::Kind::Custom;
    out.reason.payload = std::move(*payload);
    return out;
}

[[nodiscard]] std::int64_t saturating_fixnum_value(std::uint64_t value) {
    constexpr std::uint64_t max_fixnum =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (value > max_fixnum) {
        return std::numeric_limits<std::int64_t>::max();
    }
    return static_cast<std::int64_t>(value);
}

std::expected<LispVal, RuntimeError> make_fixnum_u64(
    Heap& heap,
    std::uint64_t value) {
    return memory::factory::make_fixnum(heap, saturating_fixnum_value(value));
}

std::expected<LispVal, RuntimeError> encode_pid_list(
    const std::vector<types::Pid>& pids,
    Heap& heap) {
    auto roots = heap.make_external_root_frame();
    std::vector<LispVal> values;
    values.reserve(pids.size());

    for (const auto& pid : pids) {
        auto pid_value = memory::factory::make_pid(heap, pid);
        if (!pid_value.has_value()) return std::unexpected(pid_value.error());
        roots.push(*pid_value);
        values.push_back(*pid_value);
    }
    return make_list(heap, std::span<const LispVal>(values));
}

std::expected<LispVal, RuntimeError> encode_monitor_ref_list(
    const std::vector<actor::ActorSystem::MonitorRef>& refs,
    Heap& heap) {
    auto roots = heap.make_external_root_frame();
    std::vector<LispVal> values;
    values.reserve(refs.size());

    for (const auto ref : refs) {
        auto ref_value = make_fixnum_u64(heap, ref);
        if (!ref_value.has_value()) return std::unexpected(ref_value.error());
        roots.push(*ref_value);
        values.push_back(*ref_value);
    }
    return make_list(heap, std::span<const LispVal>(values));
}

std::expected<LispVal, RuntimeError> encode_yield_reason(
    actor::ActorSystem::YieldReason reason,
    InternTable& intern_table) {
    using YieldReason = actor::ActorSystem::YieldReason;
    switch (reason) {
        case YieldReason::None:
            return memory::factory::make_symbol(intern_table, "none");
        case YieldReason::BudgetExhausted:
            return memory::factory::make_symbol(intern_table, "budget-exhausted");
        case YieldReason::BlockedOnReceive:
            return memory::factory::make_symbol(intern_table, "blocked-on-receive");
        case YieldReason::Finished:
            return memory::factory::make_symbol(intern_table, "finished");
        case YieldReason::Error:
            return memory::factory::make_symbol(intern_table, "error");
    }
    return memory::factory::make_symbol(intern_table, "none");
}

std::expected<LispVal, RuntimeError> encode_run_state(
    actor::ActorSystem::RunState state,
    InternTable& intern_table) {
    using RunState = actor::ActorSystem::RunState;
    switch (state) {
        case RunState::Runnable:
            return memory::factory::make_symbol(intern_table, "runnable");
        case RunState::Running:
            return memory::factory::make_symbol(intern_table, "running");
        case RunState::Waiting:
            return memory::factory::make_symbol(intern_table, "waiting");
        case RunState::Exited:
            return memory::factory::make_symbol(intern_table, "exited");
    }
    return memory::factory::make_symbol(intern_table, "running");
}

std::expected<LispVal, RuntimeError> encode_process_info_value(
    const actor::ActorSystem::ProcessInfo& info,
    std::string_view key,
    Heap& heap,
    InternTable& intern_table) {
    if (key == "pid") {
        return memory::factory::make_pid(heap, info.pid);
    }
    if (key == "state") {
        return encode_run_state(info.run_state, intern_table);
    }
    if (key == "last-yield-reason") {
        return encode_yield_reason(info.last_yield_reason, intern_table);
    }
    if (key == "message-queue-len") {
        return make_fixnum_u64(heap, static_cast<std::uint64_t>(info.mailbox_length));
    }
    if (key == "registered-name") {
        if (info.registered_name.empty()) return nanbox::False;
        return memory::factory::make_symbol(intern_table, info.registered_name);
    }
    if (key == "links") {
        return encode_pid_list(info.links, heap);
    }
    if (key == "monitors") {
        return encode_monitor_ref_list(info.monitors, heap);
    }
    if (key == "reductions") {
        return make_fixnum_u64(heap, info.reductions);
    }
    return nanbox::False;
}

std::expected<LispVal, RuntimeError> encode_process_info_alist(
    const actor::ActorSystem::ProcessInfo& info,
    Heap& heap,
    InternTable& intern_table) {
    constexpr std::array<std::string_view, 8> kProcessInfoKeys{
        "pid",
        "state",
        "last-yield-reason",
        "message-queue-len",
        "registered-name",
        "links",
        "monitors",
        "reductions"};

    auto roots = heap.make_external_root_frame();
    std::vector<LispVal> entries;
    entries.reserve(kProcessInfoKeys.size());

    for (const auto key : kProcessInfoKeys) {
        auto value = encode_process_info_value(info, key, heap, intern_table);
        if (!value.has_value()) return std::unexpected(value.error());
        roots.push(*value);

        auto key_symbol = memory::factory::make_symbol(intern_table, std::string(key));
        if (!key_symbol.has_value()) return std::unexpected(key_symbol.error());
        roots.push(*key_symbol);

        auto pair = memory::factory::make_cons(heap, *key_symbol, *value);
        if (!pair.has_value()) return std::unexpected(pair.error());
        roots.push(*pair);
        entries.push_back(*pair);
    }

    return make_list(heap, std::span<const LispVal>(entries));
}

constexpr std::array<std::string_view, actor::kTraceEventKindCount> kTraceKindNames{
    "spawn", "exit", "link", "unlink", "send", "receive", "in", "out", "crash"};

/// Builds an alist, keeping each new value rooted until the list is made.
class AlistBuilder {
public:
    AlistBuilder(Heap& heap, InternTable& intern_table)
        : heap_(heap), intern_table_(intern_table), roots_(heap.make_external_root_frame()) {}

    std::expected<void, RuntimeError> add(
        std::string_view key,
        std::expected<LispVal, RuntimeError> value) {
        if (!value.has_value()) return std::unexpected(value.error());
        roots_.push(*value);
        auto key_symbol = memory::factory::make_symbol(intern_table_, std::string(key));
        if (!key_symbol.has_value()) return std::unexpected(key_symbol.error());
        roots_.push(*key_symbol);
        auto pair = memory::factory::make_cons(heap_, *key_symbol, *value);
        if (!pair.has_value()) return std::unexpected(pair.error());
        roots_.push(*pair);
        entries_.push_back(*pair);
        return {};
    }

    std::expected<LispVal, RuntimeError> finish() {
        return make_list(heap_, std::span<const LispVal>(entries_));
    }

private:
    Heap& heap_;
    InternTable& intern_table_;
    Heap::ExternalRootFrame roots_;
    std::vector<LispVal> entries_{};
};

std::expected<LispVal, RuntimeError> encode_optional_pid(const types::Pid& pid, Heap& heap) {
    if (pid.actor_id == 0 && pid.node_id == 0) return nanbox::False;
    return memory::factory::make_pid(heap, pid);
}

/**
 * One event as an alist: kind, time (microseconds since the trace started),
 * pid, peer (#f when none) and size (message bytes; 0 for other kinds), then
 * reason for exit (the exit reason) and out (the yield reason), and message
 * for send and receive when the trace keeps contents (#f if it cannot be read).
 */
std::expected<LispVal, RuntimeError> encode_trace_event(
    const actor::TraceEvent& event,
    Heap& heap,
    InternTable& intern_table) {
    AlistBuilder alist(heap, intern_table);
    const auto kind_index = static_cast<std::size_t>(event.kind);
    if (auto r = alist.add(
            "kind",
            memory::factory::make_symbol(intern_table, std::string(kTraceKindNames[kind_index])));
        !r) return std::unexpected(r.error());
    if (auto r = alist.add("time", memory::factory::make_fixnum(heap, event.time_ns / 1000)); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = alist.add("pid", encode_optional_pid(event.pid, heap)); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = alist.add("peer", encode_optional_pid(event.peer, heap)); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = alist.add("size", make_fixnum_u64(heap, event.size)); !r) {
        return std::unexpected(r.error());
    }
    if ((event.kind == actor::TraceEventKind::Exit || event.kind == actor::TraceEventKind::Crash)
        && event.reason) {
        if (auto r = alist.add("reason", decode_exit_reason(*event.reason, heap, intern_table)); !r) {
            return std::unexpected(r.error());
        }
    }
    if (event.kind == actor::TraceEventKind::Out) {
        if (auto r = alist.add(
                "reason",
                encode_yield_reason(
                    static_cast<actor::ActorSystem::YieldReason>(event.detail),
                    intern_table));
            !r) return std::unexpected(r.error());
    }
    if (event.contents) {
        /// A message that cannot be read back here (it is the sender's bytes) shows as #f.
        auto decoded = decode_binary_payload(*event.contents, heap, intern_table);
        if (auto r = alist.add("message", decoded.has_value() ? *decoded : nanbox::False); !r) {
            return std::unexpected(r.error());
        }
    }
    return alist.finish();
}

std::expected<LispVal, RuntimeError> encode_trace_events(
    const std::vector<actor::TraceEvent>& events,
    Heap& heap,
    InternTable& intern_table) {
    auto roots = heap.make_external_root_frame();
    std::vector<LispVal> rows;
    rows.reserve(events.size());
    for (const auto& event : events) {
        auto row = encode_trace_event(event, heap, intern_table);
        if (!row.has_value()) return std::unexpected(row.error());
        roots.push(*row);
        rows.push_back(*row);
    }
    return make_list(heap, std::span<const LispVal>(rows));
}

/// The elements of a proper list, or an error naming `what`.
std::expected<std::vector<LispVal>, RuntimeError> list_elements(
    Heap& heap,
    LispVal list,
    std::string_view op_name,
    std::string_view what) {
    std::vector<LispVal> items;
    while (list != nanbox::Nil) {
        auto* cell = (ops::is_boxed(list) && ops::tag(list) == Tag::HeapObject)
            ? heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(list))
            : nullptr;
        if (!cell) {
            return std::unexpected(RuntimeError{VMError{
                RuntimeErrorCode::TypeError,
                std::string(op_name) + ": " + std::string(what) + " must be #t or a list"}});
        }
        items.push_back(cell->car);
        list = cell->cdr;
    }
    return items;
}

} // namespace

void PrimReg::register_actor_bridge() {
    const auto rt = this->rt;
    using Args = PrimReg::Args;
    auto& env = this->env;
    auto& heap = this->heap;
    auto& intern_table = this->intern_table;
    auto* vm = this->vm;

    env.register_builtin("%actor-self", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto pid = expect_current_pid(vm, "%actor-self");
            if (!pid.has_value()) return std::unexpected(pid.error());
            return memory::factory::make_pid(heap, *pid);
        });

    env.register_builtin("%actor-pid?", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            if (!ops::is_boxed(args[0]) || ops::tag(args[0]) != Tag::HeapObject) {
                return nanbox::False;
            }
            return heap.try_get_as<ObjectKind::Pid, types::Pid>(ops::payload(args[0]))
                ? nanbox::True
                : nanbox::False;
        });

    env.register_builtin("%actor-alive?", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-alive?: actor system is not available"}});
            }

            auto pid = expect_pid(heap, args[0], "%actor-alive?");
            if (!pid.has_value()) return std::unexpected(pid.error());
            return vm->actor_system()->pid_exists(*pid)
                ? nanbox::True
                : nanbox::False;
        });

    /**
     * (%actor-spawn thunk option ...): 'link links the new actor to the
     * caller and 'monitor makes the caller monitor it, both before it can
     * run; 'link-to pid and 'monitor-by pid do the same for another actor
     * (a supervisor's carrier spawns children for it). With a monitor the
     * result is (pid . monitor-ref).
     */
    env.register_builtin("%actor-spawn", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-spawn: VM context is unavailable"}});
            }

            actor::SpawnOptions options;
            std::uint64_t monitor_ref = 0;
            bool want_monitor = false;
            if (args.size() > 1) {
                auto self = expect_current_pid(vm, "%actor-spawn");
                if (!self.has_value()) return std::unexpected(self.error());
                for (std::size_t i = 1; i < args.size(); ++i) {
                    if (symbol_eq(args[i], intern_table, "mailbox-limit")
                        || symbol_eq(args[i], intern_table, "on-full")) {
                        const bool limit = symbol_eq(args[i], intern_table, "mailbox-limit");
                        if (i + 1 >= args.size()) {
                            return std::unexpected(RuntimeError{VMError{
                                RuntimeErrorCode::TypeError,
                                "%actor-spawn: 'mailbox-limit and 'on-full take a value"}});
                        }
                        if (limit) {
                            auto n = decode_mailbox_limit(heap, args[++i], "%actor-spawn");
                            if (!n.has_value()) return std::unexpected(n.error());
                            options.mailbox_limit = *n;
                        } else {
                            auto action = decode_on_full(intern_table, args[++i], "%actor-spawn");
                            if (!action.has_value()) return std::unexpected(action.error());
                            options.on_full = *action;
                        }
                        continue;
                    }
                    const bool link_to = symbol_eq(args[i], intern_table, "link-to");
                    const bool monitor_by = symbol_eq(args[i], intern_table, "monitor-by");
                    if (link_to || monitor_by) {
                        if (i + 1 >= args.size()) {
                            return std::unexpected(RuntimeError{VMError{
                                RuntimeErrorCode::TypeError,
                                "%actor-spawn: 'link-to and 'monitor-by take a pid"}});
                        }
                        auto other = expect_pid(heap, args[++i], "%actor-spawn");
                        if (!other.has_value()) return std::unexpected(other.error());
                        if (link_to) {
                            options.link_to = *other;
                        } else {
                            options.monitor_by = *other;
                            options.monitor_ref_out = &monitor_ref;
                            want_monitor = true;
                        }
                    } else if (symbol_eq(args[i], intern_table, "link")) {
                        options.link_to = *self;
                    } else if (symbol_eq(args[i], intern_table, "monitor")) {
                        options.monitor_by = *self;
                        options.monitor_ref_out = &monitor_ref;
                        want_monitor = true;
                    } else {
                        return std::unexpected(RuntimeError{VMError{
                            RuntimeErrorCode::TypeError,
                            "%actor-spawn: options are 'link, 'monitor, 'link-to pid, 'monitor-by pid, "
                            "'mailbox-limit n and 'on-full 'refuse|'stop"}});
                    }
                }
            }

            auto pid = vm->spawn_actor(args[0], options);
            if (!pid.has_value()) return std::unexpected(pid.error());
            auto pid_value = memory::factory::make_pid(heap, *pid);
            if (!pid_value.has_value() || !want_monitor) return pid_value;

            auto roots = heap.make_external_root_frame();
            roots.push(*pid_value);
            auto ref = memory::factory::make_fixnum(heap, static_cast<std::int64_t>(monitor_ref));
            if (!ref.has_value()) return std::unexpected(ref.error());
            return memory::factory::make_cons(heap, *pid_value, *ref);
        });

    env.register_builtin("%actor-send", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-send: actor system is not available"}});
            }

            auto named = try_decode_named_target(heap, intern_table, args[0]);
            types::Pid target_pid{};
            if (named.has_value()) {
                // Resolved on the destination node, below.
            } else if (auto pid = try_decode_pid(heap, args[0]); pid.has_value()) {
                target_pid = *pid;
            } else {
                auto name = decode_registry_name(intern_table, args[0], "%actor-send");
                if (!name.has_value()) return std::unexpected(name.error());
                auto resolved = vm->actor_system()->whereis(*name);
                if (!resolved.has_value()) return nanbox::False;
                target_pid = *resolved;
            }

            auto payload = eta::nng::serialize_binary_strict(args[1], heap, intern_table);
            if (!payload.has_value()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError,
                    "%actor-send: payload is not serializable: " + payload.error()}});
            }

            if (named.has_value()) {
                const auto status = vm->actor_system()->send_named(
                    named->second, named->first, std::move(*payload));
                return status == actor::ActorSystem::SendStatus::Delivered ? args[1] : nanbox::False;
            }

            const bool sent = vm->actor_system()->send(target_pid, std::move(*payload));
            return sent ? args[1] : nanbox::False;
        });

    env.register_builtin("%actor-send-checked", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-send-checked: actor system is not available"}});
            }

            auto named = try_decode_named_target(heap, intern_table, args[0]);
            if (named.has_value()) {
                auto payload = eta::nng::serialize_binary_strict(args[1], heap, intern_table);
                if (!payload.has_value()) {
                    return std::unexpected(RuntimeError{VMError{
                        RuntimeErrorCode::TypeError,
                        "%actor-send-checked: payload is not serializable: " + payload.error()}});
                }
                const auto status = vm->actor_system()->send_named(
                    named->second, named->first, std::move(*payload));
                auto encoded = encode_send_status(status, intern_table);
                if (!encoded.has_value()) return std::unexpected(encoded.error());
                return *encoded;
            }

            types::Pid target_pid{};
            if (auto pid = try_decode_pid(heap, args[0]); pid.has_value()) {
                target_pid = *pid;
            } else {
                auto name = decode_registry_name(intern_table, args[0], "%actor-send-checked");
                if (!name.has_value()) return std::unexpected(name.error());
                auto resolved = vm->actor_system()->whereis(*name);
                if (!resolved.has_value()) {
                    auto status = memory::factory::make_symbol(intern_table, "no-process");
                    if (!status.has_value()) return std::unexpected(status.error());
                    return *status;
                }
                target_pid = *resolved;
            }

            auto payload = eta::nng::serialize_binary_strict(args[1], heap, intern_table);
            if (!payload.has_value()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError,
                    "%actor-send-checked: payload is not serializable: " + payload.error()}});
            }

            const auto status = vm->actor_system()->send_checked(target_pid, std::move(*payload));
            auto encoded = encode_send_status(status, intern_table);
            if (!encoded.has_value()) return std::unexpected(encoded.error());
            return *encoded;
        });

    env.register_builtin("%actor-receive", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-receive: actor system is not available"}});
            }

            auto pid = expect_current_pid(vm, "%actor-receive");
            if (!pid.has_value()) return std::unexpected(pid.error());

            auto timeout = decode_receive_timeout(heap, intern_table, args[1]);
            if (!timeout.has_value()) return std::unexpected(timeout.error());

            /**
             * An actor on the pool scheduler must not wait on its thread
             * (see VM::receive_may_suspend): it looks without waiting and,
             * finding nothing it wants, suspends; the VM runs this receive
             * again when a newer message arrives or the deadline passes.
             */
            const auto now = std::chrono::steady_clock::now();
            const bool may_suspend = vm->receive_may_suspend()
                && (!timeout->has_value() || (*timeout)->count() > 0);
            auto& deadline = vm->receive_deadline();
            std::size_t seen_before = 0;
            std::optional<std::chrono::milliseconds> wait_for = *timeout;
            if (may_suspend) {
                if (!deadline.has_value() && timeout->has_value()) deadline = now + **timeout;
                seen_before = vm->actor_system()->mailbox_size(*pid).value_or(0);
                wait_for = std::chrono::milliseconds(0);
            }

            std::optional<actor::ActorSystem::Message> payload;
            if (args[0] == nanbox::False) {
                payload = vm->actor_system()->receive(*pid, wait_for);
            } else {
                auto matched_payload = vm->actor_system()->receive_matching(
                    *pid,
                    wait_for,
                    [&heap, &intern_table, vm, matcher = args[0]](
                        const actor::ActorSystem::Message& candidate)
                        -> std::expected<bool, RuntimeError> {
                        auto decoded = decode_actor_message(candidate, heap, intern_table);
                        if (!decoded.has_value()) return std::unexpected(decoded.error());

                        auto roots = heap.make_external_root_frame();
                        roots.push(matcher);
                        roots.push(*decoded);
                        auto matched = vm->call_value(matcher, {*decoded});
                        if (!matched.has_value()) return std::unexpected(matched.error());
                        return *matched != nanbox::False;
                    });
                if (!matched_payload.has_value()) {
                    if (may_suspend) deadline.reset();
                    return std::unexpected(matched_payload.error());
                }
                payload = *matched_payload;
            }

            if (may_suspend) {
                if (!payload.has_value()
                    && !(deadline.has_value() && std::chrono::steady_clock::now() >= *deadline)) {
                    vm->actor_system()->prepare_receive_suspend(*pid, seen_before, deadline);
                    vm->request_receive_suspend();
                    return nanbox::Nil;
                }
                /// Received, or timed out: this receive is over.
                deadline.reset();
            }

            if (!payload.has_value()) return nanbox::False;

            auto decoded = decode_actor_message(*payload, heap, intern_table);
            if (!decoded.has_value()) return std::unexpected(decoded.error());
            return *decoded;
        });

    env.register_builtin("%actor-mailbox-len", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto pid = expect_current_pid(vm, "%actor-mailbox-len");
            if (!pid.has_value()) return std::unexpected(pid.error());

            auto len = vm->actor_system()->mailbox_size(*pid);
            if (!len.has_value()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-mailbox-len: mailbox is unavailable"}});
            }

            return memory::factory::make_fixnum(heap, static_cast<std::int64_t>(*len));
        });

    env.register_builtin("%actor-process-info", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-process-info: actor system is not available"}});
            }

            if (args.size() > 2) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InvalidArity,
                    "%actor-process-info: expected 1 or 2 arguments"}});
            }

            auto pid = expect_pid(heap, args[0], "%actor-process-info");
            if (!pid.has_value()) return std::unexpected(pid.error());

            auto info = vm->actor_system()->process_info(*pid);
            if (!info.has_value()) return nanbox::False;

            if (args.size() == 1) {
                auto encoded = encode_process_info_alist(*info, heap, intern_table);
                if (!encoded.has_value()) return std::unexpected(encoded.error());
                return *encoded;
            }

            auto key = decode_registry_name(intern_table, args[1], "%actor-process-info");
            if (!key.has_value()) return std::unexpected(key.error());

            auto value = encode_process_info_value(*info, *key, heap, intern_table);
            if (!value.has_value()) return std::unexpected(value.error());
            return *value;
        });

    /// (%actor-list): the process-info of every live actor, in pid order.
    env.register_builtin("%actor-list", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-list: actor system is not available"}});
            }

            auto roots = heap.make_external_root_frame();
            std::vector<LispVal> rows;
            for (const auto& info : vm->actor_system()->list_processes()) {
                /// An exited actor is gone, even while its record is cleared away.
                if (!info.alive) continue;
                auto row = encode_process_info_alist(info, heap, intern_table);
                if (!row.has_value()) return std::unexpected(row.error());
                roots.push(*row);
                rows.push_back(*row);
            }
            return make_list(heap, std::span<const LispVal>(rows));
        });

    /// (%actor-scheduler-stats): an alist of the scheduler's counters.
    env.register_builtin("%actor-scheduler-stats", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-scheduler-stats: actor system is not available"}});
            }

            using Mode = actor::ActorSystem::SchedulerMode;
            const auto stats = vm->actor_system()->scheduler_stats();
            const char* mode = "pool";
            if (stats.mode == Mode::ThreadPerActor) mode = "thread-per-actor";
            if (stats.mode == Mode::PoolShadow) mode = "pool-shadow";

            auto roots = heap.make_external_root_frame();
            std::vector<LispVal> entries;
            auto add = [&](std::string_view key, std::expected<LispVal, RuntimeError> value)
                -> std::expected<void, RuntimeError> {
                if (!value.has_value()) return std::unexpected(value.error());
                roots.push(*value);
                auto key_symbol = memory::factory::make_symbol(intern_table, std::string(key));
                if (!key_symbol.has_value()) return std::unexpected(key_symbol.error());
                roots.push(*key_symbol);
                auto pair = memory::factory::make_cons(heap, *key_symbol, *value);
                if (!pair.has_value()) return std::unexpected(pair.error());
                roots.push(*pair);
                entries.push_back(*pair);
                return {};
            };

            const std::array<std::pair<std::string_view, std::uint64_t>, 10> counters{{
                {"schedulers", stats.worker_count},
                {"actors", stats.live_actors},
                {"runnable", stats.runnable_queue_depth},
                {"global-queue", stats.global_queue_depth},
                {"enqueued", stats.enqueued},
                {"dequeued", stats.dequeued},
                {"steals", stats.steals},
                {"wakeups", stats.scheduler_wakeups},
                {"stall-handoffs", stats.stall_handoffs},
                {"stalled-threads", stats.stalled_threads},
            }};
            if (auto added = add("mode", memory::factory::make_symbol(intern_table, mode)); !added) {
                return std::unexpected(added.error());
            }
            for (const auto& [key, value] : counters) {
                if (auto added = add(key, make_fixnum_u64(heap, value)); !added) {
                    return std::unexpected(added.error());
                }
            }
            return make_list(heap, std::span<const LispVal>(entries));
        });

    /**
     * (%actor-trace-start actors kinds contents? buffer-size): start a trace.
     * actors: #t for every actor, or a list of pids and registered names
     * (looked up now). kinds: #t for every kind, or a list of the symbols
     * spawn exit link unlink send receive in out crash. Replaces a running trace.
     */
    env.register_builtin("%actor-trace-start", 4, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-trace-start: actor system is not available"}});
            }
            constexpr std::string_view op = "%actor-trace-start";
            actor::TraceOptions options;

            if (args[0] != nanbox::True) {
                auto actors = list_elements(heap, args[0], op, "actors");
                if (!actors.has_value()) return std::unexpected(actors.error());
                for (const auto item : *actors) {
                    if (auto pid = try_decode_pid(heap, item)) {
                        options.pids.push_back(*pid);
                        continue;
                    }
                    auto name = decode_registry_name(intern_table, item, op);
                    if (!name.has_value()) {
                        return std::unexpected(RuntimeError{VMError{
                            RuntimeErrorCode::TypeError,
                            std::string(op) + ": actors must be pids or registered names"}});
                    }
                    auto pid = vm->actor_system()->whereis(*name);
                    if (!pid.has_value()) {
                        return std::unexpected(RuntimeError{VMError{
                            RuntimeErrorCode::TypeError,
                            std::string(op) + ": no actor is registered as " + *name}});
                    }
                    options.pids.push_back(*pid);
                }
                /// An empty list would mean every actor: say none instead.
                if (options.pids.empty()) {
                    return std::unexpected(RuntimeError{VMError{
                        RuntimeErrorCode::TypeError,
                        std::string(op) + ": actors is empty (use #t for every actor)"}});
                }
            }

            if (args[1] != nanbox::True) {
                auto kinds = list_elements(heap, args[1], op, "kinds");
                if (!kinds.has_value()) return std::unexpected(kinds.error());
                options.kinds = 0;
                for (const auto item : *kinds) {
                    bool known = false;
                    for (std::size_t i = 0; i < kTraceKindNames.size(); ++i) {
                        if (symbol_eq(item, intern_table, kTraceKindNames[i])) {
                            options.kinds |= 1u << i;
                            known = true;
                        }
                    }
                    if (!known) {
                        return std::unexpected(RuntimeError{VMError{
                            RuntimeErrorCode::TypeError,
                            std::string(op)
                                + ": kinds are spawn, exit, link, unlink, send, receive, in, out and crash"}});
                    }
                }
            }

            auto contents = decode_bool_option(args[2], op, "contents");
            if (!contents.has_value()) return std::unexpected(contents.error());
            options.contents = *contents;

            auto buffer_size = decode_positive_int_option(heap, args[3], op, "buffer-size");
            if (!buffer_size.has_value()) return std::unexpected(buffer_size.error());
            options.buffer_size = static_cast<std::size_t>(*buffer_size);

            vm->actor_system()->tracer().start(std::move(options));
            return nanbox::True;
        });

    /// (%actor-trace-stop): stop the trace; the events not yet collected.
    env.register_builtin("%actor-trace-stop", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-trace-stop: actor system is not available"}});
            }
            return encode_trace_events(vm->actor_system()->tracer().stop(), heap, intern_table);
        });

    /// (%actor-trace-events): the events since the last call; the trace runs on.
    env.register_builtin("%actor-trace-events", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-trace-events: actor system is not available"}});
            }
            return encode_trace_events(vm->actor_system()->tracer().collect(), heap, intern_table);
        });

    /// (%actor-trace-dropped): events the running (or last) trace dropped.
    env.register_builtin("%actor-trace-dropped", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-trace-dropped: actor system is not available"}});
            }
            return make_fixnum_u64(heap, vm->actor_system()->tracer().dropped());
        });

    /// (%actor-crash-reports-to pid [enabled?]): send pid (crash-report failed-pid reason) for each failure.
    env.register_builtin("%actor-crash-reports-to", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-crash-reports-to: actor system is not available"}});
            }
            if (args.size() > 2) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InvalidArity,
                    "%actor-crash-reports-to: expected 1 or 2 arguments"}});
            }
            auto pid = expect_pid(heap, args[0], "%actor-crash-reports-to");
            if (!pid.has_value()) return std::unexpected(pid.error());
            bool enabled = true;
            if (args.size() == 2) {
                auto flag = decode_bool_option(args[1], "%actor-crash-reports-to", "enabled");
                if (!flag.has_value()) return std::unexpected(flag.error());
                enabled = *flag;
            }
            return vm->actor_system()->crash_reports_to(*pid, enabled) ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-trap-exit!", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto* vm = rt.vm();
            auto pid = expect_current_pid(vm, "%actor-trap-exit!");
            if (!pid.has_value()) return std::unexpected(pid.error());

            const bool enabled = args[0] != nanbox::False;
            const bool ok = vm->actor_system()->set_trap_exit(*pid, enabled);
            if (!ok) return nanbox::False;
            return enabled ? nanbox::True : nanbox::False;
        });

    /// (%actor-set-mailbox-limit! limit [on-full]): for the calling actor;
    /// limit #f or 0 removes it, on-full is 'refuse (default) or 'stop.
    env.register_builtin("%actor-set-mailbox-limit!", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            auto pid = expect_current_pid(vm, "%actor-set-mailbox-limit!");
            if (!pid.has_value()) return std::unexpected(pid.error());

            auto limit = decode_mailbox_limit(heap, args[0], "%actor-set-mailbox-limit!");
            if (!limit.has_value()) return std::unexpected(limit.error());
            auto on_full = actor::MailboxFullAction::Refuse;
            if (args.size() > 1) {
                auto action = decode_on_full(intern_table, args[1], "%actor-set-mailbox-limit!");
                if (!action.has_value()) return std::unexpected(action.error());
                on_full = *action;
            }
            const bool ok = vm->actor_system()->set_mailbox_limit(*pid, *limit, on_full);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-link", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto self = expect_current_pid(vm, "%actor-link");
            if (!self.has_value()) return std::unexpected(self.error());

            auto target = expect_pid(heap, args[0], "%actor-link");
            if (!target.has_value()) return std::unexpected(target.error());

            return vm->actor_system()->link(*self, *target)
                ? nanbox::True
                : nanbox::False;
        });

    env.register_builtin("%actor-unlink", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto self = expect_current_pid(vm, "%actor-unlink");
            if (!self.has_value()) return std::unexpected(self.error());

            auto target = expect_pid(heap, args[0], "%actor-unlink");
            if (!target.has_value()) return std::unexpected(target.error());

            return vm->actor_system()->unlink(*self, *target)
                ? nanbox::True
                : nanbox::False;
        });

    env.register_builtin("%actor-monitor", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto watcher = expect_current_pid(vm, "%actor-monitor");
            if (!watcher.has_value()) return std::unexpected(watcher.error());

            auto target = expect_pid(heap, args[0], "%actor-monitor");
            if (!target.has_value()) return std::unexpected(target.error());

            auto ref = vm->actor_system()->monitor(*watcher, *target);
            if (!ref.has_value()) return nanbox::False;
            return memory::factory::make_fixnum(heap, static_cast<std::int64_t>(*ref));
        });

    env.register_builtin("%actor-demonitor", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto watcher = expect_current_pid(vm, "%actor-demonitor");
            if (!watcher.has_value()) return std::unexpected(watcher.error());

            auto ref = decode_monitor_ref(heap, args[0], "%actor-demonitor");
            if (!ref.has_value()) return std::unexpected(ref.error());

            const bool flush = args.size() > 1 && args[1] != nanbox::False;
            const bool ok = vm->actor_system()->demonitor(*watcher, *ref, flush);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-exit", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            auto from = expect_current_pid(vm, "%actor-exit");
            if (!from.has_value()) return std::unexpected(from.error());

            auto target = expect_pid(heap, args[0], "%actor-exit");
            if (!target.has_value()) return std::unexpected(target.error());

            auto reason = decode_exit_signal_reason(
                heap,
                intern_table,
                args[1],
                "%actor-exit");
            if (!reason.has_value()) return std::unexpected(reason.error());

            const bool ok = vm->actor_system()->signal_exit(
                *from,
                *target,
                std::move(reason->reason),
                reason->untrappable);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-kill", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto* vm = rt.vm();
            auto from = expect_current_pid(vm, "%actor-kill");
            if (!from.has_value()) return std::unexpected(from.error());

            auto target = expect_pid(heap, args[0], "%actor-kill");
            if (!target.has_value()) return std::unexpected(target.error());

            actor::ActorSystem::ExitReason reason;
            reason.kind = actor::ActorSystem::ExitReason::Kind::Killed;
            const bool ok = vm->actor_system()->signal_exit(
                *from,
                *target,
                std::move(reason),
                true);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-register", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-register: actor system is not available"}});
            }

            auto name = decode_registry_name(intern_table, args[0], "%actor-register");
            if (!name.has_value()) return std::unexpected(name.error());

            auto pid = expect_pid(heap, args[1], "%actor-register");
            if (!pid.has_value()) return std::unexpected(pid.error());

            const bool ok = vm->actor_system()->register_name(std::move(*name), *pid);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-unregister", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-unregister: actor system is not available"}});
            }

            auto name = decode_registry_name(intern_table, args[0], "%actor-unregister");
            if (!name.has_value()) return std::unexpected(name.error());

            const bool ok = vm->actor_system()->unregister_name(*name);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-whereis", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-whereis: actor system is not available"}});
            }

            auto name = decode_registry_name(intern_table, args[0], "%actor-whereis");
            if (!name.has_value()) return std::unexpected(name.error());

            auto pid = vm->actor_system()->whereis(*name);
            if (!pid.has_value()) return nanbox::False;
            return memory::factory::make_pid(heap, *pid);
        });

    env.register_builtin("%actor-registered", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-registered: actor system is not available"}});
            }

            const auto names = vm->actor_system()->registered_names();
            std::vector<LispVal> symbols;
            symbols.reserve(names.size());

            for (const auto& name : names) {
                auto symbol = memory::factory::make_symbol(intern_table, name);
                if (!symbol.has_value()) return std::unexpected(symbol.error());
                symbols.push_back(*symbol);
            }

            return make_list(heap, std::span<const LispVal>(symbols));
        });

    env.register_builtin("%actor-node-name", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-node-name: actor system is not available"}});
            }

            return memory::factory::make_string(
                heap,
                intern_table,
                vm->actor_system()->node_name());
        });

    env.register_builtin("%actor-monitor-node", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-monitor-node: actor system is not available"}});
            }

            auto watcher = expect_current_pid(vm, "%actor-monitor-node");
            if (!watcher.has_value()) return std::unexpected(watcher.error());

            auto node_name = decode_text_value(
                intern_table,
                args[0],
                "%actor-monitor-node",
                "node name");
            if (!node_name.has_value()) return std::unexpected(node_name.error());

            auto ref = vm->actor_system()->monitor_node(*watcher, *node_name);
            if (!ref.has_value()) return nanbox::False;
            return memory::factory::make_fixnum(heap, static_cast<std::int64_t>(*ref));
        });

    env.register_builtin("%actor-node-listen", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-node-listen: actor system is not available"}});
            }

            auto endpoint = decode_text_value(
                intern_table,
                args[0],
                "%actor-node-listen",
                "endpoint");
            if (!endpoint.has_value()) return std::unexpected(endpoint.error());

            auto options = decode_node_options(
                heap,
                intern_table,
                args,
                1u,
                "%actor-node-listen");
            if (!options.has_value()) return std::unexpected(options.error());
            vm->actor_system()->apply_node_settings(options->settings);

            if (options->node_name.has_value()) {
                std::string configure_error;
                if (!vm->actor_system()->configure_node(
                        *options->node_name,
                        *options->cookie,
                        &configure_error)) {
                    return nanbox::False;
                }
            }

            std::string error_message;
            std::string bound_endpoint;
            const bool ok = vm->actor_system()->node_listen(
                *endpoint,
                &error_message,
                &bound_endpoint);
            if (!ok) return nanbox::False;
            // The endpoint peers should dial (with the real port for port 0).
            return memory::factory::make_string(heap, intern_table, bound_endpoint);
        });

    env.register_builtin("%actor-node-connect", 1, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-node-connect: actor system is not available"}});
            }

            auto endpoint = decode_text_value(
                intern_table,
                args[0],
                "%actor-node-connect",
                "endpoint");
            if (!endpoint.has_value()) return std::unexpected(endpoint.error());

            auto options = decode_node_options(
                heap,
                intern_table,
                args,
                1u,
                "%actor-node-connect");
            if (!options.has_value()) return std::unexpected(options.error());
            vm->actor_system()->apply_node_settings(options->settings);

            if (options->node_name.has_value()) {
                std::string configure_error;
                if (!vm->actor_system()->configure_node(
                        *options->node_name,
                        *options->cookie,
                        &configure_error)) {
                    return nanbox::False;
                }
            }

            std::string error_message;
            const bool ok = vm->actor_system()->node_connect(
                *endpoint,
                &error_message,
                options->reconnect);
            return ok ? nanbox::True : nanbox::False;
        });

    env.register_builtin("%actor-nodes", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-nodes: actor system is not available"}});
            }

            const auto nodes = vm->actor_system()->connected_nodes();
            auto roots = heap.make_external_root_frame();
            std::vector<LispVal> entries;
            entries.reserve(nodes.size());

            for (const auto& node : nodes) {
                auto name = memory::factory::make_string(
                    heap,
                    intern_table,
                    node.node_name);
                if (!name.has_value()) return std::unexpected(name.error());
                roots.push(*name);

                auto node_id = memory::factory::make_fixnum(
                    heap,
                    static_cast<std::int64_t>(node.node_id));
                if (!node_id.has_value()) return std::unexpected(node_id.error());
                roots.push(*node_id);

                auto endpoint = memory::factory::make_string(
                    heap,
                    intern_table,
                    node.endpoint);
                if (!endpoint.has_value()) return std::unexpected(endpoint.error());
                roots.push(*endpoint);

                std::array<LispVal, 3> node_values{*name, *node_id, *endpoint};
                auto node_entry = make_list(heap, node_values);
                if (!node_entry.has_value()) return std::unexpected(node_entry.error());
                roots.push(*node_entry);
                entries.push_back(*node_entry);
            }

            return make_list(heap, std::span<const LispVal>(entries));
        });

    env.register_builtin("%actor-disconnect-node", 1, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-disconnect-node: actor system is not available"}});
            }

            auto node_name = decode_text_value(
                intern_table,
                args[0],
                "%actor-disconnect-node",
                "node name");
            if (!node_name.has_value()) return std::unexpected(node_name.error());

            return vm->actor_system()->disconnect_node(*node_name)
                ? nanbox::True
                : nanbox::False;
        });

    /**
     * (%actor-whereis-on node name [timeout-ms])
     *   pid               registered there
     *   #f                nothing registered under that name there
     *   (error "why")     the node could not be asked (not connected, timeout)
     */
    env.register_builtin("%actor-whereis-on", 2, true,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-whereis-on: actor system is not available"}});
            }
            if (args.size() > 3) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError,
                    "%actor-whereis-on: expected node name [timeout-ms]"}});
            }

            auto node_name = decode_text_value(intern_table, args[0], "%actor-whereis-on", "node name");
            if (!node_name.has_value()) return std::unexpected(node_name.error());
            auto name = decode_registry_name(intern_table, args[1], "%actor-whereis-on");
            if (!name.has_value()) return std::unexpected(name.error());

            std::chrono::milliseconds timeout(5000);
            if (args.size() == 3) {
                auto ms = decode_positive_int_option(heap, args[2], "%actor-whereis-on", "timeout-ms");
                if (!ms.has_value()) return std::unexpected(ms.error());
                timeout = std::chrono::milliseconds(*ms);
            }

            auto result = vm->actor_system()->whereis_on(*node_name, *name, timeout);
            if (!result.has_value()) {
                auto sym_error = memory::factory::make_symbol(intern_table, "error");
                if (!sym_error.has_value()) return std::unexpected(sym_error.error());
                auto message = memory::factory::make_string(heap, intern_table, result.error());
                if (!message.has_value()) return std::unexpected(message.error());
                std::array<LispVal, 2> values{*sym_error, *message};
                return make_list(heap, values);
            }
            if (!result->has_value()) return nanbox::False;
            return memory::factory::make_pid(heap, **result);
        });

    env.register_builtin("%actor-node-endpoints", 0, false,
        [rt](Args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            [[maybe_unused]] auto& intern_table = rt.intern_table();
            [[maybe_unused]] auto* vm = rt.vm();
            if (!vm || !vm->actor_system()) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::InternalError,
                    "%actor-node-endpoints: actor system is not available"}});
            }
            const auto endpoints = vm->actor_system()->node_listen_endpoints();
            auto roots = heap.make_external_root_frame();
            std::vector<LispVal> values;
            values.reserve(endpoints.size());
            for (const auto& endpoint : endpoints) {
                auto value = memory::factory::make_string(heap, intern_table, endpoint);
                if (!value.has_value()) return std::unexpected(value.error());
                roots.push(*value);
                values.push_back(*value);
            }
            return make_list(heap, std::span<const LispVal>(values));
        });
}

} // namespace eta::runtime
