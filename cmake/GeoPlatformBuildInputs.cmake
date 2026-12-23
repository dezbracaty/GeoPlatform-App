include_guard(GLOBAL)

# Ref selection belongs to the configure entry, before either native or
# universal configuration reads product files. Never check out the controller.
function(_geoplatform_git directory output)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${_geoplatform_git_environment}
        "${GIT_EXECUTABLE}" -C "${directory}"
        -c submodule.recurse=false ${_geoplatform_git_config} ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE value ERROR_VARIABLE error
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Git failed in ${directory}: ${error}")
    endif()
    set(${output} "${value}" PARENT_SCOPE)
endfunction()

function(_geoplatform_check_clean directory app)
    set(exclusions)
    if(app)
        # TestAssets is checked separately by its preparation helper.
        set(exclusions -- . ":(exclude)tests/TestAssets")
    endif()
    _geoplatform_git("${directory}" dirty status --porcelain
        --untracked-files=all --ignore-submodules=all ${exclusions})
    if(dirty)
        message(FATAL_ERROR "Refusing to change modified sources in ${directory}:\n${dirty}")
    endif()
endfunction()

function(_geoplatform_checkout directory url ref output)
    execute_process(COMMAND "${GIT_EXECUTABLE}" check-ref-format --allow-onelevel "${ref}"
        RESULT_VARIABLE invalid OUTPUT_QUIET ERROR_QUIET)
    if(invalid OR ref MATCHES "^-")
        message(FATAL_ERROR "Invalid source ref: ${ref}")
    endif()
    if(NOT EXISTS "${directory}/.git")
        if(EXISTS "${directory}")
            file(GLOB contents "${directory}/*" "${directory}/.[!.]*")
            if(contents)
                message(FATAL_ERROR "Refusing to initialize nonempty checkout: ${directory}")
            endif()
        endif()
        _geoplatform_git("${CMAKE_CURRENT_SOURCE_DIR}" ignored clone --no-checkout "${url}" "${directory}")
    endif()
    _geoplatform_git("${directory}" top rev-parse --show-toplevel)
    file(REAL_PATH "${directory}" expected)
    if(NOT top STREQUAL expected)
        message(FATAL_ERROR "Not a source checkout root: ${directory}")
    endif()
    _geoplatform_git("${directory}" origin remote get-url origin)
    string(REGEX REPLACE "\\.git$" "" origin "${origin}")
    string(REGEX REPLACE "\\.git$" "" expected_url "${url}")
    if(NOT origin STREQUAL expected_url)
        message(FATAL_ERROR "Unexpected source remote in ${directory}: ${origin}")
    endif()
    string(LENGTH "${ref}" ref_length)
    if(ref MATCHES "^[0-9a-fA-F]+$" AND ref_length EQUAL 40)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}"
            rev-parse --verify "${ref}^{commit}" RESULT_VARIABLE missing
            OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    else()
        set(missing 1)
    endif()
    if(missing)
        _geoplatform_git("${directory}" ignored fetch --no-tags origin "${ref}")
        _geoplatform_git("${directory}" commit rev-parse --verify "FETCH_HEAD^{commit}")
    endif()
    _geoplatform_git("${directory}" ignored checkout --detach "${commit}")
    set(${output} "${commit}" PARENT_SCOPE)
endfunction()

# Preserve the CI source-byte contract formerly applied by the Python checkout
# path. SDK provenance hashes the working files, including their line endings.
function(_geoplatform_prepare_orca directory)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}"
        config --local --get-regexp "^core\\.(autocrlf|eol)$"
        OUTPUT_VARIABLE policy OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(policy MATCHES "core.autocrlf false" AND policy MATCHES "core.eol lf")
        return()
    endif()
    _geoplatform_git("${directory}" git_dir rev-parse --absolute-git-dir)
    string(RANDOM LENGTH 16 ALPHABET "0123456789abcdef" nonce)
    set(index "${git_dir}/geoplatform-index-${nonce}")
    list(APPEND _geoplatform_git_environment "GIT_INDEX_FILE=${index}")
    _geoplatform_git("${directory}" ignored read-tree HEAD)
    _geoplatform_git("${directory}" ignored -c core.autocrlf=false -c core.eol=lf
        checkout-index --all --force --index)
    _geoplatform_git("${directory}" ignored -c core.autocrlf=false -c core.eol=lf
        update-index --refresh)
    file(RENAME "${index}" "${git_dir}/index")
    _geoplatform_git("${directory}" ignored config --local core.autocrlf false)
    _geoplatform_git("${directory}" ignored config --local core.eol lf)
