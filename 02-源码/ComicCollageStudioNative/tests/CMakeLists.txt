# Native unit and integration tests.
#
# Every binary here is a normal CTest target; the harness lives in
# tests/support/test.h and needs no external framework.

ccs_add_test(ccs_test_py_numeric
    SOURCES native/py_numeric_test.cpp
    LIBS ccs_core)

ccs_add_test(ccs_test_natural_sort
    SOURCES native/natural_sort_test.cpp
    LIBS ccs_core)

ccs_add_test(ccs_test_paper
    SOURCES native/paper_test.cpp
    LIBS ccs_core)

ccs_add_fixture_test(ccs_test_imposition
    SOURCES native/imposition_test.cpp
    LIBS ccs_core ccs_json)

ccs_add_fixture_test(ccs_test_layout
    SOURCES native/layout_test.cpp
    LIBS ccs_core ccs_json)

ccs_add_test(ccs_test_asset_scan
    SOURCES native/asset_scan_test.cpp
    LIBS ccs_core)

ccs_add_fixture_test(ccs_test_cover
    SOURCES native/cover_test.cpp
    LIBS ccs_core ccs_json)
# M1 vertical slice: real adapters, real files, real PDF.
ccs_add_test(ccs_test_m1_slice
    SOURCES native/m1_slice_test.cpp
    LIBS ccs_core ccs_ports ccs_adapters)
ccs_add_test(ccs_test_adapters
    SOURCES native/adapter_test.cpp
    LIBS ccs_core ccs_ports ccs_adapters)
ccs_add_test(ccs_test_protocol
    SOURCES native/protocol_test.cpp
    LIBS ccs_core ccs_protocol)

ccs_add_test(ccs_test_job_manager
    SOURCES native/job_manager_test.cpp
    LIBS ccs_core ccs_application
    TIMEOUT 120)

ccs_add_test(ccs_test_file_output
    SOURCES native/file_output_test.cpp
    LIBS ccs_core ccs_application
    TIMEOUT 120)
ccs_add_test(ccs_test_asset_services
    SOURCES native/asset_services_test.cpp
    LIBS ccs_core ccs_application ccs_adapters
    TIMEOUT 120)
ccs_add_test(ccs_test_command_router
    SOURCES native/command_router_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_protocol ccs_json
    TIMEOUT 180)
ccs_add_test(ccs_test_export_services
    SOURCES native/export_services_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)
ccs_add_test(ccs_test_integration
    SOURCES native/integration_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_protocol ccs_ports ccs_json
    TIMEOUT 300)
ccs_add_test(ccs_test_cover_organize
    SOURCES native/cover_organize_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)

# ---------------------------------------------------------------------------
# Reference renderer: a development/verification CLI, not a shipped component.
#
# tools/measure_visual_diff.py runs this to render the same collage with the same engine
# the application uses, so native output can be compared against the legacy Pillow output
# without going through WebView2.
# ---------------------------------------------------------------------------
add_executable(ccs_render_reference tools/render_reference.cpp)
target_link_libraries(ccs_render_reference PRIVATE
    ccs_core ccs_ports ccs_adapters ccs_json ccs_warnings ccs_win32)
set_target_properties(ccs_render_reference PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CCS_OUTPUT_BIN_DIR}")

# Resource probe: repeats render+encode+write in one process and reports its own handle
# and working-set figures.  tools/measure_resources.py drives it.
add_executable(ccs_resource_probe tools/resource_probe.cpp)
target_link_libraries(ccs_resource_probe PRIVATE
    ccs_core ccs_ports ccs_adapters ccs_warnings ccs_win32 psapi)
set_target_properties(ccs_resource_probe PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CCS_OUTPUT_BIN_DIR}")

# Protocol probe: prints the REAL router responses so the TypeScript client's declared
# field names can be checked against what the host actually sends.
add_executable(ccs_protocol_probe tools/protocol_probe.cpp)
target_link_libraries(ccs_protocol_probe PRIVATE
    ccs_core ccs_ports ccs_adapters ccs_application ccs_json ccs_warnings ccs_win32)
target_compile_definitions(ccs_protocol_probe PRIVATE
    CCS_REPO_ROOT="${CMAKE_SOURCE_DIR}")
set_target_properties(ccs_protocol_probe PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CCS_OUTPUT_BIN_DIR}")
ccs_add_test(ccs_test_fault_injection
    SOURCES native/fault_injection_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)
