include_guard(GLOBAL)
if(NOT CMAKE_BUILD_TYPE OR CMAKE_CONFIGURATION_TYPES)
    message(FATAL_ERROR "Select one SDK configuration with -DCMAKE_BUILD_TYPE=Release or Debug")
endif()
set(_sdk_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(MSVC)
    string(REGEX REPLACE "^x64$" "AMD64" _sdk_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
elseif(CMAKE_OSX_ARCHITECTURES)
    set(_sdk_arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
if(NOT DEFINED GPLATFORM_SDK_ROOT AND NOT "$ENV{GPLATFORM_SDK_ROOT}" STREQUAL "")
    set(GPLATFORM_SDK_ROOT "$ENV{GPLATFORM_SDK_ROOT}" CACHE PATH "Selected platform SDK checkout or package")
endif()
if(NOT DEFINED GPLATFORM_SDK_ROOT OR "${GPLATFORM_SDK_ROOT}" STREQUAL "")
    message(FATAL_ERROR "Set GPLATFORM_SDK_ROOT explicitly to the selected platform SDK checkout or package/SDK directory. See README.md; no SDK submodule fallback is supported.")
endif()
set(_sdk_slot "${GPLATFORM_SDK_ROOT}/${_sdk_arch}/${CMAKE_BUILD_TYPE}")
if(NOT EXISTS "${_sdk_slot}/sdk-build.json")
    file(GLOB _available_sdk_builds RELATIVE "${GPLATFORM_SDK_ROOT}" "${GPLATFORM_SDK_ROOT}/*/*/sdk-build.json")
    message(FATAL_ERROR "The selected SDK has no ${CMAKE_SYSTEM_NAME}/${_sdk_arch}/${CMAKE_BUILD_TYPE} package at ${_sdk_slot}. Available builds: ${_available_sdk_builds}. Fetch a matching SDK from the platform branch (macos/windows), materialize its LFS files, and set GPLATFORM_SDK_ROOT to that checkout or exported package/SDK.")
endif()
# Check files used by configure and link, including runtime DLLs. LFS metadata
# and CMake packages must be materialized before parsing them.
file(GLOB_RECURSE _sdk_files "${_sdk_slot}/lib/*.a" "${_sdk_slot}/lib/*.lib"
    "${_sdk_slot}/lib/*.o" "${_sdk_slot}/lib/*.obj"
    "${_sdk_slot}/objects/*.o" "${_sdk_slot}/objects/*.obj"
    "${_sdk_slot}/lib/*.cmake" "${_sdk_slot}/lib/*.dll" "${_sdk_slot}/bin/*.dll"
    "${_sdk_slot}/lib/*.dylib" "${_sdk_slot}/lib/*.so*")
list(APPEND _sdk_files "${_sdk_slot}/sdk-build.json")
foreach(_sdk_file IN LISTS _sdk_files)
    file(READ "${_sdk_file}" _first_line LIMIT 100)
    if(_first_line MATCHES "^version https://git-lfs.github.com/spec/")
        message(FATAL_ERROR "SDK contains Git LFS pointers. Install Git LFS and run git lfs pull inside ${GPLATFORM_SDK_ROOT}.")
    endif()
endforeach()
file(READ "${_sdk_slot}/sdk-build.json" _sdk_info)
string(JSON _sdk_system GET "${_sdk_info}" CMAKE_SYSTEM_NAME)
if(NOT _sdk_system STREQUAL CMAKE_SYSTEM_NAME)
    message(FATAL_ERROR "This SDK was built for ${_sdk_system}; consumer uses ${CMAKE_SYSTEM_NAME}")
endif()
string(JSON _sdk_format ERROR_VARIABLE _sdk_format_error GET "${_sdk_info}" SDK_FORMAT)
if(_sdk_format_error OR NOT _sdk_format EQUAL 3)
    message(FATAL_ERROR "This App requires SDK format 3 with UI package 1. Build and package a matching SDK in the root project; source UI providers and older SDKs cannot be mixed.")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/source_inputs.py" verify
    --third-party "${CMAKE_CURRENT_LIST_DIR}/../ThirdParty"
    --manifest "${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/source-inputs.json"
    --metadata "${_sdk_slot}/sdk-build.json"
    --sdk-root "${_sdk_slot}" --mode consumer
    COMMAND_ERROR_IS_FATAL ANY)

if(NOT EXISTS "${_sdk_slot}/lib/cmake/GPlatformSDK/GPlatformSDKConfig.cmake")
    message(FATAL_ERROR "Cannot load GPlatformSDK: package configuration is missing from ${_sdk_slot}")
endif()
string(JSON _sdk_compiler GET "${_sdk_info}" CMAKE_CXX_COMPILER_ID)
string(JSON _sdk_compiler_version GET "${_sdk_info}" CMAKE_CXX_COMPILER_VERSION)
if(NOT "${_sdk_compiler}" STREQUAL "${CMAKE_CXX_COMPILER_ID}")
    message(FATAL_ERROR "SDK compiler ${_sdk_compiler} does not match ${CMAKE_CXX_COMPILER_ID}")
endif()
if(MSVC)
    string(REGEX MATCH "^[0-9]+\\.[0-9]+" _sdk_msvc "${_sdk_compiler_version}")
    string(REGEX MATCH "^[0-9]+\\.[0-9]+" _local_msvc "${CMAKE_CXX_COMPILER_VERSION}")
    if(NOT _sdk_msvc STREQUAL _local_msvc)
        message(FATAL_ERROR "SDK requires the MSVC ${_sdk_msvc} toolset; local compiler is ${CMAKE_CXX_COMPILER_VERSION}")
    endif()
    string(JSON _sdk_runtime GET "${_sdk_info}" CMAKE_MSVC_RUNTIME_LIBRARY)
    if(NOT _sdk_runtime STREQUAL "${CMAKE_MSVC_RUNTIME_LIBRARY}")
        message(FATAL_ERROR "CMAKE_MSVC_RUNTIME_LIBRARY must match the SDK: ${_sdk_runtime}")
    endif()
endif()

# Apply the producer's existing version/feature inputs before fetching anything.
string(JSON _sdk_dependencies GET "${_sdk_info}" DEPENDENCIES)
string(JSON _sdk_dependency_count LENGTH "${_sdk_dependencies}")
math(EXPR _sdk_dependency_last "${_sdk_dependency_count} - 1")
foreach(index RANGE ${_sdk_dependency_last})
    string(JSON key MEMBER "${_sdk_dependencies}" ${index})
    if(key STREQUAL "GPLATFORM_ENABLE_FILAMENT" OR key MATCHES "^FILAMENT_")
        message(FATAL_ERROR
            "The selected SDK owns Filament (${key}). Use the paired SDK for this App.")
    endif()
    if(key MATCHES "^VTK_")
        message(FATAL_ERROR
            "The selected SDK owns VTK (${key}). Use the paired SDK for this App.")
    endif()
endforeach()
foreach(index RANGE ${_sdk_dependency_last})
    string(JSON key MEMBER "${_sdk_dependencies}" ${index})
    string(JSON expected GET "${_sdk_dependencies}" "${key}")
    set(_sdk_requested "${${key}}")
    if(key STREQUAL "SMOOTHUI_BUILD_STATIC_LIB" AND DEFINED ${key})
        if(${key})
            set(_sdk_requested ON)
        else()
            set(_sdk_requested OFF)
        endif()
    endif()
    if(DEFINED ${key} AND NOT "${_sdk_requested}" STREQUAL "${expected}")
        message(FATAL_ERROR "${key}=${${key}} conflicts with the SDK requirement ${expected}. Use matching SDK dependencies.")
    endif()
    set(${key} "${expected}")
endforeach()
string(JSON _sdk_qt_version GET "${_sdk_info}" Qt6_VERSION)
if(CMAKE_HOST_WIN32)
    find_package(Qt6 ${_sdk_qt_version} EXACT CONFIG COMPONENTS Core Gui Qml Quick QuickControls2 Network Quick3D Concurrent Multimedia Widgets OpenGL OpenGLWidgets Sql
        PATHS "${Qt6_DIR}" NO_DEFAULT_PATH)
else()
    find_package(Qt6 ${_sdk_qt_version} EXACT COMPONENTS Core Gui Qml Quick QuickControls2 Network Quick3D Concurrent Multimedia Widgets OpenGL OpenGLWidgets Sql)
endif()
if(NOT Qt6_FOUND)
    message(FATAL_ERROR
        "This SDK requires Qt ${_sdk_qt_version} EXACT: ${Qt6_NOT_FOUND_MESSAGE}\n"
        "Set Qt6_DIR to the directory containing Qt6Config.cmake, or CMAKE_PREFIX_PATH to the Qt installation prefix; an IDE Qt Kit is also supported.\n"
        "Example: cmake --preset release -DQt6_DIR=\"<Qt>/lib/cmake/Qt6\"\n"
        "Use a new build directory when changing Qt installations.")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/GPlatformThirdParty.cmake")
# Detect recipes/ABI inputs that disagree after provider resolution as well.
foreach(index RANGE ${_sdk_dependency_last})
    string(JSON key MEMBER "${_sdk_dependencies}" ${index})
    string(JSON expected GET "${_sdk_dependencies}" "${key}")
    if(NOT "${${key}}" STREQUAL "${expected}")
        message(FATAL_ERROR "Provider ${key}=${${key}} does not match the SDK input ${expected}")
    endif()
endforeach()
set(GPlatformSDK_DIR "${_sdk_slot}/lib/cmake/GPlatformSDK" CACHE PATH "Selected SDK package" FORCE)
find_package(GPlatformSDK CONFIG REQUIRED PATHS "${GPlatformSDK_DIR}" NO_DEFAULT_PATH)
get_property(_sdk_renderer_targets GLOBAL PROPERTY GPLATFORM_RENDERER_BACKEND_TARGETS)
get_property(_sdk_renderer_factories GLOBAL PROPERTY GPLATFORM_RENDERER_BACKEND_FACTORY_FUNCTIONS)
if(TARGET RendererBackendFilament OR TARGET GPlatform::RendererBackendFilament OR
   "RendererBackendFilament" IN_LIST _sdk_renderer_targets OR
   "GPlatform::RendererBackendFilament" IN_LIST _sdk_renderer_targets OR
   "registerFilamentRendererBackend" IN_LIST _sdk_renderer_factories)
    message(FATAL_ERROR "The selected SDK exports the built-in Filament provider. Use the paired SDK for this App.")
endif()
if(TARGET RendererBackendVtk OR TARGET GPlatform::RendererBackendVtk OR
   "RendererBackendVtk" IN_LIST _sdk_renderer_targets OR
   "GPlatform::RendererBackendVtk" IN_LIST _sdk_renderer_targets OR
   "registerVtkRendererBackend" IN_LIST _sdk_renderer_factories)
    message(FATAL_ERROR "The selected SDK exports the built-in VTK provider. Use the paired SDK for this App.")
endif()
set(GPLATFORM_I18N_EXTRA_SOURCES "${_sdk_slot}/share/ui/i18n/ui_messages.hpp")

function(gplatform_get_sdk_runtime_files output)
    if(APPLE)
        file(GLOB runtime CONFIGURE_DEPENDS "${_sdk_slot}/lib/*.dylib")
    elseif(WIN32)
        file(GLOB runtime CONFIGURE_DEPENDS "${_sdk_slot}/lib/*.dll")
    else()
        file(GLOB runtime CONFIGURE_DEPENDS "${_sdk_slot}/lib/*.so*")
    endif()
    set(${output} "${runtime}" PARENT_SCOPE)
endfunction()

function(gplatform_deploy_sdk_runtime target)
    gplatform_get_sdk_runtime_files(runtime)
    if(APPLE)
        set(destination "$<TARGET_FILE_DIR:${target}>/../Frameworks")
        set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "@executable_path/../Frameworks")
    elseif(WIN32)
        set(destination "$<TARGET_FILE_DIR:${target}>")
    else()
        set(destination "$<TARGET_FILE_DIR:${target}>")
    endif()
    if(runtime)
        set(stamp "${CMAKE_CURRENT_BINARY_DIR}/${target}-sdk-runtime.stamp")
        # One process per library avoids Windows command-line length limits.
        set(copy_commands "")
        foreach(library IN LISTS runtime)
            list(APPEND copy_commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${library}" "${destination}")
        endforeach()
        add_custom_command(OUTPUT "${stamp}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${destination}"
            ${copy_commands}
            COMMAND "${CMAKE_COMMAND}" -E touch "${stamp}"
            DEPENDS ${runtime} "${_sdk_slot}/sdk-manifest.json"
            COMMAND_EXPAND_LISTS VERBATIM)
        add_custom_target(${target}_sdk_runtime DEPENDS "${stamp}")
        add_dependencies(${target} ${target}_sdk_runtime)
    endif()
endfunction()
