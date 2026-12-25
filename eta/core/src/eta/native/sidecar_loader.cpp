#include "eta/native/sidecar_loader.h"
#include "eta/runtime/primitive_runtime.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "eta/native/libtorch_runtime.h"
#include "eta/native/sdk.h"
#include "eta/native/runtime_binding.h"
#include "eta/package/lockfile.h"
#include "eta/package/resolver.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/types/primitive.h"
#include "eta/util/path.h"
#include "eta/util/sha256.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace eta::native {

namespace {

[[nodiscard]] std::string lower_ascii(std::string value) {
    std::transform(value.begin(),
                   value.end(),
                   value.begin(),
                   [](const char c) {
                       return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                   });
    return value;
}

[[nodiscard]] std::expected<void, SidecarLoaderError> unexpected_with(
    const SidecarLoaderError::Code code,
    std::string message) {
    return std::unexpected(SidecarLoaderError{code, std::move(message)});
}

#if defined(_WIN32)
[[nodiscard]] std::string win32_error_message(const DWORD error_code) {
    LPSTR buffer = nullptr;
    const DWORD size = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error_code,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer),
        0,
        nullptr);
    std::string message;
    if (size > 0 && buffer != nullptr) {
        message.assign(buffer, buffer + size);
        while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) {
            message.pop_back();
        }
    } else {
        message = "Win32 error "
            + std::to_string(static_cast<unsigned long long>(error_code));
    }
    if (buffer != nullptr) LocalFree(buffer);
    return message;
}

struct Win32LibraryLoadResult {
    HMODULE handle{nullptr};
    DWORD error_code{ERROR_SUCCESS};
};

[[nodiscard]] Win32LibraryLoadResult load_library_with_dependencies(
    const fs::path& artifact_path) {
#if defined(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR) && defined(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
    constexpr DWORD kLoadFlags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    if (HMODULE handle = LoadLibraryExW(artifact_path.c_str(), nullptr, kLoadFlags);
        handle != nullptr) {
        return {handle, ERROR_SUCCESS};
    }

    const DWORD first_error = GetLastError();
    if (first_error != ERROR_INVALID_PARAMETER && first_error != ERROR_CALL_NOT_IMPLEMENTED) {
        return {nullptr, first_error};
    }
#endif

    if (HMODULE handle =
            LoadLibraryExW(artifact_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        handle != nullptr) {
        return {handle, ERROR_SUCCESS};
    }
    return {nullptr, GetLastError()};
}
#endif

using util::sha256::Sha256Context;
using util::sha256::sha256_finalize;
using util::sha256::sha256_update;
using util::sha256::to_lower_hex;

[[nodiscard]] std::expected<std::string, SidecarLoaderError> compute_sha256_file_impl(
    const fs::path& file_path) {
    std::ifstream in(file_path, std::ios::binary);
    if (!in.is_open()) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::ChecksumMismatch,
            "failed to open sidecar for checksum verification: " + file_path.string(),
        });
    }

    Sha256Context context;
    std::array<char, 4096u> chunk{};
    while (in.good()) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto bytes_read = in.gcount();
        if (bytes_read <= 0) break;
        sha256_update(context,
                      reinterpret_cast<const std::uint8_t*>(chunk.data()),
                      static_cast<std::size_t>(bytes_read));
    }
    if (in.bad()) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::ChecksumMismatch,
            "failed while reading sidecar for checksum verification: " + file_path.string(),
        });
    }

    return to_lower_hex(sha256_finalize(context));
}

struct PendingRegistration {
    std::vector<ExtensionSymbolDescriptor> symbols;
    std::string reported_error;
};

int register_primitive_bridge(void* user_data,
                              const char* name,
                              std::uint32_t arity,
                              std::uint8_t has_rest,
                              void* callable) {
    auto* pending = static_cast<PendingRegistration*>(user_data);
    if (pending == nullptr || name == nullptr || name[0] == '\0') {
        return ETA_NATIVE_STATUS_ERROR;
    }

    ExtensionSymbolDescriptor descriptor;
    descriptor.name = name;
    descriptor.arity = arity;
    descriptor.has_rest = has_rest != 0;
    if (callable != nullptr) {
        /// Copied now (copies_callables_on_register): the sidecar may free its own on return.
        auto owned = std::make_shared<const runtime::types::PrimitiveFunc>(
            *static_cast<const runtime::types::PrimitiveFunc*>(callable));
        descriptor.callable = const_cast<runtime::types::PrimitiveFunc*>(owned.get());
        descriptor.owned_callable = std::move(owned);
    }
    pending->symbols.push_back(std::move(descriptor));
    return ETA_NATIVE_STATUS_OK;
}

