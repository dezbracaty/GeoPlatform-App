add_library(GeoPlatformServices STATIC
    DownloadManager.h
    DownloadManager.cpp
    FlashForgeModelService.h
    FlashForgeModelService.cpp
    IModelPreviewService.h
    IModelService.h
    LocalModelLibraryService.h
    LocalModelLibraryService.cpp
    ModelPreviewService.h
    ModelPreviewService.cpp
    ModelPreviewDBSession.h
    ModelPreviewDBSession.cpp
    ModelService.h
    ModelService.cpp
    ServicesRegistration.hpp
    ServicesRegistration.cpp
)
add_library(GeoPlatform::Services ALIAS GeoPlatformServices)

target_include_directories(GeoPlatformServices PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(GeoPlatformServices
    PUBLIC
        Qt6::Core
        Foundation::QmlRegistration
    PRIVATE
        Qt6::Concurrent
        Qt6::Gui
        Qt6::Network
        AppDB
        Document
        Utils
        miniz
)

set_target_properties(GeoPlatformServices PROPERTIES
    AUTOMOC ON
    POSITION_INDEPENDENT_CODE ON
)

geoplatform_register_module(
    TARGET GeoPlatformServices
    HEADER ServicesRegistration.hpp
    FUNCTION GeoPlatform::Services::registerModule
)
