add_library(ccs_ports INTERFACE)
target_include_directories(ccs_ports INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/native/core/include>)
target_link_libraries(ccs_ports INTERFACE ccs_core)
