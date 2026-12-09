/**
 * @file sidecar_manager.cpp
 * @brief Native sidecar discovery/load orchestration for eta runtimes.
 */

#include "eta/native/sidecar_manager.h"

#include <algorithm>
#include <array>
#include <expected>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "eta/package/discovery.h"
#include "eta/package/lockfile.h"
#include "eta/package/manifest.h"
#include "eta/runtime/builtin_catalog.h"
#include "eta/runtime/error.h"
#include "eta/runtime/nanbox.h"
#include "eta/util/path.h"
#include "eta/util/runtime_layout.h"

namespace eta::native {

namespace {

constexpr std::size_t kModulePathCollectionDepthLimit = 3u;
constexpr std::string_view kModulePathSidecarManifestKey = "__eta.module-path-sidecars__";

[[nodiscard]] bool is_all_zero_sha256(std::string_view digest) {
    if (digest.size() != 64u) return false;
    for (const char ch : digest) {
        if (ch != '0') return false;
    }
    return true;
}

[[nodiscard]] std::string host_target_triple() {
#if defined(_WIN32)
#if defined(_M_X64) || defined(__x86_64__)
    return "x86_64-pc-windows-msvc";
#elif defined(_M_ARM64) || defined(__aarch64__)
    return "aarch64-pc-windows-msvc";
#else
    return "unknown-pc-windows-msvc";
#endif
#elif defined(__APPLE__)
#if defined(__aarch64__)
    return "aarch64-apple-darwin";
#else
    return "x86_64-apple-darwin";
#endif
#elif defined(__linux__)
#if defined(__aarch64__)
    return "aarch64-unknown-linux-gnu";
#else
    return "x86_64-unknown-linux-gnu";
#endif
#else
    return "unknown-unknown-unknown";
#endif
}

[[nodiscard]] const package::ManifestNativeTarget* select_native_target_for_host(
    const package::ManifestNative& native) {
    const auto triple = host_target_triple();
    const auto it = std::find_if(native.targets.begin(),
                                 native.targets.end(),
                                 [&](const package::ManifestNativeTarget& target) {
                                     return target.triple == triple;
                                 });
    if (it == native.targets.end()) return nullptr;
    return &*it;
}

[[nodiscard]] bool has_complete_native_lockfile_metadata(
    const package::LockfilePackage& package) {
    return package.native_id.has_value()
        && package.native_abi.has_value()
        && package.native_entry.has_value()
        && package.native_target_triple.has_value()
        && package.native_artifact_relpath.has_value()
        && package.native_sha256.has_value();
}

[[nodiscard]] std::string lockfile_package_id(std::string_view name, std::string_view version) {
    std::string id;
    id.reserve(name.size() + version.size() + 1u);
    id.append(name);
    id.push_back('@');
    id.append(version);
    return id;
}

[[nodiscard]] fs::path package_root_from_lockfile_source(const package::LockfilePackage& package,
                                                         const fs::path& lockfile_root,
                                                         const fs::path& modules_root) {
    if (package.source == "root") {
        return util::canonicalize_path(lockfile_root);
    }

    constexpr std::string_view kWorkspacePrefix = "workspace+";
    if (package.source.starts_with(kWorkspacePrefix)) {
        const std::string rel = package.source.substr(kWorkspacePrefix.size());
        if (rel.empty() || rel == ".") {
            return util::canonicalize_path(lockfile_root);
        }
        return util::canonicalize_path(lockfile_root / fs::path(rel));
    }

    constexpr std::string_view kPathPrefix = "path+";
    if (package.source.starts_with(kPathPrefix)) {
        fs::path source_path = fs::path(package.source.substr(kPathPrefix.size()));
        if (!source_path.is_absolute()) {
            source_path = lockfile_root / source_path;
        }
        return util::canonicalize_path(source_path);
    }

    return util::canonicalize_path(modules_root / (package.name + "-" + package.version));
}

} // namespace

void NativeSidecarManager::set_runtime_context(void* runtime_context) noexcept {
    runtime_context_ = runtime_context;
    loader_.set_runtime_context(runtime_context);
}

bool NativeSidecarManager::ensure_package_sidecars_loaded(std::optional<fs::path> start_dir,
                                                          std::span<const fs::path> module_dirs,
                                                          std::string_view etai_path) {
    (void)etai_path;
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!ensure_eager_sidecars_loaded(std::move(start_dir), module_dirs)) return false;
    if (lazy_registered_) return true;
    lazy_registered_ = true;
    collect_installed_lazy_packages(module_dirs);
    return register_lazy_primitives();
}

std::size_t NativeSidecarManager::lazy_primitive_count() const {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::size_t count = 0;
    for (const auto& package : lazy_packages_) count += package.primitives.size();
    return count;
}

std::size_t NativeSidecarManager::loaded_sidecar_count() const {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    return loader_.loaded_library_count();
}

