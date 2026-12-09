#include "eta/native/runtime_binding.h"
#include "eta/native/sdk.h"
#include "eta/runtime/builtin_catalog.h"
#include "eta/runtime/builtin_env.h"
#include "eta/runtime/error.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/primitive_runtime.h"
#include "eta/runtime/types/types.h"
#include "eta/log/log_primitives.h"
#include "eta/nng/nng_primitives.h"
#include "eta/stats/stats_primitives.h"
#include "eta/torch/torch_primitives.h"
#include "eta/ui/ui_primitives.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

using PrimitiveFunc = eta::runtime::types::PrimitiveFunc;

struct RegisteredPrimitive {
    std::string name;
    std::uint32_t arity{0};
    std::uint8_t has_rest{0};
    std::unique_ptr<PrimitiveFunc> func;
};

using PrimitiveBatch = std::vector<RegisteredPrimitive>;

/**
 * One batch per runtime binding. The host calls an entrypoint once per
 * runtime (the main VM, then each spawned actor's VM) and copies the
 * callables it is given, so a later binding at the same address (an actor
 * VM that has since exited) simply replaces the earlier batch.
 */
using PrimitiveBatches = std::unordered_map<const void*, std::unique_ptr<PrimitiveBatch>>;

std::mutex g_batches_mutex;
PrimitiveBatches g_log_primitive_batches;
PrimitiveBatches g_stats_primitive_batches;
PrimitiveBatches g_torch_primitive_batches;
PrimitiveBatches g_nng_primitive_batches;
PrimitiveBatches g_ui_primitive_batches;

void fill_extension_info(EtaExtensionInfoV1* out_info,
                         const char* abi,
                         const char* extension_id,
                         const bool shared = false) {
    if (out_info == nullptr) return;
    /// An older host's info has no capabilities: do not write past it.
    const bool host_has_capabilities = ETA_EXTENSION_INFO_V1_HAS_FIELD(out_info, capabilities);
    out_info->struct_size = host_has_capabilities
        ? static_cast<std::uint32_t>(sizeof(EtaExtensionInfoV1))
        : static_cast<std::uint32_t>(offsetof(EtaExtensionInfoV1, capabilities));
    out_info->abi_id = abi;
    out_info->extension_id = extension_id;
    out_info->extension_version = "0.1.0";
    if (host_has_capabilities) {
        out_info->capabilities = shared ? ETA_EXTENSION_CAP_SHARED_RUNTIME : 0u;
    }
}

/// The host asks for primitives shared by all its runtimes (sdk.h).
[[nodiscard]] bool shared_runtime_requested(const EtaNativeApiV1* api) {
    return ETA_NATIVE_API_V1_HAS_FIELD(api, current_runtime_vm)
        && api->shared_runtime != 0
        && api->current_runtime_vm != nullptr;
}

/**
 * Run a registration either as usual (primitives bound to the binding's
 * runtime) or, when shared, in dynamic mode: each primitive then works on the
 * host VM current on the calling thread, which this module learns from the host.
 */
template <typename RegisterFn>
int register_maybe_shared(const EtaNativeApiV1* api, const bool shared, RegisterFn&& register_fn) {
    if (!shared) return register_fn();
    eta::runtime::PrimitiveRuntime::set_current_vm_source(api->current_runtime_vm);
    eta::runtime::PrimitiveRuntime::DynamicRegistrationScope dynamic_registration;
    return register_fn();
}

template <typename Predicate>
int register_builtin_symbol_metadata(const EtaNativeApiV1* api, Predicate&& predicate) {
    if (api == nullptr || api->register_primitive == nullptr) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    eta::runtime::BuiltinEnvironment builtins;
    eta::runtime::register_builtin_specs(builtins);
    for (const auto& symbol : builtins.specs()) {
        if (!predicate(symbol.name)) continue;
        const int status = api->register_primitive(
            api->user_data,
            symbol.name.c_str(),
            symbol.arity,
            static_cast<std::uint8_t>(symbol.has_rest ? 1u : 0u),
            nullptr);
        if (status != ETA_NATIVE_STATUS_OK) return status;
    }
    return ETA_NATIVE_STATUS_OK;
}

[[nodiscard]] bool is_log_primitive_name(const std::string_view name) {
    return name.rfind("%log-", 0u) == 0u;
}

[[nodiscard]] bool is_stats_primitive_name(const std::string_view name) {
    return name == "%stats-mean-vec"
        || name == "%stats-var-vec"
        || name == "%stats-cov-matrix"
        || name == "%stats-cor-matrix"
        || name == "%stats-quantile-vec"
        || name == "%stats-ols-multi"
        || name.rfind("%linalg-", 0u) == 0u;
}

