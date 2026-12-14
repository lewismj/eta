#include "eta/runtime/builtin_catalog.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "eta/runtime/builtin_env.h"
#include "eta/runtime/builtin_specs_seed.h"

namespace eta::runtime {
namespace {

struct BundledLazyPrimitive {
    std::string_view package;
    std::string_view name;
};

constexpr BundledLazyPrimitive kBundledLazyPrimitives[] = {
#define ETA_BUNDLED_LAZY_PRIMITIVE(package, name, arity, rest) {package, name},
#include "eta/runtime/generated/bundled_lazy_primitives.inc"
#undef ETA_BUNDLED_LAZY_PRIMITIVE
    {"", ""}, /// keeps the array non-empty when no package declares any
};

[[nodiscard]] std::optional<std::string_view> bundled_lazy_package(std::string_view name) {
    for (const auto& entry : kBundledLazyPrimitives) {
        if (!entry.name.empty() && entry.name == name) return entry.package;
    }
    return std::nullopt;
}

[[nodiscard]] bool is_torch_builtin(std::string_view name) {
    return name.starts_with("torch/")
        || name.starts_with("nn/")
        || name.starts_with("optim/");
}

[[nodiscard]] bool is_stats_sidecar_builtin(std::string_view name) {
    return name == "%stats-mean-vec"
        || name == "%stats-var-vec"
        || name == "%stats-cov-matrix"
        || name == "%stats-cor-matrix"
        || name == "%stats-quantile-vec"
        || name == "%stats-ols-multi"
        || name.starts_with("%linalg-");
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

/**
 * Builtins that may hold a thread for a long time. Called from an actor that
 * the pool scheduler runs, they run on a dirty scheduler thread while the
 * actor is parked, so they do not stall the actors queued behind it (see
 * VM dirty dispatch). Two kinds:
 *   - waits: sleeps, process and thread joins, blocking receives;
 *   - long native computations that never call back into Eta: LightGBM
 *     training and batch prediction, and CLP(R) LP/QP optimisation. Each
 *     reaches its runtime through per-call thread-local state that the
 *     dirty task sets up (PrimitiveRuntime::CurrentVmScope, or the
 *     sidecar's own per-call binding).
 * Torch is left out on purpose: libtorch keeps per-thread state (grad mode,
 * inference mode) that would not follow the call to another thread.
 */
[[nodiscard]] bool is_blocking_builtin(std::string_view name) {
    return name == "%process-run"
        || name == "%ui-recv"
        || name == "%process-wait"
        || name == "%time-sleep-ms"
        || name == "recv!"
        || name == "spawn-wait"
        || name == "thread-join"
        || name == "lgbm/train!"
        || name == "lgbm/predict-batch"
        || name == "lgbm/predict-contrib"
        || name == "%clp-r-minimize"
        || name == "%clp-r-maximize"
        || name == "%clp-r-qp-minimize"
        || name == "%clp-r-qp-maximize";
}

[[nodiscard]] std::string owner_for_builtin(std::string_view name) {
    if (is_torch_builtin(name)) return "sidecar:eta-torch";
    if (is_stats_sidecar_builtin(name)) return "sidecar:eta-stats";
    if (is_log_builtin(name)) return "sidecar:eta-log";
    if (is_nng_builtin(name)) return "sidecar:eta-nng";
    if (is_ui_builtin(name)) return "sidecar:eta-ui";
    if (auto package = bundled_lazy_package(name)) return "sidecar:" + std::string(*package);
    return "core";
}

[[nodiscard]] const std::vector<BuiltinCatalogEntry>& builtin_catalog_storage() {
    static const std::vector<BuiltinCatalogEntry> catalog = [] {
        BuiltinEnvironment env;
        detail::register_builtin_specs_seed(env);

        std::vector<BuiltinCatalogEntry> out;
        out.reserve(env.specs().size());
        for (const auto& spec : env.specs()) {
            BuiltinCatalogEntry entry;
            entry.name = spec.name;
            entry.arity = spec.arity;
            entry.has_rest = spec.has_rest;
            entry.is_blocking = is_blocking_builtin(spec.name);
            entry.owner = owner_for_builtin(spec.name);
            out.push_back(std::move(entry));
        }
        return out;
    }();
    return catalog;
}

} // namespace

std::span<const BuiltinCatalogEntry> builtin_catalog() {
    const auto& catalog = builtin_catalog_storage();
    return std::span<const BuiltinCatalogEntry>(catalog.data(), catalog.size());
}

bool builtin_is_blocking(std::string_view name) {
    return is_blocking_builtin(name);
}

std::optional<std::string_view> builtin_lazy_sidecar_package(std::string_view name) {
    return bundled_lazy_package(name);
}

void register_builtin_specs(BuiltinEnvironment& env) {
    for (const auto& entry : builtin_catalog()) {
        env.register_builtin(entry.name, entry.arity, entry.has_rest, PrimitiveFunc{});
    }
}

} // namespace eta::runtime
