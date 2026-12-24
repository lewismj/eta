#include "eta/runtime/random_engines.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <deque>
#include <type_traits>
#include <utility>

#include <boost/random/normal_distribution.hpp>
#include <boost/random/sobol.hpp>

#include "eta/runtime/special_functions.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <bcrypt.h>
#elif defined(__linux__)
#  include <cerrno>
#  include <sys/random.h>
#else
#  include <cstdlib>
#endif

#if defined(_MSC_VER)
#  include <intrin.h>
#endif

namespace eta::runtime::random {

namespace {

constexpr std::uint32_t kMagic = 0x47525445;  ///< "ETRG"
constexpr std::uint32_t kMinstdModulus = 2147483647;
constexpr std::uint32_t kMinstdMultiplier = 16807;

struct Header {
    std::uint32_t magic;
    std::uint8_t kind;
    std::uint8_t pad[3];
};

struct PhiloxState {
    std::uint32_t key[2];
    std::uint64_t stream;        ///< counter words 2 and 3
    std::uint64_t position;      ///< the next 64-bit draw; position / 2 is counter words 0 and 1
    std::uint64_t cached_block;  ///< the block in `block`, when has_block
    std::uint32_t block[4];
    std::uint32_t has_block;
    std::uint32_t pad;
};

struct XoshiroState {
    std::uint64_t s[4];
};

struct MinstdState {
    std::uint32_t x;
};

/// Followed by dims * 32 direction numbers (dimension-major), then dims masks
/// (the digital shift, or the Owen scrambling seed, of each dimension).
struct SobolHead {
    std::uint32_t dims;
    std::uint32_t scramble;
    std::uint64_t index;  ///< the next point
    std::uint64_t seed;
};

constexpr std::size_t kBody = sizeof(Header);
constexpr std::size_t kSobolDirs = kBody + sizeof(SobolHead);

template <class T>
T load(std::span<const std::uint8_t> b, std::size_t offset) {
    static_assert(std::is_trivially_copyable_v<T>);
    T v;
    std::memcpy(&v, b.data() + offset, sizeof v);
    return v;
}

template <class T>
void store(Bytes& b, std::size_t offset, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(b.data() + offset, &v, sizeof v);
}

template <class S>
Bytes make_bytes(Kind kind, const S& state, std::size_t extra = 0) {
    Bytes b(kBody + sizeof(S) + extra, 0);
    store(b, 0, Header{kMagic, static_cast<std::uint8_t>(kind), {0, 0, 0}});
    store(b, kBody, state);
    return b;
}

std::uint64_t splitmix64(std::uint64_t& x) {
    std::uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

/// The high and low halves of a * b.
std::uint64_t mul_hi(std::uint64_t a, std::uint64_t b, std::uint64_t& lo) {
#if defined(_MSC_VER) && defined(_M_X64)
    std::uint64_t hi;
    lo = _umul128(a, b, &hi);
    return hi;
#elif defined(_MSC_VER) && defined(_M_ARM64)
    lo = a * b;
    return __umulh(a, b);
#else
    const unsigned __int128 p = static_cast<unsigned __int128>(a) * b;
    lo = static_cast<std::uint64_t>(p);
    return static_cast<std::uint64_t>(p >> 64);
#endif
}

void xoshiro_step(XoshiroState& st) {
    auto& s = st.s;
    const std::uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = std::rotl(s[3], 45);
}

std::uint64_t xoshiro_next(XoshiroState& st) {
    const std::uint64_t result = std::rotl(st.s[1] * 5, 7) * 9;
    xoshiro_step(st);
    return result;
}

/// 2^128 draws ahead (Blackman and Vigna's jump polynomial).
void xoshiro_jump(XoshiroState& st) {
    static constexpr std::uint64_t jump[] = {0x180ec6d33cfd0abaULL, 0xd5a61266f0c9392cULL,
                                             0xa9582618e03fc9aaULL, 0x39abdc4529b1661cULL};
    XoshiroState acc{};
    for (const std::uint64_t word : jump) {
        for (int b = 0; b < 64; ++b) {
            if (word & (std::uint64_t{1} << b)) {
                for (int i = 0; i < 4; ++i) acc.s[i] ^= st.s[i];
            }
            xoshiro_step(st);
        }
    }
    st = acc;
}

std::uint32_t minstd_next(MinstdState& st) {
    st.x = static_cast<std::uint32_t>((std::uint64_t{kMinstdMultiplier} * st.x) % kMinstdModulus);
    return st.x;
}

/// A generator's state while drawing: loaded from the bytes, saved back after.
struct Engine {
    Kind kind{};
    PhiloxState philox{};
    XoshiroState xoshiro{};
    MinstdState minstd{};

    static std::expected<Engine, std::string> load_from(std::span<const std::uint8_t> g) {
        const auto k = kind_of(g);
        if (!k) return std::unexpected(std::string("not a random generator"));
        Engine e;
        e.kind = *k;
        switch (*k) {
            case Kind::Philox:  e.philox = load<PhiloxState>(g, kBody); break;
            case Kind::Xoshiro: e.xoshiro = load<XoshiroState>(g, kBody); break;
            case Kind::Minstd:  e.minstd = load<MinstdState>(g, kBody); break;
            case Kind::Sobol:
                return std::unexpected(std::string(
                    "a Sobol sequence gives points, not draws: use random:sobol-next!"));
        }
        return e;
    }

    void save_to(Bytes& g) const {
        switch (kind) {
            case Kind::Philox:  store(g, kBody, philox); break;
            case Kind::Xoshiro: store(g, kBody, xoshiro); break;
            case Kind::Minstd:  store(g, kBody, minstd); break;
            case Kind::Sobol:   break;
        }
    }

    /// 64 random bits (Philox and xoshiro).
    std::uint64_t next64() {
        if (kind == Kind::Xoshiro) return xoshiro_next(xoshiro);
        auto& p = philox;
        const std::uint64_t block = p.position >> 1;
        if (!p.has_block || p.cached_block != block) {
            const auto r = philox4x32_10(
                {static_cast<std::uint32_t>(block), static_cast<std::uint32_t>(block >> 32),
                 static_cast<std::uint32_t>(p.stream), static_cast<std::uint32_t>(p.stream >> 32)},
                {p.key[0], p.key[1]});
            std::copy(r.begin(), r.end(), p.block);
            p.cached_block = block;
            p.has_block = 1;
        }
        const std::size_t half = (p.position & 1) * 2;
        ++p.position;
        return (std::uint64_t{p.block[half + 1]} << 32) | p.block[half];
    }

    double uniform() {
        if (kind == Kind::Minstd) return minstd_next(minstd) / 2147483647.0;
        return (static_cast<double>(next64() >> 12) + 0.5) * 0x1.0p-52;
    }

    double normal(NormalMethod method) {
        if (kind == Kind::Minstd) {
            /// 0.4.7's Box-Muller, operation for operation.
            const double u1 = uniform();
            const double u2 = uniform();
            return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
        }
        if (method == NormalMethod::Ziggurat) {
            boost::random::normal_distribution<double> unit;
            return unit(*this);
        }
        return special::norm_inv(uniform());
    }

    std::int64_t integer(std::int64_t n) {
        if (kind == Kind::Minstd) {
            /// 0.4.7: floor(u * n), at most n - 1.
            const auto k = static_cast<std::int64_t>(std::floor(uniform() * static_cast<double>(n)));
            return std::min(n - 1, k);
        }
        const auto range = static_cast<std::uint64_t>(n);
        std::uint64_t lo = 0;
        std::uint64_t hi = mul_hi(next64(), range, lo);
        if (lo < range) {
            const std::uint64_t threshold = (0 - range) % range;
            while (lo < threshold) hi = mul_hi(next64(), range, lo);
        }
        return static_cast<std::int64_t>(hi);
    }

    /// For boost::random::normal_distribution (its ziggurat).
    using result_type = std::uint64_t;
    static constexpr result_type min() { return 0; }
    static constexpr result_type max() { return ~result_type{0}; }
    result_type operator()() { return next64(); }
};

std::expected<void, std::string> check_normal_method(const Engine& e, NormalMethod method) {
    if (e.kind == Kind::Minstd && method == NormalMethod::Ziggurat) {
        return std::unexpected(std::string(
            "minstd draws normals by Box-Muller only, as in 0.4.7"));
    }
    return {};
}

std::expected<void, std::string> check_antithetic(std::size_t n, bool antithetic) {
    if (antithetic && n % 2 != 0) {
        return std::unexpected(std::string("antithetic draws need an even length"));
    }
    return {};
}

/// Sobol layout helpers.
std::size_t sobol_mask_offset(std::uint32_t dims) {
    return kSobolDirs + std::size_t{dims} * 32 * sizeof(std::uint32_t);
}

std::uint32_t sobol_dir(std::span<const std::uint8_t> s, std::uint32_t dim, unsigned bit) {
    return load<std::uint32_t>(s, kSobolDirs + (std::size_t{dim} * 32 + bit) * sizeof(std::uint32_t));
}

std::uint32_t sobol_mask(std::span<const std::uint8_t> s, std::uint32_t dims, std::uint32_t dim) {
    return load<std::uint32_t>(s, sobol_mask_offset(dims) + std::size_t{dim} * sizeof(std::uint32_t));
}

/// Owen scrambling by hashing (Burley, "Practical Hash-based Owen Scrambling", 2020).
std::uint32_t reverse_bits(std::uint32_t x) {
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0f0f0f0fu) | ((x & 0x0f0f0f0fu) << 4);
    x = ((x >> 8) & 0x00ff00ffu) | ((x & 0x00ff00ffu) << 8);
    return (x >> 16) | (x << 16);
}

std::uint32_t owen_scramble(std::uint32_t x, std::uint32_t seed) {
    x = reverse_bits(x);
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    x ^= x * 0x8d22f6e6u;
    return reverse_bits(x);
}

std::uint32_t lo32(std::uint64_t v) { return static_cast<std::uint32_t>(v); }
std::uint32_t hi32(std::uint64_t v) { return static_cast<std::uint32_t>(v >> 32); }
std::uint64_t join(std::uint64_t lo, std::uint64_t hi) { return (hi << 32) | lo; }

} // namespace

std::array<std::uint32_t, 4> philox4x32_10(std::array<std::uint32_t, 4> ctr,
                                           std::array<std::uint32_t, 2> key) {
    constexpr std::uint64_t m0 = 0xD2511F53, m1 = 0xCD9E8D57;
    constexpr std::uint32_t w0 = 0x9E3779B9, w1 = 0xBB67AE85;
    for (int round = 0; round < 10; ++round) {
        if (round > 0) {
            key[0] += w0;
            key[1] += w1;
        }
        const std::uint64_t p0 = m0 * ctr[0];
        const std::uint64_t p1 = m1 * ctr[2];
        ctr = {static_cast<std::uint32_t>(p1 >> 32) ^ ctr[1] ^ key[0], static_cast<std::uint32_t>(p1),
               static_cast<std::uint32_t>(p0 >> 32) ^ ctr[3] ^ key[1], static_cast<std::uint32_t>(p0)};
    }
    return ctr;
}

std::optional<Kind> kind_of(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < kBody) return std::nullopt;
    const auto h = load<Header>(bytes, 0);
    if (h.magic != kMagic) return std::nullopt;
    std::size_t need = 0;
    switch (static_cast<Kind>(h.kind)) {
        case Kind::Philox:  need = kBody + sizeof(PhiloxState); break;
        case Kind::Xoshiro: need = kBody + sizeof(XoshiroState); break;
        case Kind::Minstd:  need = kBody + sizeof(MinstdState); break;
        case Kind::Sobol: {
            if (bytes.size() < kSobolDirs) return std::nullopt;
            const std::uint32_t dims = load<SobolHead>(bytes, kBody).dims;
            need = sobol_mask_offset(dims) + std::size_t{dims} * sizeof(std::uint32_t);
            break;
        }
        default: return std::nullopt;
    }
    if (bytes.size() != need) return std::nullopt;
    return static_cast<Kind>(h.kind);
}

