#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "eta/runtime/datum_reader.h"
#include "eta/runtime/hash_table_ops.h"
#include "eta/runtime/value_formatter.h"
#include "eta/runtime/types/types.h"

namespace eta::nng {

using namespace eta::runtime;
using namespace eta::runtime::nanbox;
using namespace eta::runtime::error;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::intern;

/**
 * @brief Serialize a LispVal to its s-expression (Write-mode) string.
 *
 * Uses the existing format_value() in Write mode, which produces
 * machine-readable output (quoted strings, #\ char syntax, etc.)
 * suitable for round-trip through deserialize_value().
 *
 * Non-serializable values (closures, continuations, ports, tensors)
 * will produce opaque strings like "#<closure>" that cannot be
 * deserialized.
 */
inline std::string serialize_value(LispVal v, Heap& heap, InternTable& intern) {
    return format_value(v, FormatMode::Write, heap, intern);
}

/**
 * @brief Deserialize an s-expression string back to a LispVal.
 *
 * Parses the string using the Eta reader (Lexer + Parser) and
 * converts the resulting AST into runtime heap objects.
 *
 * @param data   The s-expression text to parse.
 * @param heap   The runtime heap for allocating objects.
 * @param intern The intern table for strings and symbols.
 * @return The deserialized LispVal, or an error on malformed input.
 */
inline std::expected<LispVal, RuntimeError>
deserialize_value(std::string_view data, Heap& heap, InternTable& intern) {
    return parse_datum_string(data, heap, intern);
}

/// Heartbeat wire format

/**
 * Magic byte that marks a heartbeat control message (ping/pong).
 * Distinct from the binary format version byte (0xEA) and all printable ASCII.
 */
constexpr uint8_t HEARTBEAT_VERSION_BYTE = 0xEB;
constexpr uint8_t HB_PING = 0x00;  ///< second byte for ping
constexpr uint8_t HB_PONG = 0x01;  ///< second byte for pong

/// Return true if the buffer contains a heartbeat ping message.
inline bool is_heartbeat_ping(const uint8_t* d, size_t sz) noexcept {
    return sz == 2 && d[0] == HEARTBEAT_VERSION_BYTE && d[1] == HB_PING;
}
/// Return true if the buffer contains a heartbeat pong message.
inline bool is_heartbeat_pong(const uint8_t* d, size_t sz) noexcept {
    return sz == 2 && d[0] == HEARTBEAT_VERSION_BYTE && d[1] == HB_PONG;
}
/// Build a heartbeat ping message.
inline std::vector<uint8_t> make_heartbeat_ping() {
    return {HEARTBEAT_VERSION_BYTE, HB_PING};
}
/// Build a heartbeat pong message.
inline std::vector<uint8_t> make_heartbeat_pong() {
    return {HEARTBEAT_VERSION_BYTE, HB_PONG};
}

/// Binary wire format

/**
 * Magic version byte that marks a binary-format nng message.
 * S-expression messages always start with a printable ASCII character,
 * so 0xEA (outside ASCII printable range) is unambiguous.
 */
constexpr uint8_t BINARY_VERSION_BYTE = 0xEA;

/// Longest symbol name accepted by the decoder; decoded symbols are interned permanently.
constexpr std::size_t MAX_WIRE_SYMBOL_BYTES = 4096;

/// Cap on the up-front reservation for a decoded vector; it grows as elements arrive.
constexpr std::size_t MAX_WIRE_VECTOR_RESERVE = 1024;

/**
 * Tag bytes used in the binary format.
 * Values 0-12 intentionally match BytecodeSerializer::ConstTag for
 * symmetry; CT_ByteVec (13) is an extension for bytevectors.
 */
enum BinaryTag : uint8_t {
    BT_Nil      =  0,
    BT_True     =  1,
    BT_Fixnum   =  2,   ///< followed by i64 LE
    BT_Double   =  3,   ///< followed by f64 LE (raw bits)
    BT_Char     =  4,   ///< followed by u32 LE codepoint
    BT_String   =  5,   ///< followed by u32 len + UTF-8 bytes
    BT_Symbol   =  6,   ///< followed by u32 len + UTF-8 bytes
    BT_HeapCons =  8,   ///< car (recursive) + cdr (recursive)
    BT_HeapVec  =  9,   ///< u32 len + elements (recursive)
    BT_False    = 12,
    BT_ByteVec  = 13,   ///< u32 len + raw bytes
    BT_Pid      = 14,   ///< node_id u64 + actor_id u64 + incarnation u32
    BT_HashMap  = 15,   ///< u32 entry count + key, value, key, value, ... (recursive)
    BT_HashSet  = 16,   ///< u32 element count + elements (recursive)
};

/// Internal: buffered binary writer

namespace detail {

struct BinaryWriter {
    std::vector<uint8_t>& buf;
    const Heap& heap;
    const InternTable& intern;
    bool strict{false};
    std::string error_msg{};

