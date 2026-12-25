add_library(GeoPlatformCore STATIC
    AppInfo.h
    AppInfo.cpp
    ApplicationHelper.h
    ApplicationHelper.cpp
    CoreRegistration.hpp
    CoreRegistration.cpp
    CrashHandler.hpp
    CrashHandler.cpp
    GettextBridge.h
    GettextBridge.cpp
    SettingsHelper.h
    SettingsHelper.cpp
    WorkspaceLoadingFrame.hpp
    WorkspaceLoadingFrame.cpp
)
add_library(GeoPlatform::Core ALIAS GeoPlatformCore)

target_include_directories(GeoPlatformCore
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(GeoPlatformCore
    PUBLIC
        Qt6::Core
        Qt6::Quick
        Foundation::QmlRegistration
        BaseUI
    PRIVATE
        Bridge
        BaseInteraction
        Document
        GeoPlatform::Tr
        $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:breakpad>
)

target_compile_definitions(GeoPlatformCore PRIVATE
    PROJECT_HOTLOAD_ENABLED="${HOTLOAD_ENABLED}"
    $<$<BOOL:${HOTLOAD_ENABLED}>:PROJECT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../..">
    $<$<NOT:$<BOOL:${HOTLOAD_ENABLED}>>:PROJECT_SOURCE_DIR="">
    $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:HAS_BREAKPAD>
)

target_include_directories(GeoPlatformCore PRIVATE
    $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:${BREAKPAD_INCLUDE_DIRS}>
)

set_target_properties(GeoPlatformCore PROPERTIES
    AUTOMOC ON
    POSITION_INDEPENDENT_CODE ON
)

geoplatform_register_module(
    TARGET GeoPlatformCore
    HEADER CoreRegistration.hpp
    FUNCTION GeoPlatform::Core::registerModule
)
