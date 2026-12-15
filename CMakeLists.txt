cmake_minimum_required(VERSION 3.28)

project(eta VERSION 0.4.0 LANGUAGES C CXX)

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

include(cmake/FetchXeus.cmake)

add_subdirectory(eta)

# The Eta SDK (eta_core, headers, EtaConfig.cmake) for building sidecar
# packages, such as eta-packages, against an installed release. Its own
# install component: `cmake --install <build> --component eta_sdk`.
include(cmake/EtaSdk.cmake)

# VS Code extension (needs Node.js and npm, like the std.ui front end).
add_subdirectory(editors/vscode)

set(ETA_LIGHTGBM_PACKAGE_DIR "${ETA_REPO_ROOT_DIR}/packages/ml/native/lightgbm")
set(ETA_DUCKDB_PACKAGE_DIR "${ETA_REPO_ROOT_DIR}/packages/db/native/duckdb")
set(ETA_HTTP_PACKAGE_DIR "${ETA_REPO_ROOT_DIR}/packages/net/native/http")

# The native sidecar packages (LightGBM, DuckDB, HTTP) are part of the core
# release: always built here, with their unit and Eta smoke tests, and each
# records its library's SHA-256 in its eta.toml after every link.
block()
    add_subdirectory("${ETA_LIGHTGBM_PACKAGE_DIR}" "packages/ml/native/lightgbm")
    add_subdirectory("${ETA_DUCKDB_PACKAGE_DIR}" "packages/db/native/duckdb")
    add_subdirectory("${ETA_HTTP_PACKAGE_DIR}" "packages/net/native/http")

    if(WIN32)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^[Aa][Rr][Mm]64|aarch64")
            set(ETA_PACKAGE_HOST_TRIPLE "aarch64-pc-windows-msvc")
        else()
            set(ETA_PACKAGE_HOST_TRIPLE "x86_64-pc-windows-msvc")
        endif()
    elseif(APPLE)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
            set(ETA_PACKAGE_HOST_TRIPLE "aarch64-apple-darwin")
        else()
            set(ETA_PACKAGE_HOST_TRIPLE "x86_64-apple-darwin")
        endif()
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        set(ETA_PACKAGE_HOST_TRIPLE "aarch64-unknown-linux-gnu")
    else()
        set(ETA_PACKAGE_HOST_TRIPLE "x86_64-unknown-linux-gnu")
    endif()

    set(ETA_PACKAGE_STAGE_SUPPORTED_TRIPLE FALSE)
    if(ETA_PACKAGE_HOST_TRIPLE STREQUAL "x86_64-pc-windows-msvc"
       OR ETA_PACKAGE_HOST_TRIPLE STREQUAL "x86_64-unknown-linux-gnu"
       OR ETA_PACKAGE_HOST_TRIPLE STREQUAL "aarch64-unknown-linux-gnu"
       OR ETA_PACKAGE_HOST_TRIPLE STREQUAL "x86_64-apple-darwin"
       OR ETA_PACKAGE_HOST_TRIPLE STREQUAL "aarch64-apple-darwin")
        set(ETA_PACKAGE_STAGE_SUPPORTED_TRIPLE TRUE)
    endif()

    if(ETA_PACKAGE_STAGE_SUPPORTED_TRIPLE)
        add_custom_target(eta_stage_native_packages
            COMMAND "${CMAKE_COMMAND}"
                -DPACKAGE_ROOT=${ETA_LIGHTGBM_PACKAGE_DIR}
                -DSIDECAR_BINARY=$<TARGET_FILE:eta_lightgbm>
                -DHOST_TARGET_TRIPLE=${ETA_PACKAGE_HOST_TRIPLE}
                -P "${ETA_LIGHTGBM_PACKAGE_DIR}/cmake/StageLightGBMSidecar.cmake"
            COMMAND "${CMAKE_COMMAND}"
                -DPACKAGE_ROOT=${ETA_DUCKDB_PACKAGE_DIR}
                -DSIDECAR_BINARY=$<TARGET_FILE:eta_duckdb>
                -DHOST_TARGET_TRIPLE=${ETA_PACKAGE_HOST_TRIPLE}
                -P "${ETA_DUCKDB_PACKAGE_DIR}/cmake/StageDuckDBSidecar.cmake"
            COMMAND "${CMAKE_COMMAND}"
                -DPACKAGE_ROOT=${ETA_HTTP_PACKAGE_DIR}
                -DSIDECAR_BINARY=$<TARGET_FILE:eta_http>
                -DHOST_TARGET_TRIPLE=${ETA_PACKAGE_HOST_TRIPLE}
                -P "${ETA_HTTP_PACKAGE_DIR}/cmake/StageHttpSidecar.cmake"
            DEPENDS eta_lightgbm eta_duckdb eta_http
            COMMENT "Stage package sidecars and refresh host sha256 entries"
            VERBATIM
        )
    else()
        message(FATAL_ERROR
            "Package sidecar staging does not support host triple ${ETA_PACKAGE_HOST_TRIPLE}")
    endif()