    void write_u8(uint8_t v) {
        buf.push_back(v);
    }

    void write_u32(uint32_t v) {
        buf.push_back(static_cast<uint8_t>(v));
        buf.push_back(static_cast<uint8_t>(v >> 8));
        buf.push_back(static_cast<uint8_t>(v >> 16));
        buf.push_back(static_cast<uint8_t>(v >> 24));
    }

    void write_i64(int64_t v) {
        uint64_t u = static_cast<uint64_t>(v);
        for (int i = 0; i < 8; ++i)
            buf.push_back(static_cast<uint8_t>(u >> (8 * i)));
    }

    void write_u64(uint64_t v) {
        for (int i = 0; i < 8; ++i)
            buf.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }

    void write_f64(double v) {
        uint64_t u;
        std::memcpy(&u, &v, 8);
        for (int i = 0; i < 8; ++i)
            buf.push_back(static_cast<uint8_t>(u >> (8 * i)));
    }

    void write_str(std::string_view sv) {
        write_u32(static_cast<uint32_t>(sv.size()));
        buf.insert(buf.end(), sv.begin(), sv.end());
    }

    std::string describe_non_serializable(LispVal v) const {
        if (!ops::is_boxed(v)) return "unsupported non-boxed value";
        if (ops::tag(v) != Tag::HeapObject) {
            return "unsupported boxed tag " + std::to_string(static_cast<int>(ops::tag(v)));
        }
        HeapEntry entry;
        if (!heap.try_get(ops::payload(v), entry)) {
            return "unsupported dangling heap reference";
        }
        return "unsupported heap object kind " + std::string(to_string(entry.header.kind));
    }

    bool fail_non_serializable(LispVal v) {
        if (strict && error_msg.empty()) error_msg = describe_non_serializable(v);
        return !strict;
    }

    bool write_heap_value(LispVal v, std::vector<LispVal>& pending) {
        using namespace eta::runtime::memory::heap;
        auto id = ops::payload(v);

        /// Heap-allocated big fixnum (int64_t that didn't fit in 47-bit nanbox)
        if (auto* big = heap.try_get_as<ObjectKind::Fixnum, int64_t>(id)) {
            write_u8(BT_Fixnum);
            write_i64(*big);
            return true;
        }
        /// Cons cell
        if (auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(id)) {
            write_u8(BT_HeapCons);
            // Preserve wire order (car then cdr) with LIFO stack.
            pending.push_back(cons->cdr);
            pending.push_back(cons->car);
            return true;
        }
        /// Vector
        if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(id)) {
            write_u8(BT_HeapVec);
            write_u32(static_cast<uint32_t>(vec->elements.size()));
            // Preserve element order with LIFO stack.
            for (std::size_t i = vec->elements.size(); i > 0; --i) {
                pending.push_back(vec->elements[i - 1]);
            }
            return true;
        }
        /// ByteVector
        if (auto* bv = heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(id)) {
            write_u8(BT_ByteVec);
            write_u32(static_cast<uint32_t>(bv->data.size()));
            buf.insert(buf.end(), bv->data.begin(), bv->data.end());
            return true;
        }
        /// Actor PID
        if (auto* pid = heap.try_get_as<ObjectKind::Pid, types::Pid>(id)) {
            write_u8(BT_Pid);
            write_u64(pid->node_id);
            write_u64(pid->actor_id);
            write_u32(pid->incarnation);
            return true;
        }
        /**
         * Hash map: entries only. Hashes depend on the VM (symbols hash by
         * intern id), so the receiver rebuilds the table.
         */
        if (auto* map = heap.try_get_as<ObjectKind::HashMap, types::HashMap>(id)) {
            write_u8(BT_HashMap);
            write_u32(static_cast<uint32_t>(map->size));
            // Preserve key, value order with LIFO stack.
            for (std::size_t i = map->state.size(); i > 0; --i) {
                if (map->state[i - 1] != static_cast<std::uint8_t>(types::HashSlotState::Occupied)) continue;
                pending.push_back(map->values[i - 1]);
                pending.push_back(map->keys[i - 1]);
            }
            return true;
        }
        /// Hash set: elements only, rebuilt by the receiver.
        if (auto* set = heap.try_get_as<ObjectKind::HashSet, types::HashSet>(id)) {
            write_u8(BT_HashSet);
            write_u32(static_cast<uint32_t>(set->table.size));
            for (std::size_t i = set->table.state.size(); i > 0; --i) {
                if (set->table.state[i - 1] != static_cast<std::uint8_t>(types::HashSlotState::Occupied)) continue;
                pending.push_back(set->table.keys[i - 1]);
            }
            return true;
        }
        if (!fail_non_serializable(v)) return false;
        write_u8(BT_Nil);
        return true;
    }