std::string_view kind_name(Kind kind) {
    switch (kind) {
        case Kind::Philox:  return "philox";
        case Kind::Xoshiro: return "xoshiro";
        case Kind::Minstd:  return "minstd";
        case Kind::Sobol:   return "sobol";
    }
    return "?";
}

std::optional<Kind> kind_from_name(std::string_view name) {
    for (const Kind k : {Kind::Philox, Kind::Xoshiro, Kind::Minstd, Kind::Sobol}) {
        if (kind_name(k) == name) return k;
    }
    return std::nullopt;
}

Bytes make_philox(std::int64_t seed, std::uint64_t stream) {
    std::uint64_t sm = static_cast<std::uint64_t>(seed);
    const std::uint64_t key = splitmix64(sm);
    PhiloxState st{};
    st.key[0] = lo32(key);
    st.key[1] = hi32(key);
    st.stream = stream;
    return make_bytes(Kind::Philox, st);
}

Bytes make_xoshiro(std::int64_t seed, std::uint64_t stream) {
    std::uint64_t sm = static_cast<std::uint64_t>(seed);
    XoshiroState st{};
    for (auto& w : st.s) w = splitmix64(sm);
    for (std::uint64_t i = 0; i < stream; ++i) xoshiro_jump(st);
    return make_bytes(Kind::Xoshiro, st);
}

