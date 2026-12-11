cmake_minimum_required(VERSION 3.28)

project(ComicCollageStudioNative
    VERSION 0.1.0
    DESCRIPTION "Comic Collage Studio - native Windows rewrite"
    LANGUAGES CXX)

# A Chinese MSVC installation can emit UTF-8 /showIncludes lines that CMake
# decodes as GBK during compiler identification. Ninja then silently ignores
# header dependencies, leaving old class layouts linked into incremental builds.
if(MSVC AND CMAKE_GENERATOR STREQUAL "Ninja" AND
   CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰:")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
endif()

# ---------------------------------------------------------------------------
# Global build settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "Comic Collage Studio is a Windows desktop application.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Only x64 builds are supported; configure with --preset windows-x64-release.")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Everything lands in a predictable tree so packaging can find it.
set(CCS_OUTPUT_BIN_DIR "${CMAKE_BINARY_DIR}/bin" CACHE PATH "Runtime output directory")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CCS_OUTPUT_BIN_DIR}")
foreach(config Debug Release RelWithDebInfo)
    string(TOUPPER "${config}" config_upper)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config_upper} "${CCS_OUTPUT_BIN_DIR}")
endforeach()

include(cmake/Dependencies.cmake)
include(cmake/TestSupport.cmake)

# ---------------------------------------------------------------------------
# Code quality: warnings are errors for our own targets only (third party
# headers are included as SYSTEM so they never trip these).
# ---------------------------------------------------------------------------
add_library(ccs_warnings INTERFACE)
target_compile_options(ccs_warnings INTERFACE
    /W4
    /permissive-
    /utf-8
    /Zc:__cplusplus
    /Zc:preprocessor
    /Zc:externConstexpr
    /EHsc
    $<$<CONFIG:Release>:/O2>
    $<$<CONFIG:RelWithDebInfo>:/O2>
)

add_library(ccs_warnings_as_errors INTERFACE)
target_link_libraries(ccs_warnings_as_errors INTERFACE ccs_warnings)
target_compile_options(ccs_warnings_as_errors INTERFACE /WX)

# ---------------------------------------------------------------------------
# Windows configuration for every target.
#
# windows.h defines min/max as macros unless NOMINMAX is set, which breaks
# std::min/std::max and every header that uses them.  UNICODE/_UNICODE select the
# wide Win32 entry points, which the docs require (no ANSI APIs on user paths).
# ---------------------------------------------------------------------------
add_library(ccs_win32 INTERFACE)
target_compile_definitions(ccs_win32 INTERFACE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
)

# ---------------------------------------------------------------------------
# Target list
# ---------------------------------------------------------------------------
set(CCS_LIBRARIES "")

add_subdirectory(native/core)
add_subdirectory(native/ports)
add_subdirectory(native/protocol)
add_subdirectory(native/application)
add_subdirectory(native/adapters)
add_subdirectory(native/host)

if(CCS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

message(STATUS "")
message(STATUS "ComicCollageStudioNative ${PROJECT_VERSION}")
message(STATUS "  generator        : ${CMAKE_GENERATOR}")
message(STATUS "  build type       : ${CMAKE_BUILD_TYPE}")
message(STATUS "  runtime output   : ${CCS_OUTPUT_BIN_DIR}")
message(STATUS "  tests            : ${CCS_BUILD_TESTS}")
message(STATUS "  WebView2 SDK     : ${CCS_WEBVIEW2_SDK_DIR}")
message(STATUS "  PDFium           : ${CCS_PDFIUM_DIR}")
message(STATUS "")
