project(eta)

set(ETA_CMAKE_MODULE_DIR "${ETA_CMAKE_DIR}")
set(ETA_LAYOUT_ROOT_DIR "${ETA_SOURCE_DIR}")

set(ETA_CORE_DIR "${ETA_LAYOUT_ROOT_DIR}/core")
set(ETA_STDLIB_NATIVE_DIR "${ETA_REPO_ROOT_DIR}/packages/stdlib/native")
set(ETA_STDLIB_NATIVE_TORCH_SRC_DIR "${ETA_STDLIB_NATIVE_DIR}/torch/src")
set(ETA_STDLIB_NATIVE_NNG_SRC_DIR "${ETA_STDLIB_NATIVE_DIR}/nng/src")
set(ETA_STDLIB_NATIVE_STATS_SRC_DIR "${ETA_STDLIB_NATIVE_DIR}/stats/src")
set(ETA_STDLIB_NATIVE_LOG_SRC_DIR "${ETA_STDLIB_NATIVE_DIR}/log/src")
set(ETA_STDLIB_NATIVE_UI_SRC_DIR "${ETA_STDLIB_NATIVE_DIR}/ui/src")
set(ETA_INTERPRETER_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/interpreter")
set(ETA_COMPILER_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/compiler")
set(ETA_CLI_DIR "${ETA_LAYOUT_ROOT_DIR}/cli")
set(ETA_LSP_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/lsp")
set(ETA_DAP_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/dap")
set(ETA_JUPYTER_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/jupyter")
set(ETA_PROF_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/prof")
set(ETA_TEST_DIR "${ETA_LAYOUT_ROOT_DIR}/qa/test")
set(ETA_PKG_TEST_DIR "${ETA_LAYOUT_ROOT_DIR}/qa/pkg_test")
set(ETA_CLI_TEST_DIR "${ETA_LAYOUT_ROOT_DIR}/qa/cli_test")
set(ETA_TEST_RUNNER_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/test_runner")
set(ETA_BENCH_DIR "${ETA_LAYOUT_ROOT_DIR}/qa/bench")
set(ETA_FUZZ_DIR "${ETA_LAYOUT_ROOT_DIR}/qa/fuzz")

set(ETA_SESSION_SRC_DIR "${ETA_LAYOUT_ROOT_DIR}/session/src")
set(ETA_INTERPRETER_SRC_DIR "${ETA_INTERPRETER_DIR}/src")
set(ETA_DAP_SRC_DIR "${ETA_DAP_DIR}/src")
set(ETA_LSP_SRC_DIR "${ETA_LSP_DIR}/src")
set(ETA_JUPYTER_SRC_DIR "${ETA_JUPYTER_DIR}/src")
set(ETA_STDLIB_RUNTIME_DIR "${CMAKE_BINARY_DIR}/stdlib")
set(ETA_STDLIB_BUILD_SCRIPT "${ETA_REPO_ROOT_DIR}/scripts/build_stdlib_etac.py")
set(ETA_STDLIB_DOC_BUILD_SCRIPT "${ETA_REPO_ROOT_DIR}/scripts/build_stdlib_docs.py")
set(ETA_GENERATED_INCLUDE_DIR "${CMAKE_BINARY_DIR}/generated")
set(ETA_STDLIB_DOC_REGISTRY_INC
    "${ETA_GENERATED_INCLUDE_DIR}/eta/docs/generated/stdlib_docs.inc")

# Clean legacy test output path from pre-qa/test layout so stale binaries
# cannot shadow the active eta_core_test target.
file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/eta/test")


# Specify dependencies.
if(POLICY CMP0167)
    # Boost config/bjam/vcpkg is generally a mess,
    # until Boost gets rid of bjam, set this policy
    # to OLD.
    cmake_policy(SET CMP0167 OLD)
endif()

# stacktrace_windbg gives rich symbols on Windows; stacktrace_basic is the
# portable fallback on Linux/macOS (addresses only unless addr2line is present).
find_package(Boost 1.88 REQUIRED COMPONENTS unit_test_framework)
if(NOT Boost_FOUND)
    message(FATAL_ERROR "Boost not found.")
endif()
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
find_package(CMakeTools)

option(ETA_PROF_PPROF "Enable experimental pprof export support for profiling" OFF)
if(ETA_PROF_PPROF)
    add_compile_definitions(ETA_PROF_PPROF=1)
endif()

# ── libtorch (always required) ────────────────────────────────────────────
set(ETA_TORCH_BACKEND "cpu" CACHE STRING
    "libtorch backend for auto-download: cpu, cu126, cu128, or cu130")
set(ETA_LIBTORCH_VER "2.11.0" CACHE STRING
    "libtorch version for auto-download fallback")

find_package(Torch QUIET)
if(Torch_FOUND)
    message(STATUS "libtorch found — enabling native sidecar runtime support")
else()
    message(STATUS "libtorch not found locally — attempting auto-download (backend=${ETA_TORCH_BACKEND})")
    include("${ETA_CMAKE_MODULE_DIR}/FetchLibtorch.cmake")
    find_package(Torch REQUIRED)
    message(STATUS "libtorch auto-downloaded — enabling native sidecar runtime support (backend=${ETA_TORCH_BACKEND})")
endif()

# ── Utility: copy libtorch DLLs next to a target (Windows only) ──────
# Defined here (parent scope) so all subdirectories can call it.
# Usage: eta_copy_torch_dlls(<target>)
function(eta_copy_torch_dlls target)
    if(WIN32 AND TORCH_INSTALL_PREFIX)
        file(GLOB _torch_dlls "${TORCH_INSTALL_PREFIX}/lib/*.dll")
        foreach(dll IN LISTS _torch_dlls)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${dll}"
                    $<TARGET_FILE_DIR:${target}>
            )
        endforeach()
        list(LENGTH _torch_dlls _n)
        if(_n GREATER 0)
            message(STATUS "Will copy ${_n} libtorch DLL(s) to ${target} output dir")
        endif()
    endif()
endfunction()

# ── nng (always required) ─────────────────────────────────────────────────
message(STATUS "Fetching nng (nanomsg-next-gen) v1.11 ...")
include("${ETA_CMAKE_MODULE_DIR}/FetchNng.cmake")
message(STATUS "Fetching spdlog 1.17.0 ...")
include("${ETA_CMAKE_MODULE_DIR}/FetchSpdlog.cmake")
if(NOT TARGET spdlog::spdlog)
    message(FATAL_ERROR "spdlog fetch FAILED - spdlog::spdlog target missing")
endif()
if(NOT TARGET nng)
    message(FATAL_ERROR "nng fetch FAILED — nng is a required dependency")
endif()

# ── Eigen (always required for stats primitives) ──────────────────────────
message(STATUS "Fetching Eigen 5.0.0 (header-only) ...")
include("${ETA_CMAKE_MODULE_DIR}/FetchEigen.cmake")
message(STATUS "Fetching csv-parser 4.0.0 ...")
include("${ETA_CMAKE_MODULE_DIR}/FetchCsvParser.cmake")
if(NOT TARGET csv::parser)
    message(FATAL_ERROR "csv-parser fetch FAILED - csv::parser target missing")
endif()
if(NOT TARGET Eigen3::Eigen)
    message(FATAL_ERROR "Eigen fetch FAILED — Eigen is a required dependency")
endif()

# ── Utility: copy nng DLL next to a target (Windows only) ────────────
# On Windows, nng is built as a shared library; the DLL must sit beside
# each executable.  On Linux/macOS nng is static — this is a no-op.
# Usage: eta_copy_nng_dlls(<target>)
function(eta_copy_nng_dlls target)
    if(WIN32 AND TARGET nng)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:nng>
                $<TARGET_FILE_DIR:${target}>
            COMMENT "Copying nng DLL to ${target} output dir"
        )
    endif()
endfunction()

function(eta_spdlog_target out_var)
    if(TARGET spdlog)
        set(${out_var} spdlog PARENT_SCOPE)
    elseif(TARGET spdlog::spdlog)
        set(${out_var} spdlog::spdlog PARENT_SCOPE)
    else()
        set(${out_var} "" PARENT_SCOPE)
    endif()
endfunction()

function(eta_copy_log_dlls target)
    eta_spdlog_target(_eta_spdlog_target)
    if(WIN32 AND _eta_spdlog_target)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:${_eta_spdlog_target}>
                $<TARGET_FILE_DIR:${target}>
            COMMENT "Copying spdlog DLL to ${target} output dir"
        )
    endif()
endfunction()

function(eta_link_sidecar_builtin_runtime target)
    target_include_directories(${target} PRIVATE
        ${ETA_SESSION_SRC_DIR}
        ${ETA_STDLIB_NATIVE_TORCH_SRC_DIR}
        ${ETA_STDLIB_NATIVE_NNG_SRC_DIR}
        ${ETA_STDLIB_NATIVE_STATS_SRC_DIR}
        ${ETA_STDLIB_NATIVE_LOG_SRC_DIR}
        ${ETA_STDLIB_NATIVE_UI_SRC_DIR}
    )

    target_include_directories(${target} SYSTEM PRIVATE
        ${TORCH_INCLUDE_DIRS}
    )

    target_link_libraries(${target} PRIVATE
        ${TORCH_LIBRARIES}
        nng
        Eigen3::Eigen
    )

    eta_spdlog_target(_eta_spdlog_target)
    if(_eta_spdlog_target)
        target_link_libraries(${target} PRIVATE ${_eta_spdlog_target})
    endif()

    if(TORCH_CXX_FLAGS)
        target_compile_options(${target} PRIVATE ${TORCH_CXX_FLAGS})
    endif()

    if(MSVC)
        target_compile_options(${target} PRIVATE
            /wd4127
            /wd4244
            /wd4267
        )
    endif()

    # Linux sidecars are dlopen'd MODULE libraries that resolve eta_core
    # references from the host process; executable hosts must export symbols.
    if(UNIX AND NOT APPLE)
        get_target_property(_eta_target_type ${target} TYPE)
        if(_eta_target_type STREQUAL "EXECUTABLE")
            target_link_options(${target} PRIVATE -rdynamic)
        endif()
    endif()
endfunction()

# On Linux/macOS, set RPATH so installed binaries find libtorch in ../lib.
# Must be set before add_subdirectory() so it applies to all executable targets.
if(NOT WIN32)
    set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib")
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()

# Runtime core.
add_subdirectory("${ETA_CORE_DIR}" core)

if(WIN32)
    set(ETA_STDLIB_NATIVE_ARTIFACT_SUBDIR "native/windows-x64")
elseif(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(ETA_STDLIB_NATIVE_ARTIFACT_SUBDIR "native/macos-arm64")
    else()
        set(ETA_STDLIB_NATIVE_ARTIFACT_SUBDIR "native/macos-x64")
    endif()
else()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(ETA_STDLIB_NATIVE_ARTIFACT_SUBDIR "native/linux-arm64")
    else()
        set(ETA_STDLIB_NATIVE_ARTIFACT_SUBDIR "native/linux-x64")
    endif()
endif()

set(ETA_LINTER_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/linter")

function(eta_add_stdlib_native_sidecar target_name output_name package_dir)
    set(_eta_stdlib_package_root "${ETA_STDLIB_NATIVE_DIR}/${package_dir}")
    set(_eta_stdlib_artifact_dir
        "${_eta_stdlib_package_root}/${ETA_STDLIB_NATIVE_ARTIFACT_SUBDIR}")
    set(_eta_legacy_artifact_dir "${CMAKE_BINARY_DIR}/eta")

    add_library(${target_name} MODULE
        ${ETA_CORE_DIR}/src/eta/native/stdlib_sidecar_extension.cpp
    )
    set_target_properties(${target_name} PROPERTIES
        CXX_SCAN_FOR_MODULES OFF
        OUTPUT_NAME ${output_name}
        # Keep stdlib sidecar outputs in package layout so eta_all produces a
        # copyable packages/ tree without extra install-time staging.
        LIBRARY_OUTPUT_DIRECTORY          "${_eta_stdlib_artifact_dir}"
        RUNTIME_OUTPUT_DIRECTORY          "${_eta_stdlib_artifact_dir}"
        ARCHIVE_OUTPUT_DIRECTORY          "${_eta_stdlib_artifact_dir}"
        LIBRARY_OUTPUT_DIRECTORY_RELEASE  "${_eta_stdlib_artifact_dir}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE  "${_eta_stdlib_artifact_dir}"
        ARCHIVE_OUTPUT_DIRECTORY_RELEASE  "${_eta_stdlib_artifact_dir}"
        LIBRARY_OUTPUT_DIRECTORY_DEBUG    "${_eta_stdlib_artifact_dir}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG    "${_eta_stdlib_artifact_dir}"
        ARCHIVE_OUTPUT_DIRECTORY_DEBUG    "${_eta_stdlib_artifact_dir}"
    )
    target_include_directories(${target_name} PRIVATE
        ${ETA_CORE_DIR}/src
        ${Boost_INCLUDE_DIRS}
    )
    if(WIN32 OR APPLE)
        target_link_libraries(${target_name} PRIVATE eta_core)
    else()
        target_link_options(${target_name} PRIVATE
            -Wl,--allow-shlib-undefined
        )
    endif()
    eta_link_sidecar_builtin_runtime(${target_name})
    target_compile_definitions(${target_name} PRIVATE
        ETA_NATIVE_EXPORT_SYMBOLS=1
    )
    # Remove stale legacy outputs from older build layouts so incremental
    # builds do not leave duplicate sidecar artifacts in out/<cfg>/eta/.
    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "${_eta_stdlib_artifact_dir}/${output_name}.exp"
            "${_eta_legacy_artifact_dir}/${output_name}.dll"
            "${_eta_legacy_artifact_dir}/${output_name}.lib"
            "${_eta_legacy_artifact_dir}/${output_name}.exp"
            "${_eta_legacy_artifact_dir}/lib${output_name}.so"
            "${_eta_legacy_artifact_dir}/lib${output_name}.dylib"
        VERBATIM
    )
endfunction()

eta_add_stdlib_native_sidecar(eta_log_sidecar eta_log log)
eta_add_stdlib_native_sidecar(eta_stats_sidecar eta_stats stats)
eta_add_stdlib_native_sidecar(eta_torch_sidecar eta_torch torch)
eta_add_stdlib_native_sidecar(eta_nng_sidecar eta_nng nng)
eta_add_stdlib_native_sidecar(eta_ui_sidecar eta_ui ui)

# std.ui standalone window (`etai app.eta --ui window`): Windows only, a Win32
# window hosting Microsoft Edge WebView2 (runtime ships with Windows 10/11).
# Only the WebView2 SDK is fetched (headers + static loader, so there is no
# loader DLL to ship). Elsewhere `--ui window` falls back to the browser.
if(WIN32 AND MSVC)
    set(_eta_ui_window_default ON)
else()
    set(_eta_ui_window_default OFF)
endif()
option(ETA_UI_WINDOW "Build the native std.ui window (WebView2, Windows only)" ${_eta_ui_window_default})
if(ETA_UI_WINDOW AND NOT (WIN32 AND MSVC))
    message(WARNING "ETA_UI_WINDOW needs Windows with MSVC; disabling it")
    set(ETA_UI_WINDOW OFF CACHE BOOL "" FORCE)
endif()
if(ETA_UI_WINDOW)
    include(FetchContent)
    set(ETA_WEBVIEW2_SDK_VERSION "1.0.4314.35" CACHE STRING "Microsoft.Web.WebView2 NuGet SDK version")
    FetchContent_Declare(
        microsoft_web_webview2
        URL      "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${ETA_WEBVIEW2_SDK_VERSION}/microsoft.web.webview2.${ETA_WEBVIEW2_SDK_VERSION}.nupkg"
        URL_HASH SHA256=90778deb1b77e36292828b4b5833c9255c27533f40e0ddd55891ae718944edc4
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        DOWNLOAD_NAME "microsoft.web.webview2.${ETA_WEBVIEW2_SDK_VERSION}.zip"
    )
    FetchContent_MakeAvailable(microsoft_web_webview2)
    set(_eta_wv2 "${microsoft_web_webview2_SOURCE_DIR}/build/native")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
        set(_eta_wv2_arch arm64)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(_eta_wv2_arch x64)
    else()
        set(_eta_wv2_arch x86)
    endif()
    target_sources(eta_ui_sidecar PRIVATE "${ETA_STDLIB_NATIVE_UI_SRC_DIR}/eta/ui/ui_window.cpp")
    target_include_directories(eta_ui_sidecar SYSTEM PRIVATE "${_eta_wv2}/include")
    target_link_libraries(eta_ui_sidecar PRIVATE
        "${_eta_wv2}/${_eta_wv2_arch}/WebView2LoaderStatic.lib"
        advapi32 ole32 shell32 shlwapi user32 version)
    target_compile_definitions(eta_ui_sidecar PRIVATE ETA_UI_HAS_WINDOW=1 _WIN32_WINNT=0x0A00)
endif()

# std.ui demo package: the wrong-way-risk explorer compiled to .etac with
# one-click launchers (demo/wwr). `cmake --build <dir> --target eta_ui_demo`;
# also installed with releases under <prefix>/demo/wwr.
set(ETA_UI_DEMO_SRC "${ETA_REPO_ROOT_DIR}/cookbook/ui/wwr")
set(ETA_UI_DEMO_OUT "${CMAKE_BINARY_DIR}/demo/wwr")
set(ETA_UI_DEMO_TEMPLATES "${ETA_LAYOUT_ROOT_DIR}/tools/ui/demo")
add_custom_command(
    OUTPUT "${ETA_UI_DEMO_OUT}/wwr.etac" "${ETA_UI_DEMO_OUT}/wwr-model.etac"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ETA_UI_DEMO_OUT}"
    COMMAND $<TARGET_FILE:etac> --path "${ETA_STDLIB_SOURCE_DIR}" -O --no-debug
            "${ETA_UI_DEMO_SRC}/wwr-model.eta" -o "${ETA_UI_DEMO_OUT}/wwr-model.etac"
    COMMAND $<TARGET_FILE:etac> --path "${ETA_STDLIB_SOURCE_DIR}" -O --no-debug
            "${ETA_UI_DEMO_SRC}/wwr.eta" -o "${ETA_UI_DEMO_OUT}/wwr.etac"
    WORKING_DIRECTORY "${ETA_UI_DEMO_SRC}"
    DEPENDS etac eta_stdlib_etac eta_ui_sidecar
            "${ETA_UI_DEMO_SRC}/wwr.eta" "${ETA_UI_DEMO_SRC}/wwr-model.eta"
    COMMENT "Compiling the std.ui wrong-way-risk demo"
    VERBATIM)
set(DEMO_TITLE "Eta - Wrong-way risk explorer")
set(DEMO_MAIN "wwr.etac")
set(ETA_STDLIB_BUILD_DIR "${ETA_STDLIB_SOURCE_DIR}")
if(WIN32)
    file(TO_NATIVE_PATH "${ETA_STDLIB_SOURCE_DIR}" ETA_STDLIB_BUILD_DIR)
endif()
set(_eta_demo_launchers)
foreach(_cfg_ext IN ITEMS cmd sh)
    set(_eta_demo_name "Run WWR Demo.${_cfg_ext}")
    if(_cfg_ext STREQUAL "sh")
        set(_eta_demo_name "run-wwr-demo.sh")
    endif()
    # The etai path differs per generator configuration, so generate at build time.
    set(ETAI_BUILD_PATH "$<TARGET_FILE:etai>")
    configure_file("${ETA_UI_DEMO_TEMPLATES}/run-demo.${_cfg_ext}.in"
                   "${CMAKE_BINARY_DIR}/demo-templates/${_eta_demo_name}.in" @ONLY)
    file(GENERATE OUTPUT "${ETA_UI_DEMO_OUT}/${_eta_demo_name}"
                  INPUT "${CMAKE_BINARY_DIR}/demo-templates/${_eta_demo_name}.in")
    list(APPEND _eta_demo_launchers "${ETA_UI_DEMO_OUT}/${_eta_demo_name}")
endforeach()
add_custom_target(eta_ui_demo ALL DEPENDS "${ETA_UI_DEMO_OUT}/wwr.etac" "${ETA_UI_DEMO_OUT}/wwr-model.etac")
install(DIRECTORY "${CMAKE_BINARY_DIR}/demo/" DESTINATION demo OPTIONAL
        PATTERN "*.sh" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

# std.ui front end: a Vite/TypeScript bundle written into the eta-ui sidecar
# package (packages/stdlib/native/ui/web) so it ships with the runtime.
# Needs Node.js + npm at build time only; nothing JS-related runs at run time.
option(ETA_BUILD_UI_FRONTEND "Build the std.ui front-end bundle with npm" ON)
set(ETA_UI_FRONTEND_DIR "${ETA_LAYOUT_ROOT_DIR}/tools/ui/frontend")
if(ETA_BUILD_UI_FRONTEND)
    find_program(ETA_NPM_EXECUTABLE NAMES npm.cmd npm)
    if(ETA_NPM_EXECUTABLE)
        file(GLOB_RECURSE ETA_UI_FRONTEND_SOURCES CONFIGURE_DEPENDS
            "${ETA_UI_FRONTEND_DIR}/src/*"
            "${ETA_UI_FRONTEND_DIR}/index.html")
        set(ETA_UI_FRONTEND_DEPS_STAMP "${CMAKE_BINARY_DIR}/eta_ui_frontend_deps.stamp")
        set(ETA_UI_FRONTEND_STAMP "${CMAKE_BINARY_DIR}/eta_ui_frontend.stamp")
        add_custom_command(
            OUTPUT "${ETA_UI_FRONTEND_DEPS_STAMP}"
            COMMAND "${ETA_NPM_EXECUTABLE}" ci --no-audit --no-fund
            COMMAND ${CMAKE_COMMAND} -E touch "${ETA_UI_FRONTEND_DEPS_STAMP}"
            WORKING_DIRECTORY "${ETA_UI_FRONTEND_DIR}"
            DEPENDS "${ETA_UI_FRONTEND_DIR}/package.json" "${ETA_UI_FRONTEND_DIR}/package-lock.json"
            COMMENT "Installing std.ui front-end dependencies (npm ci)"
            VERBATIM)
        add_custom_command(
            OUTPUT "${ETA_UI_FRONTEND_STAMP}"
            COMMAND "${ETA_NPM_EXECUTABLE}" run build
            COMMAND ${CMAKE_COMMAND} -E touch "${ETA_UI_FRONTEND_STAMP}"
            WORKING_DIRECTORY "${ETA_UI_FRONTEND_DIR}"
            DEPENDS "${ETA_UI_FRONTEND_DEPS_STAMP}" ${ETA_UI_FRONTEND_SOURCES}
                    "${ETA_UI_FRONTEND_DIR}/vite.config.ts"
            COMMENT "Building std.ui front-end bundle"
            VERBATIM)
        add_custom_target(eta_ui_frontend ALL DEPENDS "${ETA_UI_FRONTEND_STAMP}")
        add_dependencies(eta_ui_sidecar eta_ui_frontend)
        # Front-end unit tests (Vitest) and screenshot tests (Playwright,
        # installed Microsoft Edge, label "visual": ctest -L visual).
        add_test(NAME eta_ui_frontend_unit_tests
                 COMMAND "${ETA_NPM_EXECUTABLE}" run test
                 WORKING_DIRECTORY "${ETA_UI_FRONTEND_DIR}")
        add_test(NAME eta_ui_visual_tests
                 COMMAND "${ETA_NPM_EXECUTABLE}" run test:visual
                 WORKING_DIRECTORY "${ETA_UI_FRONTEND_DIR}")
        set_tests_properties(eta_ui_visual_tests PROPERTIES LABELS "visual")
    else()
        message(WARNING "npm not found: the std.ui front end will not be built. "
                        "Install Node.js or set -DETA_BUILD_UI_FRONTEND=OFF.")
    endif()
endif()

# User-facing tools and protocol servers.
add_subdirectory("${ETA_INTERPRETER_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/interpreter")
add_subdirectory("${ETA_COMPILER_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/compiler")
add_subdirectory("${ETA_PROF_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/prof")
add_subdirectory("${ETA_CLI_DIR}" "${CMAKE_BINARY_DIR}/eta/cli")
# The shared CST, linter and formatter libraries are declared before the LSP so
# that eta_lsp can link eta_linter_lib and eta_format_lib directly (§8.2).
add_subdirectory("tools/shared" "${CMAKE_BINARY_DIR}/eta/tools/shared")
add_subdirectory("${ETA_LINTER_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/linter")
add_subdirectory("tools/formatter" "${CMAKE_BINARY_DIR}/eta/tools/formatter")
add_subdirectory("${ETA_LSP_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/lsp")
add_subdirectory("${ETA_DAP_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/dap")
add_subdirectory("${ETA_JUPYTER_DIR}" "${CMAKE_BINARY_DIR}/eta/tools/jupyter")

# Quality and performance targets.
add_test(NAME eta_lint_rule_schema
    COMMAND ${Python3_EXECUTABLE} "${ETA_REPO_ROOT_DIR}/scripts/check_lint_rule_specs.py")
add_test(NAME eta_lint_rule_schema_tests
    COMMAND ${Python3_EXECUTABLE} "${ETA_REPO_ROOT_DIR}/scripts/tests/test_lint_rule_specs.py")
add_test(NAME eta_tooling_diagnostic_inventory
    COMMAND ${Python3_EXECUTABLE} "${ETA_REPO_ROOT_DIR}/scripts/tooling_diagnostic_inventory.py")
add_test(NAME eta_tooling_benchmark_manifest
    COMMAND ${Python3_EXECUTABLE} "${ETA_REPO_ROOT_DIR}/scripts/tooling_benchmark.py" --check)
add_subdirectory("${ETA_TEST_DIR}")
add_subdirectory("${ETA_PKG_TEST_DIR}")
add_subdirectory("${ETA_CLI_TEST_DIR}")
add_subdirectory("${ETA_TEST_RUNNER_DIR}")
add_subdirectory("${ETA_BENCH_DIR}")
add_subdirectory("${ETA_FUZZ_DIR}")

file(GLOB_RECURSE ETA_STDLIB_ETA_SOURCES CONFIGURE_DEPENDS
    "${ETA_STDLIB_SOURCE_DIR}/*.eta")

add_custom_command(
    OUTPUT "${ETA_STDLIB_DOC_REGISTRY_INC}"
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${ETA_GENERATED_INCLUDE_DIR}/eta/docs/generated"
    COMMAND ${Python3_EXECUTABLE} "${ETA_STDLIB_DOC_BUILD_SCRIPT}"
            --src-root "${ETA_STDLIB_SOURCE_DIR}"
            --out "${ETA_STDLIB_DOC_REGISTRY_INC}"
    DEPENDS "${ETA_STDLIB_DOC_BUILD_SCRIPT}" ${ETA_STDLIB_ETA_SOURCES}
    VERBATIM
)
add_custom_target(eta_stdlib_doc_registry DEPENDS "${ETA_STDLIB_DOC_REGISTRY_INC}")

set(ETA_STDLIB_BUILD_STAMP "${ETA_STDLIB_RUNTIME_DIR}/.eta_stdlib_etac.stamp")
# etac dlopens the bundled stdlib sidecars while compiling, and they live in
# the source tree (shared by every build dir), so rebuild them first; a stale
# one fails with an undefined host symbol after any eta_core ABI change.
set(ETA_STDLIB_SIDECAR_TARGETS)
foreach(_t IN ITEMS eta_log_sidecar eta_stats_sidecar eta_torch_sidecar eta_nng_sidecar eta_ui_sidecar)
    if(TARGET ${_t})
        list(APPEND ETA_STDLIB_SIDECAR_TARGETS ${_t})
    endif()
endforeach()
add_custom_command(
    OUTPUT "${ETA_STDLIB_BUILD_STAMP}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ETA_STDLIB_RUNTIME_DIR}"
    COMMAND ${Python3_EXECUTABLE} "${ETA_STDLIB_BUILD_SCRIPT}"
            --etac "$<TARGET_FILE:etac>"
            --src-root "${ETA_STDLIB_SOURCE_DIR}"
            --out-root "${ETA_STDLIB_RUNTIME_DIR}"
    COMMAND ${CMAKE_COMMAND} -E touch "${ETA_STDLIB_BUILD_STAMP}"
    DEPENDS etac ${ETA_STDLIB_SIDECAR_TARGETS} "${ETA_STDLIB_BUILD_SCRIPT}" ${ETA_STDLIB_ETA_SOURCES}
    VERBATIM
)
add_custom_target(eta_stdlib_etac DEPENDS "${ETA_STDLIB_BUILD_STAMP}")

if(TARGET eta_core)
    add_dependencies(eta_core eta_stdlib_doc_registry)
endif()

foreach(_t IN ITEMS etai eta_repl eta_lsp eta_dap eta_jupyter)
    if(TARGET ${_t})
        add_dependencies(${_t} eta_stdlib_etac)
    endif()
endforeach()

# Keep the common local workflow target aligned with test/runtime dependencies:
# building eta_core_test should also rebuild etai + etac + eta_test_runner.
if(TARGET eta_core_test AND TARGET etai AND TARGET etac AND TARGET eta_test)
    add_dependencies(eta_core_test etai etac eta_test)
endif()

# Convenience target: rebuild core binaries and run the two canonical test suites.
add_custom_target(eta_rebuild_and_test
    COMMAND $<TARGET_FILE:eta_core_test>
    COMMAND $<TARGET_FILE:eta_test>
        --path "${ETA_STDLIB_SOURCE_DIR}"
        "${ETA_STDLIB_SOURCE_DIR}/tests"
    DEPENDS etai etac eta_test eta_core_test
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Rebuild etai + etac + eta_test + eta_core_test, then run runtime + stdlib tests"
    USES_TERMINAL
)

add_test(
    NAME stdlib_doc_extractor_tests
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/test_build_stdlib_docs.py"
)
set_tests_properties(stdlib_doc_extractor_tests PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

add_test(
    NAME builtin_catalog_docs_guard
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/check_builtin_catalog_docs.py"
        --root "${ETA_REPO_ROOT_DIR}"
)
set_tests_properties(builtin_catalog_docs_guard PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

add_test(
    NAME builtin_catalog_docs_guard_tests
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/test_check_builtin_catalog_docs.py"
)
set_tests_properties(builtin_catalog_docs_guard_tests PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

add_test(
    NAME actor_m0_design_lock_guard
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/check_actor_m0_design_lock.py"
        --root "${ETA_REPO_ROOT_DIR}"
)
set_tests_properties(actor_m0_design_lock_guard PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

add_test(
    NAME actor_m0_design_lock_guard_tests
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/test_check_actor_m0_design_lock.py"
)
set_tests_properties(actor_m0_design_lock_guard_tests PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

add_test(
    NAME legacy_builtin_names_symbol_guard
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/check_legacy_builtin_names_symbol.py"
        --root "${ETA_REPO_ROOT_DIR}"
)
set_tests_properties(legacy_builtin_names_symbol_guard PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

add_test(
    NAME legacy_builtin_names_symbol_guard_tests
    COMMAND ${Python3_EXECUTABLE}
        "${ETA_REPO_ROOT_DIR}/scripts/tests/test_check_legacy_builtin_names_symbol.py"
)
set_tests_properties(legacy_builtin_names_symbol_guard_tests PROPERTIES
    WORKING_DIRECTORY "${ETA_REPO_ROOT_DIR}")

# Install libtorch runtime libraries alongside Eta binaries.
if(TORCH_INSTALL_PREFIX)
    if(WIN32)
        file(GLOB _torch_runtime_dlls "${TORCH_INSTALL_PREFIX}/lib/*.dll")
        install(FILES ${_torch_runtime_dlls} DESTINATION bin)
    else()
        file(GLOB _torch_runtime_so
            "${TORCH_INSTALL_PREFIX}/lib/*.so*"
            "${TORCH_INSTALL_PREFIX}/lib/*.dylib*")
        install(FILES ${_torch_runtime_so} DESTINATION lib)
    endif()
endif()

# Install native sidecar package metadata/artifact layout expected by
# runtime bundled-sidecar discovery.
if(EXISTS "${ETA_STDLIB_NATIVE_DIR}")
    install(
        DIRECTORY "${ETA_STDLIB_NATIVE_DIR}/"
        DESTINATION "packages/stdlib/native")
endif()

# Install nng DLL on Windows
if(WIN32 AND TARGET nng)
    install(FILES $<TARGET_FILE:nng> DESTINATION bin)
endif()

eta_spdlog_target(_eta_install_spdlog_target)
if(WIN32 AND _eta_install_spdlog_target)
    install(FILES $<TARGET_FILE:${_eta_install_spdlog_target}> DESTINATION bin)
endif()