bool NativeSidecarManager::ensure_eager_sidecars_loaded(std::optional<fs::path> start_dir,
                                                        std::span<const fs::path> module_dirs) {
    if (sidecar_manifest_key_.has_value()) {
        if (!registry_.extensions().empty()) return true;
        return ensure_bundled_sidecars_loaded(module_dirs);
    }

    const auto load_non_package_sidecars = [&]() {
        if (!ensure_module_path_sidecars_loaded(module_dirs)) return false;
        if (module_path_sidecars_loaded_ && !sidecar_manifest_key_.has_value()) {
            sidecar_manifest_key_ = std::string(kModulePathSidecarManifestKey);
        }
        if (module_path_sidecars_loaded_) {
            return true;
        }
        return ensure_bundled_sidecars_loaded(module_dirs);
    };

    fs::path discovery_start;
    if (start_dir.has_value()) {
        discovery_start = *start_dir;
    } else {
        std::error_code ec;
        discovery_start = fs::current_path(ec);
        if (ec) return load_non_package_sidecars();
    }
    if (discovery_start.empty()) return load_non_package_sidecars();

    auto discovery = package::discover_manifest_context(discovery_start);
    if (!discovery) {
        host_.emit_sidecar_error(
            "failed to discover package context for native sidecars: " + discovery.error().message);
        return false;
    }
    if (!discovery->context.has_value()) return load_non_package_sidecars();
    if (*discovery->context == package::ManifestContextKind::WorkspaceNonMember) {
        return load_non_package_sidecars();
    }
    if (!discovery->package_manifest_path.has_value()) {
        /**
         * Workspace virtual roots have no selected package context.
         * Keep core-only behavior until a concrete package is selected.
         */
        return load_non_package_sidecars();
    }

    const auto package_manifest_path = util::canonicalize_path(*discovery->package_manifest_path);
    const auto package_manifest_key = util::canonical_path_key(package_manifest_path);

    const auto workspace_manifest_path = discovery->workspace_manifest_path.has_value()
        ? std::optional<fs::path>(util::canonicalize_path(*discovery->workspace_manifest_path))
        : std::nullopt;
    const auto lockfile_root = workspace_manifest_path.has_value()
        ? workspace_manifest_path->parent_path()
        : package_manifest_path.parent_path();
    const auto lockfile_path = lockfile_root / "eta.lock";

    std::error_code lockfile_ec;
    if (!fs::is_regular_file(lockfile_path, lockfile_ec) || lockfile_ec) {
        sidecar_manifest_key_ = package_manifest_key;
        return ensure_bundled_sidecars_loaded(module_dirs);
    }

    auto lockfile = package::read_lockfile(lockfile_path);
    if (!lockfile) {
        host_.emit_sidecar_error(
            "failed to read lockfile for native sidecar loading: " + lockfile.error().message);
        return false;
    }

    auto package_manifest = package::read_manifest(package_manifest_path);
    if (!package_manifest) {
        host_.emit_sidecar_error(
            "failed to read package manifest for native sidecar loading: "
            + package_manifest.error().message);
        return false;
    }

    const auto modules_root = util::canonicalize_path(lockfile_root / ".eta" / "modules");
    const auto active_package_id =
        lockfile_package_id(package_manifest->name, package_manifest->version);
    std::unordered_map<std::string, const package::LockfilePackage*> package_by_id;
    package_by_id.reserve(lockfile->packages.size());
    const package::LockfilePackage* active_lock_package = nullptr;
    for (const auto& package : lockfile->packages) {
        const auto package_id = lockfile_package_id(package.name, package.version);
        package_by_id.emplace(package_id, &package);
        if (package_id == active_package_id && active_lock_package == nullptr) {
            active_lock_package = &package;
        }
    }

    if (active_lock_package == nullptr) {
        sidecar_manifest_key_ = package_manifest_key;
        return ensure_bundled_sidecars_loaded(module_dirs);
    }

    std::unordered_set<std::string> closure_names;
    std::unordered_set<std::string> visited_package_ids;
    std::vector<const package::LockfilePackage*> pending;
    pending.push_back(active_lock_package);
    while (!pending.empty()) {
        const auto* package = pending.back();
        pending.pop_back();
        const auto package_id = lockfile_package_id(package->name, package->version);
        if (!visited_package_ids.insert(package_id).second) continue;
        closure_names.insert(package->name);
        for (const auto& dependency : package->dependencies) {
            const auto dep_id = lockfile_package_id(dependency.name, dependency.version);
            const auto dep_it = package_by_id.find(dep_id);
            if (dep_it != package_by_id.end()) {
                pending.push_back(dep_it->second);
            }
        }
    }

    NativeLoadContext load_context;
    load_context.context_kind = *discovery->context;
    load_context.active_manifest_path = package_manifest_path;
    load_context.workspace_manifest_path = workspace_manifest_path;
    load_context.lockfile_root = util::canonicalize_path(lockfile_root);
    load_context.modules_root = modules_root;
    for (const auto& package : lockfile->packages) {
        if (!closure_names.contains(package.name)) continue;
        if (load_context.package_root_by_name.contains(package.name)) continue;
        load_context.package_root_by_name[package.name] =
            package_root_from_lockfile_source(package, lockfile_root, modules_root);
    }

    std::vector<NativeSidecarSpec> sidecar_specs;
    sidecar_specs.reserve(lockfile->packages.size());
    for (const auto& package : lockfile->packages) {
        if (!closure_names.contains(package.name)) continue;
        if (!has_complete_native_lockfile_metadata(package)) continue;

        NativeSidecarSpec spec;
        spec.package_name = package.name;
        spec.artifact_relpath = fs::path(*package.native_artifact_relpath);
        spec.abi = *package.native_abi;
        spec.entrypoint = *package.native_entry;
        spec.expected_extension_id = *package.native_id;
        spec.expected_sha256 = *package.native_sha256;

        /// A package that declares its primitives loads on first call.
        const auto root_it = load_context.package_root_by_name.find(package.name);
        if (root_it != load_context.package_root_by_name.end()) {
            auto manifest = package::read_manifest(root_it->second / "eta.toml");
            if (manifest && manifest->native.has_value()
                && !manifest->native->primitives.empty()) {
                LazyPackage lazy;
                lazy.package_name = package.name;
                lazy.extension_id = *package.native_id;
                lazy.primitives = manifest->native->primitives;
                const auto artifact_abs =
                    util::canonicalize_path(root_it->second / spec.artifact_relpath);
                std::error_code ec;
                if (!is_path_within(root_it->second, artifact_abs)) {
                    lazy.unavailable = "its sidecar path leaves the package folder";
                } else if (!fs::is_regular_file(artifact_abs, ec) || ec) {
                    lazy.unavailable = "its sidecar library is missing: " + artifact_abs.string();
                } else {
                    lazy.sidecar = ResolvedNativeSidecar{spec, root_it->second, artifact_abs};
                }
                add_lazy_package(std::move(lazy));
                continue;
            }
        }
        sidecar_specs.push_back(std::move(spec));
    }

    if (sidecar_specs.empty()) {
        sidecar_manifest_key_ = package_manifest_key;
        return ensure_bundled_sidecars_loaded(module_dirs);
    }

    auto resolved_sidecars = resolve_native_sidecars(load_context, sidecar_specs);
    if (!resolved_sidecars) {
        host_.emit_sidecar_error(
            "failed to resolve native sidecar artifact paths: " + resolved_sidecars.error().message);
        return false;
    }

    for (const auto& sidecar : *resolved_sidecars) {
        auto loaded = loader_.load(sidecar);
        if (!loaded) {
            host_.emit_sidecar_error(
                "failed to load native sidecar for package '" + sidecar.spec.package_name
                + "': " + loaded.error().message);
            return false;
        }
    }

    if (!sync_sidecar_extensions_into_environment()) return false;
    sidecar_manifest_key_ = package_manifest_key;
    return true;
}

