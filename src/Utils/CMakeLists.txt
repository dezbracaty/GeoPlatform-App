# Utils库 - 提供通用工具功能，包括IO操作等
set(MODULE_NAME Utils)

message(STATUS "Configuring ${MODULE_NAME}...")

# 自动收集源文件
file(GLOB_RECURSE UTILS_HEADERS 
    ${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/include/*.h
)

file(GLOB_RECURSE UTILS_SOURCES 
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc
)

# 创建静态库
add_library(${MODULE_NAME} STATIC
    ${UTILS_HEADERS}
    ${UTILS_SOURCES}
)

# 设置包含目录
target_include_directories(${MODULE_NAME}
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# 链接VTK库 - 只有Utils链接VTK，其他库通过Utils访问
target_link_libraries(${MODULE_NAME}
    PUBLIC
        Qt6::Core
        Qt6::Gui
        BaseTypes
        AppDB
    PRIVATE
        # VTK IO 相关库
        VTK::CommonCore
        VTK::CommonDataModel
        VTK::IOGeometry      # 包含 STL, OBJ, GLTF reader
        VTK::IOPLY          # PLY reader
        VTK::IOImport       # 3DS reader 和其他导入器
        VTK::IOCore
        VTK::FiltersCore
        VTK::vtksys
)

# 设置目标属性
set_target_properties(${MODULE_NAME} PROPERTIES
    AUTOMOC ON
    FOLDER "Libraries"
)

message(STATUS "${MODULE_NAME} configured successfully")
