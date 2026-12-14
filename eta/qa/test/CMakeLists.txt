project(eta_core_test LANGUAGES CXX)

set(SOURCES
        src/parser_tests.cpp
        src/lexer_tests.cpp
        src/cst_tests.cpp
        src/formatter_tests.cpp
        src/heap_tests.cpp
        src/factory_tests.cpp
        src/gc_tests.cpp
        src/gc_stress_tests.cpp
        src/gc_rooting_tests.cpp
        src/hazard_ptr_tests.cpp
        src/intern_table_tests.cpp
        src/nanbox_tests.cpp
        src/module_linker_tests.cpp
        src/semantics_tests.cpp
        src/vm_tests.cpp
        src/eval_tests.cpp
        src/eval_engine_tests.cpp
        src/eta_test.cpp
        src/emitter_tests.cpp
        src/port_tests.cpp
        src/expander_tests.cpp
        src/diagnostic_tests.cpp
        src/functional_tests.cpp
        src/debug_tests.cpp
        src/dap_tests.cpp
        src/lsp_tests.cpp
        src/module_path_tests.cpp
        src/path_util_tests.cpp
        src/compilation_session_tests.cpp
        src/display_classifier_tests.cpp
        src/etac_loader_tests.cpp
        src/repl_input_tests.cpp
        src/runtime_primitives_tests.cpp
        src/source_file_registry_tests.cpp
        src/native_sidecar_loader_tests.cpp
        src/native_sidecar_manager_tests.cpp
        src/packaging_contract_tests.cpp
        src/semver_tests.cpp
        src/repl_redefine_tests.cpp
        src/higher_order_tests.cpp
        src/cookbook/example_runner_tests.cpp
        src/cookbook/compiled_example_tests.cpp
        src/bytecode_serializer_tests.cpp
        src/disassembler_tests.cpp
        src/optimization_tests.cpp
        src/numeric_tests.cpp
        src/cons_pool_tests.cpp
        src/stats_tests.cpp
        src/time_primitives_tests.cpp
        src/os_primitives_tests.cpp
        src/process_primitives_tests.cpp
        src/csv_reader_tests.cpp
        src/csv_writer_tests.cpp
        src/csv_fact_table_tests.cpp
        src/atom_tests.cpp
        src/hash_map_tests.cpp
        src/regex_tests.cpp
        src/json_tests.cpp
        src/ui_tests.cpp
        src/ui_app_tests.cpp
        src/log_tests.cpp
        src/nng_tests.cpp
        src/nng_session_runtime_tests.cpp
        src/actor_runtime_tests.cpp
        src/actor_mailbox_tests.cpp
        src/actor_distribution_tests.cpp
        src/actor_scheduler_tests.cpp
        src/actor_scheduler_scale_tests.cpp
        src/actor_monte_carlo_perf_tests.cpp
        src/clp_linear_tests.cpp
        src/clp_qp_linearize_tests.cpp
        src/clp_qp_matrix_tests.cpp
        src/clp_qp_solver_tests.cpp
        src/clp_fm_tests.cpp
        src/clp_simplex_tests.cpp
        src/builtin_sync_tests.cpp
        src/driver_facade_tests.cpp
        src/stdlib_doc_tests.cpp
        src/driver_jupyter_test.cpp
        src/jupyter_kernel_config_test.cpp
        src/jupyter_magics_test.cpp)