    bool write_value(LispVal root) {
        std::vector<LispVal> pending;
        pending.push_back(root);

        while (!pending.empty()) {
            const LispVal v = pending.back();
            pending.pop_back();

            /// Sentinel values
            if (v == Nil)   { write_u8(BT_Nil);   continue; }
            if (v == True)  { write_u8(BT_True);  continue; }
            if (v == False) { write_u8(BT_False); continue; }

            if (!ops::is_boxed(v)) {
                /// Raw double (including negative doubles)
                write_u8(BT_Double);
                write_f64(std::bit_cast<double>(v));
                continue;
            }

            switch (ops::tag(v)) {
                case Tag::Nil:
                case Tag::TapeRef:
                    if (!fail_non_serializable(v)) return false;
                    write_u8(BT_Nil);
                    continue;
                case Tag::Fixnum: {
                    write_u8(BT_Fixnum);
                    write_i64(ops::decode<int64_t>(v).value_or(0));
                    continue;
                }
                case Tag::Char: {
                    write_u8(BT_Char);
                    write_u32(static_cast<uint32_t>(ops::decode<char32_t>(v).value_or(0)));
                    continue;
                }
                case Tag::String: {
                    write_u8(BT_String);
                    auto sv = intern.get_string(ops::payload(v));
                    write_str(sv.value_or(""));
                    continue;
                }
                case Tag::Symbol: {
                    write_u8(BT_Symbol);
                    auto sv = intern.get_string(ops::payload(v));
                    write_str(sv.value_or(""));
                    continue;
                }
                case Tag::HeapObject: {
                    if (!write_heap_value(v, pending)) return false;
                    continue;
                }
                case Tag::Nan: {
                    write_u8(BT_Double);
                    write_f64(std::numeric_limits<double>::quiet_NaN());
                    continue;
                }
                default:
                    if (!fail_non_serializable(v)) return false;
                    write_u8(BT_Nil);
                    continue;
            }
        }
        return true;
    }
};

/// Internal: buffered binary reader

struct BinaryReader {
    std::span<const uint8_t> data;
    size_t pos = 0;
    Heap& heap;
    InternTable& intern;

    static std::unexpected<RuntimeError> err(const char* msg) {
        return std::unexpected(RuntimeError{
            VMError{RuntimeErrorCode::InternalError,
                    std::string("binary wire format: ") + msg}});
    }

