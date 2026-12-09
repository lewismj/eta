#pragma once

#include <expected>
#include <string>

#include "eta/runtime/prof/archive.h"

namespace eta::runtime::prof {

/**
 * @brief Render a pprof payload (not implemented yet: returns an error).
 */
[[nodiscard]] std::expected<std::string, std::string> write_pprof_profile(
    const ArchiveSession& session);

} ///< namespace eta::runtime::prof

