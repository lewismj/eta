#pragma once

/**
 * @file hash_table_ops.h
 * @brief Hashing, key equality and table construction for Eta hash maps and
 *        hash sets.
 *
 * One implementation shared by the hash-map primitives
 * (core_primitives_sequences.cpp) and by anything else that has to build a
 * table outside them, such as the binary wire decoder, which rebuilds maps
 * received from another VM. Hash values depend on the receiving VM (symbols
 * hash by intern id, strings by a per-table seed), so a table can never be
 * copied between VMs: it is rebuilt from its entries with these functions.
 */

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "eta/runtime/error.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/numeric_value.h"
#include "eta/runtime/string_view.h"
#include "eta/runtime/types/types.h"
#include "eta/runtime/util/siphash.h"

namespace eta::runtime::hash_table {

using nanbox::LispVal;
using memory::heap::Heap;
using memory::heap::ObjectKind;
using memory::intern::InternTable;
using error::RuntimeError;
using error::RuntimeErrorCode;
using error::VMError;

/// Depth to which composite keys are hashed structurally.
inline constexpr int kKeyHashDepth = 8;

[[nodiscard]] inline std::uint64_t splitmix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/**
 * @brief Process-wide random seed for new tables.
 *
 * Seeds are stored in each table, so tables built with different seeds
 * coexist; a random seed only makes collision attacks on string keys harder.
 */
[[nodiscard]] inline std::uint64_t process_seed() {
    static const std::uint64_t seed = []() {
        std::random_device rd;
        std::uint64_t s =
            (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
        if (s == 0) s = 1;
        return s;
    }();
    return seed;
}

[[nodiscard]] inline bool slot_occupied(const types::HashMap& map, const std::size_t i) noexcept {
    return map.state[i] == static_cast<std::uint8_t>(types::HashSlotState::Occupied);
}

[[nodiscard]] inline bool keys_equal(Heap& heap, InternTable& intern, LispVal a, LispVal b);

/// Linear search by key equality (used for structural comparison of tables).
[[nodiscard]] inline std::optional<std::size_t> find_linear(
    Heap& heap,
    InternTable& intern,
    const types::HashMap& map,
    const LispVal key) {
    for (std::size_t i = 0; i < map.state.size(); ++i) {
        if (!slot_occupied(map, i)) continue;
        if (keys_equal(heap, intern, map.keys[i], key)) return i;
    }
    return std::nullopt;
}

/**
 * @brief Key equality for hash tables: equal? on strings, numbers (exactness
 *        preserved), pairs, vectors, bytevectors, maps, sets and regexes;
 *        identity otherwise.
 */
[[nodiscard]] inline bool keys_equal(Heap& heap, InternTable& intern, LispVal a, LispVal b) {
    using namespace nanbox;
    if (a == b) return true;
    if (!ops::is_boxed(a) || !ops::is_boxed(b)) return false;

    if (ops::tag(a) == Tag::String && ops::tag(b) == Tag::String) {
        auto sa = StringView::try_from(a, intern);
        auto sb = StringView::try_from(b, intern);
        return sa && sb && sa->view() == sb->view();
    }

    auto na = classify_numeric(a, heap);
    auto nb = classify_numeric(b, heap);
    if (na.is_valid() && nb.is_valid()) {
        if (na.is_fixnum() != nb.is_fixnum()) return false;
        if (na.is_flonum()) return na.float_val == nb.float_val;
        return na.int_val == nb.int_val;
    }

    if (ops::tag(a) != Tag::HeapObject || ops::tag(b) != Tag::HeapObject) return false;

    auto* ca = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(a));
    auto* cb = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(b));
    if (ca && cb) {
        return keys_equal(heap, intern, ca->car, cb->car)
            && keys_equal(heap, intern, ca->cdr, cb->cdr);
    }

