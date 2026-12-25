#include "eta/native/libtorch_runtime.h"

#include <cstdlib>
#include <mutex>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifndef ETA_LIBTORCH_VERSION
#error "ETA_LIBTORCH_VERSION must be defined (the libtorch version the sidecars build against)"
#endif

namespace eta::native::libtorch {

namespace {

#ifdef _WIN32
constexpr const char* kCudaLibrary = "torch_cuda.dll";
constexpr const char* kCoreLibraries[] = {"c10.dll", "torch_cpu.dll"};
constexpr const char* kTorchLibraries[] = {"torch_cuda.dll", "torch.dll"};
#else
constexpr const char* kCudaLibrary = "libtorch_cuda.so";
constexpr const char* kCoreLibraries[] = {"libc10.so", "libtorch_cpu.so"};
constexpr const char* kTorchLibraries[] = {"libtorch_cuda.so", "libtorch.so"};
#endif

std::optional<fs::path> home_dir() {
#ifdef _WIN32
    if (const char* p = std::getenv("USERPROFILE"); p && *p) return fs::path(p);
#else
    if (const char* p = std::getenv("HOME"); p && *p) return fs::path(p);
#endif
    return std::nullopt;
}

/// Whether a library of this name is loaded already, from anywhere.
bool loaded(const char* name) {
#ifdef _WIN32
    return GetModuleHandleA(name) != nullptr;
#else
    void* h = dlopen(name, RTLD_NOW | RTLD_NOLOAD);
    if (h) dlclose(h);
    return h != nullptr;
#endif
}

/// Loads @p name from @p dir by absolute path, its dependencies from the same directory.
bool load_from(const fs::path& dir, const char* name) {
    const fs::path path = dir / name;
#ifdef _WIN32
    return LoadLibraryExW(path.c_str(), nullptr,
                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) != nullptr;
#else
    /// RTLD_GLOBAL: a sidecar opened later finds these by soname instead of the bundle's copies.
    return dlopen(path.string().c_str(), RTLD_NOW | RTLD_GLOBAL) != nullptr;
#endif
}

bool use_cuda_libraries() {
    return requested_device() != "cpu" && nvidia_driver_present() && cuda_installed();
}

} ///< namespace

std::string_view version() { return ETA_LIBTORCH_VERSION; }

std::optional<fs::path> cuda_root() {
    auto home = home_dir();
    if (!home) return std::nullopt;
    return *home / ".eta" / "torch" / (std::string(version()) + "-cuda");
}

bool cuda_installed() {
    auto root = cuda_root();
    std::error_code ec;
    return root && fs::is_regular_file(*root / "lib" / kCudaLibrary, ec);
}

bool nvidia_driver_present() {
#ifdef _WIN32
    /// The driver installs nvcuda.dll in System32; look for it rather than run its initialisation.
    wchar_t system_dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(system_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    std::error_code ec;
    return fs::is_regular_file(fs::path(system_dir) / "nvcuda.dll", ec);
#else
    void* h = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (h) dlclose(h);
    return h != nullptr;
#endif
}

std::string requested_device() {
    const char* d = std::getenv("ETA_TORCH_DEVICE");
    return d ? std::string(d) : std::string();
}

bool cuda_libraries_loaded() { return loaded(kCudaLibrary); }

void prepare_for_sidecar(bool torch_sidecar) {
    static std::once_flag core_once, torch_once;
    static bool core_from_cuda = false;
    std::call_once(core_once, [] {
        if (!use_cuda_libraries()) return;
        /// Something linked libtorch itself (a test executable): leave it alone.
        for (const char* name : kCoreLibraries) {
            if (loaded(name)) return;
        }
        const fs::path lib = *cuda_root() / "lib";
        for (const char* name : kCoreLibraries) {
            if (!load_from(lib, name)) return;
        }
        core_from_cuda = true;
    });
    if (!torch_sidecar || !core_from_cuda) return;
    std::call_once(torch_once, [] {
        const fs::path lib = *cuda_root() / "lib";
        for (const char* name : kTorchLibraries) {
            if (!load_from(lib, name)) return;
        }
    });
}

std::string cpu_reason() {
    if (requested_device() == "cpu" || !nvidia_driver_present()) return {};
#ifdef _WIN32
    const std::string installer = "install.cmd -CudaOnly";
#else
    const std::string installer = "install.sh --cuda-only";
#endif
    if (!cuda_installed())
        return "std.torch: using the CPU; to use the NVIDIA GPU, run the Eta installer again with `" + installer
            + "` (downloads the CUDA build of libtorch " + std::string(version()) + " for your driver, 2 to 3 GB)";
    if (!cuda_libraries_loaded())
        return "std.torch: using the CPU; the CUDA libtorch in " + cuda_root()->string()
            + " did not load (run `" + installer + "` again to repair it)";
    return "std.torch: using the CPU; CUDA did not start. The libtorch in " + cuda_root()->string()
        + " is built for the CUDA version in its build-version file, which the driver must support"
        + " (nvidia-smi shows the driver's); after a driver change, run `" + installer + "` again";
}

} ///< namespace eta::native::libtorch