endblock()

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

# Install package-managed sidecars and Eta wrapper modules.
install(FILES
    "${ETA_LIGHTGBM_PACKAGE_DIR}/eta.toml"
    "${ETA_LIGHTGBM_PACKAGE_DIR}/README.md"
    DESTINATION "packages/ml/native/lightgbm")
install(DIRECTORY "${ETA_LIGHTGBM_PACKAGE_DIR}/src/"
    DESTINATION "packages/ml/native/lightgbm/src"
    FILES_MATCHING PATTERN "*.eta")
install(DIRECTORY "${ETA_LIGHTGBM_PACKAGE_DIR}/libs/"
    DESTINATION "packages/ml/native/lightgbm/libs"
    OPTIONAL
    FILES_MATCHING
        PATTERN "*.dll"
        PATTERN "*.so"
        PATTERN "*.dylib")

install(FILES
    "${ETA_DUCKDB_PACKAGE_DIR}/eta.toml"
    "${ETA_DUCKDB_PACKAGE_DIR}/README.md"
    DESTINATION "packages/db/native/duckdb")
install(DIRECTORY "${ETA_DUCKDB_PACKAGE_DIR}/src/"
    DESTINATION "packages/db/native/duckdb/src"
    FILES_MATCHING PATTERN "*.eta")
install(DIRECTORY "${ETA_DUCKDB_PACKAGE_DIR}/libs/"
    DESTINATION "packages/db/native/duckdb/libs"
    OPTIONAL
    FILES_MATCHING
        PATTERN "*.dll"
        PATTERN "*.so"
        PATTERN "*.dylib")

install(FILES
    "${ETA_HTTP_PACKAGE_DIR}/eta.toml"
    "${ETA_HTTP_PACKAGE_DIR}/README.md"
    DESTINATION "packages/net/native/http")
install(DIRECTORY "${ETA_HTTP_PACKAGE_DIR}/src/"
    DESTINATION "packages/net/native/http/src"
    FILES_MATCHING PATTERN "*.eta")
install(DIRECTORY "${ETA_HTTP_PACKAGE_DIR}/libs/"
    DESTINATION "packages/net/native/http/libs"
    OPTIONAL
    FILES_MATCHING
        PATTERN "*.dll"
        PATTERN "*.so"
        PATTERN "*.dylib")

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
    eta_lightgbm
    eta_lightgbm_unit_tests
    eta_duckdb
    eta_duckdb_unit_tests
    eta_http
    eta_http_unit_tests
    eta_stage_native_packages
)
    # Every one is part of the release: a missing target is a build error,
    # not something to skip.
    if(NOT TARGET ${_t})
        message(FATAL_ERROR "eta_all: target ${_t} is not defined")
    endif()
    add_dependencies(eta_all ${_t})
endforeach()