endfunction()

function(geoplatform_initialize_sources)
    # Only source preparation receives the read credential. Never inherit it in
    # the selected App's configure/build commands or persist it in a cache.
    set(_geoplatform_git_environment GIT_TERMINAL_PROMPT=0)
    set(_geoplatform_git_config "")
    if(NOT "$ENV{GEOPLATFORM_SOURCE_GIT_AUTH}" STREQUAL "")
        list(APPEND _geoplatform_git_environment "GIT_CONFIG_COUNT=1"
            "GIT_CONFIG_KEY_0=http.https://github.com/.extraheader"
            "GIT_CONFIG_VALUE_0=$ENV{GEOPLATFORM_SOURCE_GIT_AUTH}")
        # On Windows, cmake -E env drops empty environment values.
        set(_geoplatform_git_config -c credential.helper=)
    endif()
    unset(ENV{GEOPLATFORM_SOURCE_GIT_AUTH})
    unset(ENV{GEOPLATFORM_SOURCE_TOKEN})
    if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR OR
       ("$ENV{APP_REF}" STREQUAL "" AND "$ENV{SDK_REF}" STREQUAL "" AND
        "$ENV{LIBSLICER_REF}" STREQUAL "" AND "$ENV{TEST_ASSETS_REF}" STREQUAL ""))
        return()
    endif()
    find_package(Git REQUIRED)
    set(root "$ENV{GEOPLATFORM_CI_SOURCE_ROOT}")
    if(NOT root)
        set(root "${CMAKE_BINARY_DIR}/S")
    endif()
    get_filename_component(root "${root}" ABSOLUTE)
    file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}" controller)
    file(REAL_PATH "${root}/App" app)
    if(app STREQUAL controller)
        message(FATAL_ERROR "Selected App must be separate from the configuring control checkout: ${app}")
    endif()
    # Check all existing source checkouts before changing any of them. A
    # different clean Orca HEAD is a dependency selection, not an App edit.
    set(sources "${app}" "${app}/ThirdParty/OrcaSlicer")
    if(NOT "$ENV{SDK_REF}" STREQUAL "")
        list(APPEND sources "${root}/SDK")
    endif()
    foreach(source IN LISTS sources)
        if(EXISTS "${source}/.git")
            if(source STREQUAL app)
                _geoplatform_check_clean("${source}" TRUE)
            else()
                _geoplatform_check_clean("${source}" FALSE)
            endif()
        endif()
    endforeach()
    set(app_ref "$ENV{APP_REF}")
    if(NOT app_ref)
        _geoplatform_git("${controller}" app_ref rev-parse HEAD)
    endif()
    _geoplatform_checkout("${app}" "https://github.com/dezbracaty/GeoPlatform-App.git"
        "${app_ref}" app_sha)
    set(orca "${app}/ThirdParty/OrcaSlicer")
    set(orca_ref "$ENV{LIBSLICER_REF}")
    if(NOT orca_ref)
        _geoplatform_git("${app}" gitlink ls-tree HEAD ThirdParty/OrcaSlicer)
        if(NOT gitlink MATCHES "^160000 commit ([0-9a-f]+)")
            message(FATAL_ERROR "Selected App has no OrcaSlicer gitlink")
        endif()
        set(orca_ref "${CMAKE_MATCH_1}")
    endif()
    _geoplatform_checkout("${orca}" "https://github.com/dezbracaty/OrcaSlicer.git"
        "${orca_ref}" orca_sha)
    _geoplatform_git("${orca}" ignored submodule update --init --recursive)
    _geoplatform_prepare_orca("${orca}")

    set(sdk_ref "$ENV{SDK_REF}")
    if(sdk_ref)
        set(sdk "${root}/SDK")
        # Materialize only after the checkout has been pinned.
        set(skip_smudge "$ENV{GIT_LFS_SKIP_SMUDGE}")
        set(ENV{GIT_LFS_SKIP_SMUDGE} 1)
        _geoplatform_checkout("${sdk}" "https://github.com/dezbracaty/GeoPlatform-SDK.git"
            "${sdk_ref}" sdk_sha)
        set(ENV{GIT_LFS_SKIP_SMUDGE} "${skip_smudge}")
        if(CMAKE_HOST_APPLE)
            _geoplatform_git("${sdk}" ignored lfs pull
                "--include=arm64/${CMAKE_BUILD_TYPE}/**,x86_64/${CMAKE_BUILD_TYPE}/**" --exclude=)
        else()
            _geoplatform_git("${sdk}" ignored lfs pull)
        endif()
    else()
        set(sdk "${GEOPLATFORM_SDK_ROOT}")
        if(NOT sdk)
            set(sdk "$ENV{GEOPLATFORM_SDK_ROOT}")
        endif()
        if(NOT sdk)
            message(FATAL_ERROR "Set GEOPLATFORM_SDK_ROOT or SDK_REF for the selected App")
        endif()
        get_filename_component(sdk "${sdk}" ABSOLUTE)
        if(EXISTS "${sdk}/.git")
            _geoplatform_git("${sdk}" sdk_sha rev-parse HEAD)
        else()
            set(sdk_sha "package")
        endif()
    endif()
    set(TEST_ASSETS_REF "$ENV{TEST_ASSETS_REF}")
    if(NOT TEST_ASSETS_REF STREQUAL "")
        include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/thirdparty/fetch_test_assets.cmake")
        _test_assets_prepare("${app}")
        set(GEOPLATFORM_TEST_ASSETS_SHA "${GEOPLATFORM_TEST_ASSETS_SHA}" PARENT_SCOPE)
        message(STATUS "GEOPLATFORM_SELECTED_TEST_ASSETS=${GEOPLATFORM_TEST_ASSETS_SHA} SOURCE=${app}/tests/TestAssets")
    endif()
    message(STATUS "GEOPLATFORM_SELECTED_APP=${app_sha} SOURCE=${app}")
    message(STATUS "GEOPLATFORM_SELECTED_LIBSLICER=${orca_sha} SOURCE=${orca}")
    message(STATUS "GEOPLATFORM_SELECTED_SDK=${sdk_sha} SOURCE=${sdk}")
    set(_geoplatform_selected_app "${app}" PARENT_SCOPE)
    set(GEOPLATFORM_SDK_ROOT "${sdk}" PARENT_SCOPE)