Bytes make_minstd(std::int64_t seed) {
    constexpr std::int64_t period = kMinstdModulus - 1;
    const std::int64_t r = ((seed % period) + period) % period;
    return make_bytes(Kind::Minstd, MinstdState{static_cast<std::uint32_t>(r + 1)});
}

std::uint32_t sobol_max_dims() {
    return boost::random::default_sobol_table::max_dimension;
}

std::expected<Bytes, std::string> make_sobol(std::uint32_t dims, Scramble scramble,
                                             std::int64_t seed, bool include_zero) {
    if (dims < 1 || dims > sobol_max_dims()) {
        return std::unexpected("the dimension must be from 1 to " + std::to_string(sobol_max_dims()));
    }
    const SobolHead head{dims, static_cast<std::uint32_t>(scramble), include_zero ? 0u : 1u,
                         static_cast<std::uint64_t>(seed)};
    Bytes b = make_bytes(Kind::Sobol, head, std::size_t{dims} * 33 * sizeof(std::uint32_t));

    /// Boost's engine gives points, not direction numbers, but point 2^j is
    /// v_j xor v_(j-1) (the Gray code of 2^j has bits j and j - 1), and point 1
    /// is v_0. seed(n) makes point n + 1 the next.
    boost::random::sobol_engine<std::uint32_t, 32> engine(dims);
    std::vector<std::uint32_t> previous(dims, 0);
    for (unsigned j = 0; j < 32; ++j) {
        engine.seed(static_cast<std::uint32_t>((std::uint64_t{1} << j) - 1));
        for (std::uint32_t d = 0; d < dims; ++d) {
            const std::uint32_t v = engine() ^ previous[d];
            store(b, kSobolDirs + (std::size_t{d} * 32 + j) * sizeof(std::uint32_t), v);
            previous[d] = v;
        }
    }

    std::uint64_t sm = static_cast<std::uint64_t>(seed);
    for (std::uint32_t d = 0; d < dims; ++d) {
        const std::uint32_t mask = scramble == Scramble::None ? 0u : hi32(splitmix64(sm));
        store(b, sobol_mask_offset(dims) + std::size_t{d} * sizeof(std::uint32_t), mask);
    }
    return b;
}

