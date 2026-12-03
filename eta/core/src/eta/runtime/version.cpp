#include "eta/runtime/version.h"

#ifndef ETA_RUNTIME_VERSION
#error ETA_RUNTIME_VERSION must be defined by CMake
#endif

namespace eta::runtime {

const char* eta_runtime_version() noexcept { return ETA_RUNTIME_VERSION; }

} ///< namespace eta::runtime
