#include "eta/runtime/prof/pprof.h"

namespace eta::runtime::prof {

std::expected<std::string, std::string> write_pprof_profile(const ArchiveSession& /*session*/) {
    return std::unexpected("pprof export is not implemented yet");
}

} ///< namespace eta::runtime::prof