    bool read_u8(uint8_t& v) {
        if (pos >= data.size()) return false;
        v = data[pos++];
        return true;
    }
    bool read_u32(uint32_t& v) {
        if (pos + 4 > data.size()) return false;
        v = static_cast<uint32_t>(data[pos])
          | (static_cast<uint32_t>(data[pos+1]) << 8)
          | (static_cast<uint32_t>(data[pos+2]) << 16)
          | (static_cast<uint32_t>(data[pos+3]) << 24);
        pos += 4;
        return true;
    }
    bool read_i64(int64_t& v) {
        if (pos + 8 > data.size()) return false;
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i)
            u |= (static_cast<uint64_t>(data[pos + i]) << (8 * i));
        v = static_cast<int64_t>(u);
        pos += 8;
        return true;
    }
    bool read_u64(uint64_t& v) {
        if (pos + 8 > data.size()) return false;
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i)
            u |= (static_cast<uint64_t>(data[pos + i]) << (8 * i));
        v = u;
        pos += 8;
        return true;
    }
    bool read_f64(double& v) {
        if (pos + 8 > data.size()) return false;
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i)
            u |= (static_cast<uint64_t>(data[pos + i]) << (8 * i));
        std::memcpy(&v, &u, 8);
        pos += 8;
        return true;
    }
    bool read_str(std::string& s) {
        uint32_t len;
        if (!read_u32(len)) return false;
        if (pos + len > data.size()) return false;
        s.assign(reinterpret_cast<const char*>(data.data() + pos), len);
        pos += len;
        return true;
    }

    /// Build a vector, hash map or hash set from its decoded elements.
    std::expected<LispVal, RuntimeError> finish_collection(
        int kind_index,
        std::vector<LispVal> elems) {
        using namespace memory::factory;
        // 0 Cons (unused here), 1 Vector, 2 HashMap, 3 HashSet
        if (kind_index == 1) return make_vector(heap, std::move(elems));

        std::vector<std::pair<LispVal, LispVal>> entries;
        if (kind_index == 2) {
            entries.reserve(elems.size() / 2);
            for (std::size_t i = 0; i + 1 < elems.size(); i += 2) {
                entries.emplace_back(elems[i], elems[i + 1]);
            }
        } else {
            entries.reserve(elems.size());
            for (auto v : elems) entries.emplace_back(v, Nil);
        }
        auto table = hash_table::build_from_entries(
            heap, intern, entries, hash_table::process_seed(), "binary wire format");
        if (!table) return std::unexpected(table.error());
        if (kind_index == 2) return make_hash_map(heap, std::move(*table));
        return make_hash_set(heap, types::HashSet{.table = std::move(*table)});
    }

    template <typename KindT>
    std::expected<LispVal, RuntimeError> finish_collection(KindT kind, std::vector<LispVal> elems) {
        return finish_collection(static_cast<int>(kind), std::move(elems));
    }

    std::expected<LispVal, RuntimeError> read_value() {
        uint8_t tag_byte;
        using namespace memory::factory;

        struct PendingFrame {
            enum class Kind { Cons, Vector, HashMap, HashSet };
            Kind kind{Kind::Cons};
            bool have_car{false};
            LispVal car{Nil};
            std::uint32_t expected_len{0};
            std::vector<LispVal> elems{};
        };

        std::vector<PendingFrame> frames;
        frames.reserve(32);
        auto roots = heap.make_external_root_frame();
        std::optional<LispVal> current{};

        while (true) {
            if (current.has_value()) {
                const LispVal produced = *current;
                current.reset();
                roots.push(produced);

                if (frames.empty()) {
                    return produced;
                }

                auto& frame = frames.back();
                if (frame.kind == PendingFrame::Kind::Cons) {
                    if (!frame.have_car) {
                        frame.car = produced;
                        frame.have_car = true;
                        continue;
                    }

                    auto cons = make_cons(heap, frame.car, produced);
                    if (!cons) return std::unexpected(cons.error());
                    frames.pop_back();
                    current = *cons;
                    continue;
                }

                frame.elems.push_back(produced);
                if (frame.elems.size() == frame.expected_len) {
                    auto built = finish_collection(frame.kind, std::move(frame.elems));
                    if (!built) return std::unexpected(built.error());
                    frames.pop_back();
                    current = *built;
                }
                continue;
            }

            if (!read_u8(tag_byte)) return err("truncated (missing tag byte)");

            switch (static_cast<BinaryTag>(tag_byte)) {
                case BT_Nil:
                    current = Nil;
                    continue;
                case BT_True:
                    current = True;
                    continue;
                case BT_False:
                    current = False;
                    continue;

                case BT_Fixnum: {
                    int64_t val;
                    if (!read_i64(val)) return err("truncated fixnum");
                    auto res = make_fixnum(heap, val);
                    if (!res) return std::unexpected(res.error());
                    current = *res;
                    continue;
                }
                case BT_Double: {
                    double val;
                    if (!read_f64(val)) return err("truncated double");
                    auto enc = make_flonum(val);
                    if (!enc) return std::unexpected(enc.error());
                    current = *enc;
                    continue;
                }
                case BT_Char: {
                    uint32_t cp;
                    if (!read_u32(cp)) return err("truncated char");
                    auto enc = ops::encode(static_cast<char32_t>(cp));
                    if (!enc) return std::unexpected(RuntimeError{enc.error()});
                    current = *enc;
                    continue;
                }
                case BT_String: {
                    std::string s;
                    if (!read_str(s)) return err("truncated string");
                    auto res = make_string(heap, intern, s);
                    if (!res) return std::unexpected(res.error());
                    current = *res;
                    continue;
                }
                case BT_Symbol: {
                    std::string s;
                    if (!read_str(s)) return err("truncated symbol");
                    if (s.size() > MAX_WIRE_SYMBOL_BYTES) return err("symbol name too long");
                    auto res = make_symbol(intern, s);
                    if (!res) return std::unexpected(res.error());
                    current = *res;
                    continue;
                }
                case BT_HeapCons: {
                    frames.push_back(PendingFrame{});
                    continue;
                }
                case BT_HeapVec: {
                    uint32_t len;
                    if (!read_u32(len)) return err("truncated vector length");
                    if (len == 0) {
                        auto vec = make_vector(heap, {});
                        if (!vec) return std::unexpected(vec.error());
                        current = *vec;
                        continue;
                    }
                    /**
                     * Every element needs at least its tag byte, so a longer count is
                     * corrupt or hostile.  The reservation is capped too: nested vectors
                     * could otherwise each reserve up to the remaining payload.
                     */
                    if (len > data.size() - pos) return err("vector length exceeds remaining payload");
                    PendingFrame frame;
                    frame.kind = PendingFrame::Kind::Vector;
                    frame.expected_len = len;
                    frame.elems.reserve(std::min<std::size_t>(len, MAX_WIRE_VECTOR_RESERVE));
                    frames.push_back(std::move(frame));
                    continue;
                }
                case BT_ByteVec: {
                    uint32_t len;
                    if (!read_u32(len)) return err("truncated bytevector length");
                    if (pos + len > data.size()) return err("truncated bytevector data");
                    std::vector<uint8_t> bytes(data.begin() + pos, data.begin() + pos + len);
                    pos += len;
                    auto res = make_bytevector(heap, std::move(bytes));
                    if (!res) return std::unexpected(res.error());
                    current = *res;
                    continue;
                }
                case BT_Pid: {
                    std::uint64_t node_id = 0;
                    std::uint64_t actor_id = 0;
                    std::uint32_t incarnation = 0;
                    if (!read_u64(node_id)) return err("truncated pid node id");
                    if (!read_u64(actor_id)) return err("truncated pid actor id");
                    if (!read_u32(incarnation)) return err("truncated pid incarnation");
                    auto res = make_pid(heap, types::Pid{node_id, actor_id, incarnation});
                    if (!res) return std::unexpected(res.error());
                    current = *res;
                    continue;
                }
                case BT_HashMap:
                case BT_HashSet: {
                    const bool is_map = static_cast<BinaryTag>(tag_byte) == BT_HashMap;
                    uint32_t count;
                    if (!read_u32(count)) return err("truncated hash table length");
                    const std::uint64_t elems = is_map
                        ? static_cast<std::uint64_t>(count) * 2u
                        : static_cast<std::uint64_t>(count);
                    if (elems == 0) {
                        auto empty = finish_collection(
                            is_map ? PendingFrame::Kind::HashMap : PendingFrame::Kind::HashSet,
                            {});
                        if (!empty) return std::unexpected(empty.error());
                        current = *empty;
                        continue;
                    }
                    /// Every element needs at least its tag byte.
                    if (elems > data.size() - pos) return err("hash table length exceeds remaining payload");
                    PendingFrame frame;
                    frame.kind = is_map ? PendingFrame::Kind::HashMap : PendingFrame::Kind::HashSet;
                    frame.expected_len = static_cast<std::uint32_t>(elems);
                    frame.elems.reserve(std::min<std::size_t>(elems, MAX_WIRE_VECTOR_RESERVE));
                    frames.push_back(std::move(frame));
                    continue;
                }
                default:
                    return err("unknown binary tag");
            }
        }
    }
};

} ///< namespace detail

