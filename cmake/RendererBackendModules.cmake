include_guard(GLOBAL)

file(REAL_PATH "${CMAKE_CURRENT_LIST_DIR}/../src/Rendering/Backends/Filament"
    GEOPLATFORM_APP_FILAMENT_SOURCE_DIR)
file(REAL_PATH "${CMAKE_CURRENT_LIST_DIR}/../src/Rendering/Backends/Vtk"
    GEOPLATFORM_APP_VTK_SOURCE_DIR)

# Shared by Core source providers and App source providers.
function(geoplatform_register_renderer_backend_module)
    cmake_parse_arguments(
        BACKEND "" "TARGET;FACTORY_FUNCTION;CATEGORY" "" ${ARGN})
    if(NOT BACKEND_CATEGORY)
        set(BACKEND_CATEGORY NEUTRAL)
    endif()
    if(NOT BACKEND_CATEGORY MATCHES "^(NEUTRAL|APP_DOCUMENT)$")
        message(FATAL_ERROR "Unsupported renderer factory category: ${BACKEND_CATEGORY}")
    endif()
    if(GEOPLATFORM_REGISTERING_SDK_RENDERERS AND NOT BACKEND_CATEGORY STREQUAL "NEUTRAL")
        message(FATAL_ERROR "SDK renderer providers must register neutral factories: ${BACKEND_TARGET}")
    endif()
    if(NOT BACKEND_TARGET OR NOT TARGET ${BACKEND_TARGET})
        message(FATAL_ERROR
            "Renderer backend registration requires an existing TARGET")
    endif()
    if(NOT BACKEND_FACTORY_FUNCTION)
        message(FATAL_ERROR
            "Renderer backend ${BACKEND_TARGET} has no FACTORY_FUNCTION")
    endif()

    set(requested_target "${BACKEND_TARGET}")
    _geoplatform_resolve_renderer_target(BACKEND_TARGET ${BACKEND_TARGET})
    get_target_property(source_dir ${BACKEND_TARGET} SOURCE_DIR)
    file(REAL_PATH "${source_dir}" source_dir)
    if((BACKEND_TARGET STREQUAL "RendererBackendVtk" OR
        requested_target STREQUAL "GeoPlatform::RendererBackendVtk" OR
        BACKEND_FACTORY_FUNCTION STREQUAL "registerVtkRendererBackend") AND
       NOT source_dir STREQUAL GEOPLATFORM_APP_VTK_SOURCE_DIR)
        message(FATAL_ERROR
            "${BACKEND_TARGET} /${BACKEND_FACTORY_FUNCTION} is reserved for the built-in App VTK provider: ${source_dir}")
    endif()
    if((BACKEND_TARGET STREQUAL "RendererBackendFilament" OR
        requested_target STREQUAL "GeoPlatform::RendererBackendFilament" OR
        BACKEND_FACTORY_FUNCTION STREQUAL "registerFilamentRendererBackend") AND
       NOT source_dir STREQUAL GEOPLATFORM_APP_FILAMENT_SOURCE_DIR)
        message(FATAL_ERROR
            "${BACKEND_TARGET} /${BACKEND_FACTORY_FUNCTION} is reserved for the built-in App Filament provider: ${source_dir}")
    endif()
    get_property(registered_targets GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_TARGETS)
    if(BACKEND_TARGET IN_LIST registered_targets)
        message(FATAL_ERROR "Duplicate renderer provider target: ${BACKEND_TARGET} (${source_dir})")
    endif()

    # Static backends exchange application-owned C++ types through std::any
    # and RTTI. Compile them with the same default visibility as App/Base:
    # mixing hidden and default type identities breaks casts on Darwin arm64.
    # Private headers and the SDK source boundary control implementation access.
    # Shared-library backends require their own explicit exported ABI.
    get_target_property(_backend_type ${BACKEND_TARGET} TYPE)
    if(_backend_type STREQUAL "STATIC_LIBRARY")
        set_target_properties(${BACKEND_TARGET} PROPERTIES
            CXX_VISIBILITY_PRESET default
            VISIBILITY_INLINES_HIDDEN NO)
    endif()

    get_property(_factory_functions GLOBAL PROPERTY
        GEOPLATFORM_RENDERER_BACKEND_FACTORY_FUNCTIONS)
    if(BACKEND_FACTORY_FUNCTION IN_LIST _factory_functions)
        message(FATAL_ERROR
            "Duplicate renderer factory function: ${BACKEND_FACTORY_FUNCTION}")
    endif()

    set_property(GLOBAL APPEND PROPERTY
        GEOPLATFORM_RENDERER_BACKEND_TARGETS ${BACKEND_TARGET})
    set_property(GLOBAL APPEND PROPERTY
        GEOPLATFORM_RENDERER_BACKEND_FACTORY_FUNCTIONS
        ${BACKEND_FACTORY_FUNCTION})
    set_property(GLOBAL APPEND PROPERTY
        GEOPLATFORM_RENDERER_BACKEND_CATEGORIES ${BACKEND_CATEGORY})
endfunction()

function(geoplatform_has_app_filament result)
    set(has_filament OFF)
    get_property(registered_targets GLOBAL PROPERTY GEOPLATFORM_RENDERER_BACKEND_TARGETS)
    if(GEOPLATFORM_ENABLE_FILAMENT AND "RendererBackendFilament" IN_LIST registered_targets
       AND TARGET RendererBackendFilament)
        get_target_property(source_dir RendererBackendFilament SOURCE_DIR)
        file(REAL_PATH "${source_dir}" source_dir)
        if(source_dir STREQUAL GEOPLATFORM_APP_FILAMENT_SOURCE_DIR)
            set(has_filament ON)
        endif()
    endif()
    set(${result} ${has_filament} PARENT_SCOPE)
endfunction()

function(geoplatform_add_app_renderer_resources target)
    geoplatform_add_renderer_resources(${target})
    geoplatform_has_app_filament(has_filament)
    if(has_filament)
        set_source_files_properties("${GEOPLATFORM_RENDERER_MONKEY_OBJ}"
            PROPERTIES QT_RESOURCE_ALIAS monkey.obj)
        qt_add_resources(${target} geoplatform_filament_showcase_fixture
            PREFIX "/startup-tests/renderers" FILES "${GEOPLATFORM_RENDERER_MONKEY_OBJ}")
    endif()
endfunction()
