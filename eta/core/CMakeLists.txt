cmake_minimum_required(VERSION 3.28)
project(eta_core LANGUAGES CXX)

set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

add_library(${PROJECT_NAME} STATIC)
add_library(eta_cst STATIC
    src/eta/cst/source.cpp
    src/eta/cst/parse.cpp
    src/eta/cst/bridge_sexpr.cpp
    src/eta/cst/diagnostic.cpp
)
target_link_libraries(eta_cst PUBLIC eta_core)
set_target_properties(eta_cst PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_SCAN_FOR_MODULES OFF)
set_target_properties(${PROJECT_NAME} PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(${PROJECT_NAME}
        PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src
        PUBLIC ${Boost_INCLUDE_DIRS}
        PRIVATE ${PROJECT_SOURCE_DIR}
)

# The libtorch version the sidecars build against. The loader looks for the
# CUDA build of the same version, which the installer downloads when asked.
# Torch_VERSION when find_package found a local libtorch, else the download's.
if(Torch_VERSION)
    set(_eta_libtorch_version "${Torch_VERSION}")
else()
    set(_eta_libtorch_version "${ETA_LIBTORCH_VER}")
endif()
set_source_files_properties(src/eta/native/libtorch_runtime.cpp PROPERTIES
    COMPILE_DEFINITIONS "ETA_LIBTORCH_VERSION=\"${_eta_libtorch_version}\"")

if(DEFINED ETA_SESSION_SRC_DIR)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ETA_SESSION_SRC_DIR})
endif()
if(DEFINED ETA_INTERPRETER_SRC_DIR)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ETA_INTERPRETER_SRC_DIR})
endif()
if(DEFINED ETA_STDLIB_NATIVE_NNG_SRC_DIR)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ETA_STDLIB_NATIVE_NNG_SRC_DIR})
endif()

if(DEFINED ETA_GENERATED_INCLUDE_DIR)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ETA_GENERATED_INCLUDE_DIR})
endif()

# Eigen is header-only; propagate PUBLIC so downstream targets (eta_stats etc.)
# inherit the include paths automatically.
target_link_libraries(${PROJECT_NAME} PUBLIC Eigen3::Eigen)
target_link_libraries(${PROJECT_NAME} PRIVATE csv::parser)
# random:secure-bytes reads the system generator: BCryptGenRandom on Windows.
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE bcrypt)
endif()

# eta_core compiles sources that include <nng/...>, but linking nng at this
# layer introduces a cross-target dependency cycle (tests depend on etac ->
# eta_core). Import nng usage requirements for compilation only; final
# executables/modules link nng via eta_link_sidecar_builtin_runtime().
if(TARGET nng)
    target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE
        $<TARGET_PROPERTY:nng,INTERFACE_INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        $<TARGET_PROPERTY:nng,INTERFACE_COMPILE_DEFINITIONS>
    )
endif()