/// Public API

/**
 * @brief Check whether a raw byte buffer starts with the binary wire-format
 *        version byte (0xEA).  Used by recv! to auto-detect the format.
 */
inline bool is_binary_format(const uint8_t* data, size_t size) {
    return size > 0 && data[0] == BINARY_VERSION_BYTE;
}

inline bool is_binary_format(std::span<const uint8_t> data) {
    return !data.empty() && data[0] == BINARY_VERSION_BYTE;
}

/**
 * @brief Serialize a LispVal to the compact binary wire format.
 *
 * The output starts with BINARY_VERSION_BYTE (0xEA) so that recv! can
 * auto-detect and choose the correct deserializer.
 *
 * Supported types: nil, bool, fixnum (any size), flonum, char, string,
 * symbol, cons/list, vector, bytevector, pid, hash map, hash set (recursive).
 *
 * Non-serializable values (closures, continuations, ports, tensors) are
 * silently encoded as nil. Use this only for runtime-built messages whose
 * contents are known to be transferable (e.g. monitor DOWN lists); user
 * payloads must go through serialize_binary_strict().
 *
 * @param v      The value to serialize.
 * @param heap   The heap (needed to dereference heap objects).
 * @param intern The intern table (needed to resolve string/symbol IDs).
 * @return A byte vector starting with 0xEA followed by the encoded value.
 */