void report_error_bridge(void* user_data, const char* message) {
    auto* pending = static_cast<PendingRegistration*>(user_data);
    if (pending == nullptr || message == nullptr) return;
    pending->reported_error = message;
}

[[nodiscard]] eta::native::SidecarRuntimeBindingV1* runtime_binding_from_context(
    void* runtime_context) {
    if (runtime_context == nullptr) return nullptr;
    auto* binding = static_cast<eta::native::SidecarRuntimeBindingV1*>(runtime_context);
    if (binding->heap == nullptr) return nullptr;
    return binding;
}

int alloc_native_object_bridge(void* runtime_context,
                               const EtaNativeObjectVTable* vtable,
                               void* payload,
                               std::uint64_t* out_val) {
    auto* binding = runtime_binding_from_context(runtime_context);
    if (binding == nullptr || vtable == nullptr || out_val == nullptr) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    auto allocated = binding->heap->allocate<
        eta::runtime::memory::heap::NativeObjectHeader,
        eta::runtime::memory::heap::ObjectKind::NativeObject>(
        eta::runtime::memory::heap::NativeObjectHeader{vtable, payload});
    if (!allocated.has_value()) return ETA_NATIVE_STATUS_ERROR;

    *out_val = eta::runtime::nanbox::ops::box(
        eta::runtime::nanbox::Tag::HeapObject,
        static_cast<eta::runtime::nanbox::LispVal>(*allocated));
    return ETA_NATIVE_STATUS_OK;
}

void* get_native_object_bridge(void* runtime_context,
                               const std::uint64_t raw_val,
                               const EtaNativeObjectVTable* vtable) {
    auto* binding = runtime_binding_from_context(runtime_context);
    if (binding == nullptr || vtable == nullptr) return nullptr;

    const eta::runtime::nanbox::LispVal value = raw_val;
    if (!eta::runtime::nanbox::ops::is_boxed(value)
        || eta::runtime::nanbox::ops::tag(value) != eta::runtime::nanbox::Tag::HeapObject) {
        return nullptr;
    }

    auto* native_header = binding->heap->try_get_as<
        eta::runtime::memory::heap::ObjectKind::NativeObject,
        eta::runtime::memory::heap::NativeObjectHeader>(eta::runtime::nanbox::ops::payload(value));
    if (native_header == nullptr || native_header->vtable != vtable) return nullptr;
    return native_header->user_data;
}

[[nodiscard]] std::expected<void, SidecarLoaderError> validate_registration_conflicts(
    const ExtensionRegistry& registry,
    std::string_view extension_id,
    std::span<const ExtensionSymbolDescriptor> symbols) {
    if (registry.find_extension(extension_id) != nullptr) {
        return unexpected_with(
            SidecarLoaderError::Code::RegistryConflict,
            "duplicate extension id '" + std::string(extension_id) + "'");
    }

    std::unordered_set<std::string> seen_symbols;
    seen_symbols.reserve(symbols.size());
    for (const auto& symbol : symbols) {
        if (!seen_symbols.insert(symbol.name).second) {
            return unexpected_with(
                SidecarLoaderError::Code::RegistryConflict,
                "duplicate symbol '" + symbol.name + "' in extension '"
                    + std::string(extension_id) + "'");
        }
        if (auto owner = registry.symbol_owner(symbol.name); owner.has_value()) {
            return unexpected_with(
                SidecarLoaderError::Code::RegistryConflict,
                "duplicate symbol '" + symbol.name + "' already owned by '"
                    + std::string(*owner) + "'");
        }
    }
    return {};
}

} // namespace

std::expected<std::string, SidecarLoaderError> compute_sidecar_sha256(
    const fs::path& file_path) {
    return compute_sha256_file_impl(file_path);
}

bool is_path_within(const fs::path& root, const fs::path& candidate) {
    const auto root_key = util::canonical_path_key(root);
    const auto candidate_key = util::canonical_path_key(candidate);
    if (candidate_key == root_key) return true;
    if (candidate_key.size() <= root_key.size()) return false;
    if (candidate_key.compare(0u, root_key.size(), root_key) != 0) return false;
    if (!root_key.empty() && (root_key.back() == '/' || root_key.back() == '\\')) return true;
    const char boundary = candidate_key[root_key.size()];
    return boundary == '/' || boundary == '\\';
}