target_sources(${PROJECT_NAME}
        PRIVATE
        src/eta/runtime/memory/intern_table.cpp
        src/eta/runtime/memory/heap.cpp
        src/eta/runtime/memory/mark_sweep_gc.cpp
        src/eta/reader/lexer.cpp
        src/eta/reader/parser.cpp
        src/eta/reader/expander.cpp
        src/eta/reader/module_linker.cpp
        src/eta/semantics/semantic_analyzer.cpp
        src/eta/semantics/emitter.cpp
        src/eta/runtime/vm/vm.cpp
        src/eta/runtime/vm/vm_gc.cpp
        src/eta/runtime/vm/vm_debug.cpp
        src/eta/runtime/vm/vm_errors.cpp
        src/eta/runtime/vm/vm_unify.cpp
        src/eta/runtime/vm/bytecode_serializer.cpp
        src/eta/runtime/vm/verifier.cpp
        src/eta/runtime/vm/sandbox.cpp
        src/eta/runtime/value_formatter.cpp
        src/eta/runtime/actor/mailbox.cpp
        src/eta/runtime/actor/scheduler.cpp
        src/eta/runtime/actor/actor_system.cpp
        src/eta/runtime/actor/trace.cpp
        src/eta/runtime/actor/node_transport.cpp
        src/eta/runtime/csv_builtins.cpp
        src/eta/runtime/regex_builtins.cpp
        src/eta/runtime/json_builtins.cpp
        src/eta/runtime/builtin_catalog.cpp
        src/eta/runtime/builtin_metadata.cpp
        src/eta/runtime/core_primitives.cpp
        src/eta/runtime/primitive_runtime.cpp
        src/eta/runtime/primitives/core_primitives_arithmetic.cpp
        src/eta/runtime/primitives/core_primitives_math.cpp
        src/eta/runtime/special_functions.cpp
        src/eta/runtime/distributions.cpp
        src/eta/runtime/primitives/core_primitives_sequences.cpp
        src/eta/runtime/primitives/core_primitives_strings.cpp
        src/eta/runtime/primitives/core_primitives_misc.cpp
        src/eta/runtime/primitives/core_primitives_logic.cpp
        src/eta/runtime/primitives/core_primitives_clp.cpp
        src/eta/runtime/primitives/core_primitives_aad.cpp
        src/eta/runtime/primitives/core_primitives_stats.cpp
        src/eta/runtime/primitives/core_primitives_random.cpp
        src/eta/runtime/random_engines.cpp
        src/eta/runtime/primitives/core_primitives_actor.cpp
        src/eta/docs/stdlib_docs.cpp
        src/eta/runtime/process_primitives.cpp
        src/eta/runtime/prof/profiler.cpp
        src/eta/runtime/prof/aggregator.cpp
        src/eta/runtime/prof/frame_id.cpp
        src/eta/runtime/prof/sample_buffer.cpp
        src/eta/runtime/prof/speedscope.cpp
        src/eta/runtime/prof/report.cpp
        src/eta/runtime/prof/archive.cpp
        src/eta/runtime/prof/chrome.cpp
        src/eta/runtime/prof/pprof.cpp
        src/eta/runtime/clp/linear.cpp
        src/eta/runtime/clp/quadratic.cpp
        src/eta/runtime/clp/qp_solver.cpp
        src/eta/runtime/clp/fm.cpp
        src/eta/runtime/clp/simplex.cpp
        src/eta/runtime/clp/real_store.cpp
        src/eta/package/manifest.cpp
        src/eta/package/discovery.cpp
        src/eta/package/lockfile.cpp
        src/eta/package/resolver.cpp
        src/eta/package/git_source.cpp
        src/eta/native/extension_registry.cpp
        src/eta/native/libtorch_runtime.cpp
        src/eta/native/sidecar_loader.cpp
        src/eta/native/sidecar_manager.cpp
        src/eta/util/path.cpp
        src/eta/runtime/version.cpp
)

if(DEFINED ETA_SESSION_SRC_DIR)
    target_sources(${PROJECT_NAME}
            PRIVATE
            ${ETA_SESSION_SRC_DIR}/eta/session/driver.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/compilation_session.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/display_classifier.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/eval_engine.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/etac_loader.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/repl_controller.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/repl_input.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/runtime_primitives.cpp
            ${ETA_SESSION_SRC_DIR}/eta/session/source_file_registry.cpp
    )
endif()

if(DEFINED ETA_INTERPRETER_SRC_DIR)
    target_sources(${PROJECT_NAME}
            PRIVATE
            ${ETA_INTERPRETER_SRC_DIR}/eta/interpreter/repl_wrap.cpp
    )
endif()

if(DEFINED ETA_STDLIB_NATIVE_NNG_SRC_DIR)
    target_sources(${PROJECT_NAME}
            PRIVATE
            ${ETA_STDLIB_NATIVE_NNG_SRC_DIR}/eta/nng/session_actor_runtime.cpp
    )
endif()

# Runtime version announced in the distributed-node handshake: nodes of
# different releases refuse each other. Same rule as the CLI's --version.
set(ETA_RUNTIME_VERSION_STRING "${CMAKE_PROJECT_VERSION}")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_SOURCE_DIR}" describe --tags --dirty
        RESULT_VARIABLE ETA_RUNTIME_GIT_DESCRIBE_RESULT
        OUTPUT_VARIABLE ETA_RUNTIME_GIT_DESCRIBE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(ETA_RUNTIME_GIT_DESCRIBE_RESULT EQUAL 0 AND NOT ETA_RUNTIME_GIT_DESCRIBE STREQUAL "")
        # Only when the tag is this version (see eta/cli/CMakeLists.txt).
        string(REGEX REPLACE "^v?([0-9]+\\.[0-9]+\\.[0-9]+).*" "\\1"
               ETA_RUNTIME_GIT_TAG_VERSION "${ETA_RUNTIME_GIT_DESCRIBE}")
        if(ETA_RUNTIME_GIT_TAG_VERSION VERSION_EQUAL CMAKE_PROJECT_VERSION)
            set(ETA_RUNTIME_VERSION_STRING "${ETA_RUNTIME_GIT_DESCRIBE}")
        endif()
    endif()
endif()
set_source_files_properties(src/eta/runtime/actor/node_transport.cpp src/eta/runtime/version.cpp
    PROPERTIES COMPILE_DEFINITIONS "ETA_RUNTIME_VERSION=\"${ETA_RUNTIME_VERSION_STRING}\"")

# Convex QP support is part of the required core runtime surface.
target_compile_definitions(${PROJECT_NAME} PRIVATE ETA_CLP_QP_BACKEND=1)

