add_library(ccs_adapters STATIC
    src/win32_path.cpp
    src/wic_image_decoder.cpp
    src/image_encode_win.cpp
    src/d2d_renderer.cpp
    src/pdfium_pdf.cpp
)

target_include_directories(ccs_adapters PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_link_libraries(ccs_adapters PUBLIC
    ccs_ports
    ccs_libwebp
    ccs_pdfium
    windowscodecs
    d2d1
    dwrite
    bcrypt
    shell32
    ole32
    shlwapi)

target_link_libraries(ccs_adapters PRIVATE ccs_warnings ccs_win32)
set_target_properties(ccs_adapters PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
