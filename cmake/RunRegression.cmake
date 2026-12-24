set(task_key "$ENV{GPLATFORM_CI_TASK_KEY}")
if(NOT task_key)
    string(RANDOM LENGTH 32 ALPHABET 0123456789abcdef nonce)
    set(task_key "local-${nonce}-regression")
    set(local_task_environment "GPLATFORM_CI_TASK_KEY=${task_key}")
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
    file(REMOVE "${native_junit}" "${journal_receipt}" "${journal_receipt}.tmp"
        "${TESTING_DIRECTORY}/ci-regression.json" "${TESTING_DIRECTORY}/ci-regression.json.tmp")
    set(native_options --output-junit "${native_junit}" --output-log "${TESTING_DIRECTORY}/ci-native.log")
    set(journal_options --output-log "${TESTING_DIRECTORY}/ci-journal.log")
    set(journal_environment "${CMAKE_COMMAND}" -E env ${local_task_environment}
        "GPLATFORM_CI_JOURNAL_RECEIPT=${journal_receipt}")
endif()

set(native_environment)
if(CMAKE_HOST_APPLE)
    # A Journal selection must not change native/unit-test fixture discovery.
    set(native_environment --unset=GPLATFORM_REGRESSION_CASES)
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${native_environment}
    --modify "PATH=path_list_prepend:${APP_RUNTIME_DIRECTORY}"
    --modify "PATH=path_list_prepend:${QT_RUNTIME_DIRECTORY}"
    "${CTEST_COMMAND}" --preset regression-native ${native_options}
    RESULT_VARIABLE native_result)
execute_process(COMMAND ${journal_environment} "${CTEST_COMMAND}" --preset regression-journal ${journal_options}
    RESULT_VARIABLE journal_result)

# The Journal process owns business validation. Accept only its fresh,
# task-scoped verdict and a usable report under this App's result directory.
set(journal_verified false)
if(EXISTS "${journal_receipt}" AND NOT IS_SYMLINK "${journal_receipt}" AND NOT IS_DIRECTORY "${journal_receipt}")
    file(READ "${journal_receipt}" journal)
    string(JSON journal_key ERROR_VARIABLE key_error GET "${journal}" task_key)
    string(JSON session ERROR_VARIABLE session_error GET "${journal}" session)
    string(JSON passed_type ERROR_VARIABLE passed_error TYPE "${journal}" full_passed)
    string(JSON summary_sha256 ERROR_VARIABLE digest_error GET "${journal}" summary_sha256)
    if(NOT key_error AND NOT session_error AND NOT passed_error AND NOT digest_error
            AND journal_key STREQUAL task_key AND passed_type STREQUAL "BOOLEAN"
            AND IS_ABSOLUTE "${session}" AND EXISTS "${session}/summary.json")
        file(REAL_PATH "${APP_DIRECTORY}/output/regression" journal_root)
        file(REAL_PATH "${session}" resolved_session)
        cmake_path(IS_PREFIX journal_root "${resolved_session}" NORMALIZE inside)
        if(inside AND resolved_session STREQUAL session AND NOT IS_SYMLINK "${session}/summary.json"
                AND NOT IS_DIRECTORY "${session}/summary.json")
            file(READ "${session}/summary.json" journal_summary)
            file(SHA256 "${session}/summary.json" report_sha256)
            string(JSON scope ERROR_VARIABLE scope_error GET "${journal_summary}" selectionScope)
            string(JSON full_passed GET "${journal}" full_passed)
            if(summary_sha256 STREQUAL report_sha256 AND NOT scope_error AND scope STREQUAL "all"
                    AND full_passed AND (NOT CMAKE_HOST_APPLE OR "$ENV{GPLATFORM_REGRESSION_CASES}" STREQUAL ""))
                set(journal_verified true)
            endif()
        endif()
    endif()
endif()

if(task_key)
    # execute_process may also report a launch failure as text.
    foreach(stage IN ITEMS native journal)
        if(NOT "${${stage}_result}" MATCHES "^[0-9]+$")
            set(${stage}_result 1)
        endif()
    endforeach()
    set(receipt "${TESTING_DIRECTORY}/ci-regression.json")
    file(WRITE "${receipt}.tmp"
        "{\"task_key\":\"${task_key}\",\"native_exit\":${native_result},\"journal_exit\":${journal_result},\"journal_verified\":${journal_verified}}\n")
    file(RENAME "${receipt}.tmp" "${receipt}")
    message(STATUS "GPLATFORM_TASK_RESULT=${receipt}")
endif()

message(STATUS "Regression results: native=${native_result}, Journal=${journal_result}, full pass=${journal_verified}")
if(NOT native_result STREQUAL "0" OR NOT journal_result STREQUAL "0" OR NOT journal_verified)
    message(FATAL_ERROR "Regression failed. See the native and Journal test results above.")
endif()