std::uint32_t sobol_dims(std::span<const std::uint8_t> s) {
    return load<SobolHead>(s, kBody).dims;
}

std::expected<void, std::string> sobol_fill(Bytes& s, std::span<double> out) {
    if (kind_of(s) != Kind::Sobol) return std::unexpected(std::string("not a Sobol sequence"));
    auto head = load<SobolHead>(s, kBody);
    const std::uint32_t dims = head.dims;
    if (out.size() % dims != 0) {
        return std::unexpected("the length must be a multiple of the dimension, " + std::to_string(dims));
    }
    const std::uint64_t points = out.size() / dims;
    if (points == 0) return {};
    if (head.index + points > (std::uint64_t{1} << 32)) {
        return std::unexpected(std::string("the Sobol sequence has no more points (it has 2^32)"));
    }

    /// The point at head.index directly, then each next by its Gray code step.
    std::vector<std::uint32_t> x(dims, 0);
    const std::uint64_t gray = head.index ^ (head.index >> 1);
    for (unsigned bit = 0; bit < 32; ++bit) {
        if (gray & (std::uint64_t{1} << bit)) {
            for (std::uint32_t d = 0; d < dims; ++d) x[d] ^= sobol_dir(s, d, bit);
        }
    }
    const auto scramble = static_cast<Scramble>(head.scramble);
    std::vector<std::uint32_t> masks(dims);
    for (std::uint32_t d = 0; d < dims; ++d) masks[d] = sobol_mask(s, dims, d);

    for (std::uint64_t p = 0; p < points; ++p) {
        if (p > 0) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(head.index + p));
            for (std::uint32_t d = 0; d < dims; ++d) x[d] ^= sobol_dir(s, d, bit);
        }
        double* row = out.data() + p * dims;
        for (std::uint32_t d = 0; d < dims; ++d) {
            switch (scramble) {
                case Scramble::None:
                    row[d] = x[d] * 0x1.0p-32;
                    break;
                case Scramble::Shift:
                    row[d] = ((x[d] ^ masks[d]) + 0.5) * 0x1.0p-32;
                    break;
                case Scramble::Owen:
                    row[d] = (owen_scramble(x[d], masks[d]) + 0.5) * 0x1.0p-32;
                    break;
            }
        }
    }
    head.index += points;
    store(s, kBody, head);
    return {};
}

