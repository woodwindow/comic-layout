# Build the Svelte frontend.
#
# Invoked by CMake as a script so the npm invocation is expressed once, with the arguments
# CMake's COMMAND cannot pass cleanly (npm needs a shell on Windows because it is npm.cmd).
#
# Parameters (all required):
#   WORKING_DIR  the frontend directory
#   NPM          the npm executable CMake found
#
# Fails loudly: a frontend build error must stop the native build, not leave a stale bundle
# that silently ships.
if(NOT DEFINED WORKING_DIR)
    message(FATAL_ERROR "npm_build.cmake: WORKING_DIR is required")
endif()
if(NOT DEFINED NPM)
    message(FATAL_ERROR "npm_build.cmake: NPM is required")
endif()

# npm ci only when there is no installed tree: re-running it on every build would dominate
# incremental build time for no benefit.
if(NOT EXISTS "${WORKING_DIR}/node_modules")
    message(STATUS "Installing frontend dependencies (npm ci)")
    execute_process(
        COMMAND "${NPM}" ci --no-audit --no-fund
        WORKING_DIRECTORY "${WORKING_DIR}"
        RESULT_VARIABLE install_result
        OUTPUT_VARIABLE install_output
        ERROR_VARIABLE install_error)
    if(NOT install_result EQUAL 0)
        message(FATAL_ERROR
            "npm ci failed in ${WORKING_DIR} (exit ${install_result}).\n"
            "${install_output}\n${install_error}")
    endif()
endif()

message(STATUS "Building the frontend bundle (npm run build)")
execute_process(
    COMMAND "${NPM}" run build
    WORKING_DIRECTORY "${WORKING_DIR}"
    RESULT_VARIABLE build_result
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error)
if(NOT build_result EQUAL 0)
    message(FATAL_ERROR
        "npm run build failed in ${WORKING_DIR} (exit ${build_result}).\n"
        "${build_output}\n${build_error}")
endif()

# Verify the bundle actually exists: a "successful" build that produced nothing must not
# proceed to the embed step, which would then write an empty asset table.
if(NOT EXISTS "${WORKING_DIR}/dist/index.html")
    message(FATAL_ERROR
        "npm run build reported success but ${WORKING_DIR}/dist/index.html is missing. "
        "The embedded assets would be empty and the application would show no UI.")
endif()

message(STATUS "Frontend bundle built")
