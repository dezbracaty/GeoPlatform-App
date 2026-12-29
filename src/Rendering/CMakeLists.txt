# App source providers use this entry in both source and SDK builds. SDK
# factories already registered through Core or the paired SDK metadata come first.
add_library(AppRendererBackend INTERFACE)
target_include_directories(AppRendererBackend INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Backends")
target_link_libraries(AppRendererBackend INTERFACE GeoPlatform::RendererBackendSDK BaseDB)
target_compile_features(AppRendererBackend INTERFACE cxx_std_20)

if(GeoPlatformSDK_FOUND)
    get_property(sdk_targets GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_TARGETS)
    get_property(sdk_factories GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_FACTORY_FUNCTIONS)
    list(LENGTH sdk_targets sdk_target_count)
    list(LENGTH sdk_factories sdk_factory_count)
    if(NOT sdk_target_count EQUAL sdk_factory_count)
        message(FATAL_ERROR "SDK renderer provider target and factory lists disagree.")
    endif()
    foreach(sdk_target IN LISTS sdk_targets)
        if(NOT TARGET "${sdk_target}")
            message(FATAL_ERROR "SDK renderer provider target is missing: ${sdk_target}")
        endif()
        set_property(GLOBAL APPEND PROPERTY GEOPLATFORM_RENDERER_BACKEND_CATEGORIES NEUTRAL)
    endforeach()
endif()

set(app_provider_sources "")
if(DEFINED GEOPLATFORM_APP_RENDERER_BACKEND_SOURCE_DIRS)
    set(app_provider_sources ${GEOPLATFORM_APP_RENDERER_BACKEND_SOURCE_DIRS})
else()
    set(app_provider_sources "${GEOPLATFORM_APP_VTK_SOURCE_DIR}" "${GEOPLATFORM_APP_FILAMENT_SOURCE_DIR}")
endif()

set(provider_paths ${GEOPLATFORM_SDK_RENDERER_SOURCE_DIRS})
set(provider_index 0)
foreach(source_dir IN LISTS app_provider_sources)
    file(REAL_PATH "${source_dir}" source_dir BASE_DIRECTORY "${PROJECT_SOURCE_DIR}")
    if(source_dir IN_LIST provider_paths)
        message(FATAL_ERROR "Duplicate renderer provider directory: ${source_dir}")
    endif()
    list(APPEND provider_paths "${source_dir}")
    if(source_dir STREQUAL GEOPLATFORM_APP_FILAMENT_SOURCE_DIR AND NOT GEOPLATFORM_ENABLE_FILAMENT)
        continue()
    endif()
    if(NOT EXISTS "${source_dir}/CMakeLists.txt")
        message(FATAL_ERROR "App renderer backend is unavailable at ${source_dir}")
    endif()
    math(EXPR provider_index "${provider_index} + 1")
    add_subdirectory("${source_dir}" "${CMAKE_CURRENT_BINARY_DIR}/Backends/${provider_index}")
endforeach()

get_property(renderer_targets GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_TARGETS)
get_property(renderer_factories GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_FACTORY_FUNCTIONS)
get_property(renderer_categories GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_CATEGORIES)
list(LENGTH renderer_targets renderer_target_count)
list(LENGTH renderer_factories renderer_factory_count)
list(LENGTH renderer_categories renderer_category_count)
if(renderer_target_count EQUAL 0 OR NOT renderer_target_count EQUAL renderer_factory_count OR
   NOT renderer_target_count EQUAL renderer_category_count)
    message(FATAL_ERROR "App renderer provider metadata is incomplete. Use a matching GeoPlatform SDK.")
endif()

list(FIND renderer_targets RendererBackendVtk vtk_provider_index)
if(vtk_provider_index LESS 0)
    message(FATAL_ERROR
        "App requires its built-in VTK provider. Include ${GEOPLATFORM_APP_VTK_SOURCE_DIR} "
        "in GEOPLATFORM_APP_RENDERER_BACKEND_SOURCE_DIRS, or use the default list.")
endif()
list(GET renderer_factories ${vtk_provider_index} vtk_provider_factory)
get_target_property(vtk_provider_source RendererBackendVtk SOURCE_DIR)
get_target_property(vtk_provider_imported RendererBackendVtk IMPORTED)
file(REAL_PATH "${vtk_provider_source}" vtk_provider_source)
if(vtk_provider_imported OR NOT vtk_provider_source STREQUAL GEOPLATFORM_APP_VTK_SOURCE_DIR OR
   NOT vtk_provider_factory STREQUAL "registerVtkRendererBackend")
    message(FATAL_ERROR "App requires the paired local VTK target and factory from ${GEOPLATFORM_APP_VTK_SOURCE_DIR}.")
endif()

foreach(target IN LISTS renderer_targets)
    get_target_property(imported ${target} IMPORTED)
    if(NOT imported)
        geoplatform_assert_renderer_library_boundaries(Render "${target}")
    endif()
endforeach()

set(renderer_factory_declarations "")
set(renderer_factory_calls "")
foreach(factory category IN ZIP_LISTS renderer_factories renderer_categories)
    if(category STREQUAL "APP_DOCUMENT")
        string(APPEND renderer_factory_declarations "void ${factory}(const RegisterAppRendererBackend&);\n")
        string(APPEND renderer_factory_calls "            ${factory}(registerTyped);\n            if (!result.isEmpty()) return;\n")
    else()
        string(APPEND renderer_factory_declarations "void ${factory}(RendererBackendCatalog&);\n")
        string(APPEND renderer_factory_calls "            if (!registerNeutral(\"${factory}\", ${factory})) return;\n")
    endif()
endforeach()
configure_file(AppRendererFactories.cpp.in AppRendererFactories.cpp @ONLY)

add_library(AppRendering STATIC
    "${CMAKE_CURRENT_BINARY_DIR}/AppRendererFactories.cpp"
    AppRenderingRegistration.cpp
    include/AppRenderingRegistration.hpp
    include/ActorDBSync.hpp
    include/RenderObjectDBSync.hpp
    include/WidgetDBSync.hpp
    Common/ModelRenderAppearanceResolver.cpp
    Vtk/ActorDBSync.cpp
    Vtk/VtkAntialiasingController.hpp
    Vtk/CameraDBSync.cpp
    Vtk/CutPlaneWidgetDBSync.cpp
    Vtk/CutPreviewDBSync.cpp
    Vtk/DebugActorDBSync.cpp
    Vtk/LightDBSync.cpp
    Vtk/ManualSupportDBSync.cpp
    Vtk/ModelInstanceDBSync.cpp
    Vtk/ModelOrientationWidgetDBSync.cpp
    Vtk/ModelScaleWidgetDBSync.cpp
    Vtk/ModelTranslateWidgetDBSync.cpp
    Vtk/PrintBedDBSync.cpp
    Vtk/RenderObjectDBSync.cpp
    Vtk/SelectionBoxWidgetDBSync.cpp
    Vtk/SkyboxDBSync.cpp
    Vtk/SnapPreviewDBSync.cpp
    Vtk/ToolpathBillboardMapper.cpp
    Vtk/ToolpathPreviewDBSync.cpp
    Vtk/TransientPolyDataActorDBSync.cpp
    Vtk/WidgetDBSync.cpp
)
target_compile_features(AppRendering PUBLIC cxx_std_20)
set_target_properties(AppRendering PROPERTIES
    AUTOMOC ON
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET default
    VISIBILITY_INLINES_HIDDEN NO)
target_include_directories(AppRendering
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE Common Vtk ${VTK_INCLUDE_DIRS})
target_link_libraries(AppRendering PUBLIC AppRendererBackend PRIVATE
    BaseTypes BaseRender AppDB Document Foundation Utils FacetPaintingCore ModelSlicingPolicy
    GeoPlatform::RendererBackendSDK Qt6::Qml Qt6::OpenGL Qt6::Concurrent Qt6::Svg ${VTK_LIBRARIES})
geoplatform_link_self_registering_modules(AppRendering ${renderer_targets})
geoplatform_has_app_filament(has_filament)
if(has_filament)
    target_sources(AppRendering PRIVATE
        Filament/FilamentActorPresentation.cpp
        Filament/FilamentActorPresentation.hpp
        Filament/FilamentCameraDBSync.cpp
        Filament/FilamentGlbDBSync.cpp
        Filament/FilamentLightDBSync.cpp
        Filament/FilamentManualSupportDBSync.cpp
        Filament/FilamentModelInstanceDBSync.cpp
        Filament/FilamentPolyDataDBSync.cpp
        Filament/FilamentPrintBedDBSync.cpp
        Filament/FilamentSkyboxDBSync.cpp
        Filament/FilamentSyncRegistration.cpp
    )
    target_include_directories(AppRendering PRIVATE Filament)
    target_compile_definitions(AppRendering PRIVATE GEOPLATFORM_ENABLE_FILAMENT)
    target_link_libraries(AppRendering PRIVATE
        Filament::Filament Filament::gltfio_core
        Filament::uberarchive Filament::ktxreader)
endif()
if(COMMAND vtk_module_autoinit)
    vtk_module_autoinit(TARGETS AppRendering MODULES ${VTK_LIBRARIES})
endif()
geoplatform_register_module(
    TARGET AppRendering
    HEADER AppRenderingRegistration.hpp
    FUNCTION GeoPlatform::Rendering::registerAppRendering)
# Preserve the same read-only Document boundary for source-owned adapters.
_geoplatform_assert_backend_uses_document_read_view(AppRendering)
