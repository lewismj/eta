#pragma once

/**
 * @file version.h
 * @brief The Eta release this runtime was built from, for `%eta-version`.
 *
 * The same string the distributed-node handshake announces: the project
 * version, or `git describe --tags --dirty` when the build has a checkout
 * (`v0.2.1-14-gabc1234-dirty`).
 */

namespace eta::runtime {

[[nodiscard]] const char* eta_runtime_version() noexcept;

} ///< namespace eta::runtime
