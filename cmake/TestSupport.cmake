# ---------------------------------------------------------------------------
# Shared test helper.  Included from the top level so both tests/CMakeLists.txt
# and any future subdirectory can register a test binary.
# ---------------------------------------------------------------------------

add_library(ccs_test_support INTERFACE)
target_include_directories(ccs_test_support INTERFACE "${CMAKE_SOURCE_DIR}/tests/support")
target_compile_definitions(ccs_test_support INTERFACE
    CCS_TEST_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures"
    CCS_REPO_ROOT="${CMAKE_SOURCE_DIR}"
)

# ccs_add_test(<name> SOURCES <...> LIBS <...> [TIMEOUT <seconds>])
function(ccs_add_test name)
    cmake_parse_arguments(TEST "" "TIMEOUT" "SOURCES;LIBS" ${ARGN})
    add_executable(${name} ${TEST_SOURCES})
    target_link_libraries(${name} PRIVATE ccs_test_support ${TEST_LIBS})
    target_link_libraries(${name} PRIVATE ccs_warnings)
    set_target_properties(${name} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME ${name} COMMAND ${name})
    set(timeout 600)
    if(TEST_TIMEOUT)
        set(timeout ${TEST_TIMEOUT})
    endif()
    set_tests_properties(${name} PROPERTIES
        TIMEOUT ${timeout}
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
endfunction()

# ccs_add_fixture_test(<name> SOURCES <...> LIBS <...>)
# Same as ccs_add_test but ignores the binary if the fixture corpus is absent,
# so a source-only checkout still configures and builds.
function(ccs_add_fixture_test name)
    ccs_add_test(${name} ${ARGN})
    set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
endfunction()
