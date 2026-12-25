#pragma once

/**
 * @file libtorch_runtime.h
 * @brief Which libtorch a process uses: the bundled CPU one, or the CUDA one
 *        that the Eta installer downloads when asked (install.cmd -Cuda,
 *        install.sh --cuda). This only finds and loads it; it never downloads.
 *
 * Every stdlib sidecar is built once, against the CPU libtorch, and imports
 * libtorch's libraries by name. The CUDA build of the same libtorch version
 * has libraries of the same names, so whichever set is loaded first serves
 * every sidecar. The host loads the CUDA set first when it is installed and
 * an NVIDIA driver is present:
 *
 *  - before the first sidecar of any kind: the CUDA build's core libraries
 *    (c10, torch_cpu), no larger than the CPU ones, so a program that uses
 *    only std.stats pays nothing extra;
 *  - before the torch sidecar: torch_cuda and torch, which register the CUDA
 *    kernels.
 *
 * The torch sidecar (its own copy of this code) then asks libtorch whether
 * CUDA came up, and uses the reasons below to say why not.
 * ETA_TORCH_DEVICE=cpu skips all of it.
 */

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace eta::native::libtorch {

namespace fs = std::filesystem;

/// The libtorch version every sidecar is built against, e.g. "2.11.0".
[[nodiscard]] std::string_view version();

/// Where the installer puts the CUDA build of that version: ~/.eta/torch/<version>-cuda
/// (libraries in lib/). Which CUDA build (cu126, cu128, cu130) is the installer's
/// choice, from the driver; its build-version file says which.
[[nodiscard]] std::optional<fs::path> cuda_root();

/// Whether the CUDA libtorch is installed there (its torch_cuda library is present).
[[nodiscard]] bool cuda_installed();

/// Whether an NVIDIA driver is installed: nvcuda.dll in System32, or libcuda.so.1 loads.
[[nodiscard]] bool nvidia_driver_present();

/// ETA_TORCH_DEVICE: "cpu", "cuda", or empty when unset.
[[nodiscard]] std::string requested_device();

/// Whether the CUDA libtorch's torch_cuda library is loaded in this process.
[[nodiscard]] bool cuda_libraries_loaded();

/**
 * Host side, before loading a sidecar. Once per process, before the first
 * sidecar, loads the CUDA build's core libraries when it is installed, a
 * driver is present, ETA_TORCH_DEVICE is not "cpu" and no libtorch is loaded
 * yet (a second copy of libtorch in one process would break both). With
 * @p torch_sidecar, also loads torch_cuda and torch, once.
 */
void prepare_for_sidecar(bool torch_sidecar);

/**
 * Why std.torch runs on the CPU when CUDA is not up, for its one log line:
 * empty when there is nothing to fix (no driver, or ETA_TORCH_DEVICE=cpu).
 */
[[nodiscard]] std::string cpu_reason();

} ///< namespace eta::native::libtorch