endfunction()

# A selected App configures itself with its original preset and product paths.
# Only the public build targets are relayed through the fixed control checkout.
function(geoplatform_configure_selected_app)
    string(TOLOWER "${CMAKE_BUILD_TYPE}" configuration)
    if(GEOPLATFORM_LOCAL_REGRESSION)
        set(preset regression)
    elseif(GEOPLATFORM_UNIVERSAL_BUILD)
        set(preset "universal_${configuration}")
    elseif(CMAKE_HOST_APPLE AND GEOPLATFORM_TARGET_ARCH)
        if(GEOPLATFORM_TARGET_ARCH STREQUAL "arm64")
            set(preset "arm_${configuration}")
        else()
            set(preset "x86_${configuration}")
        endif()
    else()
        set(preset "${configuration}")
    endif()
    set(command "${CMAKE_COMMAND}" -E env --unset=APP_REF --unset=SDK_REF --unset=LIBSLICER_REF
        --unset=TEST_ASSETS_REF --unset=GEOPLATFORM_SOURCE_GIT_AUTH --unset=GEOPLATFORM_SOURCE_TOKEN
        "${CMAKE_COMMAND}")
    set(inputs "-DGEOPLATFORM_SDK_ROOT=${GEOPLATFORM_SDK_ROOT}")
    foreach(input CMAKE_FETCH_CACHE CMAKE_MAKE_PROGRAM Qt6_DIR CMAKE_PREFIX_PATH
            CMAKE_TOOLCHAIN_FILE CMAKE_C_COMPILER CMAKE_CXX_COMPILER
            CMAKE_OSX_DEPLOYMENT_TARGET GEOPLATFORM_TEST_ASSETS_SHA
            Python3_EXECUTABLE GIT_EXECUTABLE PERL_EXECUTABLE)
        if(DEFINED ${input} AND NOT "${${input}}" STREQUAL "")
            string(REPLACE ";" "\\;" value "${${input}}")
            list(APPEND inputs "-D${input}=${value}")
        endif()
    endforeach()
    execute_process(COMMAND ${command} --preset "${preset}" ${inputs}
        WORKING_DIRECTORY "${_geoplatform_selected_app}" COMMAND_ERROR_IS_FATAL ANY)
    add_custom_target(GeoPlatform ALL
        COMMAND ${command} --build --preset "${preset}"
        WORKING_DIRECTORY "${_geoplatform_selected_app}" USES_TERMINAL VERBATIM)
    if(GEOPLATFORM_UNIVERSAL_BUILD)
        add_custom_target(geoplatform_build DEPENDS GeoPlatform)
    endif()
    if(GEOPLATFORM_LOCAL_REGRESSION)
        add_custom_target(GeoPlatform_regression
            # Older selected Apps may still have a downloading fixture. Check
            # readiness with the fixed controller before entering that runner.
            COMMAND ${command} "-DAPP_DIRECTORY=${_geoplatform_selected_app}"
                "-DGEOPLATFORM_TEST_ASSETS_SHA=${GEOPLATFORM_TEST_ASSETS_SHA}" -DTEST_ASSETS_REF=
                -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/thirdparty/fetch_test_assets.cmake"
            COMMAND ${command} --build --preset regression-check
            WORKING_DIRECTORY "${_geoplatform_selected_app}" USES_TERMINAL VERBATIM)
    elseif(CMAKE_BUILD_TYPE STREQUAL "Release" AND
           (GEOPLATFORM_UNIVERSAL_BUILD OR NOT CMAKE_HOST_APPLE))
        foreach(target GeoPlatform_installer GeoPlatform_installer_cleanup)
            add_custom_target(${target}
                COMMAND ${command} --build --preset "${preset}" --target "${target}"
                WORKING_DIRECTORY "${_geoplatform_selected_app}" USES_TERMINAL VERBATIM)
        endforeach()
    endif()
