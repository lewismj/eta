#include <algorithm>
#include <cmath>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "eta/runtime/core_primitives_internal.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/numeric_value.h"
#include "eta/runtime/random_engines.h"
#include "eta/runtime/stats_extract.h"
#include "eta/runtime/string_view.h"

namespace eta::runtime {

namespace {

using Bytes = random::Bytes;

RuntimeError random_error(std::string_view who, std::string_view what) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, std::string(who) + ": " + std::string(what)}};
}

/// An integer argument: a fixnum, or a flonum with no fraction.
std::optional<std::int64_t> as_integer(LispVal v, Heap& heap) {
    const auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return n.int_val;
    if (n.is_flonum() && std::isfinite(n.float_val) && n.float_val == std::floor(n.float_val)
        && std::fabs(n.float_val) < 0x1.0p62) {
        return static_cast<std::int64_t>(n.float_val);
    }
    return std::nullopt;
}

std::optional<std::int64_t> as_count(LispVal v, Heap& heap) {
    const auto n = as_integer(v, heap);
    if (!n || *n < 0) return std::nullopt;
    return n;
}

/// The generator's bytes, or nullptr when `v` is not a bytevector.
Bytes* bytes_of(LispVal v, Heap& heap) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    auto* bv = heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(v));
    return bv ? &bv->data : nullptr;
}

std::expected<Bytes*, RuntimeError> generator_arg(LispVal v, Heap& heap, std::string_view who) {
    auto* b = bytes_of(v, heap);
    if (!b || !random::kind_of(*b)) return std::unexpected(random_error(who, "not a random generator"));
    return b;
}

std::expected<Bytes*, RuntimeError> sobol_arg(LispVal v, Heap& heap, std::string_view who) {
    auto* b = bytes_of(v, heap);
    if (!b || random::kind_of(*b) != random::Kind::Sobol) {
        return std::unexpected(random_error(who, "not a Sobol sequence (see random:sobol)"));
    }
    return b;
}

std::expected<LispVal, RuntimeError> symbol(InternTable& intern, std::string_view name) {
    return make_symbol(intern, std::string(name));
}

std::expected<LispVal, RuntimeError> new_vector(Heap& heap, std::size_t n) {
    return make_vector(heap, std::vector<LispVal>(n, *make_flonum(0.0)));
}

/// `target` itself when it is a vector, or a new vector when it is a length.
/// It may allocate, so take the generator's bytes again after it.
std::expected<LispVal, RuntimeError> target_vector(LispVal target, Heap& heap, std::string_view who) {
    if (ops::is_boxed(target) && ops::tag(target) == Tag::HeapObject
        && heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(target))) {
        return target;
    }
    const auto n = as_count(target, heap);
    if (!n) return std::unexpected(random_error(who, "the target must be a vector or a length"));
    return new_vector(heap, static_cast<std::size_t>(*n));
}

types::Vector& vector_of(LispVal v, Heap& heap) {
    return *heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(v));
}

/// A list of item(0) .. item(n - 1), each rooted while the rest is made.
template <class Item>
std::expected<LispVal, RuntimeError> make_list(Heap& heap, std::size_t n, Item item) {
    auto roots = heap.make_external_root_frame();
    LispVal list = nanbox::Nil;
    for (std::size_t i = n; i-- > 0;) {
        roots.push(list);
        auto v = item(i);
        if (!v) return std::unexpected(v.error());
        roots.push(*v);
        auto cell = make_cons(heap, *v, list);
        if (!cell) return std::unexpected(cell.error());
        list = *cell;
    }
    return list;
}

std::expected<LispVal, RuntimeError> store_doubles(LispVal vec, const std::vector<double>& xs, Heap& heap) {
    auto& elements = vector_of(vec, heap).elements;
    for (std::size_t i = 0; i < xs.size(); ++i) elements[i] = *make_flonum(xs[i]);
    return vec;
}

