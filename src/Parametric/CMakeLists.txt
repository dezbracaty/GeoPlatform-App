cmake_minimum_required(VERSION 3.21)

project(Parametric)

set(CMAKE_AUTOMOC ON)

set(PARAMETRIC_HEADERS
    include/CommandPayloadNormalizer.hpp
    include/ParametricModelTypes.hpp
    include/ParametricErrors.hpp
    include/GraphMeshExecutor.hpp
    include/ParametricCommandNames.hpp
    include/ParametricResult.hpp
    include/GeometryCommandGateway.hpp
    include/GeometryCommandBridge.hpp
    include/ParametricOrchestrator.hpp
    include/TransactionAdapter.hpp
    include/TessellationService.hpp
    include/VersionCommitCoordinator.hpp
    include/ParametricModelRepository.hpp
)

set(PARAMETRIC_SOURCES
    src/CommandPayloadNormalizer.cpp
    src/GraphMeshExecutor.cpp
    src/GeometryCommandGateway.cpp
    src/GeometryCommandBridge.cpp
    src/ParametricOrchestrator.cpp
    src/TransactionAdapter.cpp
    src/TessellationService.cpp
    src/VersionCommitCoordinator.cpp
    src/ParametricModelRepository.cpp
)

add_library(Parametric STATIC
    ${PARAMETRIC_HEADERS}
    ${PARAMETRIC_SOURCES}
)

target_include_directories(Parametric
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(Parametric
    PUBLIC
        Qt6::Core
        BaseTypes
        AppDB
        Utils
)

# GraphMeshExecutor is OCCT-based and is not supported without OpenCASCADE.
if(NOT (OpenCASCADE_FOUND OR OCCT_FOUND))
    message(FATAL_ERROR "Parametric module requires OpenCASCADE (OCCT), but it is unavailable")
endif()

set(_parametric_occt_libs)
foreach(_lib TKernel TKMath TKG2d TKG3d TKBRep TKPrim TKTopAlgo TKGeomBase TKGeomAlgo TKBO TKOffset TKFillet TKMesh)
    if(TARGET OpenCASCADE::${_lib})
        list(APPEND _parametric_occt_libs OpenCASCADE::${_lib})
    elseif(TARGET OCCT::${_lib})
        list(APPEND _parametric_occt_libs OCCT::${_lib})
    elseif(TARGET ${_lib})
        list(APPEND _parametric_occt_libs ${_lib})
    endif()
endforeach()

if(_parametric_occt_libs)
    target_link_libraries(Parametric PRIVATE ${_parametric_occt_libs})
elseif(OpenCASCADE_LIBRARIES)
    target_link_libraries(Parametric PRIVATE ${OpenCASCADE_LIBRARIES})
elseif(OpenCASCADE_DIR)
    # Fallback for cases where OCCT is found in another CMake directory scope
    # and imported targets/variables are not propagated to this subdirectory.
    get_filename_component(_occt_cmake_dir "${OpenCASCADE_DIR}" ABSOLUTE)
    get_filename_component(_occt_cmake_parent "${_occt_cmake_dir}" DIRECTORY) # .../lib/cmake
    get_filename_component(_occt_lib_dir "${_occt_cmake_parent}" DIRECTORY)    # .../lib
    get_filename_component(_occt_root_dir "${_occt_lib_dir}" DIRECTORY)         # prefix

    set(_parametric_occt_manual_libs)
    foreach(_lib TKernel TKMath TKG2d TKG3d TKBRep TKPrim TKTopAlgo TKGeomBase TKGeomAlgo TKBO TKOffset TKFillet TKMesh)
        set(_lib_path "${_occt_lib_dir}/${CMAKE_SHARED_LIBRARY_PREFIX}${_lib}${CMAKE_SHARED_LIBRARY_SUFFIX}")
        if(EXISTS "${_lib_path}")
            list(APPEND _parametric_occt_manual_libs "${_lib_path}")
        endif()
    endforeach()

    if(_parametric_occt_manual_libs)
        target_link_libraries(Parametric PRIVATE ${_parametric_occt_manual_libs})
    endif()

    set(_occt_include_fallback "${_occt_root_dir}/include/opencascade")
    if(EXISTS "${_occt_include_fallback}")
        target_include_directories(Parametric PRIVATE "${_occt_include_fallback}")
    endif()
endif()

if(OpenCASCADE_INCLUDE_DIR)
    target_include_directories(Parametric PRIVATE ${OpenCASCADE_INCLUDE_DIR})
elseif(OpenCASCADE_INCLUDE_DIRS)
    target_include_directories(Parametric PRIVATE ${OpenCASCADE_INCLUDE_DIRS})
endif()

set_target_properties(Parametric PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)
