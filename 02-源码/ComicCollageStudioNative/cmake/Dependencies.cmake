# ---------------------------------------------------------------------------
# Third party dependency resolution.
#
# Every dependency is pinned by version and verified by SHA256 against
# third_party/manifest.json, then prepared into third_party/<name> by
# tools/prepare-deps.ps1.  Nothing here downloads at configure time: a missing
# or mismatching dependency stops the configure with an actionable message
# instead of silently producing a package that cannot render images or PDFs.
# ---------------------------------------------------------------------------

set(CCS_THIRD_PARTY_DIR "${CMAKE_CURRENT_LIST_DIR}/../third_party" CACHE PATH "Prepared third-party root")
get_filename_component(CCS_THIRD_PARTY_DIR "${CCS_THIRD_PARTY_DIR}" ABSOLUTE)

set(CCS_WEBVIEW2_SDK_DIR "${CCS_THIRD_PARTY_DIR}/webview2-sdk" CACHE PATH "WebView2 SDK root")
set(CCS_PDFIUM_DIR "${CCS_THIRD_PARTY_DIR}/pdfium" CACHE PATH "PDFium root")
set(CCS_JSON_INCLUDE_DIR "${CCS_THIRD_PARTY_DIR}/json/include" CACHE PATH "nlohmann/json include root")
set(CCS_WEBP_DIR "${CCS_THIRD_PARTY_DIR}/libwebp" CACHE PATH "libwebp root")

# ---------------------------------------------------------------------------
# nlohmann/json (header only)
# ---------------------------------------------------------------------------
if(NOT EXISTS "${CCS_JSON_INCLUDE_DIR}/nlohmann/json.hpp")
    message(FATAL_ERROR
        "nlohmann/json is missing at ${CCS_JSON_INCLUDE_DIR}.\n"
        "Run:  powershell -NoProfile -File tools/prepare-deps.ps1")
endif()
add_library(ccs_json INTERFACE)
target_include_directories(ccs_json SYSTEM INTERFACE "${CCS_JSON_INCLUDE_DIR}")

# ---------------------------------------------------------------------------
# WebView2 SDK (header + static loader library)
# ---------------------------------------------------------------------------
set(CCS_WEBVIEW2_INCLUDE_DIR "${CCS_WEBVIEW2_SDK_DIR}/build/native/include")
set(CCS_WEBVIEW2_LIB_DIR "${CCS_WEBVIEW2_SDK_DIR}/build/native/x64")

if(NOT EXISTS "${CCS_WEBVIEW2_INCLUDE_DIR}/WebView2.h")
    message(FATAL_ERROR
        "WebView2 SDK headers are missing at ${CCS_WEBVIEW2_INCLUDE_DIR}.\n"
        "Run:  powershell -NoProfile -File tools/prepare-deps.ps1")
endif()

add_library(ccs_webview2 INTERFACE)
target_include_directories(ccs_webview2 SYSTEM INTERFACE "${CCS_WEBVIEW2_INCLUDE_DIR}")
target_link_libraries(ccs_webview2 INTERFACE
    "${CCS_WEBVIEW2_LIB_DIR}/WebView2LoaderStatic.lib"
    windowscodecs
    ole32
    oleaut32
    uuid
    version
    shlwapi
)

# ---------------------------------------------------------------------------
# PDFium (prebuilt C ABI, serialised by our own adapter)
# ---------------------------------------------------------------------------
set(CCS_PDFIUM_INCLUDE_DIR "${CCS_PDFIUM_DIR}/include")
if(NOT EXISTS "${CCS_PDFIUM_INCLUDE_DIR}/fpdfview.h")
    message(FATAL_ERROR
        "PDFium headers are missing at ${CCS_PDFIUM_INCLUDE_DIR}.\n"
        "Run:  powershell -NoProfile -File tools/prepare-deps.ps1")
endif()

add_library(ccs_pdfium INTERFACE)
target_include_directories(ccs_pdfium SYSTEM INTERFACE "${CCS_PDFIUM_INCLUDE_DIR}")
if(EXISTS "${CCS_PDFIUM_DIR}/lib/pdfium.dll.lib")
    target_link_libraries(ccs_pdfium INTERFACE "${CCS_PDFIUM_DIR}/lib/pdfium.dll.lib")
elseif(EXISTS "${CCS_PDFIUM_DIR}/lib/pdfium.lib")
    target_link_libraries(ccs_pdfium INTERFACE "${CCS_PDFIUM_DIR}/lib/pdfium.lib")
else()
    message(FATAL_ERROR "PDFium import library not found under ${CCS_PDFIUM_DIR}/lib.")
endif()
add_custom_target(ccs_pdfium_runtime ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CCS_PDFIUM_DIR}/bin/pdfium.dll"
        "${CCS_OUTPUT_BIN_DIR}/pdfium.dll"
    COMMENT "Staging pdfium.dll"
    VERBATIM)

# ---------------------------------------------------------------------------
# libwebp
#
# Cards get WebP from libwebp rather than from a Store codec pack, because the
# legacy program accepted WebP everywhere and the system codec is not guaranteed
# on a clean Windows installation.  libwebp is fetched as source and built by
# CMake as a static library so no extra DLL is shipped.
# ---------------------------------------------------------------------------
set(CCS_WEBP_SOURCE_DIR "${CCS_THIRD_PARTY_DIR}/src/libwebp-1.4.0/libwebp-1.4.0"
    CACHE PATH "libwebp source root")
get_filename_component(CCS_WEBP_SOURCE_DIR "${CCS_WEBP_SOURCE_DIR}" ABSOLUTE)
if(NOT EXISTS "${CCS_WEBP_SOURCE_DIR}/CMakeLists.txt")
    # be tolerant of a single-level extraction as well
    if(EXISTS "${CCS_THIRD_PARTY_DIR}/src/libwebp-1.4.0/CMakeLists.txt")
        set(CCS_WEBP_SOURCE_DIR "${CCS_THIRD_PARTY_DIR}/src/libwebp-1.4.0")
    else()
        message(FATAL_ERROR
            "libwebp sources are missing at ${CCS_WEBP_SOURCE_DIR}.\n"
            "Run:  powershell -NoProfile -File tools/prepare-deps.ps1 -Force")
    endif()
endif()

set(WEBP_BUILD_ANIM_UTILS OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_CWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_DWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_GIF2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_IMG2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_VWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPINFO OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPMUX OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(WEBP_USE_THREAD ON CACHE BOOL "" FORCE)
add_subdirectory("${CCS_WEBP_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/third_party/libwebp" EXCLUDE_FROM_ALL)

add_library(ccs_libwebp INTERFACE)
target_link_libraries(ccs_libwebp INTERFACE webp)