runtime::types::PrimitiveFunc NativeSidecarManager::make_sidecar_placeholder_primitive(
    std::string extension_id,
    std::string symbol_name) {
    return [extension_id = std::move(extension_id), symbol_name = std::move(symbol_name)](
               runtime::types::PrimitiveArgs)
               -> std::expected<runtime::nanbox::LispVal, runtime::error::RuntimeError> {
        runtime::error::VMError error;
        error.code = runtime::error::RuntimeErrorCode::NotImplemented;
        error.message = "native sidecar primitive '" + symbol_name
            + "' from extension '" + extension_id + "' is not callable in this runtime build";
        return std::unexpected(runtime::error::RuntimeError{std::move(error)});
    };
}

runtime::types::PrimitiveFunc NativeSidecarManager::make_registered_sidecar_primitive(
    std::string extension_id,
    std::string symbol_name,
    void* callable) {
    if (callable == nullptr) {
        return make_sidecar_placeholder_primitive(std::move(extension_id), std::move(symbol_name));
    }

    auto sidecar_callable = *static_cast<const runtime::types::PrimitiveFunc*>(callable);
    return [extension_id = std::move(extension_id),
            symbol_name = std::move(symbol_name),
            sidecar_callable = std::move(sidecar_callable)](runtime::types::PrimitiveArgs args) mutable
               -> std::expected<runtime::nanbox::LispVal, runtime::error::RuntimeError> {
        if (!sidecar_callable) {
            runtime::error::VMError error;
            error.code = runtime::error::RuntimeErrorCode::NotImplemented;
            error.message = "native sidecar primitive '" + symbol_name
                + "' from extension '" + extension_id + "' has no callable implementation";
            return std::unexpected(runtime::error::RuntimeError{std::move(error)});
        }
        return sidecar_callable(args);
    };
}

std::expected<std::vector<NativeSidecarManager::BoundPrimitive>, std::string>
NativeSidecarManager::bind_loaded_sidecars(void* runtime_context) const {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto bound = loader_.bind_loaded(runtime_context);
    if (!bound) return std::unexpected(bound.error().message);

    std::vector<BoundPrimitive> primitives;
    for (auto& extension : *bound) {
        for (auto& symbol : extension.symbols) {
            primitives.push_back(BoundPrimitive{
                symbol.name,
                symbol.arity,
                symbol.has_rest,
                make_registered_sidecar_primitive(extension.extension_id, symbol.name, symbol.callable),
            });
        }
    }
    return primitives;
}

std::expected<NativeSidecarManager::SharedSidecars, std::string>
NativeSidecarManager::bind_loaded_sidecars_shared(void* runtime_context) const {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto bound = loader_.bind_loaded_shared(runtime_context);
    if (!bound) return std::unexpected(bound.error().message);

    SharedSidecars out;
    for (auto& extension : *bound) {
        if (!extension.shared) continue;
        out.shared_extension_ids.insert(extension.extension_id);
        for (auto& symbol : extension.symbols) {
            out.primitives.push_back(BoundPrimitive{
                symbol.name,
                symbol.arity,
                symbol.has_rest,
                make_registered_sidecar_primitive(extension.extension_id, symbol.name, symbol.callable),
            });
        }
    }
    return out;
}