[[nodiscard]] bool is_torch_primitive_name(const std::string_view name) {
    return name.rfind("torch/", 0u) == 0u
        || name.rfind("nn/", 0u) == 0u
        || name.rfind("optim/", 0u) == 0u;
}

[[nodiscard]] bool is_nng_primitive_name(const std::string_view name) {
    return name.rfind("nng-", 0u) == 0u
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

[[nodiscard]] bool is_ui_primitive_name(const std::string_view name) {
    return name.rfind("%ui-", 0u) == 0u;
}

[[nodiscard]] eta::native::SidecarRuntimeBindingV1* runtime_binding_or_null(
    const EtaNativeApiV1* api) {
    if (api == nullptr || api->runtime_context == nullptr) return nullptr;
    auto* binding =
        static_cast<eta::native::SidecarRuntimeBindingV1*>(api->runtime_context);
    if (binding->heap == nullptr || binding->intern_table == nullptr) return nullptr;
    return binding;
}

template <typename PopulateEnvironmentFn, typename PredicateFn>
int register_bound_symbol_set(const EtaNativeApiV1* api,
                              PopulateEnvironmentFn&& populate_environment,
                              PredicateFn&& predicate,
                              PrimitiveBatches& batches) {
    if (api == nullptr || api->register_primitive == nullptr) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    const std::lock_guard<std::mutex> lock(g_batches_mutex);

    eta::runtime::BuiltinEnvironment env;
    populate_environment(env);

    auto batch = std::make_unique<PrimitiveBatch>();
    batch->reserve(env.specs().size());
    for (const auto& spec : env.specs()) {
        if (!predicate(spec.name)) continue;
        RegisteredPrimitive primitive;
        primitive.name = spec.name;
        primitive.arity = spec.arity;
        primitive.has_rest = static_cast<std::uint8_t>(spec.has_rest ? 1u : 0u);
        primitive.func = std::make_unique<PrimitiveFunc>(spec.func.get());
        batch->push_back(std::move(primitive));
    }

    for (auto& primitive : *batch) {
        const int status = api->register_primitive(
            api->user_data,
            primitive.name.c_str(),
            primitive.arity,
            primitive.has_rest,
            static_cast<void*>(primitive.func.get()));
        if (status != ETA_NATIVE_STATUS_OK) return status;
    }

    if (ETA_NATIVE_API_V1_HAS_FIELD(api, copies_callables_on_register)
        && api->copies_callables_on_register != 0) {
        /// The host has its own copies: keep nothing (`batch` is freed here).
        batches.erase(api->runtime_context);
        return ETA_NATIVE_STATUS_OK;
    }
    /// An older host copies after this returns: keep the batch until rebound.
    batches[api->runtime_context] = std::move(batch);
    return ETA_NATIVE_STATUS_OK;
}

int register_log_bound_symbols(const EtaNativeApiV1* api,
                               const eta::native::SidecarRuntimeBindingV1& binding) {
    return register_bound_symbol_set(
        api,
        [&binding](eta::runtime::BuiltinEnvironment& env) {
            eta::log::register_log_primitives(
                env, *binding.heap, *binding.intern_table, binding.vm);
        },
        is_log_primitive_name,
        g_log_primitive_batches);
}

int register_stats_bound_symbols(const EtaNativeApiV1* api,
                                 const eta::native::SidecarRuntimeBindingV1& binding) {
    return register_bound_symbol_set(
        api,
        [&binding](eta::runtime::BuiltinEnvironment& env) {
            eta::stats_bindings::register_stats_primitives(
                env, *binding.heap, *binding.intern_table, binding.vm);
        },
        is_stats_primitive_name,
        g_stats_primitive_batches);
}

int register_torch_bound_symbols(const EtaNativeApiV1* api,
                                 const eta::native::SidecarRuntimeBindingV1& binding) {
    return register_bound_symbol_set(
        api,
        [&binding](eta::runtime::BuiltinEnvironment& env) {
            eta::torch_bindings::register_torch_primitives(
                env, *binding.heap, *binding.intern_table, binding.vm);
        },
        is_torch_primitive_name,
        g_torch_primitive_batches);
}

int register_nng_bound_symbols(const EtaNativeApiV1* api,
                               const eta::native::SidecarRuntimeBindingV1& binding) {
    eta::nng::ProcessManager* process_manager = nullptr;
    if (binding.actor_process_manager != nullptr) {
        process_manager = static_cast<eta::nng::ProcessManager*>(
            binding.actor_process_manager->native_handle());
    } else {
        process_manager = static_cast<eta::nng::ProcessManager*>(binding.process_manager);
    }
    const std::string etai_path = binding.etai_path ? *binding.etai_path : std::string{};
    const std::string module_search_path =
        binding.module_search_path ? *binding.module_search_path : std::string{};

    return register_bound_symbol_set(
        api,
        [&](eta::runtime::BuiltinEnvironment& env) {
            eta::nng::register_nng_primitives(
                env,
                *binding.heap,
                *binding.intern_table,
                process_manager,
                etai_path,
                binding.mailbox_value,
                module_search_path,
                {},
                binding.function_registry,
                binding.vm_globals);
        },
        is_nng_primitive_name,
        g_nng_primitive_batches);
}

int register_ui_bound_symbols(const EtaNativeApiV1* api,
                              const eta::native::SidecarRuntimeBindingV1& binding) {
    const std::string module_search_path =
        binding.module_search_path ? *binding.module_search_path : std::string{};
    const std::string etai_path = binding.etai_path ? *binding.etai_path : std::string{};
    return register_bound_symbol_set(
        api,
        [&](eta::runtime::BuiltinEnvironment& env) {
            eta::ui::register_ui_primitives(
                env, *binding.heap, *binding.intern_table, module_search_path, etai_path);
        },
        is_ui_primitive_name,
        g_ui_primitive_batches);
}

} // namespace

