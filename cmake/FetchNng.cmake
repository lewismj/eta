# ──────────────────────────────────────────────────────────────────────────
# FetchNng.cmake — Fetch nng (nanomsg-next-gen) and Mbed TLS via FetchContent
#
# Called by eta/CMakeLists.txt to fetch the required nng dependency.
# Downloads nng from GitHub and makes the `nng` target available.
#
# nng is a SHARED library on every platform. The host and each native sidecar
# use it, and a socket opened through one copy of nng is unknown to another.
#
# TLS between nodes uses nng's Mbed TLS engine. Mbed TLS 4.1 is an LTS branch,
# supported until March 2029 (see its BRANCHES.md). It is built static and
# position-independent, linked into the nng library only. The release tarball
# is used, not git: it carries the generated sources, so no Python is needed.
# ──────────────────────────────────────────────────────────────────────────

include(FetchContent)

FetchContent_Declare(
    mbedtls
    URL      https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2
    URL_HASH SHA256=392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    EXCLUDE_FROM_ALL
    SYSTEM
)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(TF_PSA_CRYPTO_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(_eta_old_BUILD_SHARED_LIBS_TLS "${BUILD_SHARED_LIBS}")
set(_eta_old_PIC "${CMAKE_POSITION_INDEPENDENT_CODE}")
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
FetchContent_MakeAvailable(mbedtls)
set(BUILD_SHARED_LIBS "${_eta_old_BUILD_SHARED_LIBS_TLS}")
set(CMAKE_POSITION_INDEPENDENT_CODE "${_eta_old_PIC}")

# On Windows/MSVC, nng's check_symbol_exists() calls fail because the
# cmake try-compile doesn't link kernel32.lib.  Pre-seed the cache
# variables so the checks are skipped — these APIs are guaranteed to
# exist on Vista+ / UCRT which we require.
if(WIN32 AND MSVC)
    set(NNG_HAVE_CONDVAR        1 CACHE INTERNAL "")
    set(NNG_HAVE_SNPRINTF       1 CACHE INTERNAL "")
    set(NNG_HAVE_TIMESPEC_GET   1 CACHE INTERNAL "")
endif()

FetchContent_Declare(
    nng
    GIT_REPOSITORY https://github.com/nanomsg/nng.git
    GIT_TAG        v2.1.0
    # EXCLUDE_FROM_ALL (CMake ≥ 3.28) suppresses nng's own install() rules
    # (which would otherwise drop headers into include/ and a CMake
    # config package into lib/cmake/nng/ in the release bundle).  We
    # only need the runtime library — the DLL is copied to bin/ via the
    # explicit install(FILES $<TARGET_FILE:nng> DESTINATION bin) rule
    # in eta/CMakeLists.txt on Windows.
    EXCLUDE_FROM_ALL
    SYSTEM
)

# Disable nng's own tests and tools — we only need the library.
set(NNG_TESTS OFF CACHE BOOL "" FORCE)
set(NNG_TOOLS OFF CACHE BOOL "" FORCE)
# TLS through the Mbed TLS above (nng uses the mbedtls target when it exists).
set(NNG_ENABLE_TLS ON CACHE BOOL "" FORCE)
set(NNG_TLS_ENGINE mbed CACHE STRING "" FORCE)

# Save/restore BUILD_SHARED_LIBS so we don't affect other FetchContent targets.
set(_eta_old_BUILD_SHARED_LIBS "${BUILD_SHARED_LIBS}")
set(BUILD_SHARED_LIBS ON)

FetchContent_MakeAvailable(nng)

set(BUILD_SHARED_LIBS "${_eta_old_BUILD_SHARED_LIBS}")

if(MSVC AND TARGET nng)
    # nng triggers C4022 in win_tcpconn.c on CancelIoEx calls.
    # Keep suppression local to third-party nng sources.
    target_compile_options(nng PRIVATE
        $<$<COMPILE_LANGUAGE:C>:/wd4022>)
endif()

message(STATUS "nng 2.1 and Mbed TLS 4.1 fetched — nng target available, with TLS")
