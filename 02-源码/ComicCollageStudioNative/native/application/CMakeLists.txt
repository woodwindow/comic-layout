add_library(ccs_application STATIC
    src/job_manager.cpp
    src/file_output_service.cpp
    src/asset_services.cpp
    src/command_router.cpp
    src/export_services.cpp
    src/cover_and_organize.cpp
    src/preview_store.cpp
    src/project_store.cpp
    src/print_plan.cpp
    src/batch_pipeline.cpp
)

target_include_directories(ccs_application PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_link_libraries(ccs_application PUBLIC
    ccs_core
    ccs_ports
    ccs_adapters
    ccs_protocol
    ccs_json)

target_link_libraries(ccs_application PRIVATE ccs_warnings ccs_win32)
set_target_properties(ccs_application PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
