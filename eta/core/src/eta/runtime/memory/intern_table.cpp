#include "intern_table.h"
#include <eta/runtime/nanbox.h>

namespace eta::runtime::memory::intern {

    std::expected<InternId, InternTableError> InternTable::intern(std::string_view s) {
        if (const auto it = str_to_id.find(s); it != str_to_id.end()) {
            return it->second;
        }

        const InternId id = id_to_str.size();
        if (id > nanbox::constants::PAYLOAD_MASK) {
            return std::unexpected(InternTableError::IdOutOfRange);
        }

        auto sp = std::make_shared<std::string>(s);
        id_to_str.push_back(sp);
        try {
            str_to_id.emplace(std::move(sp), id);
        } catch (...) {
            id_to_str.pop_back();
            throw;
        }
        return id;
    }

    std::expected<InternId, InternTableError> InternTable::get_id(std::string_view s) const noexcept {
        if (const auto it = str_to_id.find(s); it != str_to_id.end()) {
            return it->second;
        }
        return std::unexpected(InternTableError::MissingId);
    }


    std::expected<std::string_view, InternTableError> InternTable::get_string(const InternId& id) const noexcept {
        /// The strings are held by pointer, so a view of one outlives the vector growing.
        if (id < id_to_str.size()) {
            return std::string_view{*id_to_str[id]};
        }
        return std::unexpected(InternTableError::MissingString);
    }


}