std::expected<std::vector<NativeSidecarManager::BoundPrimitive>, std::string>
NativeSidecarManager::bind_loaded_sidecars_excluding(
    void* runtime_context,
    const std::unordered_set<std::string>& skip_extension_ids) const {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto bound = loader_.bind_loaded_excluding(runtime_context, skip_extension_ids);
    if (!bound) return std::unexpected(bound.error().message);

    std::vector<BoundPrimitive> primitives;
    for (auto& extension : *bound) {
        for (auto& symbol : extension.symbols) {
            primitives.push_back(BoundPrimitive{
                symbol.name,
                symbol.arity,
                symbol.has_rest,
                make_registered_sidecar_primitive(extension.extension_id, symbol.name, symbol.callable),
            });
        }
    }
    return primitives;
}

bool NativeSidecarManager::ensure_module_path_sidecars_loaded(
    std::span<const fs::path> module_dirs) {
    if (module_path_sidecars_attempted_) return true;
    module_path_sidecars_attempted_ = true;

    std::unordered_set<std::string> root_seen;
    std::vector<fs::path> package_roots;

    const auto add_package_root = [&](const fs::path& raw_root) {
        if (raw_root.empty()) return;
        std::error_code ec;
        if (!fs::is_directory(raw_root, ec) || ec) return;
        const auto canonical_root = util::canonicalize_path(raw_root);
        const auto root_key = util::canonical_path_key(canonical_root);
        if (!root_seen.insert(root_key).second) return;

        const auto manifest_path = canonical_root / "eta.toml";
        ec.clear();
        if (!fs::is_regular_file(manifest_path, ec) || ec) return;
        package_roots.push_back(canonical_root);
    };

    std::function<void(const fs::path&, std::size_t)> scan_collection_root;
    scan_collection_root = [&](const fs::path& raw_dir, const std::size_t depth) {
        std::error_code ec;
        if (!fs::is_directory(raw_dir, ec) || ec) return;

        const auto canonical_dir = util::canonicalize_path(raw_dir);
        const auto manifest_path = canonical_dir / "eta.toml";
        ec.clear();
        if (fs::is_regular_file(manifest_path, ec) && !ec) {
            add_package_root(canonical_dir);
            return;
        }

        if (depth >= kModulePathCollectionDepthLimit) return;

        std::vector<fs::path> children;
        for (const auto& child : fs::directory_iterator(
                 canonical_dir,
                 fs::directory_options::skip_permission_denied,
                 ec)) {
            if (ec) break;
            std::error_code child_ec;
            if (child.is_directory(child_ec) && !child_ec) {
                children.push_back(child.path());
            }
        }
        if (ec) return;

        std::sort(children.begin(),
                  children.end(),
                  [](const fs::path& lhs, const fs::path& rhs) {
                      return util::canonical_path_key(lhs)
                          < util::canonical_path_key(rhs);
                  });

        for (const auto& child : children) {
            scan_collection_root(child, depth + 1u);
        }
    };

    for (const auto& module_dir : module_dirs) {
        if (module_dir.empty()) continue;
        std::error_code ec;
        if (!fs::is_directory(module_dir, ec) || ec) continue;
        const auto canonical_dir = util::canonicalize_path(module_dir);

        fs::path ancestor = canonical_dir;
        for (std::size_t i = 0; i < 3u; ++i) {
            add_package_root(ancestor);
            const auto parent = ancestor.parent_path();
            if (parent.empty() || parent == ancestor) break;
            ancestor = parent;
        }

        scan_collection_root(canonical_dir, 0u);
    }

    if (package_roots.empty()) return true;

    std::unordered_set<std::string> package_seen;
    std::unordered_map<std::string, fs::path> package_root_by_name;
    std::vector<NativeSidecarSpec> sidecar_specs;
    sidecar_specs.reserve(package_roots.size());

    for (const auto& package_root : package_roots) {
        auto manifest = package::read_manifest(package_root / "eta.toml");
        if (!manifest) continue;
        if (!manifest->native.has_value()) continue;
        if (manifest->native->kind != "sidecar") continue;
        if (registry_.find_extension(manifest->native->id) != nullptr) continue;
        if (!manifest->native->primitives.empty()) {
            /// Declares its primitives: loads on first call.
            add_lazy_package_from_manifest(*manifest, package_root);
            continue;
        }
        if (!package_seen.insert(manifest->name).second) continue;

        const auto* selected_target = select_native_target_for_host(*manifest->native);
        if (selected_target == nullptr) continue;

        std::error_code ec;
        const auto artifact_abs =
            util::canonicalize_path(package_root / selected_target->artifact);
        if (!is_path_within(package_root, artifact_abs)) continue;
        if (!fs::is_regular_file(artifact_abs, ec) || ec) continue;

        package_root_by_name.emplace(manifest->name, package_root);

        NativeSidecarSpec spec;
        spec.package_name = manifest->name;
        spec.artifact_relpath = selected_target->artifact;
        spec.abi = manifest->native->abi;
        spec.entrypoint = manifest->native->entry;
        spec.expected_extension_id = manifest->native->id;
        if (!selected_target->sha256.empty() && !is_all_zero_sha256(selected_target->sha256)) {
            spec.expected_sha256 = selected_target->sha256;
        }
        sidecar_specs.push_back(std::move(spec));
    }

    if (sidecar_specs.empty()) return true;

    NativeLoadContext context;
    context.context_kind = package::ManifestContextKind::StandalonePackage;
    std::error_code cwd_ec;
    context.active_manifest_path = util::canonicalize_path(fs::current_path(cwd_ec));
    if (cwd_ec) context.active_manifest_path = util::canonicalize_path(fs::path("."));
    context.lockfile_root = context.active_manifest_path.parent_path();
    context.modules_root = context.lockfile_root / ".eta" / "modules";
    context.package_root_by_name = std::move(package_root_by_name);

    auto resolved_sidecars = resolve_native_sidecars(context, sidecar_specs);
    if (!resolved_sidecars) {
        host_.emit_sidecar_error(
            "failed to resolve module-path native sidecar artifact paths: "
            + resolved_sidecars.error().message);
        return false;
    }

    for (const auto& sidecar : *resolved_sidecars) {
        auto loaded = loader_.load(sidecar);
        if (!loaded) {
            host_.emit_sidecar_error(
                "failed to load module-path native sidecar for package '"
                + sidecar.spec.package_name + "': " + loaded.error().message);
            return false;
        }
    }

    if (!sync_sidecar_extensions_into_environment()) return false;
    module_path_sidecars_loaded_ = true;
    return true;
}