# libtorch ships release binaries only (_ITERATOR_DEBUG_LEVEL=0).
# MSVC Debug builds use _ITERATOR_DEBUG_LEVEL=2 which causes ABI mismatch and
# crashes inside libtorch inline template code (ordered_dict.h etc.).
# Skip torch_tests entirely in MSVC Debug; mark torch examples as skippable.
if(NOT (MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug"))
    list(APPEND SOURCES src/torch_tests.cpp)
endif()

add_executable(${PROJECT_NAME} ${SOURCES})

add_library(eta_test_native_sidecar MODULE
    src/native_sidecar_test_extension.cpp
)
set_target_properties(eta_test_native_sidecar PROPERTIES
    CXX_SCAN_FOR_MODULES OFF
)
target_include_directories(eta_test_native_sidecar PRIVATE
    ${ETA_CORE_DIR}/src
    ${Boost_INCLUDE_DIRS}
)
if(WIN32 OR APPLE)
    # On Windows/macOS, link eta_core statically into the sidecar as normal.
    # Windows DLLs must resolve all symbols at link time, and neither platform
    # has the ELF initial-exec TLS restriction that affects dlopen'd MODULEs.
    target_link_libraries(eta_test_native_sidecar PRIVATE eta_core)
else()
    # On Linux, do NOT embed eta_core.a in the sidecar MODULE.
    # Boost 1.88+ concurrent_flat_map uses [[gnu::tls_model("initial-exec")]] on
    # its internal thread-local, which generates R_X86_64_TPOFF32 relocations that
    # GCC's linker rejects inside any dlopen'd shared object — even with -fPIC.
    # The sidecar is dlopen'd by eta_core_test which already has eta_core loaded,
    # so all InternTable / Heap / BuiltinEnvironment symbols resolve from the host
    # at dlopen() time via -rdynamic (added to the test executable below).
    target_link_options(eta_test_native_sidecar PRIVATE
        -Wl,--allow-shlib-undefined
    )
endif()
eta_link_sidecar_builtin_runtime(eta_test_native_sidecar)
target_compile_definitions(eta_test_native_sidecar PRIVATE
    ETA_NATIVE_EXPORT_SYMBOLS=1
)
eta_copy_torch_dlls(eta_test_native_sidecar)
eta_copy_nng_dlls(eta_test_native_sidecar)
eta_copy_log_dlls(eta_test_native_sidecar)

# Disable C++20 module scanning — this project doesn't use modules and the
# scanner fails to locate standard library headers when Boost headers are
# transitively included (MSVC + CMake 3.28+ scanDependencies bug).
set_target_properties(${PROJECT_NAME} PROPERTIES CXX_SCAN_FOR_MODULES OFF)

# libtorch ships release binaries only (_ITERATOR_DEBUG_LEVEL=0).
# MSVC Debug uses _ITERATOR_DEBUG_LEVEL=2 — ABI mismatch crashes torch inline
# template code. Skip torch_tests (excluded above) and mark torch examples
# as skippable via ETA_TORCH_DEBUG_SKIP.
if(MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_definitions(${PROJECT_NAME} PRIVATE ETA_TORCH_DEBUG_SKIP=1)
endif()

# Inject source tree paths for the cookbook integration tests.
target_compile_definitions(${PROJECT_NAME} PRIVATE
    ETA_COOKBOOK_DIR="${ETA_COOKBOOK_SOURCE_DIR}"
    ETA_STDLIB_DIR="${ETA_STDLIB_SOURCE_DIR}"
    ETA_STDLIB_ETAC_DIR="${ETA_STDLIB_RUNTIME_DIR}"
    ETA_TEST_NATIVE_SIDECAR_PATH="$<TARGET_FILE:eta_test_native_sidecar>"
)

# Inject the path to the etai binary for spawn tests.
target_compile_definitions(${PROJECT_NAME} PRIVATE
    ETA_ETAI_PATH="$<TARGET_FILE:etai>"
    ETA_ETAC_PATH="$<TARGET_FILE:etac>"
)

# Pull in the DAP server implementation (not main_dap.cpp) so dap_tests.cpp
# can link against DapServer with injected streams.
target_sources(${PROJECT_NAME} PRIVATE
    ${ETA_DAP_SRC_DIR}/eta/dap/dap_io.cpp
    ${ETA_DAP_SRC_DIR}/eta/dap/dap_server.cpp
    ${ETA_DAP_SRC_DIR}/eta/dap/dap_server_breakpoints.cpp
    ${ETA_DAP_SRC_DIR}/eta/dap/dap_server_variables.cpp
    ${ETA_DAP_SRC_DIR}/eta/dap/dap_server_evaluate.cpp
    ${ETA_DAP_SRC_DIR}/eta/dap/dap_server_inspect.cpp
    ${ETA_LSP_SRC_DIR}/eta/lsp/lsp_server.cpp
    ${ETA_LSP_SRC_DIR}/eta/lsp/lsp_server_documents.cpp
    ${ETA_LSP_SRC_DIR}/eta/lsp/lsp_server_commands.cpp
    ${ETA_LSP_SRC_DIR}/eta/lsp/lsp_server_navigation.cpp
    ${ETA_LSP_SRC_DIR}/eta/lsp/lsp_server_completion.cpp
    ${ETA_LSP_SRC_DIR}/eta/lsp/lsp_server_structure.cpp
    ${ETA_JUPYTER_SRC_DIR}/eta/jupyter/kernel_config.cpp
    ${ETA_JUPYTER_SRC_DIR}/eta/jupyter/magics.cpp
    ${ETA_INTERPRETER_SRC_DIR}/eta/interpreter/repl_wrap.cpp
)

# Always link all runtime libraries
target_link_libraries(${PROJECT_NAME} PRIVATE eta_core)
target_link_libraries(${PROJECT_NAME} PRIVATE eta_cst)
target_link_libraries(${PROJECT_NAME} PRIVATE eta_format_lib eta_tooling_files eta_tooling_framing)
target_link_libraries(${PROJECT_NAME} PRIVATE eta_linter_lib)
eta_link_sidecar_builtin_runtime(${PROJECT_NAME})
target_link_libraries(${PROJECT_NAME} PRIVATE Boost::unit_test_framework)
target_compile_definitions(${PROJECT_NAME} PRIVATE
    ETA_HAS_TORCH=1 ETA_HAS_NNG=1 ETA_HAS_STATS=1)

if(MSVC)
    target_link_libraries(${PROJECT_NAME} PRIVATE msvcprt)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        _USE_STD_VECTOR_ALGORITHMS=0
        _USE_STD_STRING_VIEW_ALGORITHMS=0)
endif()

eta_copy_torch_dlls(${PROJECT_NAME})
eta_copy_nng_dlls(${PROJECT_NAME})
eta_copy_log_dlls(${PROJECT_NAME})
add_dependencies(${PROJECT_NAME} eta_test_native_sidecar)

# Expose session driver, interpreter helpers, DAP, and LSP headers.
target_include_directories(${PROJECT_NAME} PRIVATE
    ${ETA_INTERPRETER_SRC_DIR}
    ${ETA_SESSION_SRC_DIR}
    ${ETA_DAP_SRC_DIR}
    ${ETA_JUPYTER_SRC_DIR}
    ${ETA_LSP_SRC_DIR}
)

# vcpkg x64-windows builds shared Boost; x64-linux builds static.
if(WIN32)
    target_compile_definitions(${PROJECT_NAME} PRIVATE BOOST_TEST_DYN_LINK)
endif()

# Platform-specific libraries
if(NOT MSVC)
    target_link_libraries(${PROJECT_NAME} PRIVATE stdc++ m)

    target_compile_options(${PROJECT_NAME} PRIVATE "-msse2")

    # Export all symbols to the dynamic symbol table so that the sidecar MODULE
    # (dlopen'd at test runtime) can resolve eta_core symbols from this process.
    # Not needed on Windows (DLL model) or Apple (dyld resolves differently).
    if(NOT APPLE)
        target_link_options(${PROJECT_NAME} PRIVATE -rdynamic)
    endif()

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

if(WIN32)
    if(NOT DEFINED BOOST_ROOT)
        if(DEFINED ENV{BOOST_ROOT})
            set(BOOST_ROOT "$ENV{BOOST_ROOT}")
        elseif(Boost_INCLUDE_DIRS)
            list(GET Boost_INCLUDE_DIRS 0 _boost_inc)
            get_filename_component(BOOST_ROOT "${_boost_inc}" DIRECTORY)
        else()
            message(FATAL_ERROR "BOOST_ROOT not set.")
        endif()
    endif()

    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(BOOST_DLL_PATH "${BOOST_ROOT}/debug/bin")
    else()
        set(BOOST_DLL_PATH "${BOOST_ROOT}/bin")
    endif()
    message(STATUS "Looking for Boost DLLs in: ${BOOST_DLL_PATH}")
    file(GLOB BOOST_TEST_DLL "${BOOST_DLL_PATH}/boost_unit_test_framework*.dll")

    foreach(dll IN LISTS BOOST_TEST_DLL)
        add_custom_command(TARGET eta_core_test POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${dll}"
                $<TARGET_FILE_DIR:eta_core_test>
                COMMENT "Copying Boost.Test DLL to output directory"
        )
    endforeach()
endif()

# Register with CTest
enable_testing()
add_test(NAME ${PROJECT_NAME} COMMAND ${PROJECT_NAME})
set_tests_properties(${PROJECT_NAME} PROPERTIES
    ENVIRONMENT "ETA_MODULE_PATH=")
