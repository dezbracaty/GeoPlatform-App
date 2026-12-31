cmake_minimum_required(VERSION 3.21)

project(RendererBackendFilament LANGUAGES CXX)

if(DEFINED GEOPLATFORM_ENABLE_FILAMENT AND NOT GEOPLATFORM_ENABLE_FILAMENT)
    return()
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui OpenGL)

if(NOT TARGET GeoPlatform::RendererBackendSDK)
    message(FATAL_ERROR
        "RendererBackendFilament requires GeoPlatform::RendererBackendSDK")
endif()
if(NOT TARGET Filament::Filament)
    message(FATAL_ERROR
        "RendererBackendFilament requires the imported Filament::Filament target")
endif()
if(NOT TARGET Filament::matc OR
   NOT TARGET Filament::cmgen OR
   NOT TARGET Filament::resgen)
    message(FATAL_ERROR
        "RendererBackendFilament requires matc, cmgen and resgen "
        "from the official Filament package")
endif()
if(NOT TARGET Filament::ktxreader)
    message(FATAL_ERROR
        "RendererBackendFilament requires the Filament KTX reader library")
endif()
if(NOT COMMAND geoplatform_register_renderer_backend_module)
    message(FATAL_ERROR
        "RendererBackendFilament requires the App renderer provider registration function")
endif()

add_library(RendererBackendFilament STATIC)
add_library(GeoPlatform::RendererBackendFilament ALIAS RendererBackendFilament)

