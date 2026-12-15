cmake_minimum_required(VERSION 3.28)
project(eta_cli LANGUAGES CXX)

set(ETA_CLI_VERSION_STRING "${CMAKE_PROJECT_VERSION}")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_SOURCE_DIR}" describe --tags --dirty
        RESULT_VARIABLE ETA_CLI_GIT_DESCRIBE_RESULT
        OUTPUT_VARIABLE ETA_CLI_GIT_DESCRIBE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(ETA_CLI_GIT_DESCRIBE_RESULT EQUAL 0 AND NOT ETA_CLI_GIT_DESCRIBE STREQUAL "")
        # Only when the tag is this version: between the version bump and its
        # tag, describe names the previous release, and packages' [compatibility]
        # checks compare against this string.
        string(REGEX REPLACE "^v?([0-9]+\\.[0-9]+\\.[0-9]+).*" "\\1"
               ETA_CLI_GIT_TAG_VERSION "${ETA_CLI_GIT_DESCRIBE}")
        if(ETA_CLI_GIT_TAG_VERSION VERSION_EQUAL CMAKE_PROJECT_VERSION)
            set(ETA_CLI_VERSION_STRING "${ETA_CLI_GIT_DESCRIBE}")
        endif()
    endif()
endif()

add_executable(eta
    src/eta/cli/main_eta.cpp
    src/eta/cli/cli_cmd_deps.cpp
    src/eta/cli/cli_cmd_project.cpp
    src/eta/cli/cli_cmd_run.cpp
    src/eta/cli/cli_module_paths.cpp
    src/eta/cli/cli_packages.cpp
    src/eta/cli/cli_process.cpp
    src/eta/cli/cli_scaffold.cpp
    src/eta/cli/cli_usage.cpp
    src/eta/cli/cli_util.cpp
    src/eta/cli/cli_workspace.cpp
)

set_target_properties(eta PROPERTIES CXX_SCAN_FOR_MODULES OFF)

target_include_directories(eta
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(eta PRIVATE eta_core)
target_compile_definitions(eta PRIVATE
    ETA_CLI_VERSION="${ETA_CLI_VERSION_STRING}"
    ETA_ETAI_PATH="$<TARGET_FILE:etai>"
    ETA_ETAC_PATH="$<TARGET_FILE:etac>"
    ETA_ETA_TEST_PATH="$<TARGET_FILE:eta_test>"
    ETA_ETA_PROF_PATH="$<TARGET_FILE:eta_prof>"
)
add_dependencies(eta eta_prof)

if(NOT MSVC)
    target_link_libraries(eta PRIVATE stdc++ m)
endif()

install(TARGETS eta RUNTIME DESTINATION bin)
