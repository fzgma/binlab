execute_process(COMMAND "${PROBE}" --fixture "${KIND}" "${FIXTURE}"
    RESULT_VARIABLE fixture_result ERROR_VARIABLE fixture_error)
if(NOT fixture_result STREQUAL "0")
    message(FATAL_ERROR "Cannot create stdin fixture: ${fixture_error}")
endif()
execute_process(COMMAND "${PROBE}" "${FORMAT}" INPUT_FILE "${FIXTURE}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 10)
if(NOT result STREQUAL "${EXPECTED_EXIT}" OR NOT output STREQUAL "${EXPECTED_OUTPUT}")
    message(FATAL_ERROR "stdin ${KIND}/${FORMAT}: exit=${result}, output=${output}, stderr=${error}")
endif()