std::expected<double, std::string> uniform(Bytes& g) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    const double u = e->uniform();
    e->save_to(g);
    return u;
}

std::expected<double, std::string> normal(Bytes& g, NormalMethod method) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    if (auto ok = check_normal_method(*e, method); !ok) return std::unexpected(ok.error());
    const double z = e->normal(method);
    e->save_to(g);
    return z;
}

std::expected<std::int64_t, std::string> integer(Bytes& g, std::int64_t n) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    if (n < 1) return std::unexpected(std::string("n must be a positive integer"));
    if (e->kind == Kind::Minstd && n > std::int64_t{kMinstdModulus}) {
        return std::unexpected(std::string("minstd draws integers below 2^31 - 1 only"));
    }
    const std::int64_t k = e->integer(n);
    e->save_to(g);
    return k;
}

std::expected<void, std::string> fill_uniform(Bytes& g, std::span<double> out, bool antithetic) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    if (auto ok = check_antithetic(out.size(), antithetic); !ok) return ok;
    const std::size_t drawn = antithetic ? out.size() / 2 : out.size();
    for (std::size_t i = 0; i < drawn; ++i) out[i] = e->uniform();
    if (antithetic) {
        for (std::size_t i = 0; i < drawn; ++i) out[drawn + i] = 1.0 - out[i];
    }
    e->save_to(g);
    return {};
}