NativeLoadContextResult build_native_load_context(const fs::path& start_dir) {
    auto discovery = package::discover_manifest_context(start_dir);
    if (!discovery) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::ManifestDiscoveryFailed,
            discovery.error().message,
        });
    }
    if (!discovery->context.has_value() || !discovery->active_manifest_path.has_value()) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::MissingPackageContext,
            "no package/workspace manifest context available for sidecar loading",
        });
    }

    NativeLoadContext context;
    context.context_kind = *discovery->context;
    context.active_manifest_path = util::canonicalize_path(*discovery->active_manifest_path);
    context.workspace_manifest_path = discovery->workspace_manifest_path;
    if (context.workspace_manifest_path.has_value()) {
        *context.workspace_manifest_path = util::canonicalize_path(*context.workspace_manifest_path);
        context.lockfile_root = context.workspace_manifest_path->parent_path();
    } else {
        context.lockfile_root = context.active_manifest_path.parent_path();
    }
    context.lockfile_root = util::canonicalize_path(context.lockfile_root);
    context.modules_root = context.lockfile_root / ".eta" / "modules";

    std::optional<package::Lockfile> lockfile;
    const auto lockfile_path = context.lockfile_root / "eta.lock";
    std::error_code lock_ec;
    if (fs::is_regular_file(lockfile_path, lock_ec) && !lock_ec) {
        auto lock = package::read_lockfile(lockfile_path);
        if (!lock) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::LockfileReadFailed,
                lock.error().message,
            });
        }
        lockfile = std::move(*lock);
    }

    package::ResolveOptions options;
    options.modules_root = context.modules_root;
    if (lockfile.has_value()) options.lockfile = &*lockfile;

    auto add_packages = [&](const package::ResolvedGraph& graph) {
        for (const auto& pkg : graph.packages) {
            context.package_root_by_name[pkg.name] = util::canonicalize_path(pkg.package_root);
        }
    };

    switch (context.context_kind) {
        case package::ManifestContextKind::StandalonePackage: {
            auto graph = package::resolve_dependencies(context.active_manifest_path, options);
            if (!graph) {
                return std::unexpected(SidecarLoaderError{
                    SidecarLoaderError::Code::DependencyResolutionFailed,
                    graph.error().message,
                });
            }
            add_packages(*graph);
            break;
        }
        case package::ManifestContextKind::WorkspaceRoot:
        case package::ManifestContextKind::WorkspaceMember:
        case package::ManifestContextKind::WorkspaceNonMember: {
            if (!context.workspace_manifest_path.has_value()) {
                return std::unexpected(SidecarLoaderError{
                    SidecarLoaderError::Code::WorkspaceResolutionFailed,
                    "workspace context missing workspace manifest path",
                });
            }

            auto workspace = package::resolve_workspace_members(*context.workspace_manifest_path);
            if (!workspace) {
                return std::unexpected(SidecarLoaderError{
                    SidecarLoaderError::Code::WorkspaceResolutionFailed,
                    workspace.error().message,
                });
            }
            auto graph = package::resolve_workspace_dependencies(*workspace, options);
            if (!graph) {
                return std::unexpected(SidecarLoaderError{
                    SidecarLoaderError::Code::DependencyResolutionFailed,
                    graph.error().message,
                });
            }
            add_packages(*graph);
            break;
        }
    }

    return context;
}

NativeSidecarResolutionResult resolve_native_sidecars(
    const NativeLoadContext& context,
    const std::span<const NativeSidecarSpec> sidecars) {
    std::vector<ResolvedNativeSidecar> resolved;
    resolved.reserve(sidecars.size());

    for (const auto& sidecar : sidecars) {
        const auto package_root_it = context.package_root_by_name.find(sidecar.package_name);
        if (package_root_it == context.package_root_by_name.end()) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::UnknownPackageRoot,
                "package root not found for sidecar package '" + sidecar.package_name + "'",
            });
        }

        if (sidecar.artifact_relpath.empty() || sidecar.artifact_relpath.is_absolute()) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::ArtifactPathNotRelative,
                "sidecar artifact path must be relative for package '" + sidecar.package_name + "'",
            });
        }

        const auto package_root = util::canonicalize_path(package_root_it->second);
        const auto artifact_path = util::canonicalize_path(package_root / sidecar.artifact_relpath);
        if (!is_path_within(package_root, artifact_path)) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::ArtifactPathEscapesPackageRoot,
                "sidecar artifact path escapes package root for package '" + sidecar.package_name
                    + "': " + sidecar.artifact_relpath.generic_string(),
            });
        }

        ResolvedNativeSidecar entry;
        entry.spec = sidecar;
        if (entry.spec.abi.empty()) entry.spec.abi = ETA_NATIVE_ABI_ID_V1;
        if (entry.spec.entrypoint.empty()) entry.spec.entrypoint = "eta_register_extension_v1";
        entry.package_root = package_root;
        entry.artifact_path = artifact_path;
        resolved.push_back(std::move(entry));
    }

    return resolved;
}