bool NativeSidecarManager::ensure_bundled_sidecars_loaded(std::span<const fs::path> module_dirs) {
    if (bundled_sidecars_attempted_) return true;
    bundled_sidecars_attempted_ = true;
    const auto& layout = util::kDefaultRuntimeLayoutConfig;

    std::unordered_set<std::string> root_seen;
    std::vector<fs::path> candidate_roots;
    const auto add_candidate_root = [&](const fs::path& root) {
        if (root.empty()) return;
        std::error_code ec;
        if (!fs::is_directory(root, ec) || ec) return;
        const auto canonical = util::canonicalize_path(root);
        const auto key = util::canonical_path_key(canonical);
        if (!root_seen.insert(key).second) return;
        candidate_roots.push_back(canonical);
    };

    for (const auto& module_dir : module_dirs) {
        add_candidate_root(util::bundled_stdlib_native_root(module_dir, layout));
        add_candidate_root(util::bundled_stdlib_native_root(module_dir.parent_path(), layout));
    }

    if (candidate_roots.empty()) return true;

    std::unordered_set<std::string> package_seen;
    std::unordered_map<std::string, fs::path> package_root_by_name;
    std::vector<NativeSidecarSpec> sidecar_specs;

    const std::array<std::string_view, 5> builtin_sidecar_dirs{
        "log",
        "stats",
        "torch",
        "nng",
        "ui",
    };

    for (const auto& native_root : candidate_roots) {
        for (const auto dir_name : builtin_sidecar_dirs) {
            const auto package_root = native_root / std::string(dir_name);
            const auto manifest_path = package_root / "eta.toml";
            std::error_code ec;
            if (!fs::is_regular_file(manifest_path, ec) || ec) continue;

            auto manifest = package::read_manifest(manifest_path);
            if (!manifest) continue;
            if (!manifest->native.has_value()) continue;

            const auto* selected_target = select_native_target_for_host(*manifest->native);
            if (selected_target == nullptr) continue;

            const auto artifact_abs = util::canonicalize_path(package_root / selected_target->artifact);
            if (!is_path_within(package_root, artifact_abs)) continue;
            if (!fs::is_regular_file(artifact_abs, ec) || ec) continue;

            if (!package_seen.insert(manifest->name).second) continue;
            package_root_by_name.emplace(manifest->name, util::canonicalize_path(package_root));

            NativeSidecarSpec spec;
            spec.package_name = manifest->name;
            spec.artifact_relpath = selected_target->artifact;
            spec.abi = manifest->native->abi;
            spec.entrypoint = manifest->native->entry;
            spec.expected_extension_id = manifest->native->id;
            if (!selected_target->sha256.empty() && !is_all_zero_sha256(selected_target->sha256)) {
                spec.expected_sha256 = selected_target->sha256;
            }
            sidecar_specs.push_back(std::move(spec));
        }
    }

    if (sidecar_specs.empty()) return true;

    NativeLoadContext context;
    context.context_kind = package::ManifestContextKind::StandalonePackage;
    std::error_code cwd_ec;
    context.active_manifest_path = util::canonicalize_path(fs::current_path(cwd_ec));
    if (cwd_ec) context.active_manifest_path = util::canonicalize_path(fs::path("."));
    context.lockfile_root = context.active_manifest_path.parent_path();
    context.modules_root = context.lockfile_root / ".eta" / "modules";
    context.package_root_by_name = std::move(package_root_by_name);

    auto resolved_sidecars = resolve_native_sidecars(context, sidecar_specs);
    if (!resolved_sidecars) {
        host_.emit_sidecar_error(
            "failed to resolve bundled native sidecar artifact paths: "
            + resolved_sidecars.error().message);
        return false;
    }

    for (const auto& sidecar : *resolved_sidecars) {
        auto loaded = loader_.load(sidecar);
        if (!loaded) {
            host_.emit_sidecar_error(
                "failed to load bundled native sidecar for package '" + sidecar.spec.package_name
                + "': " + loaded.error().message);
            return false;
        }
    }

    return sync_sidecar_extensions_into_environment();
}

