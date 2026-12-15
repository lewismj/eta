# The Eta SDK: what a native sidecar package needs to build against an
# installed Eta release. eta_core (static), its headers, csv-parser (its one
# compiled dependency) and EtaConfig.cmake, which defines Eta::core.
#
# It is a separate install component, left out of the default install (the
# release bundle), because eta_core is large and only package authors need it:
#
#   cmake --install build-release --component eta_sdk --prefix <eta install>
#
# The build-release scripts package it as eta-sdk-<version>-<platform>.

include(CMakePackageConfigHelpers)

if(NOT TARGET eta_core)
    message(FATAL_ERROR "EtaSdk.cmake needs the eta_core target")
endif()
if(NOT TARGET csv)
    message(FATAL_ERROR "EtaSdk.cmake needs csv-parser's compiled csv target")
endif()

# The host's target triple, as eta.toml's [[native.targets]] name it.
if(WIN32)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^[Aa][Rr][Mm]64|aarch64")
        set(ETA_SDK_HOST_TRIPLE "aarch64-pc-windows-msvc")
    else()
        set(ETA_SDK_HOST_TRIPLE "x86_64-pc-windows-msvc")
    endif()
elseif(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(ETA_SDK_HOST_TRIPLE "aarch64-apple-darwin")
    else()
        set(ETA_SDK_HOST_TRIPLE "x86_64-apple-darwin")
    endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(ETA_SDK_HOST_TRIPLE "aarch64-unknown-linux-gnu")
else()
    set(ETA_SDK_HOST_TRIPLE "x86_64-unknown-linux-gnu")
endif()

set(ETA_SDK_VERSION "${CMAKE_PROJECT_VERSION}")
set(ETA_SDK_CORE_LIB "$<TARGET_FILE_NAME:eta_core>")
set(ETA_SDK_CSV_LIB "$<TARGET_FILE_NAME:csv>")
if(MSVC)
    set(ETA_SDK_COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
else()
    set(ETA_SDK_COMPILE_DEFINITIONS "")
endif()

set(_eta_sdk_dir "${CMAKE_BINARY_DIR}/eta_sdk")
# configure_file fills in the values; file(GENERATE) then resolves the
# library file names, which are generator expressions.
configure_file("${CMAKE_CURRENT_LIST_DIR}/EtaConfig.cmake.in"
               "${_eta_sdk_dir}/EtaConfig.cmake.genex" @ONLY)
file(GENERATE
     OUTPUT "${_eta_sdk_dir}/EtaConfig.cmake"
     INPUT "${_eta_sdk_dir}/EtaConfig.cmake.genex")

# A sidecar must be built against the core minor it runs with: 0.4.x only.
write_basic_package_version_file("${_eta_sdk_dir}/EtaConfigVersion.cmake"
    VERSION "${ETA_SDK_VERSION}"
    COMPATIBILITY SameMinorVersion)

install(FILES $<TARGET_FILE:eta_core> $<TARGET_FILE:csv>
    DESTINATION lib
    COMPONENT eta_sdk
    EXCLUDE_FROM_ALL)

# Every core header, so the SDK does not depend on which ones today's
# packages happen to include. Core's headers need only Boost from outside.
install(DIRECTORY "${ETA_REPO_ROOT_DIR}/eta/core/src/eta"
    DESTINATION include
    COMPONENT eta_sdk
    EXCLUDE_FROM_ALL
    FILES_MATCHING PATTERN "*.h")

install(FILES
        "${_eta_sdk_dir}/EtaConfig.cmake"
        "${_eta_sdk_dir}/EtaConfigVersion.cmake"
    DESTINATION lib/cmake/Eta
    COMPONENT eta_sdk
    EXCLUDE_FROM_ALL)