inline std::vector<uint8_t>
serialize_binary(LispVal v, const Heap& heap, const InternTable& intern) {
    std::vector<uint8_t> buf;
    buf.reserve(64);
    buf.push_back(BINARY_VERSION_BYTE);
    detail::BinaryWriter w{buf, heap, intern};
    (void)w.write_value(v);
    return buf;
}

/**
 * @brief Serialize a LispVal to the binary wire format, failing on unsupported
 *        value kinds.
 *
 * This is used for contexts that require explicit transfer guarantees (for
 * example closure upvalues in spawn-thread), where silently coercing unknown
 * values to nil would hide correctness issues.
 *
 * @param v      The value to serialize.
 * @param heap   The heap (needed to dereference heap objects).
 * @param intern The intern table (needed to resolve string/symbol IDs).
 * @return Binary payload on success; an error string describing the first
 *         unsupported value encountered otherwise.
 */
inline std::expected<std::vector<uint8_t>, std::string>
serialize_binary_strict(LispVal v, const Heap& heap, const InternTable& intern) {
    std::vector<uint8_t> buf;
    buf.reserve(64);
    buf.push_back(BINARY_VERSION_BYTE);
    detail::BinaryWriter w{buf, heap, intern, true, {}};
    if (!w.write_value(v)) {
        return std::unexpected(
            w.error_msg.empty() ? std::string("unsupported value") : w.error_msg);
    }
    return buf;
}

/**
 * @brief Deserialize a binary wire-format buffer back to a LispVal.
 *
 * @param data   Buffer starting with 0xEA (the version byte).
 * @param heap   The heap for allocating new objects.
 * @param intern The intern table for interning strings and symbols.
 * @return The deserialized LispVal, or an error if the data is malformed.
 */
inline std::expected<LispVal, RuntimeError>
deserialize_binary(std::span<const uint8_t> data, Heap& heap, InternTable& intern) {
    if (data.empty() || data[0] != BINARY_VERSION_BYTE) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::InternalError,
            "binary wire format: missing version byte 0xEA"}});
    }
    detail::BinaryReader r{data.subspan(1), 0, heap, intern};
    return r.read_value();
}

} ///< namespace eta::nng