# BMI2/PEXT support check
if(NOT MSVC)
	include(CheckCXXSourceCompiles)

    set(CMAKE_REQUIRED_FLAGS "-mbmi2")
    set(CMAKE_CXX_SCAN_FOR_MODULES_OLD ${CMAKE_CXX_SCAN_FOR_MODULES})
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

    check_cxx_source_compiles("
        #include <immintrin.h>
        int main() {
            unsigned long long src = 0b10101010, mask = 0b1111;
            unsigned long long res = _pext_u64(src, mask);
            (void)res;
            return 0;
        }" PEXT_SUPPORTED)

    set(CMAKE_CXX_SCAN_FOR_MODULES ${CMAKE_CXX_SCAN_FOR_MODULES_OLD})

    if(PEXT_SUPPORTED)
        message(STATUS "PEXT instruction is supported.")
        target_compile_definitions(${PROJECT_NAME} PRIVATE USE_PEXT)
        target_compile_options(${PROJECT_NAME} PRIVATE "-mbmi2")
        target_link_options(${PROJECT_NAME} PRIVATE "-mbmi2")
    else()
        message(STATUS "PEXT instruction is not supported.")
    endif()
endif()


if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(STATUS "Clang C++ compiler is being used.")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(STATUS "GCC C++ compiler is being used.")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(STATUS "MSVC C++ compiler is being used.")
else()
    message(STATUS "Unknown C++ compiler is being used: ${CMAKE_CXX_COMPILER_ID}")
endif()

# Prevent <windows.h> from injecting min/max macros that break std::min/std::max.
# PUBLIC so every target that links eta_core inherits these definitions.
if(MSVC)
    target_compile_definitions(${PROJECT_NAME} PUBLIC
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()

if(CMAKE_BUILD_TYPE MATCHES "^[Rr]elease")
    if(MSVC)
        message(STATUS "MSVC Release build: using /O2")
        target_compile_options(${PROJECT_NAME} PRIVATE /O2)
    else()
        message(STATUS "GCC/Clang Release build: using -O3")
        target_compile_options(${PROJECT_NAME} PRIVATE -O3)
    endif()
endif()

# Enforce exhaustiveness on enum switches for Clang/GCC
if (NOT MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE -Wswitch-enum)
endif()

# eta_core is not part of the release bundle. It ships in the Eta SDK, a
# separate install component (cmake/EtaSdk.cmake), for sidecar packages.


# --- Fuzzing support (Clang/LLVM only, not Windows) ---
if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT MSVC)
    add_library(${PROJECT_NAME}_sanitized)
    set_target_properties(${PROJECT_NAME}_sanitized PROPERTIES POSITION_INDEPENDENT_CODE ON)

    target_sources(${PROJECT_NAME}_sanitized
            PRIVATE
            src/eta/reader/expander.cpp
            src/eta/reader/parser.cpp
            src/eta/reader/lexer.cpp
            src/eta/runtime/memory/mark_sweep_gc.cpp
            src/eta/runtime/memory/intern_table.cpp
            src/eta/runtime/memory/heap.cpp
    )

    target_include_directories(${PROJECT_NAME}_sanitized
            PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_include_directories(${PROJECT_NAME}_sanitized PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src)

    target_compile_definitions(${PROJECT_NAME}_sanitized PUBLIC _POSIX_C_SOURCE=200112L)

    target_compile_options(${PROJECT_NAME}_sanitized PRIVATE
            -fsanitize=address
            -fno-omit-frame-pointer
            -g -O1
    )

    target_compile_options(${PROJECT_NAME}_sanitized PRIVATE -Wswitch-enum)

    target_link_options(${PROJECT_NAME}_sanitized PRIVATE -fsanitize=address)

    # Only the sources above are instrumented; everything else they reach (the
    # profiler hook in heap.cpp, the VM, ...) comes from the regular core. The
    # linker sees the sanitized objects first, so the plain copies of these same
    # files are never pulled in.
    target_link_libraries(${PROJECT_NAME}_sanitized PUBLIC ${PROJECT_NAME})

    add_library(eta_cst_sanitized STATIC
        src/eta/cst/source.cpp
        src/eta/cst/parse.cpp
        src/eta/cst/bridge_sexpr.cpp
        src/eta/cst/diagnostic.cpp
    )
    target_link_libraries(eta_cst_sanitized PUBLIC eta_core_sanitized Eigen3::Eigen)
    target_include_directories(eta_cst_sanitized SYSTEM PUBLIC ${Boost_INCLUDE_DIRS})
    target_compile_options(eta_cst_sanitized PRIVATE -fsanitize=address -fno-omit-frame-pointer -g -O1 -Wswitch-enum)
    target_link_options(eta_cst_sanitized PRIVATE -fsanitize=address)
endif()


