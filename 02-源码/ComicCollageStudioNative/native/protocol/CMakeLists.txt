add_library(ccs_protocol STATIC
    src/message.cpp
)

target_include_directories(ccs_protocol PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_link_libraries(ccs_protocol PUBLIC ccs_core ccs_json)
target_link_libraries(ccs_protocol PRIVATE ccs_warnings)
set_target_properties(ccs_protocol PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