struct SidecarLoader::LoadedLibrary {
#if defined(_WIN32)
    HMODULE handle{nullptr};
#else
    void* handle{nullptr};
#endif
    fs::path path;
    EtaRegisterExtensionFnV1 entry{nullptr};
    std::string extension_id;
    std::string abi;
    /// Loaded on first call; each runtime binds it on its own first call.
    bool lazy{false};

    LoadedLibrary() = default;
    LoadedLibrary(const LoadedLibrary&) = delete;
    LoadedLibrary& operator=(const LoadedLibrary&) = delete;
    LoadedLibrary(LoadedLibrary&&) = delete;
    LoadedLibrary& operator=(LoadedLibrary&&) = delete;

    ~LoadedLibrary() {
        /**
         * Keep sidecar libraries loaded for process lifetime.
         *
         * Core runtime structures (heap objects, primitive callables, and
         * captured closures) may retain code paths originating from sidecar
         * modules beyond one Driver instance. Explicit unload during Driver
         * teardown can invalidate those code pointers and crash finalization.
         *
         * OS loader cleanup at process exit is sufficient here.
         */
        handle = nullptr;
    }
};

SidecarLoader::SidecarLoader(ExtensionRegistry& registry)
    : registry_(registry) {}

SidecarLoader::~SidecarLoader() = default;

std::expected<void, SidecarLoaderError> SidecarLoader::load(
    const ResolvedNativeSidecar& sidecar) {
    return load_impl(sidecar, runtime_context_, false, nullptr);
}

std::expected<std::vector<ExtensionSymbolDescriptor>, SidecarLoaderError> SidecarLoader::load_lazy(
    const ResolvedNativeSidecar& sidecar,
    void* runtime_context) {
    std::vector<ExtensionSymbolDescriptor> symbols;
    auto loaded = load_impl(sidecar, runtime_context, true, &symbols);
    if (!loaded) return std::unexpected(loaded.error());
    return symbols;
}

std::expected<void, SidecarLoaderError> SidecarLoader::load_impl(
    const ResolvedNativeSidecar& sidecar,
    void* runtime_context,
    const bool lazy,
    std::vector<ExtensionSymbolDescriptor>* out_symbols) {
    auto library = std::make_unique<LoadedLibrary>();
    library->path = sidecar.artifact_path;

    if (sidecar.spec.expected_sha256.has_value()) {
        auto digest = compute_sidecar_sha256(sidecar.artifact_path);
        if (!digest) return std::unexpected(digest.error());

        const auto expected = lower_ascii(*sidecar.spec.expected_sha256);
        if (*digest != expected) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::ChecksumMismatch,
                "sidecar checksum mismatch for '" + sidecar.artifact_path.string() + "'",
            });
        }
    }

    /// Before the library loads: which libtorch it will bind to (libtorch_runtime.h).
    libtorch::prepare_for_sidecar(sidecar.spec.entrypoint == "eta_register_torch_extension_v1");

#if defined(_WIN32)
    const auto load_result = load_library_with_dependencies(sidecar.artifact_path);
    library->handle = load_result.handle;
    if (library->handle == nullptr) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::LibraryOpenFailed,
            "failed to load sidecar '" + sidecar.artifact_path.string() + "': "
                + win32_error_message(load_result.error_code),
        });
    }
#else
    library->handle = dlopen(sidecar.artifact_path.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (library->handle == nullptr) {
        const char* dl_error = dlerror();
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::LibraryOpenFailed,
            "failed to load sidecar '" + sidecar.artifact_path.string() + "': "
                + (dl_error != nullptr ? std::string(dl_error) : std::string("dlopen failed")),
        });
    }
#endif

    const auto entrypoint = sidecar.spec.entrypoint.empty()
        ? std::string("eta_register_extension_v1")
        : sidecar.spec.entrypoint;

    void* symbol = nullptr;