extern "C" ETA_NATIVE_EXPORT int eta_register_log_extension_v1(const EtaNativeApiV1* api,
                                                               EtaExtensionInfoV1* out_info) {
    const auto* binding = runtime_binding_or_null(api);
    const bool shared = binding != nullptr && shared_runtime_requested(api);
    fill_extension_info(out_info, ETA_NATIVE_ABI_ID_V1, "eta.log.sidecar", shared);
    if (binding == nullptr) {
        return register_builtin_symbol_metadata(api, is_log_primitive_name);
    }
    return register_maybe_shared(api, shared, [&] { return register_log_bound_symbols(api, *binding); });
}

extern "C" ETA_NATIVE_EXPORT int eta_register_stats_extension_v1(const EtaNativeApiV1* api,
                                                                 EtaExtensionInfoV1* out_info) {
    const auto* binding = runtime_binding_or_null(api);
    const bool shared = binding != nullptr && shared_runtime_requested(api);
    fill_extension_info(out_info, ETA_NATIVE_ABI_ID_V1, "eta.stats.sidecar", shared);
    if (binding == nullptr) {
        return register_builtin_symbol_metadata(api, is_stats_primitive_name);
    }
    return register_maybe_shared(api, shared, [&] { return register_stats_bound_symbols(api, *binding); });
}

extern "C" ETA_NATIVE_EXPORT int eta_register_torch_extension_v1(const EtaNativeApiV1* api,
                                                                 EtaExtensionInfoV1* out_info) {
    const auto* binding = runtime_binding_or_null(api);
    const bool shared = binding != nullptr && shared_runtime_requested(api);
    fill_extension_info(out_info, ETA_NATIVE_ABI_ID_V1, "eta.torch.sidecar", shared);
    if (binding == nullptr) {
        return register_builtin_symbol_metadata(api, is_torch_primitive_name);
    }
    return register_maybe_shared(api, shared, [&] { return register_torch_bound_symbols(api, *binding); });
}

extern "C" ETA_NATIVE_EXPORT int eta_register_nng_extension_v1(const EtaNativeApiV1* api,
                                                               EtaExtensionInfoV1* out_info) {
    fill_extension_info(out_info, ETA_NATIVE_ABI_ID_V1, "eta.nng.sidecar");
    const auto* binding = runtime_binding_or_null(api);
    if (binding == nullptr) {
        return register_builtin_symbol_metadata(api, is_nng_primitive_name);
    }
    return register_nng_bound_symbols(api, *binding);
}

extern "C" ETA_NATIVE_EXPORT int eta_register_ui_extension_v1(const EtaNativeApiV1* api,
                                                              EtaExtensionInfoV1* out_info) {
    const auto* binding = runtime_binding_or_null(api);
    const bool shared = binding != nullptr && shared_runtime_requested(api);
    fill_extension_info(out_info, ETA_NATIVE_ABI_ID_V1, "eta.ui.sidecar", shared);
    if (binding == nullptr) {
        return register_builtin_symbol_metadata(api, is_ui_primitive_name);
    }
    return register_maybe_shared(api, shared, [&] { return register_ui_bound_symbols(api, *binding); });
}
