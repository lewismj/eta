#pragma once

/**
 * @file sha256.h
 * @brief SHA-256 (FIPS 180-4), shared by the sidecar checksum check and the
 * `%sha256-string` / `%sha256-file` built-ins.
 */

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace eta::util::sha256 {

struct Sha256Context {
    std::array<std::uint32_t, 8u> state{
        0x6a09e667u,
        0xbb67ae85u,
        0x3c6ef372u,
        0xa54ff53au,
        0x510e527fu,
        0x9b05688cu,
        0x1f83d9abu,
        0x5be0cd19u,
    };
    std::uint64_t total_bytes{0};
    std::array<std::uint8_t, 64u> buffer{};
    std::size_t buffer_size{0};
};

inline constexpr std::array<std::uint32_t, 64u> kSha256RoundConstants{
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u,
};

[[nodiscard]] inline constexpr std::uint32_t rotr32(const std::uint32_t value, const std::uint32_t shift) {
    return (value >> shift) | (value << (32u - shift));
}

[[nodiscard]] inline constexpr std::uint32_t sha256_choice(const std::uint32_t x,
                                                    const std::uint32_t y,
                                                    const std::uint32_t z) {
    return (x & y) ^ ((~x) & z);
}

[[nodiscard]] inline constexpr std::uint32_t sha256_majority(const std::uint32_t x,
                                                      const std::uint32_t y,
                                                      const std::uint32_t z) {
    return (x & y) ^ (x & z) ^ (y & z);
}

[[nodiscard]] inline constexpr std::uint32_t sha256_big_sigma0(const std::uint32_t value) {
    return rotr32(value, 2u) ^ rotr32(value, 13u) ^ rotr32(value, 22u);
}

[[nodiscard]] inline constexpr std::uint32_t sha256_big_sigma1(const std::uint32_t value) {
    return rotr32(value, 6u) ^ rotr32(value, 11u) ^ rotr32(value, 25u);
}

[[nodiscard]] inline constexpr std::uint32_t sha256_small_sigma0(const std::uint32_t value) {
    return rotr32(value, 7u) ^ rotr32(value, 18u) ^ (value >> 3u);
}

[[nodiscard]] inline constexpr std::uint32_t sha256_small_sigma1(const std::uint32_t value) {
    return rotr32(value, 17u) ^ rotr32(value, 19u) ^ (value >> 10u);
}

inline void sha256_transform(Sha256Context& context, const std::array<std::uint8_t, 64u>& chunk) {
    std::array<std::uint32_t, 64u> schedule{};
    for (std::size_t i = 0; i < 16u; ++i) {
        const std::size_t offset = i * 4u;
        schedule[i] = (static_cast<std::uint32_t>(chunk[offset]) << 24u)
            | (static_cast<std::uint32_t>(chunk[offset + 1u]) << 16u)
            | (static_cast<std::uint32_t>(chunk[offset + 2u]) << 8u)
            | static_cast<std::uint32_t>(chunk[offset + 3u]);
    }
    for (std::size_t i = 16u; i < schedule.size(); ++i) {
        schedule[i] =
            sha256_small_sigma1(schedule[i - 2u]) + schedule[i - 7u]
            + sha256_small_sigma0(schedule[i - 15u]) + schedule[i - 16u];
    }

    std::uint32_t a = context.state[0];
    std::uint32_t b = context.state[1];
    std::uint32_t c = context.state[2];
    std::uint32_t d = context.state[3];
    std::uint32_t e = context.state[4];
    std::uint32_t f = context.state[5];
    std::uint32_t g = context.state[6];
    std::uint32_t h = context.state[7];

    for (std::size_t i = 0; i < schedule.size(); ++i) {
        const std::uint32_t temp1 =
            h + sha256_big_sigma1(e) + sha256_choice(e, f, g) + kSha256RoundConstants[i]
            + schedule[i];
        const std::uint32_t temp2 = sha256_big_sigma0(a) + sha256_majority(a, b, c);
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    context.state[0] += a;
    context.state[1] += b;
    context.state[2] += c;
    context.state[3] += d;
    context.state[4] += e;
    context.state[5] += f;
    context.state[6] += g;
    context.state[7] += h;
}

inline void sha256_update(Sha256Context& context,
                   const std::uint8_t* data,
                   const std::size_t size) {
    context.total_bytes += static_cast<std::uint64_t>(size);
    std::size_t offset = 0;
    while (offset < size) {
        const std::size_t remaining = size - offset;
        const std::size_t copy_count =
            (std::min)(remaining, context.buffer.size() - context.buffer_size);
        std::copy_n(data + offset, copy_count, context.buffer.data() + context.buffer_size);
        context.buffer_size += copy_count;
        offset += copy_count;

        if (context.buffer_size == context.buffer.size()) {
            sha256_transform(context, context.buffer);
            context.buffer_size = 0;
        }
    }
}

[[nodiscard]] inline std::array<std::uint8_t, 32u> sha256_finalize(Sha256Context& context) {
    const std::uint64_t total_bits = context.total_bytes * 8u;

    context.buffer[context.buffer_size++] = 0x80u;
    if (context.buffer_size > 56u) {
        while (context.buffer_size < context.buffer.size()) {
            context.buffer[context.buffer_size++] = 0u;
        }
        sha256_transform(context, context.buffer);
        context.buffer_size = 0;
    }

    while (context.buffer_size < 56u) {
        context.buffer[context.buffer_size++] = 0u;
    }

    for (std::size_t i = 0; i < 8u; ++i) {
        const auto shift = static_cast<std::uint32_t>((7u - i) * 8u);
        context.buffer[56u + i] = static_cast<std::uint8_t>((total_bits >> shift) & 0xffu);
    }
    sha256_transform(context, context.buffer);

    std::array<std::uint8_t, 32u> digest{};
    for (std::size_t i = 0; i < context.state.size(); ++i) {
        const std::uint32_t word = context.state[i];
        digest[i * 4u] = static_cast<std::uint8_t>((word >> 24u) & 0xffu);
        digest[i * 4u + 1u] = static_cast<std::uint8_t>((word >> 16u) & 0xffu);
        digest[i * 4u + 2u] = static_cast<std::uint8_t>((word >> 8u) & 0xffu);
        digest[i * 4u + 3u] = static_cast<std::uint8_t>(word & 0xffu);
    }
    return digest;
}

[[nodiscard]] inline std::string to_lower_hex(const std::array<std::uint8_t, 32u>& digest) {
    constexpr std::array<char, 16u> kHex{
        '0', '1', '2', '3', '4', '5', '6', '7',
        '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
    };

    std::string text;
    text.reserve(digest.size() * 2u);
    for (const auto byte : digest) {
        text.push_back(kHex[(byte >> 4u) & 0x0fu]);
        text.push_back(kHex[byte & 0x0fu]);
    }
    return text;
}

/// Lowercase hex SHA-256 of the bytes of `text`.
[[nodiscard]] inline std::string hex_of_bytes(const std::string_view text) {
    Sha256Context context;
    sha256_update(context, reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return to_lower_hex(sha256_finalize(context));
}

/// Lowercase hex SHA-256 of a file's bytes, or nullopt if it cannot be read.
[[nodiscard]] inline std::optional<std::string> hex_of_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    Sha256Context context;
    std::array<char, 65536u> chunk{};
    while (in.good()) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto bytes_read = in.gcount();
        if (bytes_read <= 0) break;
        sha256_update(context, reinterpret_cast<const std::uint8_t*>(chunk.data()),
                      static_cast<std::size_t>(bytes_read));
    }
    if (in.bad()) return std::nullopt;
    return to_lower_hex(sha256_finalize(context));
}

} // namespace eta::util::sha256
