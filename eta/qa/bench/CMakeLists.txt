cmake_minimum_required(VERSION 3.28)
project(eta_bench LANGUAGES CXX)

add_executable(eta_formatter_bench src/formatter_benchmark.cpp)
target_link_libraries(eta_formatter_bench PRIVATE eta_format_lib)
set_target_properties(eta_formatter_bench PROPERTIES CXX_SCAN_FOR_MODULES OFF)
if(WIN32)
    target_link_libraries(eta_formatter_bench PRIVATE psapi)
endif()

add_executable(eta_reader_bench src/reader_benchmark.cpp)
target_link_libraries(eta_reader_bench PRIVATE eta_cst)
set_target_properties(eta_reader_bench PROPERTIES CXX_SCAN_FOR_MODULES OFF)
if(WIN32)
    target_link_libraries(eta_reader_bench PRIVATE psapi)
endif()

add_executable(eta_qp_bench
    src/qp_benchmark.cpp
)

add_executable(eta_prof_off_bench
    prof/profiler_off_benchmark.cpp
)

set_target_properties(eta_qp_bench PROPERTIES CXX_SCAN_FOR_MODULES OFF)
set_target_properties(eta_prof_off_bench PROPERTIES CXX_SCAN_FOR_MODULES OFF)

target_link_libraries(eta_qp_bench PRIVATE eta_core)
target_link_libraries(eta_prof_off_bench PRIVATE eta_core)
if(TARGET nng)
    target_link_libraries(eta_qp_bench PRIVATE nng)
    target_link_libraries(eta_prof_off_bench PRIVATE nng)
endif()

if(NOT MSVC)
    target_link_libraries(eta_qp_bench PRIVATE stdc++ m)
    target_link_libraries(eta_prof_off_bench PRIVATE stdc++ m)
endif()

install(TARGETS eta_qp_bench RUNTIME DESTINATION bin)
install(TARGETS eta_prof_off_bench RUNTIME DESTINATION bin)

# The VM benchmarks: qa/bench/eta/vmbench/*.eta, run by eta_vm_bench. Configure
# with -DETA_BENCH_COUNTERS=ON to count instructions and allocations as well.
add_executable(eta_vm_bench src/vm_benchmark.cpp)
set_target_properties(eta_vm_bench PROPERTIES CXX_SCAN_FOR_MODULES OFF)
target_include_directories(eta_vm_bench PRIVATE
    ${ETA_INTERPRETER_SRC_DIR}
    ${ETA_SESSION_SRC_DIR}
)
target_link_libraries(eta_vm_bench PRIVATE eta_core)
eta_link_sidecar_builtin_runtime(eta_vm_bench)
target_compile_definitions(eta_vm_bench PRIVATE
    ETA_HAS_TORCH=1 ETA_HAS_NNG=1 ETA_HAS_STATS=1
    ETA_STDLIB_DIR="${ETA_STDLIB_SOURCE_DIR}"
    ETA_VM_BENCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/eta"
)
eta_copy_torch_dlls(eta_vm_bench)
eta_copy_nng_dlls(eta_vm_bench)
eta_copy_log_dlls(eta_vm_bench)
if(WIN32)
    target_link_libraries(eta_vm_bench PRIVATE psapi)
endif()
if(NOT MSVC)
    target_link_libraries(eta_vm_bench PRIVATE stdc++ m)
endif()
