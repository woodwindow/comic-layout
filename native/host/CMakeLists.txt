# ---------------------------------------------------------------------------
# Frontend orchestration.
#
# 04 §3: "CMake 编排正式前端构建和资源嵌入，形成可从源码根完成的发布流程；不依赖开发者
# 预先手工复制的 dist."
#
# Before this, embedded_frontend.cpp was only CONSUMED here. The documented workflow ordered
# npm build then embed_frontend.py then cmake, and getting the order wrong produced an EXE
# whose asset table was empty -- the app then showed a native dialog about missing assets
# instead of the UI. Nothing failed at build time, so the mistake surfaced only at launch.
#
# Now CMake runs the frontend build and the embed step itself, as a custom command that
# embedded_frontend.cpp depends on. The consequence is that a stale or missing bundle cannot
# be linked: the file is regenerated whenever the frontend sources change.
set(CCS_FRONTEND_DIR "${CMAKE_SOURCE_DIR}/frontend")
set(CCS_EMBED_SCRIPT "${CMAKE_SOURCE_DIR}/tools/embed_frontend.py")
set(CCS_EMBEDDED_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/embedded_frontend.cpp")

option(CCS_BUILD_FRONTEND
    "Build the Svelte frontend and regenerate the embedded assets during the CMake build"
    ON)

if(CCS_BUILD_FRONTEND)
    find_program(CCS_NPM_EXECUTABLE NAMES npm.cmd npm)
    find_package(Python3 COMPONENTS Interpreter QUIET)

    if(NOT CCS_NPM_EXECUTABLE)
        message(FATAL_ERROR
            "npm was not found. Install Node.js, or configure with -DCCS_BUILD_FRONTEND=OFF "
            "and run 'npm --prefix frontend run build' plus 'python tools/embed_frontend.py' "
            "yourself before building.")
    endif()
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR
            "Python 3 was not found; tools/embed_frontend.py is needed to embed the frontend.")
    endif()

    # Every frontend input, so touching a .svelte file regenerates the bundle.
    file(GLOB_RECURSE CCS_FRONTEND_SOURCES CONFIGURE_DEPENDS
        "${CCS_FRONTEND_DIR}/src/*.svelte"
        "${CCS_FRONTEND_DIR}/src/*.ts"
        "${CCS_FRONTEND_DIR}/src/*.css"
        "${CCS_FRONTEND_DIR}/index.html"
        "${CCS_FRONTEND_DIR}/package.json"
        "${CCS_FRONTEND_DIR}/vite.config.ts")

    add_custom_command(
        OUTPUT "${CCS_EMBEDDED_CPP}"
        # npm ci runs only when node_modules is absent: re-running it every build would make
        # an incremental build take seconds for no benefit.
        COMMAND ${CMAKE_COMMAND} -E echo "==> building the frontend bundle"
        COMMAND ${CMAKE_COMMAND}
            -DWORKING_DIR=${CCS_FRONTEND_DIR}
            -DNPM=${CCS_NPM_EXECUTABLE}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/resources/npm_build.cmake"
        COMMAND ${Python3_EXECUTABLE} "${CCS_EMBED_SCRIPT}"
        DEPENDS ${CCS_FRONTEND_SOURCES} "${CCS_EMBED_SCRIPT}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Building the Svelte frontend and embedding it into embedded_frontend.cpp"
        VERBATIM)
else()
    if(NOT EXISTS "${CCS_EMBEDDED_CPP}")
        message(FATAL_ERROR
            "CCS_BUILD_FRONTEND=OFF but src/embedded_frontend.cpp does not exist. "
            "Run 'python tools/embed_frontend.py' first.")
    endif()
endif()

add_custom_target(ccs_frontend DEPENDS "${CCS_EMBEDDED_CPP}")

# ---------------------------------------------------------------------------
# WebView2 host library: window, WebView2 plumbing, message pump.
# ---------------------------------------------------------------------------
add_library(ccs_host STATIC
    src/webview_host.cpp
    src/embedded_frontend.cpp
    src/folder_picker.cpp
)

# The host cannot be compiled before the embedded assets exist.
add_dependencies(ccs_host ccs_frontend)

target_include_directories(ccs_host PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_link_libraries(ccs_host PUBLIC
    ccs_protocol
    ccs_application
    ccs_webview2
    ole32
    oleaut32
    shell32
    advapi32
    user32
    gdi32)

target_link_libraries(ccs_host PRIVATE ccs_warnings ccs_win32)
set_target_properties(ccs_host PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# The application executable.
#
# Everything (frontend assets included) is compiled in, so the shipped directory needs
# only the EXE, pdfium.dll and the licence files.
#
# app.rc carries the icon, the version resource and the manifest (DPI awareness +
# longPathAware). 04 §3 requires all three; before this the EXE had only the default MSVC
# manifest, so it was neither DPI-aware nor long-path-aware at the OS level even though
# the code attempted both at runtime.
# ---------------------------------------------------------------------------
set(CCS_HOST_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/resources")

add_executable(ComicCollageStudioNative WIN32
    src/entry.cpp
    "${CCS_HOST_RESOURCES}/app.rc")
target_link_libraries(ComicCollageStudioNative PRIVATE ccs_host ccs_application ccs_warnings ccs_win32)
set_target_properties(ComicCollageStudioNative PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME "ComicCollageStudioNative"
    WIN32_EXECUTABLE TRUE
)
# The .rc compiles through the resource compiler, which needs its include directories for
# windows.h; the default MSVC setup already provides them.
set_source_files_properties("${CCS_HOST_RESOURCES}/app.rc"
    PROPERTIES LANGUAGE RC INCLUDE_DIRECTORIES "${CCS_HOST_RESOURCES}")
target_include_directories(ComicCollageStudioNative PRIVATE "${CCS_HOST_RESOURCES}")

# MSVC links a default manifest unless told not to, and two manifests in one binary is a
# hard error (CVT1100: duplicate resource type). Since app.manifest is the one that actually
# declares DPI awareness and longPathAware, the generated one is disabled.
target_link_options(ComicCollageStudioNative PRIVATE "/MANIFEST:NO")


add_dependencies(ComicCollageStudioNative ccs_pdfium_runtime)

# Copy the runtime dependency beside the executable so a debug run works without
# touching PATH.  The packaging script repeats this for the shipped layout.
add_custom_command(TARGET ComicCollageStudioNative POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CCS_PDFIUM_DIR}/bin/pdfium.dll"
        "$<TARGET_FILE_DIR:ComicCollageStudioNative>/pdfium.dll"
    COMMENT "Staging pdfium.dll beside the executable"
    VERBATIM)
