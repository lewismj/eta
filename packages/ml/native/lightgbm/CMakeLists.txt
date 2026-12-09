cmake_minimum_required(VERSION 3.28)

project(eta_lightgbm LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

get_filename_component(ETA_REPO_ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(ETA_CORE_SRC_DIR "${ETA_REPO_ROOT_DIR}/eta/core/src")
set(ETA_CORE_LIBRARY "" CACHE FILEPATH
    "Path to prebuilt eta_core static library for standalone sidecar builds.")
set(ETA_STDLIB_DIR "${ETA_REPO_ROOT_DIR}/stdlib" CACHE PATH
    "Path to the Eta stdlib source directory.")
set(ETA_ETAI_EXECUTABLE "" CACHE FILEPATH
    "Path to etai, for the Eta smoke test of a standalone sidecar build (the top-level build uses its own etai).")

if(POLICY CMP0167)
    cmake_policy(SET CMP0167 OLD)
endif()

# LightGBM is always built from the pinned upstream sources and linked in
# statically, so every build has the same LightGBM.
include(cmake/FetchLightGBM.cmake)
eta_lightgbm_fetch()

find_package(Boost 1.88 REQUIRED)

function(eta_lightgbm_resolve_core_target out_target)
    if(TARGET eta_core)
        set(${out_target} eta_core PARENT_SCOPE)
        return()
    endif()

    if(NOT "${ETA_CORE_LIBRARY}" STREQUAL "" AND EXISTS "${ETA_CORE_LIBRARY}")
        if(NOT TARGET eta_core_imported)
            add_library(eta_core_imported UNKNOWN IMPORTED)
            set_target_properties(eta_core_imported PROPERTIES
                IMPORTED_LOCATION "${ETA_CORE_LIBRARY}"
            )
        endif()
        set(${out_target} eta_core_imported PARENT_SCOPE)
        return()
    endif()

    message(FATAL_ERROR
        "Could not resolve eta_core for eta_lightgbm. "
        "Build eta_core first or pass -DETA_CORE_LIBRARY=/abs/path/to/libeta_core.{a,lib}")
endfunction()

eta_lightgbm_resolve_core_target(ETA_LIGHTGBM_CORE_TARGET)

if(NOT TARGET _lightgbm)
    message(FATAL_ERROR "Fetching LightGBM did not define the _lightgbm target.")
endif()
set(ETA_LIGHTGBM_LIBRARY_TARGET _lightgbm)
set(ETA_LIGHTGBM_INCLUDE_DIR "${ETA_LIGHTGBM_SOURCE_DIR}/include")
if(NOT EXISTS "${ETA_LIGHTGBM_INCLUDE_DIR}/LightGBM/c_api.h")
    message(FATAL_ERROR "LightGBM headers not found: ${ETA_LIGHTGBM_INCLUDE_DIR}/LightGBM/c_api.h")
endif()

add_library(eta_lightgbm MODULE
    src/eta/lightgbm/lightgbm_extension.cpp
    src/eta/lightgbm/lightgbm_primitives.cpp
    src/eta/lightgbm/lightgbm_model.cpp
)

# Route the sidecar MODULE directly into the source-tree libs/ location that
# eta.toml declares, so cmake --install and cp -a pick it up without a
# separate staging copy step.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(_ETA_LIGHTGBM_ARCH_DIR "arm64")
else()
    set(_ETA_LIGHTGBM_ARCH_DIR "amd64")
endif()
set_target_properties(eta_lightgbm PROPERTIES
    OUTPUT_NAME eta_lightgbm
    CXX_SCAN_FOR_MODULES OFF
    LIBRARY_OUTPUT_DIRECTORY          "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_ETA_LIGHTGBM_ARCH_DIR}"
    RUNTIME_OUTPUT_DIRECTORY          "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_ETA_LIGHTGBM_ARCH_DIR}"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE  "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_ETA_LIGHTGBM_ARCH_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE  "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_ETA_LIGHTGBM_ARCH_DIR}"
    LIBRARY_OUTPUT_DIRECTORY_DEBUG    "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_ETA_LIGHTGBM_ARCH_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG    "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_ETA_LIGHTGBM_ARCH_DIR}"
)
target_compile_definitions(eta_lightgbm PRIVATE
    ETA_NATIVE_EXPORT_SYMBOLS=1
)
# LightGBM is linked in statically, so the sidecar can set LightGBM's
# (per-thread) log level itself before each call.
target_compile_definitions(eta_lightgbm PRIVATE ETA_LIGHTGBM_STATIC=1)
target_include_directories(eta_lightgbm PRIVATE
    ${ETA_CORE_SRC_DIR}
    ${ETA_LIGHTGBM_INCLUDE_DIR}
    ${Boost_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(eta_lightgbm PRIVATE
    ${ETA_LIGHTGBM_LIBRARY_TARGET}
    ${ETA_LIGHTGBM_CORE_TARGET}
)

# The host's target triple, as eta.toml's [[native.targets]] name it.
if(WIN32)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^[Aa][Rr][Mm]64|aarch64")
        set(ETA_LIGHTGBM_HOST_TRIPLE "aarch64-pc-windows-msvc")
    else()
        set(ETA_LIGHTGBM_HOST_TRIPLE "x86_64-pc-windows-msvc")
    endif()
elseif(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(ETA_LIGHTGBM_HOST_TRIPLE "aarch64-apple-darwin")
    else()
        set(ETA_LIGHTGBM_HOST_TRIPLE "x86_64-apple-darwin")
    endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(ETA_LIGHTGBM_HOST_TRIPLE "aarch64-unknown-linux-gnu")
else()
    set(ETA_LIGHTGBM_HOST_TRIPLE "x86_64-unknown-linux-gnu")
endif()

# Record the new library's SHA-256 in eta.toml after every link. The library
# is built straight into libs/<arch>/, and Eta checks this hash before it
# loads the sidecar, so a stale hash makes the first LightGBM call fail.
add_custom_command(TARGET eta_lightgbm POST_BUILD
    COMMAND ${CMAKE_COMMAND}
        -DPACKAGE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DSIDECAR_BINARY=$<TARGET_FILE:eta_lightgbm>
        -DHOST_TARGET_TRIPLE=${ETA_LIGHTGBM_HOST_TRIPLE}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageLightGBMSidecar.cmake
    VERBATIM
)

# Tests: always built and registered. The unit tests cover the model code;
# the Eta smoke test loads the sidecar through the host and calls its
# primitives, as a program does.
enable_testing()

add_executable(eta_lightgbm_unit_tests
    tests/unit/lightgbm_model_tests.cpp
    src/eta/lightgbm/lightgbm_model.cpp
)
set_target_properties(eta_lightgbm_unit_tests PROPERTIES
    CXX_SCAN_FOR_MODULES OFF
)
target_include_directories(eta_lightgbm_unit_tests PRIVATE
    ${ETA_CORE_SRC_DIR}
    ${ETA_LIGHTGBM_INCLUDE_DIR}
    ${Boost_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(eta_lightgbm_unit_tests PRIVATE
    ${ETA_LIGHTGBM_LIBRARY_TARGET}
)
target_compile_definitions(eta_lightgbm_unit_tests PRIVATE ETA_LIGHTGBM_STATIC=1)
add_test(NAME eta_lightgbm_unit_tests COMMAND eta_lightgbm_unit_tests)

# etai: the top-level build's own; a standalone sidecar build must name one.
if(TARGET etai)
    set(_eta_lightgbm_etai "$<TARGET_FILE:etai>")
else()
    if(ETA_ETAI_EXECUTABLE STREQUAL "" OR NOT EXISTS "${ETA_ETAI_EXECUTABLE}")
        message(FATAL_ERROR
            "A standalone eta_lightgbm build needs -DETA_ETAI_EXECUTABLE=<path to etai> "
            "for its Eta smoke test (got '${ETA_ETAI_EXECUTABLE}').")
    endif()
    set(_eta_lightgbm_etai "${ETA_ETAI_EXECUTABLE}")
endif()
if(NOT IS_DIRECTORY "${ETA_STDLIB_DIR}")
    message(FATAL_ERROR "ETA_STDLIB_DIR does not exist: ${ETA_STDLIB_DIR}")
endif()

add_test(
    NAME eta_lightgbm_eta_smoke
    COMMAND ${CMAKE_COMMAND}
        -DPACKAGE_SOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DFIXTURE_ROOT=${CMAKE_CURRENT_BINARY_DIR}/eta_fixture
        -DSIDECAR_BINARY=$<TARGET_FILE:eta_lightgbm>
        -DETA_ETAI_EXECUTABLE=${_eta_lightgbm_etai}
        -DETA_STDLIB_DIR=${ETA_STDLIB_DIR}
        -DHOST_TARGET_TRIPLE=${ETA_LIGHTGBM_HOST_TRIPLE}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/eta/run_lightgbm_eta_smoke.cmake
)
