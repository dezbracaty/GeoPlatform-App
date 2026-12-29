include_guard(GLOBAL)
# Shared by the full-source build and the standalone SDK consumer.
set(_app_modules "${CMAKE_CURRENT_LIST_DIR}/../src")
set(_app_framework_modules Base/BaseUI Base/BaseGeometry Base/BaseDB Document AppDB Base/BaseInteraction)
foreach(module IN LISTS _app_framework_modules)
    add_subdirectory("${_app_modules}/${module}" "${CMAKE_BINARY_DIR}/AppFramework/${module}")
endforeach()