/// Flags and key-value options after the fixed arguments.
struct Options {
    std::optional<random::Kind> kind;
    std::optional<std::int64_t> stream;
    random::NormalMethod method = random::NormalMethod::Inverse;
    bool antithetic = false;
    random::Scramble scramble = random::Scramble::None;
    std::int64_t scramble_seed = 0;
    bool include_zero = false;
};

/// `allowed` lists the option names this primitive takes; `stream`, `shift`
/// and `owen` take a value.
std::expected<Options, RuntimeError> parse_options(PrimReg::Args args, std::size_t from,
                                                   std::initializer_list<std::string_view> allowed,
                                                   Heap& heap, InternTable& intern, std::string_view who) {
    Options o;
    for (std::size_t i = from; i < args.size(); ++i) {
        auto name = get_symbol_name(args[i], intern);
        const bool known = name && std::find(allowed.begin(), allowed.end(), *name) != allowed.end();
        if (!known) {
            std::string names;
            for (const auto a : allowed) names += (names.empty() ? "'" : ", '") + std::string(a);
            return std::unexpected(random_error(who, "options are " + names));
        }
        const auto value = [&]() -> std::expected<std::int64_t, RuntimeError> {
            if (i + 1 >= args.size()) {
                return std::unexpected(random_error(who, "'" + std::string(*name) + " needs a value"));
            }
            const auto v = as_integer(args[++i], heap);
            if (!v) return std::unexpected(random_error(who, "'" + std::string(*name) + " takes an integer"));
            return *v;
        };
        if (auto k = random::kind_from_name(*name); k && *k != random::Kind::Sobol) {
            o.kind = k;
        } else if (*name == "stream") {
            auto v = value();
            if (!v) return std::unexpected(v.error());
            if (*v < 0) return std::unexpected(random_error(who, "'stream takes a non-negative integer"));
            o.stream = *v;
        } else if (*name == "inverse") {
            o.method = random::NormalMethod::Inverse;
        } else if (*name == "ziggurat") {
            o.method = random::NormalMethod::Ziggurat;
        } else if (*name == "antithetic") {
            o.antithetic = true;
        } else if (*name == "shift" || *name == "owen") {
            if (o.scramble != random::Scramble::None) {
                return std::unexpected(random_error(who, "choose one of 'shift and 'owen"));
            }
            auto v = value();
            if (!v) return std::unexpected(v.error());
            o.scramble = *name == "shift" ? random::Scramble::Shift : random::Scramble::Owen;
            o.scramble_seed = *v;
        } else if (*name == "include-zero") {
            o.include_zero = true;
        }
    }
    return o;
}

} // namespace