std::expected<void, std::string> fill_normal(Bytes& g, std::span<double> out,
                                             NormalMethod method, bool antithetic) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    if (auto ok = check_normal_method(*e, method); !ok) return ok;
    if (auto ok = check_antithetic(out.size(), antithetic); !ok) return ok;
    const std::size_t drawn = antithetic ? out.size() / 2 : out.size();
    for (std::size_t i = 0; i < drawn; ++i) out[i] = e->normal(method);
    if (antithetic) {
        for (std::size_t i = 0; i < drawn; ++i) out[drawn + i] = -out[i];
    }
    e->save_to(g);
    return {};
}

std::expected<void, std::string> fill_integer(Bytes& g, std::span<std::int64_t> out, std::int64_t n) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    if (n < 1) return std::unexpected(std::string("n must be a positive integer"));
    if (e->kind == Kind::Minstd && n > std::int64_t{kMinstdModulus}) {
        return std::unexpected(std::string("minstd draws integers below 2^31 - 1 only"));
    }
    for (auto& k : out) k = e->integer(n);
    e->save_to(g);
    return {};
}

std::expected<std::vector<Bytes>, std::string> split(Bytes& g, std::size_t n) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    std::vector<Bytes> children;
    children.reserve(n);
    switch (e->kind) {
        case Kind::Philox:
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint64_t key = e->next64();
                PhiloxState child{};
                child.key[0] = lo32(key);
                child.key[1] = hi32(key);
                children.push_back(make_bytes(Kind::Philox, child));
            }
            break;
        case Kind::Xoshiro:
            for (std::size_t i = 0; i < n; ++i) {
                children.push_back(make_bytes(Kind::Xoshiro, e->xoshiro));
                xoshiro_jump(e->xoshiro);
            }
            break;
        case Kind::Minstd:
            return std::unexpected(std::string(
                "minstd has too short a period to split: use 'philox or 'xoshiro"));
        case Kind::Sobol:
            break;  ///< load_from refuses a Sobol sequence
    }
    e->save_to(g);
    return children;
}

std::expected<void, std::string> skip(Bytes& g, std::uint64_t n) {
    auto e = Engine::load_from(g);
    if (!e) return std::unexpected(e.error());
    switch (e->kind) {
        case Kind::Philox:
            e->philox.position += n;
            break;
        case Kind::Xoshiro:
            for (std::uint64_t i = 0; i < n; ++i) xoshiro_step(e->xoshiro);
            break;
        case Kind::Minstd: {
            /// x * 16807^n mod m, by squaring.
            std::uint64_t factor = 1, base = kMinstdMultiplier;
            for (std::uint64_t k = n; k > 0; k >>= 1) {
                if (k & 1) factor = factor * base % kMinstdModulus;
                base = base * base % kMinstdModulus;
            }
            e->minstd.x = static_cast<std::uint32_t>(factor * e->minstd.x % kMinstdModulus);
            break;
        }
        case Kind::Sobol:
            break;
    }
    e->save_to(g);
    return {};
}

std::expected<State, std::string> state_of(std::span<const std::uint8_t> g) {
    const auto k = kind_of(g);
    if (!k) return std::unexpected(std::string("not a random generator"));
    State st{*k, {}};
    switch (*k) {
        case Kind::Philox: {
            const auto p = load<PhiloxState>(g, kBody);
            st.words = {p.key[0], p.key[1], lo32(p.stream), hi32(p.stream),
                        lo32(p.position), hi32(p.position)};
            break;
        }
        case Kind::Xoshiro: {
            const auto x = load<XoshiroState>(g, kBody);
            for (const std::uint64_t w : x.s) {
                st.words.push_back(lo32(w));
                st.words.push_back(hi32(w));
            }
            break;
        }
        case Kind::Minstd:
            st.words = {load<MinstdState>(g, kBody).x};
            break;
        case Kind::Sobol: {
            const auto h = load<SobolHead>(g, kBody);
            st.words = {h.dims, h.scramble, lo32(h.index), hi32(h.index), lo32(h.seed), hi32(h.seed)};
            break;
        }
    }
    return st;
}

