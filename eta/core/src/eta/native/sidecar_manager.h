/**
 * @file sidecar_manager.h
 * @brief Native sidecar discovery/load orchestration for eta runtimes.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

#include "eta/native/extension_registry.h"
#include "eta/native/sidecar_loader.h"
#include "eta/package/manifest.h"
#include "eta/runtime/types/primitive.h"

namespace eta::native {

namespace fs = std::filesystem;

/**
 * @brief Coordinates package/bundled native sidecar loading and symbol sync.
 */
class NativeSidecarManager {
public:
    /**
     * @brief Runtime host callbacks used to materialize sidecar symbols.
     */
    class Host {
    public:
        virtual ~Host() = default;

        virtual void register_builtin_primitive(std::string name,
                                                uint32_t arity,
                                                bool has_rest,
                                                runtime::types::PrimitiveFunc func) = 0;
        [[nodiscard]] virtual bool has_builtin_primitive(std::string_view name) const = 0;
        virtual void overwrite_builtin_primitive(std::string_view name,
                                                 runtime::types::PrimitiveFunc func) = 0;
        /// @p blocking: the package's eta.toml names it in `[native].blocking`.
        virtual void register_extension_primitive(std::string name,
                                                  uint32_t arity,
                                                  bool has_rest,
                                                  runtime::types::PrimitiveFunc func,
                                                  bool blocking) = 0;
        [[nodiscard]] virtual bool can_register_extension_primitives() const noexcept = 0;
        virtual void invalidate_primitive_installer() = 0;
        virtual void emit_sidecar_error(std::string message) = 0;
    };

    /**
     * @brief One sidecar primitive bound to a particular runtime.
     */
    struct BoundPrimitive {
        std::string name;
        uint32_t arity{0};
        bool has_rest{false};
        runtime::types::PrimitiveFunc func;
        /// Named in the package's `[native].blocking` (lazy packages only).
        bool blocking{false};
    };

    explicit NativeSidecarManager(Host& host)
        : host_(host),
          loader_(registry_) {}

    NativeSidecarManager(const NativeSidecarManager&) = delete;
    NativeSidecarManager& operator=(const NativeSidecarManager&) = delete;
    NativeSidecarManager(NativeSidecarManager&&) = delete;
    NativeSidecarManager& operator=(NativeSidecarManager&&) = delete;

    /**
     * @brief Set runtime binding passed to sidecar entrypoints.
     */
    void set_runtime_context(void* runtime_context) noexcept;

    /**
     * @brief Load lockfile-selected native sidecars for one package context.
     *
     * The first discovered package manifest context is kept for the lifetime
     * of this manager instance to keep extension slot assignment deterministic.
     *
     * On the first call this also reserves the primitives of every sidecar
     * package that declares them (`[native].primitives` in its eta.toml) and
     * that this program can see: the project's locked dependencies, packages
     * on the module path, and the packages installed with Eta. Those
     * libraries are not loaded here: each loads the first time one of its
     * primitives is called (see make_lazy_primitives).
     */
    bool ensure_package_sidecars_loaded(std::optional<fs::path> start_dir,
                                        std::span<const fs::path> module_dirs,
                                        std::string_view etai_path);

    /**
     * @brief Stubs for every reserved lazy primitive, bound to one runtime.
     *
     * The first call to a stub loads its package's sidecar (once per
     * process, checking its SHA-256 and that it registers what eta.toml
     * declares) and binds it to @p runtime_context; the package's other stubs
     * for that runtime then forward straight to its primitives. A package
     * that cannot be loaded makes each call raise `runtime.native-unavailable`
     * (a `runtime.error`) naming the package and the reason. The main
     * runtime's stubs are registered by ensure_package_sidecars_loaded; a
     * spawned actor's VM gets its own from here.
     */
    [[nodiscard]] std::vector<BoundPrimitive> make_lazy_primitives(void* runtime_context);

    /**
     * @brief Number of sidecar libraries loaded so far, eager and lazy.
     */
    [[nodiscard]] std::size_t loaded_sidecar_count() const;

    /**
     * @brief Number of primitives reserved for lazily loaded sidecars.
     */
    [[nodiscard]] std::size_t lazy_primitive_count() const;

    /**
     * @brief Bind every sidecar loaded so far to another runtime.
     *
     * Runs each loaded sidecar's entrypoint again with @p runtime_context (a
     * SidecarRuntimeBindingV1 for that runtime) and returns its primitives,
     * ready to install there. Used for spawned actor VMs: the primitives
     * registered for the main runtime hold its heap and must not run on
     * another thread's VM. Nothing is registered with the host.
     *
     * Not synchronised: the caller serialises it with sidecar loading.
     */
    [[nodiscard]] std::expected<std::vector<BoundPrimitive>, std::string>
    bind_loaded_sidecars(void* runtime_context) const;

