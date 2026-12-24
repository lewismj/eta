#pragma once

/**
 * @file random_engines.h
 * @brief The generators behind std.random, working on a generator's bytes.
 *
 * A generator is a bytevector: a header (a magic number and the kind), then the
 * kind's state. Everything here reads and writes those bytes, so a generator is
 * plain data: it can be copied, saved as 32-bit words (state_of / from_state),
 * and filled from by the torch sidecar, which links its own copy of eta_core.
 *
 * Uniform and integer draws are integer arithmetic, so a seed gives the same
 * numbers on every platform. Normal draws go through log and exp, so they agree
 * across platforms to the last bit of those functions.
 *
 * Kinds:
 *  - Philox4x32-10 (Salmon et al., 2011): counter-based. The state is a key
 *    (from the seed), a stream number and a position, so skipping is O(1).
 *  - xoshiro256** (Blackman and Vigna, 2018), seeded through splitmix64 as
 *    Boost.Random does; jump() moves 2^128 draws ahead.
 *  - minstd: Park and Miller's minimal standard, the 0.4.7 generator, kept so
 *    old seeds replay: its uniform, normal (Box-Muller) and integer draws are
 *    the 0.4.7 ones.
 *  - Sobol: the Joe-Kuo direction numbers (new-joe-kuo-6.21201, from Boost),
 *    optionally scrambled by a random digital shift or by Owen scrambling.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eta::runtime::random {

using Bytes = std::vector<std::uint8_t>;

enum class Kind : std::uint8_t { Philox = 1, Xoshiro = 2, Minstd = 3, Sobol = 4 };
enum class NormalMethod : std::uint8_t { Inverse, Ziggurat };
enum class Scramble : std::uint8_t { None = 0, Shift = 1, Owen = 2 };

/// The kind of generator `bytes` holds, or nullopt if it is not one.
std::optional<Kind> kind_of(std::span<const std::uint8_t> bytes);
std::string_view kind_name(Kind kind);
std::optional<Kind> kind_from_name(std::string_view name);

/// Stream `stream` of `seed`. Different streams of one seed do not overlap
/// (xoshiro jumps 2^128 draws per stream, so a large stream number is slow).
Bytes make_philox(std::int64_t seed, std::uint64_t stream);
Bytes make_xoshiro(std::int64_t seed, std::uint64_t stream);
/// The 0.4.7 generator: state 1 + (seed mod (2^31 - 2)).
Bytes make_minstd(std::int64_t seed);

/// The largest number of Sobol dimensions (Boost's Joe-Kuo table).
std::uint32_t sobol_max_dims();
/// A Sobol sequence in `dims` dimensions. It starts at point 1 (point 0 is the
/// origin) unless `include_zero`. `seed` picks the shift or the scrambling.
std::expected<Bytes, std::string> make_sobol(std::uint32_t dims, Scramble scramble,
                                             std::int64_t seed, bool include_zero);
/// Precondition: kind_of(s) == Kind::Sobol.
std::uint32_t sobol_dims(std::span<const std::uint8_t> s);
/// The next out.size() / dims points, one after another. out.size() must be a
/// multiple of the dimension.
std::expected<void, std::string> sobol_fill(Bytes& s, std::span<double> out);

/// Draws from a generator that is not a Sobol sequence. A uniform is an odd
/// multiple of 2^-53 (never 0 or 1; minstd: its 0.4.7 values) and takes one
/// draw, as does an inverse-CDF normal; minstd normals take two.
std::expected<double, std::string> uniform(Bytes& g);
std::expected<double, std::string> normal(Bytes& g, NormalMethod method);
/// Uniform on 0 .. n - 1, unbiased (Lemire's method). n >= 1.
std::expected<std::int64_t, std::string> integer(Bytes& g, std::int64_t n);

/// The same draws as a loop of single draws. With `antithetic`, the second half
/// is the first reflected (1 - u, -z); out.size() must then be even.
std::expected<void, std::string> fill_uniform(Bytes& g, std::span<double> out, bool antithetic);
std::expected<void, std::string> fill_normal(Bytes& g, std::span<double> out,
                                             NormalMethod method, bool antithetic);
std::expected<void, std::string> fill_integer(Bytes& g, std::span<std::int64_t> out, std::int64_t n);

/// `n` generators that do not overlap one another or `g`'s later draws.
/// Philox: new keys drawn from `g`. xoshiro: successive jumps. Not minstd.
std::expected<std::vector<Bytes>, std::string> split(Bytes& g, std::size_t n);
/// Move `n` draws ahead: O(1) for Philox, O(log n) for minstd, O(n) for xoshiro.
std::expected<void, std::string> skip(Bytes& g, std::uint64_t n);

/// A generator's state as 32-bit words, and back.
struct State {
    Kind kind;
    std::vector<std::uint32_t> words;
};
std::expected<State, std::string> state_of(std::span<const std::uint8_t> g);
std::expected<Bytes, std::string> from_state(Kind kind, std::span<const std::uint64_t> words);

/// Brownian increments over 0 < times[0] < ... < times[m-1] from m independent
/// normals, by a Brownian bridge: the first normal sets the end point, the next
/// the midpoint, and so on by bisection, so the first normals carry the largest
/// scales.
std::expected<std::vector<double>, std::string> brownian_bridge(std::span<const double> times,
                                                                std::span<const double> normals);

/// `n` bytes from the operating system's secure generator.
std::expected<Bytes, std::string> secure_bytes(std::size_t n);

/// The Philox4x32-10 block function, for the known-answer tests.
std::array<std::uint32_t, 4> philox4x32_10(std::array<std::uint32_t, 4> counter,
                                           std::array<std::uint32_t, 2> key);

} // namespace eta::runtime::random
