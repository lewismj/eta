cmake_minimum_required(VERSION 3.28)

project(eta VERSION 0.4.7 LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# The project does not use C++20 modules; disable dependency scanning globally.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Root-anchored source paths shared by eta subdirectories.
set(ETA_REPO_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(ETA_CMAKE_DIR "${ETA_REPO_ROOT_DIR}/cmake")
set(ETA_SOURCE_DIR "${ETA_REPO_ROOT_DIR}/eta")
set(ETA_STDLIB_SOURCE_DIR "${ETA_REPO_ROOT_DIR}/stdlib")
set(ETA_COOKBOOK_SOURCE_DIR "${ETA_REPO_ROOT_DIR}/cookbook")

# GitHub Actions release jobs package from `cmake --install` directly, so
# ensure the MSVC runtime DLLs are installed into bin/ for portable bundles.
if(WIN32)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION "bin")
    include(InstallRequiredSystemLibraries)
endif()

enable_testing()

# AddressSanitizer for local builds (not run in CI). Set before any target or
# FetchContent dependency is declared so the whole build is instrumented.
#   cmake -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DETA_ENABLE_ASAN=ON
option(ETA_ENABLE_ASAN "Build with AddressSanitizer" OFF)
if(ETA_ENABLE_ASAN)
    if(MSVC)
        # MSVC ASan is incompatible with /RTC* and incremental linking. Prebuilt
        # libtorch is release-runtime only, so prefer a Release/RelWithDebInfo
        # config here; torch_tests are already skipped in MSVC Debug.
        foreach(_flags CMAKE_C_FLAGS_DEBUG CMAKE_CXX_FLAGS_DEBUG)
            string(REGEX REPLACE "/RTC[1csu]*" "" ${_flags} "${${_flags}}")
        endforeach()
        add_compile_options(/fsanitize=address /Zi)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
    message(STATUS "AddressSanitizer enabled")
endif()

# ThreadSanitizer, for the actor tests in CI (Clang on Linux). Like ASan it
# instruments the whole build, nng included, so races inside it show too.
#   cmake -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DETA_ENABLE_TSAN=ON
option(ETA_ENABLE_TSAN "Build with ThreadSanitizer" OFF)
if(ETA_ENABLE_TSAN)
    if(MSVC)
        message(FATAL_ERROR "ETA_ENABLE_TSAN needs Clang or GCC; MSVC has no ThreadSanitizer")
    endif()
    if(ETA_ENABLE_ASAN)
        message(FATAL_ERROR "ETA_ENABLE_TSAN and ETA_ENABLE_ASAN cannot be used together")
    endif()
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
    message(STATUS "ThreadSanitizer enabled")
endif()

# Benchmark counters: instructions executed and objects allocated, read by
# eta_vm_bench. Off in every shipped build; a benchmark build turns it on:
#   cmake -B build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release -DETA_BENCH_COUNTERS=ON
option(ETA_BENCH_COUNTERS "Count VM instructions and heap allocations (benchmark builds only)" OFF)
if(ETA_BENCH_COUNTERS)
    add_compile_definitions(ETA_BENCH_COUNTERS=1)
    message(STATUS "Benchmark counters enabled")
endif()

include(cmake/FetchXeus.cmake)

add_subdirectory(eta)

# The Eta SDK (eta_core, headers, EtaConfig.cmake) for building sidecar
# packages, such as eta-packages, against an installed release. Its own
# install component: `cmake --install <build> --component eta_sdk`.
include(cmake/EtaSdk.cmake)

# VS Code extension (needs Node.js and npm, like the std.ui front end).
add_subdirectory(editors/vscode)

# Native packages (DuckDB, LightGBM, HTTP) live in eta-packages
# (github.com/lewismj/eta-packages) and build against the Eta SDK above.

# Install stdlib alongside binaries.
install(DIRECTORY stdlib/ DESTINATION stdlib
    FILES_MATCHING PATTERN "*.eta"
    PATTERN "native" EXCLUDE)
install(DIRECTORY "${CMAKE_BINARY_DIR}/stdlib/" DESTINATION stdlib
    OPTIONAL
    FILES_MATCHING PATTERN "*.etac"
)

# Install cookbook programs.
# Include source examples (*.eta), Jupyter notebooks (*.ipynb) and the
# accompanying READMEs/markdown so the release bundle ships a complete
# cookbook tree (the notebooks under cookbook/notebooks/ in particular
# are referenced from README.md / TLDR.md / docs/*).
install(DIRECTORY cookbook/ DESTINATION cookbook
    FILES_MATCHING
        PATTERN "*.eta"
        PATTERN "*.ipynb"
        PATTERN "*.md")

add_custom_target(eta_all)
foreach(_t IN ITEMS
    eta_core
    eta_cst
    eta_reader_bench
    eta_formatter
    eta_formatter_bench
    eta_linter
    eta
    etai
    eta_repl
    etac
    eta_log_sidecar
    eta_stats_sidecar
    eta_torch_sidecar
    eta_nng_sidecar
    eta_ui_sidecar
    eta_lsp
    eta_dap
    eta_jupyter
    eta_prof
    eta_stdlib_doc_registry
    eta_stdlib_etac
    eta_core_test
    eta_pkg_test
    eta_cli_test
    eta_test
    eta_qp_bench
    eta_prof_off_bench
    eta_ui_frontend
    eta_vsix
)
    # Every one is part of the release: a missing target is a build error,
    # not something to skip.
    if(NOT TARGET ${_t})
        message(FATAL_ERROR "eta_all: target ${_t} is not defined")
    endif()
    add_dependencies(eta_all ${_t})
endforeach()
