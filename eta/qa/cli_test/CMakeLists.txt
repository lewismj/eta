project(eta_cli_test LANGUAGES CXX)

add_executable(${PROJECT_NAME}
    src/eta_cli_test.cpp
)

set_target_properties(${PROJECT_NAME} PROPERTIES CXX_SCAN_FOR_MODULES OFF)

target_link_libraries(${PROJECT_NAME} PRIVATE Boost::unit_test_framework)
target_link_libraries(${PROJECT_NAME} PRIVATE eta_core)
if(TARGET nng)
    target_link_libraries(${PROJECT_NAME} PRIVATE nng)
endif()
target_compile_definitions(${PROJECT_NAME} PRIVATE
    ETA_CLI_PATH="$<TARGET_FILE:eta>"
    ETA_REPL_PATH="$<TARGET_FILE:eta_repl>"
    ETA_CLI_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ETA_CLI_TEST_NATIVE_SIDECAR_PATH="$<TARGET_FILE:eta_test_native_sidecar>")
add_dependencies(${PROJECT_NAME} eta eta_repl eta_test_native_sidecar)

if(NOT MSVC)
    target_link_libraries(${PROJECT_NAME} PRIVATE stdc++ m)
endif()

if(WIN32)
    target_compile_definitions(${PROJECT_NAME} PRIVATE BOOST_TEST_DYN_LINK)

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
    file(GLOB BOOST_TEST_DLL "${BOOST_DLL_PATH}/boost_unit_test_framework*.dll")
    foreach(dll IN LISTS BOOST_TEST_DLL)
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${dll}"
                $<TARGET_FILE_DIR:${PROJECT_NAME}>
            COMMENT "Copying Boost.Test DLL to output directory"
        )
    endforeach()
endif()

eta_copy_nng_dlls(${PROJECT_NAME})

enable_testing()
add_test(NAME ${PROJECT_NAME} COMMAND ${PROJECT_NAME})
# The CLI under test must find this tree's stdlib, not one an installed
# Eta's ETA_MODULE_PATH points at.
set_tests_properties(${PROJECT_NAME} PROPERTIES
    ENVIRONMENT "ETA_MODULE_PATH=")