    auto* va = heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(a));
    auto* vb = heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(b));
    if (va && vb) {
        if (va->elements.size() != vb->elements.size()) return false;
        for (std::size_t i = 0; i < va->elements.size(); ++i) {
            if (!keys_equal(heap, intern, va->elements[i], vb->elements[i])) return false;
        }
        return true;
    }

    auto* bva = heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(a));
    auto* bvb = heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(b));
    if (bva && bvb) return bva->data == bvb->data;

    auto* hma = heap.try_get_as<ObjectKind::HashMap, types::HashMap>(ops::payload(a));
    auto* hmb = heap.try_get_as<ObjectKind::HashMap, types::HashMap>(ops::payload(b));
    if (hma && hmb) {
        if (hma->size != hmb->size) return false;
        for (std::size_t i = 0; i < hma->state.size(); ++i) {
            if (!slot_occupied(*hma, i)) continue;
            auto hit = find_linear(heap, intern, *hmb, hma->keys[i]);
            if (!hit) return false;
            if (!keys_equal(heap, intern, hma->values[i], hmb->values[*hit])) return false;
        }
        return true;
    }

    auto* hsa = heap.try_get_as<ObjectKind::HashSet, types::HashSet>(ops::payload(a));
    auto* hsb = heap.try_get_as<ObjectKind::HashSet, types::HashSet>(ops::payload(b));
    if (hsa && hsb) {
        if (hsa->table.size != hsb->table.size) return false;
        for (std::size_t i = 0; i < hsa->table.state.size(); ++i) {
            if (!slot_occupied(hsa->table, i)) continue;
            if (!find_linear(heap, intern, hsb->table, hsa->table.keys[i])) return false;
        }
        return true;
    }

    auto* ra = heap.try_get_as<ObjectKind::Regex, types::Regex>(ops::payload(a));
    auto* rb = heap.try_get_as<ObjectKind::Regex, types::Regex>(ops::payload(b));
    if (ra && rb) return ra->pattern == rb->pattern && ra->flags == rb->flags;

    return false;
}

/**
 * @brief Hash one value, structurally to @p depth levels.
 * @param op_name Primitive name used in error messages.
 */