endfunction()

option(GEOPLATFORM_BUILD_TESTS "Build GeoPlatform tests" OFF)
option(GEOPLATFORM_LOCAL_REGRESSION "Register the local regression workflow targets" OFF)

function(geoplatform_add_test_assets_fixture app)
    add_test(NAME TestAssetsReady
        COMMAND "${CMAKE_COMMAND}" "-DAPP_DIRECTORY=${app}"
            "-DGEOPLATFORM_TEST_ASSETS_SHA=${GEOPLATFORM_TEST_ASSETS_SHA}"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/thirdparty/fetch_test_assets.cmake")
    set_tests_properties(TestAssetsReady PROPERTIES FIXTURES_SETUP TestAssets)
endfunction()

# Cache/command-line values take precedence over environment defaults.
foreach(_input GEOPLATFORM_TARGET_ARCH CMAKE_FETCH_CACHE CMAKE_TOOLCHAIN_FILE
        CMAKE_C_COMPILER CMAKE_CXX_COMPILER CMAKE_MAKE_PROGRAM
        Python3_EXECUTABLE GIT_EXECUTABLE PERL_EXECUTABLE Qt6_DIR)
    if(NOT DEFINED ${_input} AND DEFINED ENV{${_input}} AND NOT "$ENV{${_input}}" STREQUAL "")
        set(${_input} "$ENV{${_input}}" CACHE STRING "Build input: ${_input}")
    endif()
endforeach()
foreach(_path_input CMAKE_FETCH_CACHE CMAKE_TOOLCHAIN_FILE
        Python3_EXECUTABLE GIT_EXECUTABLE PERL_EXECUTABLE Qt6_DIR)
    if(${_path_input})
        file(TO_CMAKE_PATH "${${_path_input}}" ${_path_input})
    endif()
endforeach()
if(CMAKE_HOST_WIN32)
    if(NOT Qt6_DIR)
        message(FATAL_ERROR
            "Qt6_DIR is required on Windows. Set it to the directory containing Qt6Config.cmake.\n"
            "VS Code: set cmake.configureEnvironment.Qt6_DIR in .vscode/settings.json.\n"
            "CLI: set the Qt6_DIR environment variable or pass -DQt6_DIR=\"<Qt>/lib/cmake/Qt6\".")
    endif()
    if(NOT IS_DIRECTORY "${Qt6_DIR}" OR NOT EXISTS "${Qt6_DIR}/Qt6Config.cmake"
            OR IS_DIRECTORY "${Qt6_DIR}/Qt6Config.cmake")
        message(FATAL_ERROR
            "Qt6_DIR does not contain Qt6Config.cmake: ${Qt6_DIR}\n"
            "Select the matching MSVC Qt installation's lib/cmake/Qt6 directory.\n"
            "Update Qt6_DIR in .vscode/settings.json, the environment, or the CMake cache.")
    endif()
endif()
if(GEOPLATFORM_TARGET_ARCH AND CMAKE_HOST_APPLE)
    set(_requested_arch "${GEOPLATFORM_TARGET_ARCH}")
    if(_requested_arch STREQUAL "x64")
        set(_requested_arch x86_64)
    endif()
    if(CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL _requested_arch)
        message(FATAL_ERROR "GEOPLATFORM_TARGET_ARCH conflicts with CMAKE_OSX_ARCHITECTURES.")
    endif()
    set(CMAKE_OSX_ARCHITECTURES "${_requested_arch}" CACHE STRING "Target architecture")
endif()

if(NOT CMAKE_FETCH_CACHE)
    if(CMAKE_HOST_WIN32)
        set(_home "$ENV{USERPROFILE}")
    else()
        set(_home "$ENV{HOME}")
    endif()
    if(NOT _home)
        message(FATAL_ERROR "Cannot determine user home. Set CMAKE_FETCH_CACHE to a writable directory.")
    endif()
    set(CMAKE_FETCH_CACHE "${_home}/.cmake_fetch_cache" CACHE PATH "Dependency cache directory" FORCE)
endif()
cmake_path(ABSOLUTE_PATH CMAKE_FETCH_CACHE BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" NORMALIZE)
set(ENV{CMAKE_FETCH_CACHE} "${CMAKE_FETCH_CACHE}")

if(CMAKE_TOOLCHAIN_FILE AND NOT EXISTS "${CMAKE_TOOLCHAIN_FILE}")
    message(FATAL_ERROR "CMAKE_TOOLCHAIN_FILE does not exist: ${CMAKE_TOOLCHAIN_FILE}")
endif()
if(CMAKE_GENERATOR STREQUAL "Ninja")
    if(NOT CMAKE_MAKE_PROGRAM AND CMAKE_HOST_WIN32)
        # VS ships Ninja alongside CMake; prefer it over unrelated PATH tools.
        get_filename_component(_geoplatform_cmake_bin "${CMAKE_COMMAND}" DIRECTORY)
        find_program(CMAKE_MAKE_PROGRAM NAMES ninja
            PATHS "${_geoplatform_cmake_bin}/../../Ninja" NO_DEFAULT_PATH)
    endif()
    if(NOT CMAKE_MAKE_PROGRAM)
        find_program(CMAKE_MAKE_PROGRAM NAMES ninja)
    endif()
    if(NOT CMAKE_MAKE_PROGRAM OR NOT EXISTS "${CMAKE_MAKE_PROGRAM}")
        message(FATAL_ERROR "Ninja was not found. Install Ninja on PATH or set CMAKE_MAKE_PROGRAM to its executable.")
    endif()
    execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" --version
        RESULT_VARIABLE _ninja_result OUTPUT_QUIET ERROR_QUIET TIMEOUT 10)
    if(NOT "${_ninja_result}" STREQUAL "0")
        message(FATAL_ERROR "CMAKE_MAKE_PROGRAM cannot run: ${CMAKE_MAKE_PROGRAM}")
    endif()
endif()
