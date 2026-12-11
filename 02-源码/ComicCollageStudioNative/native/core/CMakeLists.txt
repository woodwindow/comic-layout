add_library(ccs_core STATIC
    src/py_numeric.cpp
    src/natural_sort.cpp
    src/paper.cpp
    src/recipe.cpp
    src/imposition.cpp
    src/layout.cpp
    src/cover.cpp
    src/asset_scan.cpp
    src/result.cpp
)

target_include_directories(ccs_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(ccs_core PRIVATE ccs_warnings)

# The core is deliberately dependency free: no Windows headers, no WebView2, no
# PDFium, no JSON. tests/native/layering_test enforces this so the "pure core"
# boundary cannot erode.
target_compile_definitions(ccs_core PUBLIC
    CCS_CORE_UNICODE_VERSION_MAJOR=16
    CCS_CORE_UNICODE_VERSION_MINOR=0
)

set_target_properties(ccs_core PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
)
