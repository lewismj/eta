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
#include <string>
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

} // namespace eta::util
