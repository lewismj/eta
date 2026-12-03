#pragma once

/**
 * @file semver.h
 * @brief Versions and version ranges for `[compatibility].eta`.
 *
 * A package states which Eta releases it works with, e.g.
 * `eta = ">=0.3, <0.4"`; the CLI refuses to run, test or build it with an
 * Eta outside that range.
 *
 * Versions are `MAJOR.MINOR.PATCH` with an optional `v` prefix and an
 * optional pre-release (`0.3.0-rc1`, which sorts before `0.3.0`). Missing
 * minor or patch numbers count as 0. The version a development build
 * reports comes from `git describe` (`v0.2.1-14-gabc1234-dirty`): that is
 * a build after the 0.2.1 release, not a pre-release of it, and compares
 * as `0.2.1`.
 *
 * A range is one or more comparators separated by commas, all of which
 * must hold: `>=V`, `>V`, `<=V`, `<V`, `=V`, `^V` (same major, or for
 * 0.x the same minor), `~V` (same minor), `*`, or a bare `V` (exact).
 */

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eta::package::semver {

struct Version {
    std::uint64_t major{0};
    std::uint64_t minor{0};
    std::uint64_t patch{0};
    /// Pre-release identifier (`rc1`); empty for a release.
    std::string pre{};

    [[nodiscard]] std::strong_ordering operator<=>(const Version& other) const {
        if (auto c = major <=> other.major; c != 0) return c;
        if (auto c = minor <=> other.minor; c != 0) return c;
        if (auto c = patch <=> other.patch; c != 0) return c;
        // A release sorts after its pre-releases.
        if (pre.empty() != other.pre.empty()) {
            return pre.empty() ? std::strong_ordering::greater : std::strong_ordering::less;
        }
        if (auto c = pre.compare(other.pre); c != 0) {
            return c < 0 ? std::strong_ordering::less : std::strong_ordering::greater;
        }
        return std::strong_ordering::equal;
    }
    [[nodiscard]] bool operator==(const Version& other) const = default;

    [[nodiscard]] std::string to_string() const {
        std::string out = std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
        if (!pre.empty()) out += "-" + pre;
        return out;
    }
};

namespace detail {

inline std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

inline bool is_digit(char c) { return c >= '0' && c <= '9'; }

inline bool is_hex(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (!(is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

inline bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (!is_digit(c)) return false;
    }
    return true;
}

/// True for the part `git describe` appends after a tag: `N-gHASH`, `-dirty`, or both.
inline bool is_git_describe_suffix(std::string_view suffix) {
    if (suffix == "dirty") return true;
    const auto dash = suffix.find('-');
    if (dash == std::string_view::npos || !all_digits(suffix.substr(0, dash))) return false;
    auto rest = suffix.substr(dash + 1);
    if (rest.size() < 2 || rest.front() != 'g') return false;
    rest.remove_prefix(1);
    const auto dirty = rest.find('-');
    if (dirty != std::string_view::npos) {
        if (rest.substr(dirty + 1) != "dirty") return false;
        rest = rest.substr(0, dirty);
    }
    return is_hex(rest);
}

}  // namespace detail

/**
 * @brief Parse `1`, `1.2`, `1.2.3`, `v1.2.3`, `1.2.3-rc1`, `1.2.3+build` or
 *        a `git describe` string. Missing parts are 0.
 */
[[nodiscard]] inline std::optional<Version> parse_version(std::string_view text) {
    text = detail::trim(text);
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);
    if (const auto plus = text.find('+'); plus != std::string_view::npos) text = text.substr(0, plus);

    std::string_view numbers = text;
    std::string_view suffix{};
    if (const auto dash = text.find('-'); dash != std::string_view::npos) {
        numbers = text.substr(0, dash);
        suffix = text.substr(dash + 1);
        if (suffix.empty()) return std::nullopt;
    }

    Version v;
    std::uint64_t* parts[3] = {&v.major, &v.minor, &v.patch};
    std::size_t index = 0;
    std::size_t start = 0;
    while (start <= numbers.size()) {
        if (index >= 3) return std::nullopt;
        const auto dot = numbers.find('.', start);
        const auto piece = numbers.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
        if (!detail::all_digits(piece) || piece.size() > 18) return std::nullopt;
        std::uint64_t value = 0;
        for (const char c : piece) value = value * 10 + static_cast<std::uint64_t>(c - '0');
        *parts[index++] = value;
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    if (index == 0) return std::nullopt;

    if (!suffix.empty() && !detail::is_git_describe_suffix(suffix)) {
        for (const char c : suffix) {
            const bool ok = detail::is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                || c == '.' || c == '-';
            if (!ok) return std::nullopt;
        }
        v.pre = std::string(suffix);
    }
    return v;
}

struct Comparator {
    enum class Op { Ge, Gt, Le, Lt, Eq, Any };
    Op op{Op::Any};
    Version version{};
};

/// A range: every comparator must hold.
struct Range {
    std::vector<Comparator> comparators{};

    [[nodiscard]] bool contains(const Version& v) const {
        for (const auto& c : comparators) {
            switch (c.op) {
                case Comparator::Op::Ge: if (!(v >= c.version)) return false; break;
                case Comparator::Op::Gt: if (!(v > c.version)) return false; break;
                case Comparator::Op::Le: if (!(v <= c.version)) return false; break;
                case Comparator::Op::Lt: if (!(v < c.version)) return false; break;
                case Comparator::Op::Eq: if (!(v == c.version)) return false; break;
                case Comparator::Op::Any: break;
            }
        }
        return true;
    }
};

/// Parse a range such as `">=0.3, <0.4"`, `"^0.3"` or `"*"`; nullopt if malformed.
[[nodiscard]] inline std::optional<Range> parse_range(std::string_view text) {
    Range range;
    std::size_t start = 0;
    for (;;) {
        const auto comma = text.find(',', start);
        auto item = detail::trim(text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
        if (item.empty()) return std::nullopt;

        if (item == "*") {
            range.comparators.push_back({Comparator::Op::Any, {}});
        } else {
            std::string_view op;
            for (const std::string_view candidate : {">=", "<=", ">", "<", "=", "^", "~"}) {
                if (item.substr(0, candidate.size()) == candidate) {
                    op = candidate;
                    break;
                }
            }
            auto version = parse_version(item.substr(op.size()));
            if (!version) return std::nullopt;
            if (op == ">=") range.comparators.push_back({Comparator::Op::Ge, *version});
            else if (op == ">") range.comparators.push_back({Comparator::Op::Gt, *version});
            else if (op == "<=") range.comparators.push_back({Comparator::Op::Le, *version});
            else if (op == "<") range.comparators.push_back({Comparator::Op::Lt, *version});
            else if (op == "=" || op.empty()) range.comparators.push_back({Comparator::Op::Eq, *version});
            else {
                // ^V: compatible with V (next major, or next minor for 0.x);
                // ~V: the same minor.
                Version upper;
                if (op == "^" && version->major > 0) {
                    upper.major = version->major + 1;
                } else {
                    upper.major = version->major;
                    upper.minor = version->minor + 1;
                }
                // Pre-releases of the bound do not count as inside the range.
                upper.pre = "";
                Version lower = *version;
                range.comparators.push_back({Comparator::Op::Ge, lower});
                range.comparators.push_back({Comparator::Op::Lt, upper});
            }
        }

        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return range;
}

/**
 * @brief Check that Eta `eta_version` satisfies a package's `[compatibility].eta`.
 * @return An error message naming both, or nullopt when compatible.
 */
[[nodiscard]] inline std::optional<std::string> check_compatibility(
    std::string_view package_name,
    std::string_view range_text,
    std::string_view eta_version) {
    const auto range = parse_range(range_text);
    if (!range) {
        return "package '" + std::string(package_name) + "' has an invalid [compatibility].eta range: \""
            + std::string(range_text) + "\"";
    }
    const auto version = parse_version(eta_version);
    if (!version) {
        // An unparseable running version (a custom build): nothing to compare.
        return std::nullopt;
    }
    if (range->contains(*version)) return std::nullopt;
    return "package '" + std::string(package_name) + "' requires Eta " + std::string(range_text)
        + ", but this is Eta " + std::string(eta_version)
        + " (set ETA_IGNORE_COMPATIBILITY=1 to run it anyway)";
}

}  // namespace eta::package::semver
