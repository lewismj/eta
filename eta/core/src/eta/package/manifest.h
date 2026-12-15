#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eta::package {

namespace fs = std::filesystem;

/**
 * @brief Supported manifest dependency source kinds.
 */
enum class ManifestDependencyKind {
    Path,
    Git,
    Tarball,
};

/**
 * @brief Dependency declared in `[dependencies]` or `[dev-dependencies]`.
 */
struct ManifestDependency {
    std::string name;
    ManifestDependencyKind kind{ManifestDependencyKind::Path};
    fs::path path;
    std::string git;
    /// A git dependency names exactly one of rev (a full commit id), tag or
    /// branch. A tag or branch is resolved to a commit, which eta.lock pins.
    std::string rev;
    std::string tag;
    std::string branch;
    /// Where the package sits inside the git repository ('/'-separated);
    /// empty for the repository root.
    std::string subdir;
    std::string tarball;
    std::string sha256;
};

/**
 * @brief One `[[native.targets]]` row declared by `[native]`.
 */
struct ManifestNativeTarget {
    std::string triple;
    fs::path artifact;
    std::string sha256;
    /// Where to download the prebuilt sidecar when the artifact file is
    /// missing (https://, or file:// for a local mirror); empty for none.
    std::string url;
};

/**
 * @brief One primitive a sidecar declares in `[native].primitives`.
 *
 * Written `"name/arity"`, or `"name/arity+"` when the primitive also takes
 * rest arguments. A package that declares its primitives is loaded lazily:
 * the runtime reserves these names at startup and loads the library on the
 * first call to one of them.
 */
struct ManifestNativePrimitive {
    std::string name;
    std::uint32_t arity{0};
    bool has_rest{false};
    /// Named in `[native].blocking`: a long native call that an actor runs on
    /// a dirty scheduler thread (see VM dirty dispatch).
    bool blocking{false};
};

/**
 * @brief Native sidecar metadata declared by `[native]`.
 */
struct ManifestNative {
    std::string kind;
    std::string abi;
    std::string id;
    std::string entry;
    std::vector<ManifestNativeTarget> targets;
    /// Declared primitives; empty when the package does not declare them.
    std::vector<ManifestNativePrimitive> primitives;
    /// `[native].blocking`: names of declared primitives that may hold a
    /// thread for a long time. Validation sets `blocking` on each of them.
    std::vector<std::string> blocking;
};

/**
 * @brief Parse one `[native].primitives` entry (`"name/arity"` or `"name/arity+"`).
 */
[[nodiscard]] std::optional<ManifestNativePrimitive> parse_native_primitive(std::string_view text);

/**
 * @brief Render one primitive as its `[native].primitives` entry.
 */
[[nodiscard]] std::string render_native_primitive(const ManifestNativePrimitive& primitive);

/**
 * @brief Parsed package manifest (`eta.toml`) fields.
 */
struct Manifest {
    fs::path manifest_path;
    std::string name;
    std::string version;
    std::string license;
    std::string compatibility_eta;
    std::vector<ManifestDependency> dependencies;
    std::vector<ManifestDependency> dev_dependencies;
    std::optional<ManifestNative> native;
};

/**
 * @brief Workspace section declared by `[workspace]`.
 */
struct WorkspaceManifest {
    std::vector<std::string> members;
    std::vector<std::string> exclude;
    std::vector<std::string> default_members;
};

/**
 * @brief Parsed `eta.toml` document with optional package/workspace sections.
 */
struct ManifestDocument {
    fs::path manifest_path;
    std::optional<Manifest> package;
    std::optional<WorkspaceManifest> workspace;
};

/**
 * @brief Manifest parser/validator error.
 */
struct ManifestError {
    enum class Code {
        IoError,
        ParseError,
        MissingRequiredField,
        InvalidValue,
        UnsupportedValue,
    };

    Code code{Code::ParseError};
    std::string message;
    std::size_t line{0};
};

using ManifestResult = std::expected<Manifest, ManifestError>;
using ManifestDocumentResult = std::expected<ManifestDocument, ManifestError>;

/**
 * @brief Parse an `eta.toml` payload into a document view.
 *
 * The parser accepts:
 * - package data (`[package]`, `[compatibility]`, `[dependencies]`,
 *   `[dev-dependencies]`)
 * - workspace data (`[workspace]`: `members`, `exclude`, `default-members`)
 */
ManifestDocumentResult parse_manifest_document(std::string_view text,
                                               const fs::path& source_path = {});

/**
 * @brief Read and parse `eta.toml` from disk into a document view.
 */
ManifestDocumentResult read_manifest_document(const fs::path& manifest_path);

/**
 * @brief Parse an `eta.toml` payload.
 *
 * This package-only helper accepts the packaging subset:
 * - `[package]`: `name`, `version`, `license`
 * - `[compatibility]`: `eta`
 * - `[dependencies]` / `[dev-dependencies]`:
 *   - `name = { path = "../dep" }`
 *   - `name = { git = "...", rev = "<40-hex>" }`, or `tag = "..."` or
 *     `branch = "..."` in place of `rev`, and an optional `subdir = "a/b"`
 *   - `name = { tarball = "...", sha256 = "<64-hex>" }`
 * - optional native sidecar metadata:
 *   - `[native]`: `kind`, `abi`, `id`, `entry`
 *   - `[[native.targets]]`: `triple`, relative `artifact`, `sha256`, and an
 *     optional `url` to download the artifact from
 *
 * Returns an error when no package section is present.
 */
ManifestResult parse_manifest(std::string_view text,
                              const fs::path& source_path = {});

/**
 * @brief True when `url` is safe to hand to `git clone` as a remote.
 *
 * Accepts only `https://host/...`, `ssh://host/...` and scp-style
 * `git@host:path`. Rejects a leading `-` (option injection), a host starting
 * with `-` (ssh option injection), whitespace and control characters, `?`
 * and `#` (eta.lock uses them), and every other transport (`ext::`, local
 * paths, ...). `file:///path` is accepted only when the environment sets
 * ETA_ALLOW_FILE_GIT=1 (tests, and local mirrors on machines with no
 * network).
 */
[[nodiscard]] bool is_safe_git_url(std::string_view url);

/**
 * @brief Read and parse `eta.toml` from disk.
 */
ManifestResult read_manifest(const fs::path& manifest_path);

/**
 * @brief Serialize a manifest in deterministic key/dependency order.
 */
std::string write_manifest(const Manifest& manifest);

/**
 * @brief Serialize a manifest and write it to disk.
 */
std::expected<void, ManifestError> write_manifest_file(const Manifest& manifest,
                                                       const fs::path& manifest_path);

} // namespace eta::package
