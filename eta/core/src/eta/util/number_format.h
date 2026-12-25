#pragma once

/**
 * @file number_format.h
 * @brief Text for floating-point numbers that reads back exactly.
 *
 * Every place that turns a double into text uses these, so printed numbers
 * never lose precision: the digits are the shortest that parse back to the
 * same double (std::to_chars), as R7RS requires of number->string.
 */

#include <charconv>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace eta::util {

/**
 * Shortest round-trip digits, with no Scheme decoration: "0.1", "13",
 * "1e+20", "inf", "-inf", "nan". For data interchange (CSV, JSON).
 */
inline std::string format_double(const double d) {
    if (std::isnan(d)) return "nan";
    if (std::isinf(d)) return d > 0 ? "inf" : "-inf";
    char buf[64];
    const auto [ptr, ec] = std::to_chars(buf, buf + sizeof buf, d);
    if (ec != std::errc{}) return "nan"; // unreachable: 64 bytes fit any double
    return std::string(buf, ptr);
}

/**
 * A flonum as Scheme text: shortest round-trip digits, a decimal point on
 * integral values so they stay distinct from exact integers ("13.0",
 * "-0.0"), and the R7RS spellings "+inf.0", "-inf.0" and "+nan.0".
 * (string->number (format-flonum x)) is x again, bit for bit (NaN aside).
 */
inline std::string format_flonum(const double d) {
    if (std::isnan(d)) return "+nan.0";
    if (std::isinf(d)) return d > 0 ? "+inf.0" : "-inf.0";
    std::string s = format_double(d);
    if (s.find_first_of(".eE") == std::string::npos) s += ".0";
    return s;
}

/**
 * The double a whole string spells, or nullopt. The same on every platform:
 * std::stod throws on a subnormal such as 1e-310 under glibc (strtod sets
 * ERANGE on underflow) but not under MSVC; std::from_chars gives the nearest
 * double, subnormals included, and fails only on overflow and bad text.
 * Takes the leading + that Scheme numbers may have and from_chars does not,
 * and the R7RS spellings of the special values, +inf.0, -inf.0 and +nan.0 in
 * any case (what format_flonum prints): from_chars reads them without ".0".
 */
inline std::optional<double> parse_double(std::string_view s) {
    if (s.size() > 1 && s.front() == '+' && s[1] != '-') s.remove_prefix(1);
    const auto body = s.substr(!s.empty() && s.front() == '-' ? 1 : 0);
    if (body.size() == 5 && body.ends_with(".0")) {
        const auto is = [&](std::string_view word) {
            for (std::size_t i = 0; i < 3; ++i)
                if ((body[i] | 0x20) != word[i]) return false;
            return true;
        };
        if (is("inf") || is("nan")) s.remove_suffix(2);
    }
    double value = 0.0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size()) return std::nullopt;
    return value;
}

} // namespace eta::util