bool NativeSidecarManager::sync_sidecar_extensions_into_environment() {
    const auto& loaded_extensions = registry_.extensions();
    if (sidecar_registered_extension_count_ >= loaded_extensions.size()) {
        return true;
    }

    if (!host_.can_register_extension_primitives()) {
        host_.emit_sidecar_error(
            "native sidecar registration was requested after the session started executing modules; "
            "sidecars must be discovered from startup module paths");
        return false;
    }

    for (std::size_t i = sidecar_registered_extension_count_; i < loaded_extensions.size(); ++i) {
        const auto& extension = loaded_extensions[i];
        std::vector<ExtensionSymbolDescriptor> symbols = extension.symbols;
        std::sort(symbols.begin(),
                  symbols.end(),
                  [](const ExtensionSymbolDescriptor& lhs, const ExtensionSymbolDescriptor& rhs) {
                      return lhs.name < rhs.name;
                  });

        for (const auto& symbol : symbols) {
            auto primitive = make_registered_sidecar_primitive(
                extension.id, symbol.name, symbol.callable);
            if (host_.has_builtin_primitive(symbol.name)) {
                host_.overwrite_builtin_primitive(symbol.name, std::move(primitive));
            } else {
                host_.register_extension_primitive(
                    symbol.name,
                    symbol.arity,
                    symbol.has_rest,
                    std::move(primitive));
            }
        }
    }

    sidecar_registered_extension_count_ = loaded_extensions.size();
    host_.invalidate_primitive_installer();
    return true;
}

// ---------------------------------------------------------------------------
// Lazy sidecars: packages that declare their primitives in eta.toml.
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] runtime::error::RuntimeError native_unavailable_error(const std::string& package_name,
                                                                    const std::string& message) {
    runtime::error::VMError error;
    error.code = runtime::error::RuntimeErrorCode::UserError;
    error.message = message;
    error.tag_override = "runtime.native-unavailable";
    error.fields.push_back(runtime::error::VMErrorField{"package", package_name});
    return runtime::error::RuntimeError{std::move(error)};
}

/// "declared but not registered", "registered but not declared" and arity
/// differences between eta.toml and what the library registered; empty when
/// they agree.
[[nodiscard]] std::string primitive_mismatch(
    const std::vector<package::ManifestNativePrimitive>& declared,
    const std::vector<ExtensionSymbolDescriptor>& registered) {
    std::vector<std::string> missing;
    std::vector<std::string> extra;
    std::vector<std::string> shape;
    for (const auto& want : declared) {
        const auto it = std::find_if(registered.begin(), registered.end(),
                                     [&](const ExtensionSymbolDescriptor& s) { return s.name == want.name; });
        if (it == registered.end()) {
            missing.push_back(want.name);
        } else if (it->arity != want.arity || it->has_rest != want.has_rest) {
            package::ManifestNativePrimitive got{it->name, it->arity, it->has_rest};
            shape.push_back(want.name + " (declared " + package::render_native_primitive(want)
                            + ", registered " + package::render_native_primitive(got) + ")");
        }
    }
    for (const auto& got : registered) {
        const auto it = std::find_if(declared.begin(), declared.end(),
                                     [&](const package::ManifestNativePrimitive& p) { return p.name == got.name; });
        if (it == declared.end()) extra.push_back(got.name);
    }
    const auto join = [](const std::vector<std::string>& names) {
        std::string out;
        for (const auto& name : names) {
            if (!out.empty()) out += ", ";
            out += name;
        }
        return out;
    };
    std::string out;
    if (!missing.empty()) out += "declared but not registered: " + join(missing);
    if (!extra.empty()) out += std::string(out.empty() ? "" : "; ") + "registered but not declared: " + join(extra);
    if (!shape.empty()) out += std::string(out.empty() ? "" : "; ") + "arity differs: " + join(shape);
    return out;
}

} // namespace

void NativeSidecarManager::add_lazy_package(LazyPackage package) {
    if (registry_.find_extension(package.extension_id) != nullptr) return; /// already loaded eagerly
    for (const auto& existing : lazy_packages_) {
        /// The first copy found wins: the lockfile, then the module path, then the install.
        if (existing.package_name == package.package_name) return;
        if (existing.extension_id == package.extension_id) return;
    }
    lazy_packages_.push_back(std::move(package));
}

void NativeSidecarManager::add_lazy_package_from_manifest(const package::Manifest& manifest,
                                                          const fs::path& package_root) {
    if (!manifest.native.has_value() || manifest.native->primitives.empty()) return;
    const auto& native = *manifest.native;

    LazyPackage lazy;
    lazy.package_name = manifest.name;
    lazy.extension_id = native.id;
    lazy.primitives = native.primitives;

    const auto* target = select_native_target_for_host(native);
    if (target == nullptr) {
        std::string builds;
        for (const auto& t : native.targets) {
            if (!builds.empty()) builds += ", ";
            builds += t.triple;
        }
        lazy.unavailable = "no build for " + host_target_triple()
            + (builds.empty() ? std::string{} : " (builds: " + builds + ")");
    } else {
        const auto root = util::canonicalize_path(package_root);
        const auto artifact_abs = util::canonicalize_path(root / target->artifact);
        std::error_code ec;
        if (!is_path_within(root, artifact_abs)) {
            lazy.unavailable = "its sidecar path leaves the package folder";
        } else if (!fs::is_regular_file(artifact_abs, ec) || ec) {
            lazy.unavailable = "its sidecar library is missing: " + artifact_abs.string();
        } else {
            NativeSidecarSpec spec;
            spec.package_name = manifest.name;
            spec.artifact_relpath = target->artifact;
            spec.abi = native.abi;
            spec.entrypoint = native.entry;
            spec.expected_extension_id = native.id;
            if (!target->sha256.empty() && !is_all_zero_sha256(target->sha256)) {
                spec.expected_sha256 = target->sha256;
            }
            lazy.sidecar = ResolvedNativeSidecar{std::move(spec), root, artifact_abs};
        }
    }
    add_lazy_package(std::move(lazy));
}

