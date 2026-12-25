cmake_minimum_required(VERSION 3.16)
project(Document)

# App document adapters and window/QML integration.
if(APPLE)
    set(CMAKE_CXX_STANDARD 17)
else()
    set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

add_library(Document STATIC
    src/DocumentManager.cpp
    src/DocumentManagerReadView.cpp
    src/TempDBScope.cpp
    src/DBCopyService.cpp
    src/UndoRedoManager.cpp
    src/DocumentRegistration.cpp
    include/DocumentManager.hpp
    include/DocumentManagerReadView.hpp
    include/TempDBScope.hpp
    include/DBCopyService.hpp
    include/UndoRedoManager.hpp
    include/DBRelationTypes.hpp
    include/DocumentRegistration.hpp
)

target_include_directories(Document PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(Document PUBLIC
    BaseDocument
    Foundation::QmlRegistration
    BaseDB
)

set_target_properties(Document PROPERTIES POSITION_INDEPENDENT_CODE ON)

geoplatform_register_module(
    TARGET Document
    HEADER DocumentRegistration.hpp
    FUNCTION GeoPlatform::Document::registerModule
)