[[nodiscard]] inline std::expected<std::uint64_t, RuntimeError> hash_value(
    Heap& heap,
    InternTable& intern,
    const LispVal value,
    const int depth,
    const std::uint64_t seed,
    const char* op_name) {
    using namespace nanbox;
    if (depth <= 0) {
        return splitmix64(static_cast<std::uint64_t>(value));
    }

    if (value == Nil) return splitmix64(0x4E494CULL);
    if (value == True) return splitmix64(0x54525545ULL);
    if (value == False) return splitmix64(0x46414C5345ULL);

    if (!ops::is_boxed(value)) {
        return splitmix64(std::bit_cast<std::uint64_t>(value));
    }

    const Tag t = ops::tag(value);
    if (t == Tag::Fixnum) {
        return splitmix64(static_cast<std::uint64_t>(ops::sign_extend_fixnum(ops::payload(value))));
    }
    if (t == Tag::Char) {
        auto ch = ops::decode<char32_t>(value).value_or(U'\0');
        return splitmix64(static_cast<std::uint64_t>(ch));
    }
    if (t == Tag::Symbol) {
        return splitmix64(static_cast<std::uint64_t>(ops::payload(value)));
    }
    if (t == Tag::String) {
        auto sv = intern.get_string(ops::payload(value));
        if (!sv) {
            return std::unexpected(RuntimeError{VMError{
                RuntimeErrorCode::TypeError,
                std::string(op_name) + ": invalid string value"}});
        }
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(sv->data());
        return util::siphash24(bytes, sv->size(), seed, splitmix64(seed ^ 0xA5A5A5A5A5A5A5A5ULL));
    }
    if (t == Tag::Nan) {
        return splitmix64(0x7FF8000000000000ULL);
    }
    if (t != Tag::HeapObject) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            std::string(op_name) + ": unhashable value"}});
    }

    const auto id = ops::payload(value);
    const auto n = classify_numeric(value, heap);
    if (n.is_fixnum()) return splitmix64(static_cast<std::uint64_t>(n.int_val));
    if (n.is_flonum()) return splitmix64(std::bit_cast<std::uint64_t>(n.float_val));

    if (auto* bv = heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(id)) {
        return util::siphash24(bv->data.data(), bv->data.size(), seed, splitmix64(seed ^ 0x5A5A5A5A5A5A5A5AULL));
    }
    if (auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(id)) {
        auto car_hash = hash_value(heap, intern, cons->car, depth - 1, seed, op_name);
        if (!car_hash) return std::unexpected(car_hash.error());
        auto cdr_hash = hash_value(heap, intern, cons->cdr, depth - 1, seed, op_name);
        if (!cdr_hash) return std::unexpected(cdr_hash.error());
        return splitmix64(*car_hash ^ std::rotl(*cdr_hash, 7) ^ 0xC0DEC0DEULL);
    }
    if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(id)) {
        std::uint64_t acc = splitmix64(0x766563ULL ^ static_cast<std::uint64_t>(vec->elements.size()));
        for (auto elem : vec->elements) {
            auto elem_hash = hash_value(heap, intern, elem, depth - 1, seed, op_name);
            if (!elem_hash) return std::unexpected(elem_hash.error());
            acc = splitmix64(acc ^ *elem_hash);
        }
        return acc;
    }
    if (auto* hm = heap.try_get_as<ObjectKind::HashMap, types::HashMap>(id)) {
        std::uint64_t acc = splitmix64(0x6d6170ULL ^ static_cast<std::uint64_t>(hm->size));
        for (std::size_t i = 0; i < hm->state.size(); ++i) {
            if (!slot_occupied(*hm, i)) continue;
            auto kh = hash_value(heap, intern, hm->keys[i], depth - 1, seed, op_name);
            if (!kh) return std::unexpected(kh.error());
            auto vh = hash_value(heap, intern, hm->values[i], depth - 1, seed, op_name);
            if (!vh) return std::unexpected(vh.error());
            acc ^= splitmix64(*kh ^ std::rotl(*vh, 13));
        }
        return acc;
    }
    if (auto* hs = heap.try_get_as<ObjectKind::HashSet, types::HashSet>(id)) {
        std::uint64_t acc = splitmix64(0x736574ULL ^ static_cast<std::uint64_t>(hs->table.size));
        for (std::size_t i = 0; i < hs->table.state.size(); ++i) {
            if (!slot_occupied(hs->table, i)) continue;
            auto kh = hash_value(heap, intern, hs->table.keys[i], depth - 1, seed, op_name);
            if (!kh) return std::unexpected(kh.error());
            acc ^= splitmix64(*kh);
        }
        return acc;
    }
    if (auto* ct = heap.try_get_as<ObjectKind::CompoundTerm, types::CompoundTerm>(id)) {
        auto functor_hash = hash_value(heap, intern, ct->functor, depth - 1, seed, op_name);
        if (!functor_hash) return std::unexpected(functor_hash.error());
        std::uint64_t acc = splitmix64(*functor_hash ^ static_cast<std::uint64_t>(ct->args.size()));
        for (auto arg : ct->args) {
            auto ah = hash_value(heap, intern, arg, depth - 1, seed, op_name);
            if (!ah) return std::unexpected(ah.error());
            acc = splitmix64(acc ^ *ah);
        }
        return acc;
    }

    return std::unexpected(RuntimeError{VMError{
        RuntimeErrorCode::TypeError,
        std::string(op_name) + ": unhashable value"}});
}

[[nodiscard]] inline std::expected<std::uint64_t, RuntimeError> hash_key(
    Heap& heap,
    InternTable& intern,
    const LispVal key,
    const std::uint64_t seed,
    const char* op_name) {
    return hash_value(heap, intern, key, kKeyHashDepth, seed, op_name);
}

