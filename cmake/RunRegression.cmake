execute_process(COMMAND "${CTEST_COMMAND}" --preset regression-native
    RESULT_VARIABLE native_result)
execute_process(COMMAND "${CTEST_COMMAND}" --preset regression-journal
    RESULT_VARIABLE journal_result)

message(STATUS "Regression results: native=${native_result}, Journal=${journal_result}")
if(NOT native_result STREQUAL "0" OR NOT journal_result STREQUAL "0")
    message(FATAL_ERROR "Regression failed. See the native and Journal test results above.")
endif()
