cmake_minimum_required(VERSION 3.24)

set(report "${CMAKE_CURRENT_BINARY_DIR}/results.xml")
file(REMOVE "${report}")

set(config_args)
if(NOT "${TEST_CONFIG}" STREQUAL "")
    list(APPEND config_args -C "${TEST_CONFIG}")
endif()

execute_process(
    COMMAND "${CTEST_COMMAND}" ${config_args} --parallel 1 --no-tests=error --output-on-failure
        -R "^toneferry[.](FIRST-01|LOCAL-01)$" --output-junit "${report}"
    RESULT_VARIABLE result
)
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "Offline acceptance CTest run failed (${result}).")
endif()

# CTest can return success when only one required test ran. Require a passing result for each ID.
file(READ "${report}" report_xml)
string(REGEX MATCHALL "<testcase[ \t\r\n]+[^>]*>" testcases "${report_xml}")
foreach(id IN ITEMS FIRST-01 LOCAL-01)
    set(passed FALSE)
    foreach(testcase IN LISTS testcases)
        if(testcase MATCHES "[ \t\r\n]name=\"toneferry[.]${id}\"" AND
           testcase MATCHES "[ \t\r\n]status=\"run\"")
            set(passed TRUE)
            break()
        endif()
    endforeach()
    if(NOT passed)
        message(FATAL_ERROR "toneferry.${id} did not run and pass; see ${report}.")
    endif()
endforeach()
