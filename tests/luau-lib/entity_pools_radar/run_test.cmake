foreach(var RUNNER EXAMPLE TEST_DIR LIB NATIVES WORK)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/tests")
file(COPY "${EXAMPLE}" DESTINATION "${WORK}")
file(COPY "${TEST_DIR}/" DESTINATION "${WORK}/tests")

execute_process(
    COMMAND "${RUNNER}" "${WORK}" --lib "${LIB}" --natives "${NATIVES}"
    TIMEOUT 30
    RESULT_VARIABLE exit_code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
)
if(NOT exit_code EQUAL 0)
    message(FATAL_ERROR "entity_pools_radar smoke test failed (exit ${exit_code}):\n${out}\n${err}")
endif()
message(STATUS "${out}")
