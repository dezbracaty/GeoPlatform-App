cmake_minimum_required(VERSION 3.21)

project(RendererBackendVtk LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS Core Gui OpenGL Concurrent)

if(NOT TARGET GeoPlatform::RendererBackendSDK)
    message(FATAL_ERROR
        "RendererBackendVtk requires the GeoPlatform::RendererBackendSDK target")
endif()
if(NOT COMMAND geoplatform_register_renderer_backend_module)
    message(FATAL_ERROR
        "RendererBackendVtk requires the host renderer composition functions")
endif()

add_library(RendererBackendVtk STATIC)
add_library(GeoPlatform::RendererBackendVtk ALIAS RendererBackendVtk)

set(VTK_BACKEND_PRIVATE_DIR "${CMAKE_CURRENT_LIST_DIR}/src/private")
set(VTK_BACKEND_DBSYNC_DIR "${VTK_BACKEND_PRIVATE_DIR}/DBSync")

target_sources(RendererBackendVtk
    PRIVATE
        src/VtkRendererBackend.cpp
        src/VtkRendererSession.cpp
        src/VtkBackendRegistration.cpp
        src/VtkAntialiasingSettings.cpp
        include/VtkAntialiasingSettings.hpp
        include/VtkBackendRegistration.hpp
        src/private/VtkRendererSession.hpp

        src/private/DBRenderAdapter.cpp
        src/private/renderThread.cpp
        src/private/PickExecutor.cpp
        src/private/RenderingContext.cpp
        src/private/DBRenderAdapter.hpp
        src/private/renderThread.hpp
        src/private/VtkFrameExchange.hpp

        src/private/DBSync/IDBSync.cpp
        src/private/DBSync/VtkDBSyncFactory.cpp
)

# App integration tests can use these headers and definitions without linking
# the archive a second time. AppRendering owns the product archive linkage.
add_library(RendererBackendVtkContract INTERFACE)
target_include_directories(RendererBackendVtkContract INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>)
target_link_libraries(RendererBackendVtkContract INTERFACE AppRendererBackend)
if(GEOPLATFORM_BUILD_TESTS)
    target_compile_definitions(RendererBackendVtkContract INTERFACE GEOPLATFORM_VTK_FRAME_TESTS)
endif()

target_include_directories(RendererBackendVtk
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/src
        ${VTK_BACKEND_PRIVATE_DIR}
        ${VTK_BACKEND_DBSYNC_DIR}
        ${VTK_INCLUDE_DIRS}
)

target_link_libraries(RendererBackendVtk
    PUBLIC RendererBackendVtkContract
    PRIVATE
        BaseTypes
        GeoPlatform::RendererBackendSDK
        RenderPreferences
        Qt6::OpenGL
        Qt6::Concurrent
        ${VTK_LIBRARIES}
)

target_compile_features(RendererBackendVtk PUBLIC cxx_std_20)

set_target_properties(RendererBackendVtk PROPERTIES
    AUTOMOC ON
    AUTORCC OFF
    AUTOUIC OFF
)

geoplatform_register_renderer_backend_module(
    TARGET RendererBackendVtk
    CATEGORY APP_DOCUMENT
    FACTORY_FUNCTION registerVtkRendererBackend)

if(COMMAND vtk_module_autoinit)
    vtk_module_autoinit(
        TARGETS RendererBackendVtk
        MODULES ${VTK_LIBRARIES}
    )
endif()

if(GEOPLATFORM_BUILD_TESTS OR GEOPLATFORM_BUILD_SDK_CHECKS)
    add_executable(RendererViewContractCheck
        tests/RendererViewContractCheck.cpp
    )
    target_compile_features(RendererViewContractCheck PRIVATE cxx_std_20)
    target_include_directories(RendererViewContractCheck PRIVATE
        ${VTK_BACKEND_PRIVATE_DIR}
        ${VTK_BACKEND_DBSYNC_DIR}
    )
    target_link_libraries(RendererViewContractCheck PRIVATE
        GeoPlatform::RendererBackendSDK
        AppDB
        Document
    )
    geoplatform_link_self_registering_modules(
        RendererViewContractCheck RendererBackendVtk)
    add_test(NAME RendererViewContractCheck COMMAND RendererViewContractCheck)
    add_test(NAME VtkAntialiasingPreferencesCheck COMMAND RendererViewContractCheck --antialiasing)
    if(WIN32)
        set_tests_properties(RendererViewContractCheck VtkAntialiasingPreferencesCheck PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:GeoPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()