#if defined(_WIN32)
    symbol = reinterpret_cast<void*>(GetProcAddress(library->handle, entrypoint.c_str()));
    if (symbol == nullptr) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::SymbolLookupFailed,
            "failed to resolve sidecar entrypoint '" + entrypoint + "' in '"
                + sidecar.artifact_path.string() + "': "
                + win32_error_message(GetLastError()),
        });
    }
#else
    dlerror();
    symbol = dlsym(library->handle, entrypoint.c_str());
    const char* dlsym_error = dlerror();
    if (symbol == nullptr || dlsym_error != nullptr) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::SymbolLookupFailed,
            "failed to resolve sidecar entrypoint '" + entrypoint + "' in '"
                + sidecar.artifact_path.string() + "': "
                + (dlsym_error != nullptr ? std::string(dlsym_error)
                                          : std::string("dlsym failed")),
        });
    }
#endif

    auto entry = reinterpret_cast<EtaRegisterExtensionFnV1>(symbol);
    PendingRegistration pending;
    EtaNativeApiV1 api{};
    api.struct_size = sizeof(EtaNativeApiV1);
    api.abi_id = ETA_NATIVE_ABI_ID_V1;
    api.user_data = &pending;
    api.runtime_context = runtime_context;
    api.register_primitive = &register_primitive_bridge;
    api.report_error = &report_error_bridge;
    api.alloc_native_object = &alloc_native_object_bridge;
    api.get_native_object = &get_native_object_bridge;
    api.copies_callables_on_register = 1u;

    EtaExtensionInfoV1 info{};
    info.struct_size = sizeof(EtaExtensionInfoV1);

    const int status = entry(&api, &info);
    if (status != ETA_NATIVE_STATUS_OK) {
        std::string message = "sidecar registration failed for '"
            + sidecar.artifact_path.string() + "'";
        if (!pending.reported_error.empty()) {
            message += ": ";
            message += pending.reported_error;
        }
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::ExtensionRegistrationFailed,
            std::move(message),
        });
    }

    if (info.abi_id == nullptr || info.extension_id == nullptr
        || info.extension_id[0] == '\0') {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::InvalidExtensionMetadata,
            "sidecar '" + sidecar.artifact_path.string()
                + "' returned incomplete extension metadata",
        });
    }

    const std::string reported_abi = info.abi_id;
    if (reported_abi != sidecar.spec.abi) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::AbiMismatch,
            "sidecar '" + sidecar.artifact_path.string() + "' reported ABI '"
                + reported_abi + "' but expected '" + sidecar.spec.abi + "'",
        });
    }

    const std::string extension_id = info.extension_id;
    if (sidecar.spec.expected_extension_id.has_value()
        && *sidecar.spec.expected_extension_id != extension_id) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::InvalidExtensionMetadata,
            "sidecar '" + sidecar.artifact_path.string()
                + "' reported extension id '" + extension_id + "' but expected '"
                + *sidecar.spec.expected_extension_id + "'",
        });
    }

    auto conflict_check = validate_registration_conflicts(
        registry_, extension_id, std::span<const ExtensionSymbolDescriptor>(pending.symbols));
    if (!conflict_check) return std::unexpected(conflict_check.error());

    auto register_extension = registry_.register_extension(
        extension_id,
        info.extension_version != nullptr ? std::string(info.extension_version) : std::string{},
        reported_abi);
    if (!register_extension) {
        return std::unexpected(SidecarLoaderError{
            SidecarLoaderError::Code::RegistryConflict,
            register_extension.error().message,
        });
    }
    if (out_symbols != nullptr) *out_symbols = pending.symbols;
    for (auto& symbol_descriptor : pending.symbols) {
        auto register_symbol = registry_.register_symbol(extension_id, std::move(symbol_descriptor));
        if (!register_symbol) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::RegistryConflict,
                register_symbol.error().message,
            });
        }
    }

    library->entry = entry;
    library->extension_id = extension_id;
    library->abi = reported_abi;
    library->lazy = lazy;
    loaded_libraries_.push_back(std::move(library));
    return {};
}

std::expected<std::vector<BoundSidecarExtension>, SidecarLoaderError>
SidecarLoader::bind_loaded(void* runtime_context) const {
    std::vector<BoundSidecarExtension> bound;
    bound.reserve(loaded_libraries_.size());
    for (const auto& library : loaded_libraries_) {
        if (library->entry == nullptr || library->lazy) continue;
        auto one = bind_library(*library, runtime_context);
        if (!one) return std::unexpected(one.error());
        bound.push_back(std::move(*one));
    }
    return bound;
}

