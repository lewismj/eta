#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "eta/native/extension_registry.h"
#include "eta/package/discovery.h"

namespace eta::native {

namespace fs = std::filesystem;

/**
 * @brief Sidecar loader and native context error.
 */
struct SidecarLoaderError {
    enum class Code {
        ManifestDiscoveryFailed,
        MissingPackageContext,
        WorkspaceResolutionFailed,
        DependencyResolutionFailed,
        LockfileReadFailed,
        UnknownPackageRoot,
        ArtifactPathNotRelative,
        ArtifactPathEscapesPackageRoot,
        ChecksumMismatch,
        LibraryOpenFailed,
        SymbolLookupFailed,
        ExtensionRegistrationFailed,
        AbiMismatch,
        InvalidExtensionMetadata,
        RegistryConflict,
    };

    Code code{Code::ManifestDiscoveryFailed};
    std::string message;
};

/**
 * @brief Sidecar-aware package/workspace context resolved from a start directory.
 */
struct NativeLoadContext {
    package::ManifestContextKind context_kind{
        package::ManifestContextKind::StandalonePackage};
    fs::path active_manifest_path;
    std::optional<fs::path> workspace_manifest_path;
    fs::path lockfile_root;
    fs::path modules_root;
    std::unordered_map<std::string, fs::path> package_root_by_name;
};

using NativeLoadContextResult = std::expected<NativeLoadContext, SidecarLoaderError>;

/**
 * @brief One native sidecar entry resolved from package metadata.
 */
struct NativeSidecarSpec {
    std::string package_name;
    fs::path artifact_relpath;
    std::string abi{"eta-native-v1"};
    std::string entrypoint{"eta_register_extension_v1"};
    std::optional<std::string> expected_extension_id;
    std::optional<std::string> expected_sha256;
};

/**
 * @brief One sidecar artifact mapped to absolute package-relative paths.
 */
struct ResolvedNativeSidecar {
    NativeSidecarSpec spec;
    fs::path package_root;
    fs::path artifact_path;
};

using NativeSidecarResolutionResult =
    std::expected<std::vector<ResolvedNativeSidecar>, SidecarLoaderError>;

/**
 * @brief The symbols one loaded sidecar registered for one runtime binding.
 */
struct BoundSidecarExtension {
    std::string extension_id;
    std::vector<ExtensionSymbolDescriptor> symbols;
    /// Bound for shared use and the sidecar agreed (ETA_EXTENSION_CAP_SHARED_RUNTIME).
    bool shared{false};
};

/**
 * @brief Build a sidecar load context using package/workspace discovery rules.
 */
NativeLoadContextResult build_native_load_context(const fs::path& start_dir);

/**
 * @brief Resolve package-relative sidecar artifacts into absolute paths.
 *
 * Output order matches input order.
 */
NativeSidecarResolutionResult resolve_native_sidecars(
    const NativeLoadContext& context,
    std::span<const NativeSidecarSpec> sidecars);

/**
 * @brief Compute lowercase SHA-256 for one sidecar artifact file.
 */
std::expected<std::string, SidecarLoaderError> compute_sidecar_sha256(
    const fs::path& file_path);

/**
 * @brief Return true if @p candidate is equal to or under @p root.
 */
[[nodiscard]] bool is_path_within(const fs::path& root, const fs::path& candidate);

/**
 * @brief Dynamic sidecar loader that keeps opened library handles alive.
 */
class SidecarLoader {
public:
    explicit SidecarLoader(ExtensionRegistry& registry);
    ~SidecarLoader();

    SidecarLoader(const SidecarLoader&) = delete;
    SidecarLoader& operator=(const SidecarLoader&) = delete;
    SidecarLoader(SidecarLoader&&) = delete;
    SidecarLoader& operator=(SidecarLoader&&) = delete;

    /**
     * @brief Load one sidecar and register its extension symbols.
     */
    std::expected<void, SidecarLoaderError> load(const ResolvedNativeSidecar& sidecar);

    /**
     * @brief Load one sidecar on demand, bound to @p runtime_context.
     *
     * As load(), but the entrypoint runs with @p runtime_context (the runtime
     * whose first call triggered the load) and the symbols it registered for
     * that runtime are returned. The library is marked lazy: bind_loaded()
     * skips it, because other runtimes bind it on their own first call
     * through bind_extension().
     */
    std::expected<std::vector<ExtensionSymbolDescriptor>, SidecarLoaderError>
    load_lazy(const ResolvedNativeSidecar& sidecar, void* runtime_context);

    /**
     * @brief Run one loaded sidecar's entrypoint again for another runtime.
     *
     * Returns the symbols it registered for @p runtime_context. The registry
     * is not changed.
     */
    [[nodiscard]] std::expected<std::vector<ExtensionSymbolDescriptor>, SidecarLoaderError>
    bind_extension(std::string_view extension_id, void* runtime_context) const;

    /**
     * @brief Run every loaded sidecar's entrypoint again for another runtime.
     *
     * A sidecar's primitives are bound to the runtime (heap, intern table,
     * VM) named by the runtime context its entrypoint receives. A second
     * runtime in the same process, such as a spawned actor's VM, needs its
     * own: this calls each entrypoint, in load order, with
     * @p runtime_context and returns what it registered. The registry is not
     * changed. Entrypoints must therefore accept being called once per
     * runtime (see sdk.h).
     */
    [[nodiscard]] std::expected<std::vector<BoundSidecarExtension>, SidecarLoaderError>
    bind_loaded(void* runtime_context) const;

    /**
     * @brief As bind_loaded(), asking each sidecar for shared primitives.
     *
     * Each entrypoint runs with EtaNativeApiV1::shared_runtime set. A sidecar
     * that supports it returns primitives that work on whichever runtime
     * calls them (marked `shared`); the rest bind to @p runtime_context as
     * usual, so their primitives are not for sharing.
     */
    [[nodiscard]] std::expected<std::vector<BoundSidecarExtension>, SidecarLoaderError>
    bind_loaded_shared(void* runtime_context) const;

    /**
     * @brief As bind_loaded(), skipping the sidecars in @p skip_extension_ids.
     */
    [[nodiscard]] std::expected<std::vector<BoundSidecarExtension>, SidecarLoaderError>
    bind_loaded_excluding(
        void* runtime_context,
        const std::unordered_set<std::string>& skip_extension_ids) const;

    /**
     * @brief Whether a sidecar with extension id @p extension_id is loaded.
     */
    [[nodiscard]] bool has_extension(std::string_view extension_id) const noexcept;

    /**
     * @brief Return number of libraries currently retained by the loader.
     */
    [[nodiscard]] std::size_t loaded_library_count() const noexcept;

    /**
     * @brief Set optional runtime binding context passed into sidecar entrypoints.
     */
    void set_runtime_context(void* runtime_context) noexcept;

private:
    struct LoadedLibrary;

    std::expected<void, SidecarLoaderError> load_impl(
        const ResolvedNativeSidecar& sidecar,
        void* runtime_context,
        bool lazy,
        std::vector<ExtensionSymbolDescriptor>* out_symbols);

    [[nodiscard]] std::expected<BoundSidecarExtension, SidecarLoaderError> bind_library(
        const LoadedLibrary& library,
        void* runtime_context,
        bool shared = false) const;

    ExtensionRegistry& registry_;
    void* runtime_context_{nullptr};
    std::vector<std::unique_ptr<LoadedLibrary>> loaded_libraries_;
};

} // namespace eta::native
