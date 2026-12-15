#pragma once

#include <expected>
#include <string>
#include <string_view>

#include "eta/package/manifest.h"

namespace eta::package {

/**
 * @brief How a git dependency names its commit.
 */
enum class GitRefKind {
    Rev,     ///< a full commit id
    Tag,     ///< resolved to a commit by `git ls-remote`
    Branch,  ///< resolved to a commit by `git ls-remote`
};

/**
 * @brief A git dependency as `eta.lock` records it.
 *
 * Written `git+<url>[?<params>]#<commit>`, with params, in this order,
 * `tag=<name>` or `branch=<name>`, then `subdir=<path>`, joined by `&`:
 *
 *     git+https://github.com/org/repo#<40-hex>
 *     git+https://github.com/org/repo?tag=duckdb-v0.2.0&subdir=db/duckdb#<40-hex>
 *
 * A `rev` dependency at the repository root keeps the original
 * `git+<url>#<commit>` form, so older lockfiles still match.
 */
struct GitSource {
    std::string url;
    GitRefKind ref_kind{GitRefKind::Rev};
    std::string ref;     ///< the tag or branch name; empty for Rev
    std::string commit;  ///< 40 hex characters
    std::string subdir;  ///< '/'-separated; empty for the repository root
};

[[nodiscard]] std::string format_git_source(const GitSource& source);

[[nodiscard]] std::expected<GitSource, std::string> parse_git_source(std::string_view text);

/**
 * @brief The source a git dependency asks for, with `commit` set.
 *
 * For a `rev` dependency `commit` is the rev; for a tag or branch the
 * caller passes the commit it resolved.
 */
[[nodiscard]] GitSource git_source_for(const ManifestDependency& dependency, std::string commit);

/**
 * @brief True when a locked source satisfies a git dependency: same URL,
 * subdirectory and ref (for a `rev`, the same commit).
 */
[[nodiscard]] bool git_source_matches(const ManifestDependency& dependency, const GitSource& locked);

/**
 * @brief Key of the shared clone for one repository at one commit. Every
 * package taken from that repository and commit uses the same clone.
 */
[[nodiscard]] std::string git_clone_key(std::string_view url, std::string_view commit);

/**
 * @brief True for a tag or branch name Eta accepts: letters, digits and
 * `. _ / + -`, not starting with `-`, `.` or `/`, not ending with `/` or `.`,
 * with no `..` or `//`.
 */
[[nodiscard]] bool is_valid_git_ref_name(std::string_view name);

/**
 * @brief True for a package subdirectory Eta accepts: a relative path of
 * `/`-separated segments of letters, digits and `. _ -`, none of them
 * empty, `.` or `..`.
 */
[[nodiscard]] bool is_valid_package_subdir(std::string_view subdir);

/**
 * @brief True when every character is 0: the placeholder `sha256` of a
 * native target that has no prebuilt sidecar yet.
 */
[[nodiscard]] bool is_placeholder_sha256(std::string_view sha256);

} // namespace eta::package
