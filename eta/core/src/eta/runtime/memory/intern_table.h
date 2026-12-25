#pragma once

#include <array>
#include <atomic>
#include <expected>
#include <memory>
#include <mutex>
#include <ostream>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <boost/container_hash/hash.hpp>
#include <boost/unordered/unordered_flat_map.hpp>

namespace eta::runtime::memory::intern {
    using InternId = std::uint64_t;

    enum class InternTableError : std::uint8_t {
        MissingId,
        MissingString,
        IdOutOfRange,
    };

    constexpr const char* to_string(const InternTableError error) noexcept {
        using enum InternTableError;
        switch (error) {
            case MissingId: return "InternTableError::MissingId";
            case MissingString: return "InternTableError::MissingString";
            case IdOutOfRange: return "InternTableError::IdOutOfRange";
            default: return "InternTableError::Unknown";
        }
    }

    inline std::ostream& operator<<(std::ostream& os, const InternTableError e) {
        return os << to_string(e);
    }

    /**
     * Strings to ids and back, for one runtime. Like its heap, it is used by
     * one thread at a time, so nothing in it is synchronised.
     */
    class InternTable {
    public:
        InternTable() = default;
        ~InternTable() = default;

        //! Non-copyable, Non-movable.
        InternTable(const InternTable&) = delete;
        InternTable& operator=(const InternTable&) = delete;
        InternTable(InternTable&&) = delete;
        InternTable& operator=(InternTable&&) = delete;

        //! Intern a string, returning its InternId.
        //! Note: Not noexcept because allocations (make_shared, map insertion) can throw.
        std::expected<InternId, InternTableError> intern(std::string_view s);

        //! Look up id by string.
        std::expected<InternId, InternTableError> get_id(std::string_view s) const noexcept;

        //! Look up string by id.
        std::expected<std::string_view, InternTableError> get_string(const InternId& id) const noexcept;

    private:
        using SPtr = std::shared_ptr<std::string>;

        //! Hash for string->id.
        //!
        //! IMPORTANT:
        //! The hash seed must be carried in the map instance, not as a
        //! translation-unit static, because intern operations may be invoked
        //! from host/runtime code and sidecar code loaded in the same process.
        //! A static random seed per module can diverge across DSOs and break
        //! heterogeneous lookups, leading to duplicate IDs for equal strings.
        struct Hash {
            std::size_t seed = 0;
            using is_transparent = void;

            Hash() {
#ifdef NDEBUG
                seed = std::random_device{}();
#else
                //! For debug builds we want deterministic hashes.
                seed = 0xC0C0C0C0;
#endif
            }

            size_t operator()(const SPtr& p) const noexcept {
                std::size_t h = seed;
                boost::hash_combine(h, boost::hash_range(p->begin(), p->end()));
                return h;
            }

            size_t operator()(std::string_view sv) const noexcept {
                std::size_t h = seed;
                boost::hash_combine(h, boost::hash_range(sv.begin(), sv.end()));
                return h;
            }
        };

        //! Eq for string->id.
        struct Eq {
            using is_transparent = void;

            bool operator()(const SPtr& a, const SPtr& b) const noexcept {
                return *a == *b;
            }
            bool operator()(const SPtr& a, std::string_view b) const noexcept {
                return std::string_view{*a} == b;
            }
            bool operator()(std::string_view a, const SPtr& b) const noexcept {
                return a == std::string_view{*b};
            }
        };

        //! string->id
        boost::unordered_flat_map<SPtr, InternId, Hash, Eq> str_to_id;

        //! id->string: ids are handed out from 0 in order, so the id is the index.
        std::vector<SPtr> id_to_str;
    };

}