std::expected<std::vector<BoundSidecarExtension>, SidecarLoaderError>
SidecarLoader::bind_loaded_shared(void* runtime_context) const {
    std::vector<BoundSidecarExtension> bound;
    bound.reserve(loaded_libraries_.size());
    for (const auto& library : loaded_libraries_) {
        if (library->entry == nullptr || library->lazy) continue;
        auto one = bind_library(*library, runtime_context, /*shared=*/true);
        if (!one) return std::unexpected(one.error());
        bound.push_back(std::move(*one));
    }
    return bound;
}

std::expected<std::vector<BoundSidecarExtension>, SidecarLoaderError>
SidecarLoader::bind_loaded_excluding(
    void* runtime_context,
    const std::unordered_set<std::string>& skip_extension_ids) const {
    std::vector<BoundSidecarExtension> bound;
    bound.reserve(loaded_libraries_.size());
    for (const auto& library : loaded_libraries_) {
        if (library->entry == nullptr || library->lazy) continue;
        if (skip_extension_ids.contains(library->extension_id)) continue;
        auto one = bind_library(*library, runtime_context);
        if (!one) return std::unexpected(one.error());
        bound.push_back(std::move(*one));
    }
    return bound;
}

std::expected<std::vector<ExtensionSymbolDescriptor>, SidecarLoaderError>
SidecarLoader::bind_extension(std::string_view extension_id, void* runtime_context) const {
    for (const auto& library : loaded_libraries_) {
        if (library->entry == nullptr || library->extension_id != extension_id) continue;
        auto one = bind_library(*library, runtime_context);
        if (!one) return std::unexpected(one.error());
        return std::move(one->symbols);
    }
    return std::unexpected(SidecarLoaderError{
        SidecarLoaderError::Code::InvalidExtensionMetadata,
        "sidecar '" + std::string(extension_id) + "' is not loaded",
    });
}

bool SidecarLoader::has_extension(std::string_view extension_id) const noexcept {
    for (const auto& library : loaded_libraries_) {
        if (library->extension_id == extension_id) return true;
    }
    return false;
}

std::expected<BoundSidecarExtension, SidecarLoaderError> SidecarLoader::bind_library(
    const LoadedLibrary& library_ref,
    void* runtime_context,
    const bool shared) const {
    const auto* library = &library_ref;
    {
        PendingRegistration pending;
        EtaNativeApiV1 api{};
        api.struct_size = sizeof(EtaNativeApiV1);
        api.abi_id = ETA_NATIVE_ABI_ID_V1;
        api.user_data = &pending;
        api.runtime_context = runtime_context;
        api.register_primitive = &register_primitive_bridge;
        api.report_error = &report_error_bridge;
        api.alloc_native_object = &alloc_native_object_bridge;
        api.get_native_object = &get_native_object_bridge;
    api.copies_callables_on_register = 1u;
        api.shared_runtime = shared ? 1u : 0u;
        api.current_runtime_vm = &runtime::PrimitiveRuntime::current_vm_untyped;

        EtaExtensionInfoV1 info{};
        info.struct_size = sizeof(EtaExtensionInfoV1);

        const int status = library->entry(&api, &info);
        if (status != ETA_NATIVE_STATUS_OK) {
            std::string message = "sidecar '" + library->extension_id
                + "' failed to bind to a new runtime";
            if (!pending.reported_error.empty()) {
                message += ": ";
                message += pending.reported_error;
            }
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::ExtensionRegistrationFailed,
                std::move(message),
            });
        }
        if (info.extension_id == nullptr || library->extension_id != info.extension_id) {
            return std::unexpected(SidecarLoaderError{
                SidecarLoaderError::Code::InvalidExtensionMetadata,
                "sidecar '" + library->path.string()
                    + "' reported a different extension id when bound to a new runtime",
            });
        }

        const bool shared_capable = ETA_EXTENSION_INFO_V1_HAS_FIELD(&info, capabilities)
            && (info.capabilities & ETA_EXTENSION_CAP_SHARED_RUNTIME) != 0;
        return BoundSidecarExtension{
            library->extension_id, std::move(pending.symbols), shared && shared_capable};
    }
}

std::size_t SidecarLoader::loaded_library_count() const noexcept {
    return loaded_libraries_.size();
}

void SidecarLoader::set_runtime_context(void* runtime_context) noexcept {
    runtime_context_ = runtime_context;
}

} // namespace eta::native
