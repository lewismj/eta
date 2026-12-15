#include "eta/package/git_source.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace eta::package {

namespace {

[[nodiscard]] bool is_hex(std::string_view value, std::size_t length) {
    if (value.size() != length) return false;
    return std::all_of(value.begin(), value.end(), [](char c) {
        return std::isxdigit(static_cast<unsigned char>(c)) != 0;
    });
}

[[nodiscard]] std::string lower(std::string_view value) {
    std::string out(value);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

[[nodiscard]] std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const auto end = text.find(separator, start);
        if (end == std::string_view::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, end - start));
        start = end + 1u;
    }
}

} // namespace

std::string format_git_source(const GitSource& source) {
    std::string params;
    const auto add = [&](std::string_view key, std::string_view value) {
        params += params.empty() ? "?" : "&";
        params += key;
        params += "=";
        params += value;
    };
    if (source.ref_kind == GitRefKind::Tag) add("tag", source.ref);
    if (source.ref_kind == GitRefKind::Branch) add("branch", source.ref);
    if (!source.subdir.empty()) add("subdir", source.subdir);
    return "git+" + source.url + params + "#" + lower(source.commit);
}

std::expected<GitSource, std::string> parse_git_source(std::string_view text) {
    const auto invalid = [&](std::string_view why) {
        return std::unexpected("invalid git source '" + std::string(text) + "': " + std::string(why));
    };
    if (!text.starts_with("git+")) return invalid("it does not start with git+");

    const auto hash = text.rfind('#');
    if (hash == std::string_view::npos || hash < 4u) return invalid("it has no #<commit>");
    GitSource source;
    source.commit = lower(text.substr(hash + 1u));
    if (!is_hex(source.commit, 40u)) return invalid("the commit is not 40 hex characters");

    const auto location = text.substr(4u, hash - 4u);
    const auto query = location.find('?');
    source.url = std::string(location.substr(0u, query));
    if (source.url.empty()) return invalid("the url is empty");
    if (query == std::string_view::npos) return source;

    bool saw_ref = false;
    bool saw_subdir = false;
    for (const auto param : split(location.substr(query + 1u), '&')) {
        const auto eq = param.find('=');
        if (eq == std::string_view::npos) return invalid("a parameter has no =");
        const auto key = param.substr(0u, eq);
        const auto value = param.substr(eq + 1u);
        if (key == "tag" || key == "branch") {
            if (saw_ref) return invalid("it names more than one tag or branch");
            if (!is_valid_git_ref_name(value)) return invalid("the tag or branch name is not valid");
            source.ref_kind = key == "tag" ? GitRefKind::Tag : GitRefKind::Branch;
            source.ref = std::string(value);
            saw_ref = true;
        } else if (key == "subdir") {
            if (saw_subdir) return invalid("it names subdir twice");
            if (!is_valid_package_subdir(value)) return invalid("the subdir is not valid");
            source.subdir = std::string(value);
            saw_subdir = true;
        } else {
            return invalid("unknown parameter '" + std::string(key) + "'");
        }
    }
    return source;
}

GitSource git_source_for(const ManifestDependency& dependency, std::string commit) {
    GitSource source;
    source.url = dependency.git;
    source.subdir = dependency.subdir;
    if (!dependency.tag.empty()) {
        source.ref_kind = GitRefKind::Tag;
        source.ref = dependency.tag;
    } else if (!dependency.branch.empty()) {
        source.ref_kind = GitRefKind::Branch;
        source.ref = dependency.branch;
    }
    source.commit = lower(dependency.rev.empty() ? commit : dependency.rev);
    return source;
}

bool git_source_matches(const ManifestDependency& dependency, const GitSource& locked) {
    if (dependency.kind != ManifestDependencyKind::Git) return false;
    if (locked.url != dependency.git || locked.subdir != dependency.subdir) return false;
    if (!dependency.tag.empty()) {
        return locked.ref_kind == GitRefKind::Tag && locked.ref == dependency.tag;
    }
    if (!dependency.branch.empty()) {
        return locked.ref_kind == GitRefKind::Branch && locked.ref == dependency.branch;
    }
    return locked.ref_kind == GitRefKind::Rev && locked.commit == lower(dependency.rev);
}

std::string git_clone_key(std::string_view url, std::string_view commit) {
    return "git+" + std::string(url) + "#" + lower(commit);
}

bool is_valid_git_ref_name(std::string_view name) {
    if (name.empty() || name.size() > 255u) return false;
    if (name.front() == '-' || name.front() == '.' || name.front() == '/') return false;
    if (name.back() == '/' || name.back() == '.') return false;
    if (name.find("..") != std::string_view::npos || name.find("//") != std::string_view::npos) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0
            || c == '.' || c == '_' || c == '/' || c == '+' || c == '-';
    });
}

bool is_valid_package_subdir(std::string_view subdir) {
    if (subdir.empty() || subdir.size() > 255u) return false;
    for (const auto segment : split(subdir, '/')) {
        if (segment.empty() || segment == "." || segment == "..") return false;
        const bool ok = std::all_of(segment.begin(), segment.end(), [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) != 0
                || c == '.' || c == '_' || c == '-';
        });
        if (!ok) return false;
    }
    return true;
}

bool is_placeholder_sha256(std::string_view sha256) {
    return !sha256.empty()
        && std::all_of(sha256.begin(), sha256.end(), [](char c) { return c == '0'; });
}

} // namespace eta::package
