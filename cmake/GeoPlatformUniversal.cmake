# Configure a lightweight build driver. Each CPU retains its own real project
# and dependency cache; no multi-architecture third-party build is requested.
if(NOT CMAKE_HOST_APPLE)
    message(FATAL_ERROR "Universal application presets require macOS")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/GeoPlatformBuildInputs.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/GeoPlatformProduct.cmake")
project(GeoPlatformUniversal LANGUAGES NONE)
geoplatform_validate_build_inputs()
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "The installer workflow fixes Release.")
endif()
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
find_package(Git REQUIRED)
if(NOT Qt6_DIR)
    find_path(Qt6_DIR Qt6Config.cmake HINTS ${CMAKE_PREFIX_PATH}
        PATH_SUFFIXES lib/cmake/Qt6)
endif()
if(NOT EXISTS "${Qt6_DIR}/Qt6Config.cmake")
    message(FATAL_ERROR "Set cmake.configureEnvironment.Qt6_DIR to the selected Qt lib/cmake/Qt6 directory")
endif()

set(_universal_target GeoPlatform)
set(_universal_sdk_args)
if(EXISTS "${CMAKE_SOURCE_DIR}/App/CMakeLists.txt")
    set(_universal_target geoplatform_build)
else()
    if(NOT DEFINED GEOPLATFORM_SDK_ROOT OR "${GEOPLATFORM_SDK_ROOT}" STREQUAL "")
        message(FATAL_ERROR "Standalone Universal App requires an explicit GEOPLATFORM_SDK_ROOT; see README.md")
    endif()
    get_filename_component(GEOPLATFORM_SDK_ROOT "${GEOPLATFORM_SDK_ROOT}" ABSOLUTE)
    list(APPEND _universal_sdk_args --sdk-root "${GEOPLATFORM_SDK_ROOT}")
endif()
set(_universal_environment)
foreach(_input CMAKE_MAKE_PROGRAM CMAKE_FETCH_CACHE Python3_EXECUTABLE
        GIT_EXECUTABLE PERL_EXECUTABLE CMAKE_TOOLCHAIN_FILE CMAKE_C_COMPILER CMAKE_CXX_COMPILER)
    if(DEFINED ${_input} AND NOT "${${_input}}" STREQUAL "")
        list(APPEND _universal_environment "${_input}=${${_input}}")
    endif()
endforeach()
set(_universal_command "${CMAKE_COMMAND}" -E env ${_universal_environment}
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/build_macos_universal.py"
    --source-dir "${CMAKE_SOURCE_DIR}" --cmake "${CMAKE_COMMAND}"
    --build-dir "${CMAKE_BINARY_DIR}"
    --qt-dir "${Qt6_DIR}" --config "${CMAKE_BUILD_TYPE}"
    ${_universal_sdk_args} --target "${_universal_target}")
add_custom_target(GeoPlatform ALL
    COMMAND ${_universal_command}
    COMMENT "Build, deploy and verify macOS arm64 + x86_64 ${CMAKE_BUILD_TYPE}"
    USES_TERMINAL VERBATIM)
add_custom_target(geoplatform_build DEPENDS GeoPlatform)
if(_universal_target STREQUAL "GeoPlatform" AND CMAKE_BUILD_TYPE STREQUAL "Release")
    file(REAL_PATH "${CMAKE_BINARY_DIR}" _universal_build)
    add_custom_target(GeoPlatform_installer
        COMMAND "${CMAKE_COMMAND}" -DBUILD_DIRECTORY=${_universal_build}
            -DMODE=prepare -P "${CMAKE_CURRENT_LIST_DIR}/MacInstallerTask.cmake"
        COMMAND ${_universal_command} --dmg
        COMMAND "${CMAKE_COMMAND}" -DBUILD_DIRECTORY=${_universal_build}
            -DMODE=record -P "${CMAKE_CURRENT_LIST_DIR}/MacInstallerTask.cmake"
        COMMENT "Build, deploy, verify and package macOS Universal installer"
        USES_TERMINAL VERBATIM)
    add_custom_target(GeoPlatform_installer_cleanup
        COMMAND "${CMAKE_COMMAND}" -DBUILD_DIRECTORY=${_universal_build}
            -DMODE=cleanup -P "${CMAKE_CURRENT_LIST_DIR}/MacInstallerTask.cmake"
        VERBATIM)
    message(STATUS "GEOPLATFORM_TASK_BUILD_DIRECTORY=${_universal_build}")
endif()
message(STATUS "Universal App: ${CMAKE_BINARY_DIR}/${PROJECT_APP_NAME}.app")
if(CMAKE_EXPORT_COMPILE_COMMANDS)
    message(STATUS "Compile commands are provided by the architecture-specific build directories")
endif()