/// Smallest power-of-two capacity that keeps the load factor under 0.7.
[[nodiscard]] inline std::size_t capacity_for_size(const std::size_t count) noexcept {
    std::size_t cap = 8;
    while (count * 10 > cap * 7) cap <<= 1;
    return cap;
}

/**
 * @brief Insert into a table that has room (no resize). An equal key's value
 *        is replaced.
 */
inline void insert_no_grow(
    Heap& heap,
    InternTable& intern,
    types::HashMap& map,
    const LispVal key,
    const LispVal value,
    const std::uint64_t key_hash) {
    const auto cap = map.state.size();
    std::size_t idx = static_cast<std::size_t>(key_hash & (cap - 1));
    std::optional<std::size_t> first_tombstone;

    for (std::size_t probe = 0; probe < cap; ++probe) {
        const auto slot = map.state[idx];
        if (slot == static_cast<std::uint8_t>(types::HashSlotState::Empty)) {
            const auto target = first_tombstone.value_or(idx);
            if (map.state[target] == static_cast<std::uint8_t>(types::HashSlotState::Tombstone)) {
                --map.tombstones;
            }
            map.state[target] = static_cast<std::uint8_t>(types::HashSlotState::Occupied);
            map.keys[target] = key;
            map.values[target] = value;
            ++map.size;
            return;
        }

        if (slot == static_cast<std::uint8_t>(types::HashSlotState::Tombstone)) {
            if (!first_tombstone) first_tombstone = idx;
        } else if (keys_equal(heap, intern, map.keys[idx], key)) {
            map.values[idx] = value;
            return;
        }

        idx = (idx + 1) & (cap - 1);
    }

    if (first_tombstone) {
        const auto target = *first_tombstone;
        map.state[target] = static_cast<std::uint8_t>(types::HashSlotState::Occupied);
        map.keys[target] = key;
        map.values[target] = value;
        --map.tombstones;
        ++map.size;
    }
}

/**
 * @brief Find @p key by probing from its hash, as lookups in the VM do.
 * @return The slot index, std::nullopt when absent, or an error when the key
 *         cannot be hashed.
 */
[[nodiscard]] inline std::expected<std::optional<std::size_t>, RuntimeError> find_hashed(
    Heap& heap,
    InternTable& intern,
    const types::HashMap& map,
    const LispVal key,
    const char* op_name) {
    const auto cap = map.state.size();
    if (cap == 0) return std::optional<std::size_t>{};
    auto kh = hash_key(heap, intern, key, map.seed, op_name);
    if (!kh) return std::unexpected(kh.error());
    std::size_t idx = static_cast<std::size_t>(*kh & (cap - 1));
    for (std::size_t probe = 0; probe < cap; ++probe) {
        const auto slot = map.state[idx];
        if (slot == static_cast<std::uint8_t>(types::HashSlotState::Empty)) break;
        if (slot == static_cast<std::uint8_t>(types::HashSlotState::Occupied)
            && keys_equal(heap, intern, map.keys[idx], key)) {
            return std::optional<std::size_t>{idx};
        }
        idx = (idx + 1) & (cap - 1);
    }
    return std::optional<std::size_t>{};
}

/**
 * @brief Build a table from key/value entries. Later duplicates win.
 */
[[nodiscard]] inline std::expected<types::HashMap, RuntimeError> build_from_entries(
    Heap& heap,
    InternTable& intern,
    const std::vector<std::pair<LispVal, LispVal>>& entries,
    const std::uint64_t seed,
    const char* op_name) {
    types::HashMap out = types::make_empty_hash_map(capacity_for_size(entries.size()), seed);
    for (const auto& [k, v] : entries) {
        auto kh = hash_key(heap, intern, k, seed, op_name);
        if (!kh) return std::unexpected(kh.error());
        insert_no_grow(heap, intern, out, k, v, *kh);
    }
    return out;
}

} // namespace eta::runtime::hash_table