set(FILAMENT_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")

set(FILAMENT_SHOWCASE_MATERIAL
    "${CMAKE_CURRENT_LIST_DIR}/materials/ShowcaseRefraction.mat")
set(FILAMENT_SHOWCASE_MATERIAL_INC
    "${FILAMENT_GENERATED_DIR}/ShowcaseRefractionMaterial.inc")
add_custom_command(
    OUTPUT "${FILAMENT_SHOWCASE_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:Filament::matc>"
        -p desktop
        -a opengl
        -f header
        -o "${FILAMENT_SHOWCASE_MATERIAL_INC}"
        "${FILAMENT_SHOWCASE_MATERIAL}"
    DEPENDS
        "${FILAMENT_SHOWCASE_MATERIAL}"
        Filament::matc
    COMMENT "Compiling Filament screen-space-refraction material"
    VERBATIM)

set(FILAMENT_STANDARD_PBR_MATERIAL
    "${CMAKE_CURRENT_LIST_DIR}/materials/StandardPbr.mat")
set(FILAMENT_STANDARD_PBR_MATERIAL_INC
    "${FILAMENT_GENERATED_DIR}/StandardPbrMaterial.inc")
add_custom_command(
    OUTPUT "${FILAMENT_STANDARD_PBR_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:Filament::matc>"
        -p desktop
        -a opengl
        -f header
        -o "${FILAMENT_STANDARD_PBR_MATERIAL_INC}"
        "${FILAMENT_STANDARD_PBR_MATERIAL}"
    DEPENDS
        "${FILAMENT_STANDARD_PBR_MATERIAL}"
        Filament::matc
    COMMENT "Compiling Filament standard PBR material"
    VERBATIM)

set(FILAMENT_STANDARD_UNLIT_MATERIAL
    "${CMAKE_CURRENT_LIST_DIR}/materials/StandardUnlit.mat")
set(FILAMENT_STANDARD_UNLIT_MATERIAL_INC
    "${FILAMENT_GENERATED_DIR}/StandardUnlitMaterial.inc")
add_custom_command(
    OUTPUT "${FILAMENT_STANDARD_UNLIT_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:Filament::matc>"
        -p desktop
        -a opengl
        -f header
        -o "${FILAMENT_STANDARD_UNLIT_MATERIAL_INC}"
        "${FILAMENT_STANDARD_UNLIT_MATERIAL}"
    DEPENDS
        "${FILAMENT_STANDARD_UNLIT_MATERIAL}"
        Filament::matc
    COMMENT "Compiling Filament standard unlit material"
    VERBATIM)

set(FILAMENT_TRANSPARENT_OVERLAY_MATERIAL
    "${CMAKE_CURRENT_LIST_DIR}/materials/TransparentOverlay.mat")
set(FILAMENT_TRANSPARENT_OVERLAY_MATERIAL_INC
    "${FILAMENT_GENERATED_DIR}/TransparentOverlayMaterial.inc")
add_custom_command(
    OUTPUT "${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:Filament::matc>"
        -p desktop
        -a opengl
        -f header
        -o "${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL_INC}"
        "${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL}"
    DEPENDS
        "${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL}"
        Filament::matc
    COMMENT "Compiling Filament transparent overlay material"
    VERBATIM)

set(FILAMENT_TEXTURED_PBR_MATERIAL
    "${CMAKE_CURRENT_LIST_DIR}/materials/TexturedPbr.mat")
set(FILAMENT_TEXTURED_PBR_MATERIAL_INC
    "${FILAMENT_GENERATED_DIR}/TexturedPbrMaterial.inc")
add_custom_command(
    OUTPUT "${FILAMENT_TEXTURED_PBR_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:Filament::matc>"
        -p desktop
        -a opengl
        -f header
        -o "${FILAMENT_TEXTURED_PBR_MATERIAL_INC}"
        "${FILAMENT_TEXTURED_PBR_MATERIAL}"
    DEPENDS
        "${FILAMENT_TEXTURED_PBR_MATERIAL}"
        Filament::matc
    COMMENT "Compiling Filament textured PBR material"
    VERBATIM)

set(FILAMENT_TEXTURED_UNLIT_MATERIAL
    "${CMAKE_CURRENT_LIST_DIR}/materials/TexturedUnlit.mat")
set(FILAMENT_TEXTURED_UNLIT_MATERIAL_INC
    "${FILAMENT_GENERATED_DIR}/TexturedUnlitMaterial.inc")
add_custom_command(
    OUTPUT "${FILAMENT_TEXTURED_UNLIT_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:Filament::matc>"
        -p desktop
        -a opengl
        -f header
        -o "${FILAMENT_TEXTURED_UNLIT_MATERIAL_INC}"
        "${FILAMENT_TEXTURED_UNLIT_MATERIAL}"
    DEPENDS
        "${FILAMENT_TEXTURED_UNLIT_MATERIAL}"
        Filament::matc
    COMMENT "Compiling Filament textured unlit material"
    VERBATIM)

set(FILAMENT_SHOWCASE_IBL_DIR "${FILAMENT_GENERATED_DIR}/pillars")
set(FILAMENT_SHOWCASE_IBL
    "${FILAMENT_SHOWCASE_IBL_DIR}/pillars_ibl.ktx")
set(FILAMENT_SHOWCASE_SKYBOX
    "${FILAMENT_SHOWCASE_IBL_DIR}/pillars_skybox.ktx")
add_custom_command(
    OUTPUT
        "${FILAMENT_SHOWCASE_IBL}"
        "${FILAMENT_SHOWCASE_SKYBOX}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FILAMENT_SHOWCASE_IBL_DIR}"
    COMMAND "$<TARGET_FILE:Filament::cmgen>"
        -q
        -f ktx
        -s 256
        -x "${FILAMENT_SHOWCASE_IBL_DIR}"
        "${GEOPLATFORM_RENDERER_PILLARS_HDR}"
    DEPENDS
        "${GEOPLATFORM_RENDERER_PILLARS_HDR}"
        Filament::cmgen
    COMMENT "Generating Filament pillars IBL and skybox"
    VERBATIM)

# The visible environment is intentionally independent from the lighting
# environment. The neutral studio panoramas supply scene context while
# the HDR Pillars map above remains responsible for high-quality PBR lighting.
set(FILAMENT_STUDIO_SKYBOXES)
foreach(_theme IN ITEMS light dark)
    set(_studio_source
        "${GEOPLATFORM_RENDERER_STUDIO_RESOURCE_DIR}/studio_${_theme}.png")
    if(NOT EXISTS "${_studio_source}")
        message(FATAL_ERROR "Filament studio source is unavailable: ${_studio_source}")
    endif()
    set(_studio_dir "${FILAMENT_GENERATED_DIR}/studio_${_theme}")
    set(_studio_skybox "${_studio_dir}/studio_${_theme}_skybox.ktx")
    add_custom_command(
        OUTPUT "${_studio_skybox}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_studio_dir}"
        COMMAND "$<TARGET_FILE:Filament::cmgen>"
            -q
            -f ktx
            -s 512
            "--extract=${_studio_dir}"
            "${_studio_source}"
        DEPENDS "${_studio_source}" Filament::cmgen
        COMMENT "Generating Filament ${_theme} studio skybox"
        VERBATIM)
    list(APPEND FILAMENT_STUDIO_SKYBOXES "${_studio_skybox}")
endforeach()

set(FILAMENT_SHOWCASE_RESOURCE_DIR
    "${FILAMENT_GENERATED_DIR}/showcase-resources")
set(FILAMENT_SHOWCASE_RESOURCE_C
    "${FILAMENT_SHOWCASE_RESOURCE_DIR}/filamentshowcase.c")
set(FILAMENT_SHOWCASE_RESOURCE_H
    "${FILAMENT_SHOWCASE_RESOURCE_DIR}/filamentshowcase.h")
add_custom_command(
    OUTPUT
        "${FILAMENT_SHOWCASE_RESOURCE_C}"
        "${FILAMENT_SHOWCASE_RESOURCE_H}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${FILAMENT_SHOWCASE_RESOURCE_DIR}"
    COMMAND "$<TARGET_FILE:Filament::resgen>"
        -c
        -p filamentshowcase
        -x "${FILAMENT_SHOWCASE_RESOURCE_DIR}"
        "${FILAMENT_SHOWCASE_IBL}"
        "${FILAMENT_SHOWCASE_SKYBOX}"
        ${FILAMENT_STUDIO_SKYBOXES}
    DEPENDS
        "${FILAMENT_SHOWCASE_IBL}"
        "${FILAMENT_SHOWCASE_SKYBOX}"
        ${FILAMENT_STUDIO_SKYBOXES}
        Filament::resgen
    COMMENT "Embedding Filament showcase assets"
    VERBATIM)

set_source_files_properties(
    "${FILAMENT_SHOWCASE_MATERIAL_INC}"
    "${FILAMENT_STANDARD_PBR_MATERIAL_INC}"
    "${FILAMENT_STANDARD_UNLIT_MATERIAL_INC}"
    "${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL_INC}"
    "${FILAMENT_TEXTURED_PBR_MATERIAL_INC}"
    "${FILAMENT_TEXTURED_UNLIT_MATERIAL_INC}"
    "${FILAMENT_SHOWCASE_RESOURCE_C}"
    "${FILAMENT_SHOWCASE_RESOURCE_H}"
    PROPERTIES GENERATED TRUE)
set_source_files_properties(
    "${FILAMENT_SHOWCASE_MATERIAL_INC}"
    "${FILAMENT_STANDARD_PBR_MATERIAL_INC}"
    "${FILAMENT_STANDARD_UNLIT_MATERIAL_INC}"
    "${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL_INC}"
    "${FILAMENT_TEXTURED_PBR_MATERIAL_INC}"
    "${FILAMENT_TEXTURED_UNLIT_MATERIAL_INC}"
    "${FILAMENT_SHOWCASE_RESOURCE_H}"
    PROPERTIES HEADER_FILE_ONLY TRUE)

target_sources(RendererBackendFilament
    PRIVATE
        src/FilamentRendererBackend.cpp
        src/FilamentRendererSession.cpp
        src/private/FilamentRendererSession.hpp
        include/IFilamentDBSync.hpp
        src/private/FilamentDBSyncFactory.cpp
        include/FilamentDBSyncFactory.hpp
        src/private/FilamentEnvironmentController.cpp
        include/FilamentEnvironmentController.hpp
        src/private/FilamentMaterialLibrary.cpp
        include/FilamentMaterialLibrary.hpp
        src/private/FilamentRenderableResource.cpp
        include/FilamentRenderableResource.hpp
        include/FilamentRenderTypes.hpp
        src/private/FilamentSceneAdapter.cpp
        include/FilamentSceneAdapter.hpp
        src/private/FilamentSpace.cpp
        include/FilamentSpace.hpp
        src/private/FilamentRenderThread.cpp
        src/private/FilamentRenderThread.hpp
        ${FILAMENT_SHOWCASE_MATERIAL_INC}
        ${FILAMENT_STANDARD_PBR_MATERIAL_INC}
        ${FILAMENT_STANDARD_UNLIT_MATERIAL_INC}
        ${FILAMENT_TRANSPARENT_OVERLAY_MATERIAL_INC}
        ${FILAMENT_TEXTURED_PBR_MATERIAL_INC}
        ${FILAMENT_TEXTURED_UNLIT_MATERIAL_INC}
        ${FILAMENT_SHOWCASE_RESOURCE_C}
        ${FILAMENT_SHOWCASE_RESOURCE_H}
)

# App integration tests can consume the extension API without adding a second
# archive link. Filament and backend implementation headers stay private.
add_library(RendererBackendFilamentContract INTERFACE)
target_include_directories(RendererBackendFilamentContract INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>)
target_link_libraries(RendererBackendFilamentContract INTERFACE AppRendererBackend)
if(GEOPLATFORM_BUILD_TESTS)
    target_compile_definitions(RendererBackendFilamentContract INTERFACE GEOPLATFORM_FILAMENT_FRAME_TESTS)
endif()

target_include_directories(RendererBackendFilament
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/src
        ${CMAKE_CURRENT_LIST_DIR}/src/private
        ${FILAMENT_GENERATED_DIR}
        ${FILAMENT_SHOWCASE_RESOURCE_DIR}
)

target_link_libraries(RendererBackendFilament
    PUBLIC RendererBackendFilamentContract
    PRIVATE
        BaseTypes
        GeoPlatform::RendererBackendSDK
        Filament::Filament
        Filament::gltfio_core
        Filament::uberarchive
        Filament::ktxreader
        Qt6::Gui
        Qt6::OpenGL
)

target_compile_features(RendererBackendFilament PUBLIC cxx_std_20)

set_target_properties(RendererBackendFilament PROPERTIES
    AUTOMOC ON
    AUTORCC OFF
    AUTOUIC OFF
)

geoplatform_register_renderer_backend_module(
    TARGET RendererBackendFilament
    CATEGORY APP_DOCUMENT
    FACTORY_FUNCTION registerFilamentRendererBackend)

if(GEOPLATFORM_BUILD_TESTS)
    add_executable(FilamentSceneArchitectureCheck
        tests/FilamentSceneArchitectureCheck.cpp)
    target_compile_features(
        FilamentSceneArchitectureCheck PRIVATE cxx_std_20)
    target_include_directories(FilamentSceneArchitectureCheck PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/src/private)
    target_link_libraries(FilamentSceneArchitectureCheck PRIVATE
        RendererBackendFilament
        GeoPlatform::RendererBackendSDK
        Filament::Filament)
    add_test(NAME FilamentSceneArchitectureCheck
        COMMAND FilamentSceneArchitectureCheck)
    if(WIN32)
        set_tests_properties(FilamentSceneArchitectureCheck PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:GeoPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()