std::expected<Bytes, std::string> from_state(Kind kind, std::span<const std::uint64_t> words) {
    const auto bad = [] { return std::unexpected(std::string("not a state random:state gives")); };
    for (const std::uint64_t w : words) {
        if (w > 0xffffffffULL) return bad();
    }
    switch (kind) {
        case Kind::Philox: {
            if (words.size() != 6) return bad();
            PhiloxState p{};
            p.key[0] = lo32(words[0]);
            p.key[1] = lo32(words[1]);
            p.stream = join(words[2], words[3]);
            p.position = join(words[4], words[5]);
            return make_bytes(Kind::Philox, p);
        }
        case Kind::Xoshiro: {
            if (words.size() != 8) return bad();
            XoshiroState x{};
            for (int i = 0; i < 4; ++i) x.s[i] = join(words[2 * i], words[2 * i + 1]);
            if ((x.s[0] | x.s[1] | x.s[2] | x.s[3]) == 0) return bad();
            return make_bytes(Kind::Xoshiro, x);
        }
        case Kind::Minstd: {
            if (words.size() != 1 || words[0] < 1 || words[0] >= kMinstdModulus) return bad();
            return make_bytes(Kind::Minstd, MinstdState{lo32(words[0])});
        }
        case Kind::Sobol: {
            if (words.size() != 6 || words[1] > static_cast<std::uint64_t>(Scramble::Owen)) return bad();
            const std::uint64_t index = join(words[2], words[3]);
            if (index > (std::uint64_t{1} << 32)) return bad();
            auto s = make_sobol(lo32(words[0]), static_cast<Scramble>(words[1]),
                                static_cast<std::int64_t>(join(words[4], words[5])), true);
            if (!s) return std::unexpected(s.error());
            auto head = load<SobolHead>(*s, kBody);
            head.index = index;
            store(*s, kBody, head);
            return s;
        }
    }
    return bad();
}

std::expected<std::vector<double>, std::string> brownian_bridge(std::span<const double> times,
                                                                std::span<const double> normals) {
    const std::size_t m = times.size();
    if (m == 0) return std::unexpected(std::string("there must be at least one time"));
    if (normals.size() != m) {
        return std::unexpected(std::string("there must be one normal for each time"));
    }
    std::vector<double> t(m + 1, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        t[i + 1] = times[i];
        if (!(t[i + 1] > t[i])) {
            return std::unexpected(std::string("the times must be positive and increasing"));
        }
    }

    std::vector<double> w(m + 1, 0.0);
    w[m] = std::sqrt(t[m]) * normals[0];
    std::size_t next = 1;
    std::deque<std::pair<std::size_t, std::size_t>> spans{{0, m}};
    while (!spans.empty()) {
        const auto [l, r] = spans.front();
        spans.pop_front();
        if (r - l < 2) continue;
        const std::size_t mid = l + (r - l) / 2;
        const double a = t[r] - t[mid], b = t[mid] - t[l], c = t[r] - t[l];
        w[mid] = (a * w[l] + b * w[r]) / c + std::sqrt(a * b / c) * normals[next++];
        spans.emplace_back(l, mid);
        spans.emplace_back(mid, r);
    }

    std::vector<double> increments(m);
    for (std::size_t i = 0; i < m; ++i) increments[i] = w[i + 1] - w[i];
    return increments;
}

std::expected<Bytes, std::string> secure_bytes(std::size_t n) {
    Bytes out(n);
    if (n == 0) return out;
#if defined(_WIN32)
    if (n > 0xffffffffULL) return std::unexpected(std::string("too many bytes at once"));
    const NTSTATUS status = BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(n),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) return std::unexpected(std::string("the system generator failed"));
#elif defined(__linux__)
    std::size_t filled = 0;
    while (filled < n) {
        const ssize_t got = getrandom(out.data() + filled, n - filled, 0);
        if (got < 0) {
            if (errno == EINTR) continue;
            return std::unexpected(std::string("the system generator failed"));
        }
        filled += static_cast<std::size_t>(got);
    }
#else
    arc4random_buf(out.data(), n);
#endif
    return out;
}

} // namespace eta::runtime::random
