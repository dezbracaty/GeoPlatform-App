set(task_key "$ENV{GEOPLATFORM_CI_TASK_KEY}")
if(CMAKE_HOST_APPLE AND NOT task_key)
    string(RANDOM LENGTH 32 ALPHABET 0123456789abcdef nonce)
    set(task_key "local-macos-${nonce}-regression")
    set(local_task_environment "GEOPLATFORM_CI_TASK_KEY=${task_key}")
endif()
if(task_key)
    if((NOT local_task_environment AND NOT task_key MATCHES "^[0-9]+-[0-9]+-[0-9]+-regression$") OR
       NOT IS_ABSOLUTE "${TESTING_DIRECTORY}")
        message(FATAL_ERROR "Invalid CI regression result identity or directory")
    endif()
    file(MAKE_DIRECTORY "${TESTING_DIRECTORY}")
    file(REAL_PATH "${TESTING_DIRECTORY}" resolved_testing)
    if(NOT resolved_testing STREQUAL TESTING_DIRECTORY)
        message(FATAL_ERROR "Redirected CTest results directory")
    endif()
    set(native_junit "${TESTING_DIRECTORY}/ci-native.xml")
    set(journal_receipt "${TESTING_DIRECTORY}/ci-journal.json")
    file(REMOVE "${native_junit}" "${journal_receipt}")
    if(local_task_environment)
        file(REMOVE "${TESTING_DIRECTORY}/ci-regression.json" "${TESTING_DIRECTORY}/ci-regression.json.tmp"
            "${journal_receipt}.tmp")
    endif()
    set(native_options --output-junit "${native_junit}" --output-log "${TESTING_DIRECTORY}/ci-native.log")
    set(journal_options --output-log "${TESTING_DIRECTORY}/ci-journal.log")
    set(journal_environment "${CMAKE_COMMAND}" -E env ${local_task_environment}
        "GEOPLATFORM_CI_JOURNAL_RECEIPT=${journal_receipt}")
endif()

set(native_environment)
if(CMAKE_HOST_APPLE)
    # A Journal selection must not change native/unit-test fixture discovery.
    set(native_environment --unset=GEOPLATFORM_REGRESSION_CASES)
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${native_environment}
    --modify "PATH=path_list_prepend:${APP_RUNTIME_DIRECTORY}"
    --modify "PATH=path_list_prepend:${QT_RUNTIME_DIRECTORY}"
    "${CTEST_COMMAND}" --preset regression-native ${native_options}
    RESULT_VARIABLE native_result)
execute_process(COMMAND ${journal_environment} "${CTEST_COMMAND}" --preset regression-journal ${journal_options}
    RESULT_VARIABLE journal_result)

if(task_key)
    # execute_process may also report a launch failure as text.
    foreach(stage IN ITEMS native journal)
        if(NOT "${${stage}_result}" MATCHES "^[0-9]+$")
            set(${stage}_result 1)
        endif()
    endforeach()
    set(receipt "${TESTING_DIRECTORY}/ci-regression.json")
    file(WRITE "${receipt}.tmp"
        "{\"task_key\":\"${task_key}\",\"native_exit\":${native_result},\"journal_exit\":${journal_result}}\n")
    file(RENAME "${receipt}.tmp" "${receipt}")
    message(STATUS "GEOPLATFORM_TASK_RESULT=${receipt}")
endif()

message(STATUS "Regression results: native=${native_result}, Journal=${journal_result}")
if(NOT native_result STREQUAL "0" OR NOT journal_result STREQUAL "0")
    message(FATAL_ERROR "Regression failed. See the native and Journal test results above.")
endif()