void NativeSidecarManager::collect_installed_lazy_packages(std::span<const fs::path> module_dirs) {
    const auto& layout = util::kDefaultRuntimeLayoutConfig;

    /// An Eta install (or source tree) is a folder with packages/stdlib/native;
    /// its module path names its stdlib folder, or the folder itself.
    std::unordered_set<std::string> seen_roots;
    std::vector<fs::path> packages_roots;
    const auto consider = [&](const fs::path& runtime_root) {
        if (runtime_root.empty()) return;
        std::error_code ec;
        if (!fs::is_directory(util::bundled_stdlib_native_root(runtime_root, layout), ec) || ec) return;
        const auto packages_root = util::canonicalize_path(runtime_root / fs::path(layout.packages_dir));
        if (seen_roots.insert(util::canonical_path_key(packages_root)).second) {
            packages_roots.push_back(packages_root);
        }
    };
    for (const auto& module_dir : module_dirs) {
        if (module_dir.empty()) continue;
        consider(module_dir);
        consider(module_dir.parent_path());
    }

    std::function<void(const fs::path&, std::size_t)> scan;
    scan = [&](const fs::path& dir, const std::size_t depth) {
        std::error_code ec;
        const auto manifest_path = dir / "eta.toml";
        if (fs::is_regular_file(manifest_path, ec) && !ec) {
            auto manifest = package::read_manifest(manifest_path);
            if (manifest) add_lazy_package_from_manifest(*manifest, dir);
            return;
        }
        if (depth >= kModulePathCollectionDepthLimit + 1u) return;
        std::vector<fs::path> children;
        ec.clear();
        for (const auto& child : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            std::error_code child_ec;
            if (child.is_directory(child_ec) && !child_ec) children.push_back(child.path());
        }
        std::sort(children.begin(), children.end(), [](const fs::path& lhs, const fs::path& rhs) {
            return util::canonical_path_key(lhs) < util::canonical_path_key(rhs);
        });
        for (const auto& child : children) scan(child, depth + 1u);
    };
    for (const auto& root : packages_roots) scan(root, 0u);
}

bool NativeSidecarManager::register_lazy_primitives() {
    if (lazy_packages_.empty()) return true;

    /// The builtin reserved for a primitive of a package installed with Eta.
    const auto reserved_builtin = [](const std::string& name) -> const runtime::BuiltinCatalogEntry* {
        for (const auto& entry : runtime::builtin_catalog()) {
            if (entry.name == name) return &entry;
        }
        return nullptr;
    };

    std::unordered_map<std::string, std::string> owner;
    bool needs_extension_slots = false;
    for (auto& package : lazy_packages_) {
        for (const auto& primitive : package.primitives) {
            if (auto it = owner.find(primitive.name); it != owner.end()) {
                host_.emit_sidecar_error(
                    "native primitive '" + primitive.name + "' is declared by both '" + it->second
                    + "' and '" + package.package_name + "'");
                return false;
            }
            if (host_.has_builtin_primitive(primitive.name)) {
                /// Allowed only for the builtins this Eta reserved for that package.
                const auto reserved_for = runtime::builtin_lazy_sidecar_package(primitive.name);
                if (!reserved_for.has_value() || *reserved_for != package.package_name) {
                    host_.emit_sidecar_error(
                        "native primitive '" + primitive.name + "' declared by '" + package.package_name
                        + "' is already a builtin");
                    return false;
                }
                const auto* entry = reserved_builtin(primitive.name);
                if (entry != nullptr
                    && (entry->arity != primitive.arity || entry->has_rest != primitive.has_rest)
                    && package.unavailable.empty()) {
                    package::ManifestNativePrimitive built{entry->name, entry->arity, entry->has_rest};
                    package.unavailable = "this Eta was built for " + package::render_native_primitive(built)
                        + " but the installed eta.toml declares " + package::render_native_primitive(primitive);
                }
                owner.emplace(primitive.name, package.package_name);
                continue;
            }
            needs_extension_slots = true;
            if (auto eager = registry_.symbol_owner(primitive.name); eager.has_value()) {
                host_.emit_sidecar_error(
                    "native primitive '" + primitive.name + "' declared by '" + package.package_name
                    + "' is already registered by sidecar '" + std::string(*eager) + "'");
                return false;
            }
            owner.emplace(primitive.name, package.package_name);
        }
    }

    if (needs_extension_slots && !host_.can_register_extension_primitives()) {
        host_.emit_sidecar_error(
            "lazy native sidecars must be reserved before the session starts executing modules");
        return false;
    }

    /// Packages installed with Eta fill the builtin slots reserved for them;
    /// others (a project's dependencies, the module path) get extension slots.
    for (auto& primitive : make_lazy_primitives_locked(runtime_context_)) {
        if (host_.has_builtin_primitive(primitive.name)) {
            host_.overwrite_builtin_primitive(primitive.name, std::move(primitive.func));
        } else {
            host_.register_extension_primitive(
                std::move(primitive.name), primitive.arity, primitive.has_rest, std::move(primitive.func));
        }
    }
    host_.invalidate_primitive_installer();
    return true;
}