void PrimReg::register_random() {
    const auto rt = this->rt;
    using Args = PrimReg::Args;
    auto& env = this->env;

    /// (%random-new seed [kind] ['stream k])
    env.register_builtin("%random-new", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:new";
        auto& heap = rt.heap();
        const auto seed = as_integer(args[0], heap);
        if (!seed) return std::unexpected(random_error(who, "the seed must be an integer"));
        auto o = parse_options(args, 1, {"philox", "xoshiro", "minstd", "stream"}, heap, rt.intern_table(), who);
        if (!o) return std::unexpected(o.error());
        const auto kind = o->kind.value_or(random::Kind::Philox);
        const auto stream = static_cast<std::uint64_t>(o->stream.value_or(0));
        switch (kind) {
            case random::Kind::Xoshiro: return make_bytevector(heap, random::make_xoshiro(*seed, stream));
            case random::Kind::Minstd:
                if (o->stream) return std::unexpected(random_error(who, "minstd has no streams"));
                return make_bytevector(heap, random::make_minstd(*seed));
            default: return make_bytevector(heap, random::make_philox(*seed, stream));
        }
    });

    /// (%random-kind x): 'philox, 'xoshiro, 'minstd, 'sobol, or #f
    env.register_builtin("%random-kind", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto* b = bytes_of(args[0], rt.heap());
        const auto kind = b ? random::kind_of(*b) : std::nullopt;
        if (!kind) return nanbox::False;
        return symbol(rt.intern_table(), random::kind_name(*kind));
    });

    env.register_builtin("%random-uniform!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:uniform!";
        auto g = generator_arg(args[0], rt.heap(), who);
        if (!g) return std::unexpected(g.error());
        auto u = random::uniform(**g);
        if (!u) return std::unexpected(random_error(who, u.error()));
        return make_flonum(*u);
    });

    /// (%random-normal! g ['inverse | 'ziggurat])
    env.register_builtin("%random-normal!", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:normal!";
        auto& heap = rt.heap();
        auto g = generator_arg(args[0], heap, who);
        if (!g) return std::unexpected(g.error());
        auto o = parse_options(args, 1, {"inverse", "ziggurat"}, heap, rt.intern_table(), who);
        if (!o) return std::unexpected(o.error());
        auto z = random::normal(**g, o->method);
        if (!z) return std::unexpected(random_error(who, z.error()));
        return make_flonum(*z);
    });

    env.register_builtin("%random-integer!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:integer!";
        auto& heap = rt.heap();
        auto g = generator_arg(args[0], heap, who);
        if (!g) return std::unexpected(g.error());
        const auto n = as_integer(args[1], heap);
        if (!n || *n < 1) return std::unexpected(random_error(who, "n must be a positive integer"));
        auto k = random::integer(**g, *n);
        if (!k) return std::unexpected(random_error(who, k.error()));
        return make_fixnum(heap, *k);
    });

    /// (%random-uniform-vector! g n-or-vector ['antithetic])
    env.register_builtin("%random-uniform-vector!", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:uniform-vector!";
        auto& heap = rt.heap();
        if (auto g = generator_arg(args[0], heap, who); !g) return std::unexpected(g.error());
        auto o = parse_options(args, 2, {"antithetic"}, heap, rt.intern_table(), who);
        if (!o) return std::unexpected(o.error());
        auto vec = target_vector(args[1], heap, who);
        if (!vec) return std::unexpected(vec.error());
        std::vector<double> xs(vector_of(*vec, heap).elements.size());
        if (auto ok = random::fill_uniform(*bytes_of(args[0], heap), xs, o->antithetic); !ok) {
            return std::unexpected(random_error(who, ok.error()));
        }
        return store_doubles(*vec, xs, heap);
    });

    /// (%random-normal-vector! g n-or-vector ['antithetic] ['inverse | 'ziggurat])
    env.register_builtin("%random-normal-vector!", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:normal-vector!";
        auto& heap = rt.heap();
        if (auto g = generator_arg(args[0], heap, who); !g) return std::unexpected(g.error());
        auto o = parse_options(args, 2, {"antithetic", "inverse", "ziggurat"}, heap, rt.intern_table(), who);
        if (!o) return std::unexpected(o.error());
        auto vec = target_vector(args[1], heap, who);
        if (!vec) return std::unexpected(vec.error());
        std::vector<double> xs(vector_of(*vec, heap).elements.size());
        if (auto ok = random::fill_normal(*bytes_of(args[0], heap), xs, o->method, o->antithetic); !ok) {
            return std::unexpected(random_error(who, ok.error()));
        }
        return store_doubles(*vec, xs, heap);
    });

    /// (%random-integer-vector! g n-or-vector bound)
    env.register_builtin("%random-integer-vector!", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:integer-vector!";
        auto& heap = rt.heap();
        if (auto g = generator_arg(args[0], heap, who); !g) return std::unexpected(g.error());
        const auto bound = as_integer(args[2], heap);
        if (!bound || *bound < 1) return std::unexpected(random_error(who, "the bound must be a positive integer"));
        auto vec = target_vector(args[1], heap, who);
        if (!vec) return std::unexpected(vec.error());
        std::vector<std::int64_t> ks(vector_of(*vec, heap).elements.size());
        if (auto ok = random::fill_integer(*bytes_of(args[0], heap), ks, *bound); !ok) {
            return std::unexpected(random_error(who, ok.error()));
        }
        auto& elements = vector_of(*vec, heap).elements;
        for (std::size_t i = 0; i < ks.size(); ++i) {
            auto k = make_fixnum(heap, ks[i]);  ///< below the bound, a fixnum: never allocates
            if (!k) return std::unexpected(k.error());
            elements[i] = *k;
        }
        return *vec;
    });

    /// (%random-split g n): a list of n generators
    env.register_builtin("%random-split", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:split";
        auto& heap = rt.heap();
        auto g = generator_arg(args[0], heap, who);
        if (!g) return std::unexpected(g.error());
        const auto n = as_count(args[1], heap);
        if (!n) return std::unexpected(random_error(who, "n must be a non-negative integer"));
        auto children = random::split(**g, static_cast<std::size_t>(*n));
        if (!children) return std::unexpected(random_error(who, children.error()));

        return make_list(heap, children->size(),
                         [&](std::size_t i) { return make_bytevector(heap, std::move((*children)[i])); });
    });

    /// (%random-skip! g n): g, n draws further on
    env.register_builtin("%random-skip!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:skip!";
        auto& heap = rt.heap();
        auto g = generator_arg(args[0], heap, who);
        if (!g) return std::unexpected(g.error());
        const auto n = as_count(args[1], heap);
        if (!n) return std::unexpected(random_error(who, "n must be a non-negative integer"));
        if (auto ok = random::skip(**g, static_cast<std::uint64_t>(*n)); !ok) {
            return std::unexpected(random_error(who, ok.error()));
        }
        return args[0];
    });

    /// (%random-state g): (kind word ...), each word a 32-bit integer
    env.register_builtin("%random-state", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:state";
        auto& heap = rt.heap();
        auto g = generator_arg(args[0], heap, who);
        if (!g) return std::unexpected(g.error());
        auto st = random::state_of(**g);
        if (!st) return std::unexpected(random_error(who, st.error()));

        return make_list(heap, st->words.size() + 1, [&](std::size_t i) {
            if (i == 0) return symbol(rt.intern_table(), random::kind_name(st->kind));
            return make_fixnum(heap, static_cast<std::int64_t>(st->words[i - 1]));
        });
    });

    /// (%random-from-state s): s from %random-state, or a 0.4.7 state (an integer)
    env.register_builtin("%random-from-state", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:from-state";
        auto& heap = rt.heap();
        const auto bad = [&] { return std::unexpected(random_error(who, "not a state random:state gives")); };
        std::optional<random::Kind> kind;
        std::vector<std::uint64_t> words;
        if (const auto old = as_integer(args[0], heap)) {
            if (*old < 0) return bad();
            kind = random::Kind::Minstd;
            words.push_back(static_cast<std::uint64_t>(*old));
        } else {
            LispVal cur = args[0];
            bool first = true;
            while (cur != nanbox::Nil) {
                if (!ops::is_boxed(cur) || ops::tag(cur) != Tag::HeapObject) return bad();
                auto* cell = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(cur));
                if (!cell) return bad();
                if (first) {
                    auto name = get_symbol_name(cell->car, rt.intern_table());
                    if (!name) return bad();
                    kind = random::kind_from_name(*name);
                    if (!kind) return bad();
                    first = false;
                } else {
                    const auto w = as_integer(cell->car, heap);
                    if (!w || *w < 0) return bad();
                    words.push_back(static_cast<std::uint64_t>(*w));
                }
                cur = cell->cdr;
            }
            if (!kind) return bad();
        }
        auto g = random::from_state(*kind, words);
        if (!g) return std::unexpected(random_error(who, g.error()));
        return make_bytevector(heap, std::move(*g));
    });

    /// (%random-sobol dims ['shift seed | 'owen seed] ['include-zero])
    env.register_builtin("%random-sobol", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:sobol";
        auto& heap = rt.heap();
        const auto dims = as_integer(args[0], heap);
        if (!dims || *dims < 1 || *dims > random::sobol_max_dims()) {
            return std::unexpected(random_error(
                who, "the dimension must be from 1 to " + std::to_string(random::sobol_max_dims())));
        }
        auto o = parse_options(args, 1, {"shift", "owen", "include-zero"}, heap, rt.intern_table(), who);
        if (!o) return std::unexpected(o.error());
        auto s = random::make_sobol(static_cast<std::uint32_t>(*dims), o->scramble, o->scramble_seed,
                                    o->include_zero);
        if (!s) return std::unexpected(random_error(who, s.error()));
        return make_bytevector(heap, std::move(*s));
    });

    /// (%random-sobol-next! s): the next point, a vector
    env.register_builtin("%random-sobol-next!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:sobol-next!";
        auto& heap = rt.heap();
        auto s = sobol_arg(args[0], heap, who);
        if (!s) return std::unexpected(s.error());
        std::vector<double> xs(random::sobol_dims(**s));
        if (auto ok = random::sobol_fill(**s, xs); !ok) return std::unexpected(random_error(who, ok.error()));
        auto vec = new_vector(heap, xs.size());
        if (!vec) return std::unexpected(vec.error());
        return store_doubles(*vec, xs, heap);
    });

    /// (%random-sobol-vector! s n-or-vector): n points, one after another
    env.register_builtin("%random-sobol-vector!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:sobol-vector!";
        auto& heap = rt.heap();
        auto s = sobol_arg(args[0], heap, who);
        if (!s) return std::unexpected(s.error());
        const std::uint32_t dims = random::sobol_dims(**s);
        const auto points = as_count(args[1], heap);
        auto vec = points ? new_vector(heap, static_cast<std::size_t>(*points) * dims)
                          : target_vector(args[1], heap, who);
        if (!vec) return std::unexpected(vec.error());
        std::vector<double> xs(vector_of(*vec, heap).elements.size());
        if (auto ok = random::sobol_fill(*bytes_of(args[0], heap), xs); !ok) {
            return std::unexpected(random_error(who, ok.error()));
        }
        return store_doubles(*vec, xs, heap);
    });

    /// (%random-brownian-bridge times normals): a vector of increments
    env.register_builtin("%random-brownian-bridge", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:brownian-bridge";
        auto& heap = rt.heap();
        auto times = stats::to_eigen(heap, args[0], "random:brownian-bridge");
        if (!times) return std::unexpected(times.error());
        auto normals = stats::to_eigen(heap, args[1], "random:brownian-bridge");
        if (!normals) return std::unexpected(normals.error());
        auto dw = random::brownian_bridge(std::span<const double>(times->data(), times->size()),
                                          std::span<const double>(normals->data(), normals->size()));
        if (!dw) return std::unexpected(random_error(who, dw.error()));
        auto vec = new_vector(heap, dw->size());
        if (!vec) return std::unexpected(vec.error());
        return store_doubles(*vec, *dw, heap);
    });

    /// (%random-secure-bytes n): n bytes from the operating system, as a list
    env.register_builtin("%random-secure-bytes", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        constexpr std::string_view who = "random:secure-bytes";
        auto& heap = rt.heap();
        const auto n = as_count(args[0], heap);
        if (!n) return std::unexpected(random_error(who, "n must be a non-negative integer"));
        auto bytes = random::secure_bytes(static_cast<std::size_t>(*n));
        if (!bytes) return std::unexpected(random_error(who, bytes.error()));

        return make_list(heap, bytes->size(), [&](std::size_t i) {
            return make_fixnum(heap, static_cast<std::int64_t>((*bytes)[i]));
        });
    });
}

} // namespace eta::runtime
