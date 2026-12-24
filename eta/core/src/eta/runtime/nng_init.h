#pragma once

/**
 * @file nng_init.h
 * @brief Initialise nng once per module, before any other nng call.
 *
 * nng 2 must be initialised before a socket, stream, aio or HTTP server is
 * made. The host and its sidecars share one nng library and each calls this
 * before its first use; nng counts the calls. There is no nng_fini: the
 * library stays up for the life of the process, as other modules share it.
 */

#include <mutex>

#include <nng/nng.h>

namespace eta::runtime {

/// 0, or the nng error from the first and only nng_init of this module.
inline int ensure_nng_initialized() {
    static std::once_flag once;
    static int result = 0;
    std::call_once(once, [] { result = nng_init(nullptr); });
    return result;
}

}  // namespace eta::runtime