std::vector<NativeSidecarManager::BoundPrimitive>
NativeSidecarManager::make_lazy_primitives(void* runtime_context) {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    return make_lazy_primitives_locked(runtime_context);
}

std::optional<runtime::types::PrimitiveFunc> NativeSidecarManager::make_lazy_primitive(
    const std::string_view name,
    LazyStubCache& cache) {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    for (std::size_t i = 0; i < lazy_packages_.size(); ++i) {
        const auto& primitives = lazy_packages_[i].primitives;
        for (std::size_t slot = 0; slot < primitives.size(); ++slot) {
            if (primitives[slot].name != name) continue;
            auto& cell = cache.cells[i];
            if (!cell) {
                cell = std::make_shared<LazyCell>();
                cell->runtime_context = cache.runtime_context;
                cell->package_index = i;
            }
            return make_lazy_stub(cell, slot);
        }
    }
    return std::nullopt;
}

std::vector<NativeSidecarManager::BoundPrimitive>
NativeSidecarManager::make_lazy_primitives_locked(void* runtime_context) {
    std::vector<BoundPrimitive> out;
    for (std::size_t i = 0; i < lazy_packages_.size(); ++i) {
        auto cell = std::make_shared<LazyCell>();
        cell->runtime_context = runtime_context;
        cell->package_index = i;
        const auto& primitives = lazy_packages_[i].primitives;
        for (std::size_t slot = 0; slot < primitives.size(); ++slot) {
            out.push_back(BoundPrimitive{
                primitives[slot].name,
                primitives[slot].arity,
                primitives[slot].has_rest,
                make_lazy_stub(cell, slot),
            });
        }
    }
    return out;
}

runtime::types::PrimitiveFunc NativeSidecarManager::make_lazy_stub(std::shared_ptr<LazyCell> cell,
                                                                   const std::size_t slot) {
    /// The manager outlives every runtime it binds (it belongs to the Driver).
    return [this, cell = std::move(cell), slot](runtime::types::PrimitiveArgs args)
               -> std::expected<runtime::nanbox::LispVal, runtime::error::RuntimeError> {
        if (!cell->ready) {
            if (!cell->error.has_value()) {
                auto funcs = bind_lazy_package(cell->package_index, cell->runtime_context);
                if (funcs) {
                    cell->funcs = std::move(*funcs);
                    cell->ready = true;
                } else {
                    cell->error = std::move(funcs.error());
                }
            }
            if (!cell->ready) {
                std::string package_name;
                std::string primitive_name;
                {
                    const std::lock_guard<std::recursive_mutex> lock(mutex_);
                    const auto& package = lazy_packages_[cell->package_index];
                    package_name = package.package_name;
                    primitive_name = package.primitives[slot].name;
                }
                return std::unexpected(native_unavailable_error(
                    package_name,
                    "native package '" + package_name + "' could not be loaded for " + primitive_name
                        + ": " + *cell->error));
            }
        }
        return cell->funcs[slot](args);
    };
}

std::expected<std::vector<runtime::types::PrimitiveFunc>, std::string>
NativeSidecarManager::bind_lazy_package(const std::size_t package_index, void* runtime_context) {
    const std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto& package = lazy_packages_[package_index];
    if (!package.unavailable.empty()) return std::unexpected(package.unavailable);
    if (package.load_error.has_value()) return std::unexpected(*package.load_error);

    std::vector<ExtensionSymbolDescriptor> symbols;
    if (!package.loaded) {
        auto loaded = loader_.load_lazy(*package.sidecar, runtime_context);
        if (!loaded) {
            package.load_error = loaded.error().message;
            return std::unexpected(*package.load_error);
        }
        package.loaded = true;
        /// Lazy primitives already hold their slots: keep the eager sync off them.
        sidecar_registered_extension_count_ = registry_.extensions().size();
        if (auto mismatch = primitive_mismatch(package.primitives, *loaded); !mismatch.empty()) {
            package.load_error = "the library does not match [native].primitives in its eta.toml: " + mismatch;
            return std::unexpected(*package.load_error);
        }
        symbols = std::move(*loaded);
    } else {
        auto bound = loader_.bind_extension(package.extension_id, runtime_context);
        if (!bound) return std::unexpected(bound.error().message);
        symbols = std::move(*bound);
    }

    std::vector<runtime::types::PrimitiveFunc> funcs;
    funcs.reserve(package.primitives.size());
    for (const auto& primitive : package.primitives) {
        const auto it = std::find_if(symbols.begin(), symbols.end(),
                                     [&](const ExtensionSymbolDescriptor& s) { return s.name == primitive.name; });
        funcs.push_back(make_registered_sidecar_primitive(
            package.extension_id, primitive.name, it == symbols.end() ? nullptr : it->callable));
    }
    return funcs;
}

} // namespace eta::native
