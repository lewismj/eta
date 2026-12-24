#include "eta/runtime/builtin_metadata.h"

#include <vector>

#include "eta/runtime/builtin_catalog.h"

namespace eta::runtime {
namespace {

[[nodiscard]] bool is_torch_builtin(std::string_view name) {
    return name.starts_with("torch/")
        || name.starts_with("nn/")
        || name.starts_with("optim/");
}

[[nodiscard]] bool is_stats_builtin(std::string_view name) {
    return name.starts_with("%stats-");
}

[[nodiscard]] bool is_log_builtin(std::string_view name) {
    return name.starts_with("%log-");
}

[[nodiscard]] bool is_nng_builtin(std::string_view name) {
    return name.starts_with("nng-")
        || name == "send!"
        || name == "recv!"
        || name == "spawn"
        || name == "spawn-kill"
        || name == "spawn-wait"
        || name == "current-mailbox"
        || name == "spawn-thread-with"
        || name == "spawn-thread"
        || name == "thread-join"
        || name == "thread-alive?"
        || name == "monitor"
        || name == "demonitor"
        || name == "enable-heartbeat";
}

[[nodiscard]] bool is_ui_builtin(std::string_view name) {
    return name.starts_with("%ui-");
}

[[nodiscard]] bool is_actor_builtin(std::string_view name) {
    return name.starts_with("%actor-");
}

[[nodiscard]] std::optional<std::string_view> native_sidecar_from_owner(
    std::string_view owner) {
    constexpr std::string_view prefix = "sidecar:";
    if (!owner.starts_with(prefix)) return std::nullopt;
    return owner.substr(prefix.size());
}

[[nodiscard]] std::optional<std::string_view> catalog_sidecar_package_for_builtin(
    std::string_view name) {
    for (const auto& entry : builtin_catalog()) {
        if (entry.name != name) continue;
        return native_sidecar_from_owner(entry.owner);
    }
    return std::nullopt;
}

[[nodiscard]] std::string category_for_builtin(std::string_view name) {
    if (is_torch_builtin(name)) {
        return "Torch";
    }
    if (name.starts_with("%clp-")
        || name == "register-prop-attr!"
        || name == "%clp-prop-queue-size") {
        return "CLP";
    }
    if (is_stats_builtin(name)) return "Stats";
    if (is_log_builtin(name)) return "Log";
    if (name.starts_with("%regex-")) return "Regex";
    if (name.starts_with("%json-")) return "JSON";
    if (name.starts_with("%time-")) return "Time";
    if (name.starts_with("%process-")) return "Process";
    if (name.starts_with("%csv-")
        || name.starts_with("%fact-table")
        || name == "%make-fact-table"
        || name == "fact-table?") {
        return "Data";
    }
    if (name.starts_with("%atom-")) return "Atom";
    if (name.starts_with("dual")
        || name.starts_with("tape-")
        || name == "make-dual"
        || name == "set-aad-nondiff-policy!"
        || name == "aad-nondiff-policy") {
        return "AD";
    }
    if (name.starts_with("hash-")
        || name.starts_with("make-hash")
        || name.starts_with("list->hash")
        || name == "hash") {
        return "Hash";
    }
    if (name.starts_with("vector")
        || name == "make-vector") {
        return "Vector";
    }
    if (name == "+" || name == "-" || name == "*" || name == "/") return "Arithmetic";
    if (name == "=" || name == "<" || name == ">" || name == "<=" || name == ">=") return "Comparison";
    if (name == "map" || name == "for-each" || name == "apply") return "Higher-order";
    if (name.starts_with("string")
        || name == "symbol->string"
        || name == "string->symbol"
        || name == "number->string"
        || name == "string->number") {
        return "String";
    }
    if (name.find("port") != std::string_view::npos
        || name.starts_with("open-")
        || name.starts_with("close-")
        || name == "read-char"
        || name == "write-char"
        || name == "read-u8"
        || name == "write-u8") {
        return "Port";
    }
    if (is_actor_builtin(name)) return "Actor";
    if (is_nng_builtin(name)) return "NNG";
    if (is_ui_builtin(name)) return "UI";
    return "Builtin";
}

[[nodiscard]] std::string signature_override(std::string_view name) {
    if (name == "+") return "(+ z ...)";
    if (name == "-") return "(- z1 z2 ...)";
    if (name == "*") return "(* z ...)";
    if (name == "/") return "(/ z1 z2 ...)";
    if (name == "map") return "(map proc list ...)";
    if (name == "for-each") return "(for-each proc list ...)";
    if (name == "apply") return "(apply proc arg ... args)";
    if (name == "display") return "(display obj [port])";
    if (name == "write") return "(write obj [port])";
    if (name == "newline") return "(newline [port])";
    if (name == "string->datum") return "(string->datum text)";
    if (name == "string->datums") return "(string->datums text)";
    if (name == "error") return "(error message irritant ...)";
    if (name == "nng-socket") return "(nng-socket type-symbol)";
    if (name == "send!") return "(send! sock value [flag])";
    if (name == "recv!") return "(recv! sock [flag])";
    if (name == "%actor-self") return "(%actor-self)";
    if (name == "%actor-pid?") return "(%actor-pid? value)";
    if (name == "%actor-alive?") return "(%actor-alive? pid)";
    if (name == "%actor-spawn") return "(%actor-spawn thunk ['link] ['monitor] ['link-to pid] ['monitor-by pid] ['mailbox-limit n] ['on-full 'refuse|'stop])";
    if (name == "%actor-send") return "(%actor-send pid payload)";
    if (name == "%actor-send-checked") return "(%actor-send-checked pid payload)";
    if (name == "%actor-receive") return "(%actor-receive matcher timeout)";
    if (name == "%actor-mailbox-len") return "(%actor-mailbox-len)";
    if (name == "%actor-process-info") return "(%actor-process-info pid [key])";
    if (name == "%actor-list") return "(%actor-list)";
    if (name == "%actor-scheduler-stats") return "(%actor-scheduler-stats)";
    if (name == "%actor-trace-start") return "(%actor-trace-start actors kinds contents? buffer-size)";
    if (name == "%actor-trace-stop") return "(%actor-trace-stop)";
    if (name == "%actor-trace-events") return "(%actor-trace-events)";
    if (name == "%actor-trace-dropped") return "(%actor-trace-dropped)";
    if (name == "%actor-crash-reports-to") return "(%actor-crash-reports-to pid [enabled?])";
    if (name == "%actor-trap-exit!") return "(%actor-trap-exit! enabled?)";
    if (name == "%actor-set-mailbox-limit!") return "(%actor-set-mailbox-limit! limit [on-full])";
    if (name == "%actor-link") return "(%actor-link pid)";
    if (name == "%actor-unlink") return "(%actor-unlink pid)";
    if (name == "%actor-monitor") return "(%actor-monitor pid)";
    if (name == "%actor-demonitor") return "(%actor-demonitor ref [flush?])";
    if (name == "%actor-exit") return "(%actor-exit pid reason)";
    if (name == "%actor-kill") return "(%actor-kill pid)";
    if (name == "%actor-register") return "(%actor-register name pid)";
    if (name == "%actor-unregister") return "(%actor-unregister name)";
    if (name == "%actor-whereis") return "(%actor-whereis name)";
    if (name == "%actor-registered") return "(%actor-registered)";
    if (name == "%actor-node-name") return "(%actor-node-name)";
    if (name == "%actor-monitor-node") return "(%actor-monitor-node node-name)";
    if (name == "%actor-node-listen") return "(%actor-node-listen endpoint [key value] ...)";
    if (name == "%actor-node-connect") return "(%actor-node-connect endpoint [key value] ...)";
    if (name == "%actor-nodes") return "(%actor-nodes)";
    if (name == "%actor-disconnect-node") return "(%actor-disconnect-node node-name)";
    if (name == "%actor-whereis-on") return "(%actor-whereis-on node-name name [timeout-ms])";
    if (name == "%actor-node-endpoints") return "(%actor-node-endpoints)";
    if (name == "%module-source-path") return "(%module-source-path module-name)";
    return {};
}

[[nodiscard]] std::string summary_for_builtin(std::string_view name) {
    if (name == "map") return "Apply a procedure element-wise over lists.";
    if (name == "for-each") return "Apply a procedure for side effects over lists.";
    if (name == "apply") return "Apply a procedure to an explicit tail argument list.";
    if (name == "display") return "Write a human-readable representation to a port.";
    if (name == "write") return "Write a machine-readable representation to a port.";
    if (name == "newline") return "Write a newline to a port.";
    if (name == "string->datum") return "Read the one datum in a string, unevaluated.";
    if (name == "string->datums") return "Read every datum in a string, as a list, unevaluated.";
    if (name == "error") return "Raise a runtime error.";
    if (name == "%actor-self") return "Return the PID for the currently executing actor.";
    if (name == "%actor-pid?") return "Return #t when the argument is a PID.";
    if (name == "%actor-alive?") return "Return #t when the target PID is still alive.";
    if (name == "%actor-spawn") return "Spawn a local actor from a zero-argument closure; 'link and 'monitor are set up before it runs (with 'monitor: (pid . ref)).";
    if (name == "%actor-send") return "Send one message to a PID or registered actor name.";
    if (name == "%actor-send-checked") return "Send with explicit delivery status.";
    if (name == "%actor-receive") return "Receive one mailbox message using matcher and timeout.";
    if (name == "%actor-mailbox-len") return "Return queued message count for current actor.";
    if (name == "%actor-process-info") return "Return actor process metadata or one keyed field.";
    if (name == "%actor-list") return "Return the process-info of every live actor, in pid order.";
    if (name == "%actor-scheduler-stats") return "Return the actor scheduler's mode and counters as an alist.";
    if (name == "%actor-trace-start") return "Start tracing actor events: actors and kinds are #t or lists.";
    if (name == "%actor-trace-stop") return "Stop tracing; return the events not yet collected.";
    if (name == "%actor-trace-events") return "Return the trace events since the last call; tracing goes on.";
    if (name == "%actor-trace-dropped") return "Return how many trace events were dropped.";
    if (name == "%actor-crash-reports-to") return "Send pid a (crash-report pid reason) message for each actor that fails.";
    if (name == "%actor-trap-exit!") return "Enable or disable trapped linked exits for current actor.";
    if (name == "%actor-set-mailbox-limit!") return "Limit the current actor's mailbox (#f or 0: none); on full 'refuse (default) or 'stop.";
    if (name == "%actor-link") return "Create a bidirectional link with another actor PID.";
    if (name == "%actor-unlink") return "Remove a link with another actor PID.";
    if (name == "%actor-monitor") return "Create a monitor for one actor PID and return monitor ref.";
    if (name == "%actor-demonitor") return "Remove a monitor; optional flush removes queued DOWN.";
    if (name == "%actor-exit") return "Send an exit signal with reason to target PID.";
    if (name == "%actor-kill") return "Send an untrappable kill signal to target PID.";
    if (name == "%actor-register") return "Register a local actor name to PID.";
    if (name == "%actor-unregister") return "Remove a local actor name registration.";
    if (name == "%actor-whereis") return "Resolve a local actor name to PID or #f.";
    if (name == "%actor-registered") return "List locally registered actor names.";
    if (name == "%actor-node-name") return "Return local distributed actor node name.";
    if (name == "%actor-monitor-node") return "Monitor a remote node and receive nodeup/nodedown.";
    if (name == "%actor-node-listen") return "Listen for distributed actor node connections; returns the bound endpoint or #f.";
    if (name == "%actor-node-connect") return "Connect to a remote distributed actor node.";
    if (name == "%actor-nodes") return "List currently connected distributed nodes.";
    if (name == "%actor-disconnect-node") return "Disconnect one remote distributed actor node.";
    if (name == "%actor-whereis-on") return "Resolve a name registered on another node to a PID, #f, or (error why).";
    if (name == "%actor-node-endpoints") return "List the endpoints this node listens on, as peers should dial them.";
    if (name == "%module-source-path") return "The .eta source file of a module as found on the module path, or #f.";
    if (is_actor_builtin(name)) return "Local actor runtime primitive.";
    if (is_nng_builtin(name)) return "NNG/message-passing primitive.";
    if (is_ui_builtin(name)) return "Visual environment (std.ui) primitive.";
    return "Builtin primitive.";
}

[[nodiscard]] BuiltinMetadata make_builtin_metadata(const BuiltinCatalogEntry& entry) {
    BuiltinMetadata metadata;
    metadata.name = entry.name;
    metadata.arity = entry.arity;
    metadata.has_rest = entry.has_rest;
    metadata.category = entry.category.value_or(category_for_builtin(entry.name));
    metadata.signature = entry.signature.value_or(signature_override(entry.name));
    metadata.summary = entry.summary.value_or(summary_for_builtin(entry.name));
    if (metadata.signature.empty()) {
        metadata.signature = format_builtin_signature(metadata);
    }
    if (metadata.summary.empty()) {
        metadata.summary = format_builtin_summary(metadata);
    }
    return metadata;
}

[[nodiscard]] const std::vector<BuiltinMetadata>& builtin_metadata_storage() {
    static const std::vector<BuiltinMetadata> metadata = [] {
        const auto catalog = builtin_catalog();
        std::vector<BuiltinMetadata> out;
        out.reserve(catalog.size());
        for (const auto& entry : catalog) {
            out.push_back(make_builtin_metadata(entry));
        }
        return out;
    }();
    return metadata;
}

} // namespace

std::span<const BuiltinMetadata> builtin_metadata() {
    const auto& metadata = builtin_metadata_storage();
    return std::span<const BuiltinMetadata>(metadata.data(), metadata.size());
}

std::optional<std::string_view> builtin_native_sidecar_package(std::string_view name) {
    return catalog_sidecar_package_for_builtin(name);
}

std::optional<BuiltinMetadata> lookup_builtin_metadata(std::string_view name) {
    for (const auto& metadata : builtin_metadata_storage()) {
        if (metadata.name == name) {
            return metadata;
        }
    }
    return std::nullopt;
}

std::vector<std::string> missing_builtin_docs(
    std::span<const std::string_view> allowed_missing) {
    auto is_allowed_missing = [&allowed_missing](std::string_view name) {
        for (const auto allowed : allowed_missing) {
            if (allowed == name) return true;
        }
        return false;
    };

    std::vector<std::string> missing;
    for (const auto& builtin : builtin_metadata_storage()) {
        const bool has_all_docs = !builtin.category.empty()
            && !builtin.signature.empty()
            && !builtin.summary.empty();
        if (has_all_docs || is_allowed_missing(builtin.name)) continue;
        missing.push_back(builtin.name);
    }
    return missing;
}

std::string format_builtin_signature(const BuiltinMetadata& builtin) {
    if (!builtin.signature.empty()) return builtin.signature;

    std::string signature;
    signature.reserve(builtin.name.size() + 32);
    signature.push_back('(');
    signature += builtin.name;
    for (uint32_t i = 0; i < builtin.arity; ++i) {
        signature += " arg";
        signature += std::to_string(i + 1);
    }
    if (builtin.has_rest) {
        signature += " ...";
    }
    signature.push_back(')');
    return signature;
}

std::string format_builtin_summary(const BuiltinMetadata& builtin) {
    if (!builtin.summary.empty()) return builtin.summary;
    return "Builtin primitive.";
}

} // namespace eta::runtime