    /**
     * @brief The loaded sidecars' primitives for sharing between runtimes.
     *
     * Asks each loaded sidecar for primitives that work on whichever runtime
     * calls them (EtaNativeApiV1::shared_runtime). `primitives` holds those
     * of the sidecars that agreed, `shared_extension_ids` names them; the
     * others must still be bound per runtime (bind_loaded_sidecars with
     * them excluded). @p runtime_context is a SidecarRuntimeBindingV1 for
     * no runtime in particular. Not synchronised, like bind_loaded_sidecars.
     */
    struct SharedSidecars {
        std::vector<BoundPrimitive> primitives;
        std::unordered_set<std::string> shared_extension_ids;
    };
    [[nodiscard]] std::expected<SharedSidecars, std::string>
    bind_loaded_sidecars_shared(void* runtime_context) const;

    /**
     * @brief As bind_loaded_sidecars, except the sidecars named in @p skip_extension_ids.
     */
    [[nodiscard]] std::expected<std::vector<BoundPrimitive>, std::string>
    bind_loaded_sidecars_excluding(
        void* runtime_context,
        const std::unordered_set<std::string>& skip_extension_ids) const;

    /// One lazy package as one runtime sees it (see make_lazy_primitive).
    struct LazyCell;

    /**
     * @brief One runtime's lazy stubs, made one at a time as it needs them.
     *
     * Holds the runtime's view of each lazy package, so that its stubs for
     * one package share one binding.
     */
    struct LazyStubCache {
        void* runtime_context{nullptr};
        std::unordered_map<std::size_t, std::shared_ptr<LazyCell>> cells;
    };

    /**
     * @brief The lazy stub for primitive @p name, for the runtime of @p cache.
     *
     * As make_lazy_primitives, for one primitive: std::nullopt when @p name
     * is no lazy package's primitive.
     */
    [[nodiscard]] std::optional<runtime::types::PrimitiveFunc> make_lazy_primitive(
        std::string_view name,
        LazyStubCache& cache);

private:
    static runtime::types::PrimitiveFunc make_sidecar_placeholder_primitive(
        std::string extension_id,
        std::string symbol_name);
    static runtime::types::PrimitiveFunc make_registered_sidecar_primitive(
        std::string extension_id,
        std::string symbol_name,
        void* callable);

    /// A sidecar package whose primitives are reserved and loaded on first call.
    struct LazyPackage {
        std::string package_name;
        std::string extension_id;
        /// Where to load it from; empty when it cannot be loaded here.
        std::optional<ResolvedNativeSidecar> sidecar;
        /// Why it cannot be loaded here (no build for this host, ...).
        std::string unavailable;
        std::vector<package::ManifestNativePrimitive> primitives;
        bool loaded{false};
        std::optional<std::string> load_error;
    };

public:
    /// One runtime's view of one lazy package.
    struct LazyCell {
        void* runtime_context{nullptr};
        std::size_t package_index{0};
        bool ready{false};
        std::optional<std::string> error;
        std::vector<runtime::types::PrimitiveFunc> funcs;
    };

private:

    bool ensure_eager_sidecars_loaded(std::optional<fs::path> start_dir,
                                      std::span<const fs::path> module_dirs);
    void add_lazy_package(LazyPackage package);
    void add_lazy_package_from_manifest(const package::Manifest& manifest,
                                        const fs::path& package_root);
    void collect_installed_lazy_packages(std::span<const fs::path> module_dirs);
    bool register_lazy_primitives();
    [[nodiscard]] std::vector<BoundPrimitive> make_lazy_primitives_locked(void* runtime_context);
    runtime::types::PrimitiveFunc make_lazy_stub(std::shared_ptr<LazyCell> cell, std::size_t slot);
    std::expected<std::vector<runtime::types::PrimitiveFunc>, std::string> bind_lazy_package(
        std::size_t package_index,
        void* runtime_context);

    bool ensure_bundled_sidecars_loaded(std::span<const fs::path> module_dirs);
    bool ensure_module_path_sidecars_loaded(std::span<const fs::path> module_dirs);
    bool sync_sidecar_extensions_into_environment();

    Host& host_;
    ExtensionRegistry registry_;
    SidecarLoader loader_;
    std::size_t sidecar_registered_extension_count_{0};
    std::optional<std::string> sidecar_manifest_key_;
    bool bundled_sidecars_attempted_{false};
    void* runtime_context_{nullptr};
    std::vector<LazyPackage> lazy_packages_;
    bool lazy_registered_{false};
    /// Serialises loading (startup and lazy) with binding loaded sidecars.
    mutable std::recursive_mutex mutex_;
    bool module_path_sidecars_attempted_{false};
    bool module_path_sidecars_loaded_{false};
};

} // namespace eta::native