ccs_add_test(ccs_test_project_store
    SOURCES native/project_store_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 180)
ccs_add_test(ccs_test_batch_pipeline
    SOURCES native/batch_pipeline_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)
ccs_add_test(ccs_test_long_path
    SOURCES native/long_path_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)
ccs_add_test(ccs_test_format_matrix
    SOURCES native/format_matrix_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)
ccs_add_test(ccs_test_file_safety
    SOURCES native/file_safety_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports
    TIMEOUT 300)
ccs_add_test(ccs_test_webview_runtime
    SOURCES native/webview_runtime_test.cpp
    LIBS ccs_host ccs_core ccs_warnings ccs_win32
    TIMEOUT 180)
ccs_add_test(ccs_test_protocol_robustness
    SOURCES native/protocol_robustness_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports ccs_protocol ccs_json
    TIMEOUT 180)

# Acceptance probe: drives every workspace through the REAL router on a fixture tree and
# prints one JSON object. tools/acceptance_run.py judges the filesystem it produced.
#
# This is not a CTest target: it needs the fixtures and deliberately mutates them (the tidy
# is previewed, the tree changes, and the stale confirm must be refused), so it is run once
# per acceptance pass rather than as a unit test.
add_executable(ccs_acceptance_probe tools/acceptance_probe.cpp)
add_executable(ccs_fixture_session tools/fixture_session.cpp)
target_link_libraries(ccs_fixture_session PRIVATE
    ccs_core ccs_ports ccs_adapters ccs_application ccs_json ccs_warnings ccs_win32)
target_link_libraries(ccs_acceptance_probe PRIVATE
    ccs_core ccs_ports ccs_adapters ccs_application ccs_json ccs_warnings ccs_win32)
set_target_properties(ccs_acceptance_probe PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CCS_OUTPUT_BIN_DIR}")

# Benchmark: the timings 04 section 6 asks for, measured on fixed synthetic input so the
# performance report carries numbers instead of a list of 未执行 items.
add_executable(ccs_benchmark tools/benchmark.cpp)
target_link_libraries(ccs_benchmark PRIVATE
    ccs_core ccs_ports ccs_adapters ccs_application ccs_json ccs_warnings ccs_win32 psapi)
set_target_properties(ccs_benchmark PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CCS_OUTPUT_BIN_DIR}")
ccs_add_test(ccs_test_preview_store
    SOURCES native/preview_store_test.cpp
    LIBS ccs_core ccs_application ccs_ports
    TIMEOUT 120)

# Cross-layer behaviour: the deferred dialog protocol, plan identity and version refusal,
# file grants, preview/thumbnail authorisation, and the tidy scan/plan/execute result
# semantics. These are the checks that would have caught the four P0 blockers.
ccs_add_test(ccs_test_crosslayer
    SOURCES native/crosslayer_test.cpp
    LIBS ccs_core ccs_ports ccs_application ccs_adapters ccs_protocol ccs_json
    TIMEOUT 300)

# P0: the tidy must execute the plan the user confirmed.
#
# These cases mutate a real isolated directory between preview and confirm -- a source
# replaced, a same-named target created -- and require the host to refuse rather than move
# something the user never approved. Executed plans are also consumed once, so a repeated
# confirm cannot race the first one.
ccs_add_test(ccs_test_organize_plan
    SOURCES native/organize_plan_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports ccs_protocol ccs_json
    TIMEOUT 180)

# P1: the batch page must show the books the runner will actually use, and the step
# contracts the runner will actually enforce, instead of a one-level image scan.
ccs_add_test(ccs_test_batch_preflight
    SOURCES native/batch_preflight_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports ccs_protocol ccs_json
    TIMEOUT 180)

# P1: the cover page must render a REAL cover from the native planner, and the geometry it
# reports must equal what the exporter will use. Crop marks are never in a preview.
ccs_add_test(ccs_test_cover_preview
    SOURCES native/cover_preview_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_ports ccs_protocol ccs_json
    TIMEOUT 180)
ccs_add_test(ccs_test_corrected_imposition
    SOURCES native/corrected_imposition_test.cpp
    LIBS ccs_core ccs_application ccs_adapters ccs_protocol ccs_ports ccs_json
    TIMEOUT 300)

add_executable(ccs_print_plan_samples tools/print_plan_samples.cpp)
target_link_libraries(ccs_print_plan_samples PRIVATE
    ccs_core ccs_application ccs_json ccs_warnings)
set_target_properties(ccs_print_plan_samples PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
