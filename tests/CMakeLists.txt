if(GPLATFORM_BUILD_TESTS)
    add_test(NAME TestAssetsReady
        COMMAND "${CMAKE_COMMAND}" "-DGPLATFORM_TEST_ASSETS_SHA=${GPLATFORM_TEST_ASSETS_SHA}"
            -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/thirdparty/fetch_test_assets.cmake")
    set_tests_properties(TestAssetsReady PROPERTIES FIXTURES_SETUP TestAssets)
    if((WIN32 OR APPLE) AND GPLATFORM_LOCAL_REGRESSION)
        add_test(NAME GPlatformJournalRegression
            COMMAND "${CMAKE_COMMAND}" -E env
                "GPLATFORM_OUTPUT_ROOT=${CMAKE_SOURCE_DIR}/output"
                "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../tools/journal/journal_server.py"
                --regression --port 0 --application "$<TARGET_FILE:GPlatform>"
                --assets "${CMAKE_CURRENT_SOURCE_DIR}/TestAssets")
        set_tests_properties(GPlatformJournalRegression PROPERTIES
            FIXTURES_REQUIRED TestAssets RUN_SERIAL TRUE)
        add_custom_target(GPlatform_regression
            COMMAND "${CMAKE_COMMAND}" "-DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}"
                "-DTESTING_DIRECTORY=${CMAKE_BINARY_DIR}/Testing"
                "-DAPP_RUNTIME_DIRECTORY=$<TARGET_FILE_DIR:GPlatform>"
                "-DQT_RUNTIME_DIRECTORY=$<TARGET_FILE_DIR:Qt6::Core>"
                -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/RunRegression.cmake"
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            USES_TERMINAL VERBATIM)
    endif()
endif()

find_package(Qt6 REQUIRED COMPONENTS Test)

add_executable(TrackedImportCompletionCheck TrackedImportCompletionCheck.cpp)
target_link_libraries(TrackedImportCompletionCheck PRIVATE BaseInteraction Qt6::Gui)
add_test(NAME TrackedImportCompletionCheck COMMAND TrackedImportCompletionCheck)
set_tests_properties(TrackedImportCompletionCheck PROPERTIES TIMEOUT 10)

add_executable(ExternalOpenRequestCheck ExternalOpenRequestCheck.cpp
    ../src/Application/src/ExternalOpenRequest.cpp)
target_include_directories(ExternalOpenRequestCheck PRIVATE
    ../src/Application/include ../src/Interaction/include)
target_link_libraries(ExternalOpenRequestCheck PRIVATE Qt6::Core)
add_test(NAME ExternalOpenRequestCheck COMMAND ExternalOpenRequestCheck)

add_executable(LocalInstanceEndpointCheck LocalInstanceEndpointCheck.cpp
    ../src/Application/src/LocalInstanceEndpoint.cpp
    ../src/Application/include/LocalInstanceEndpoint.hpp
    ../src/Application/src/ExternalOpenRequest.cpp)
target_include_directories(LocalInstanceEndpointCheck PRIVATE
    ../src/Application/include ../src/Interaction/include)
target_link_libraries(LocalInstanceEndpointCheck PRIVATE Qt6::Core Qt6::Network)
add_test(NAME LocalInstanceEndpointCheck COMMAND LocalInstanceEndpointCheck)
set_tests_properties(LocalInstanceEndpointCheck PROPERTIES TIMEOUT 30)

add_executable(ExternalDownloadCheck ExternalDownloadCheck.cpp)
target_link_libraries(ExternalDownloadCheck PRIVATE GPlatform::Services Qt6::Test Qt6::Network)
add_test(NAME ExternalDownloadCheck COMMAND ExternalDownloadCheck)
set_tests_properties(ExternalDownloadCheck PROPERTIES TIMEOUT 15)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME JournalPythonClientCheck
        COMMAND ${Python3_EXECUTABLE} -m unittest discover
            -s ${CMAKE_CURRENT_SOURCE_DIR}/journal -p test_*.py -v)
    if(GPLATFORM_BUILD_TESTS)
        set_tests_properties(JournalPythonClientCheck PROPERTIES FIXTURES_REQUIRED TestAssets)
    endif()
endif()

if(GPLATFORM_BUILD_TESTS)
    add_executable(Model3MFIntegrationCheck
        Model3MFIntegrationCheck.cpp
        ${GENERATED_APPLICATION_MODULE_REGISTRATION})
    target_compile_features(Model3MFIntegrationCheck PRIVATE cxx_std_17)
    target_include_directories(Model3MFIntegrationCheck PRIVATE
        ${PROJECT_SOURCE_DIR}/src/Application/include)
    target_compile_definitions(Model3MFIntegrationCheck PRIVATE
        THREE_MF_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/TestAssets/models/three_mf"
        PRINTER_SWITCH_PROJECT="${CMAKE_CURRENT_SOURCE_DIR}/TestAssets/models/imported/printer-preset-switch/111.3mf"
        THREE_MF_MENUS="${PROJECT_SOURCE_DIR}/config/app_menus.json")
    target_link_libraries(Model3MFIntegrationCheck PRIVATE Utils Qt6::Test miniz)
    gplatform_link_registered_modules(Model3MFIntegrationCheck)
    set(_project_catalogs
        "${PROJECT_BINARY_DIR}/i18n/zh_CN/gplatform.mo"
        "${PROJECT_BINARY_DIR}/i18n/zh_CN/libslicer.mo")
    set_source_files_properties(${_project_catalogs} PROPERTIES GENERATED TRUE)
    qt_add_resources(Model3MFIntegrationCheck "project_i18n"
        PREFIX "/" BASE "${PROJECT_BINARY_DIR}" FILES ${_project_catalogs})
    add_dependencies(Model3MFIntegrationCheck gplatform_i18n_mo)
    add_test(NAME Model3MFIntegrationCheck COMMAND Model3MFIntegrationCheck)
    add_test(NAME ModelFileExportCheck COMMAND Model3MFIntegrationCheck --model-file-export)
    add_test(NAME PrintPlateLock3MFCheck COMMAND Model3MFIntegrationCheck --plate-lock-only)
    add_test(NAME PrintPlateRename3MFCheck COMMAND Model3MFIntegrationCheck --plate-name-only)
    add_test(NAME PrintPlateMoveFront3MFCheck COMMAND Model3MFIntegrationCheck --plate-move-front-only)
    add_test(NAME PrintPlateDeleteCompact3MFCheck COMMAND Model3MFIntegrationCheck --plate-delete-compact-only)
    set_tests_properties(Model3MFIntegrationCheck ModelFileExportCheck PrintPlateLock3MFCheck PrintPlateRename3MFCheck
        PrintPlateMoveFront3MFCheck PrintPlateDeleteCompact3MFCheck PROPERTIES FIXTURES_REQUIRED TestAssets)
    set_tests_properties(PrintPlateLock3MFCheck PrintPlateRename3MFCheck PrintPlateMoveFront3MFCheck
        PrintPlateDeleteCompact3MFCheck PROPERTIES TIMEOUT 90)
    set_tests_properties(ModelFileExportCheck PROPERTIES TIMEOUT 90)
    set_tests_properties(Model3MFIntegrationCheck PROPERTIES TIMEOUT 90)
endif()

add_executable(ProjectDocumentContractCheck ProjectDocumentContractCheck.cpp)
target_compile_features(ProjectDocumentContractCheck PRIVATE cxx_std_17)
target_link_libraries(ProjectDocumentContractCheck PRIVATE
    Qt6::Core AppDB DBRelations Document GPlatform::ModelSlicingPolicy)
gplatform_link_registered_modules(ProjectDocumentContractCheck DBRelations)
add_test(NAME ProjectDocumentContractCheck COMMAND ProjectDocumentContractCheck)
set_tests_properties(ProjectDocumentContractCheck PROPERTIES TIMEOUT 30)

if(WIN32)
    if(TARGET Model3MFIntegrationCheck)
        set_tests_properties(Model3MFIntegrationCheck ModelFileExportCheck PrintPlateLock3MFCheck PrintPlateRename3MFCheck
            PrintPlateMoveFront3MFCheck PrintPlateDeleteCompact3MFCheck PROPERTIES
            ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    set_tests_properties(ProjectDocumentContractCheck
        TrackedImportCompletionCheck ExternalOpenRequestCheck LocalInstanceEndpointCheck ExternalDownloadCheck PROPERTIES
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

# App QML/Bridge checks are owned here in source-host and binary-SDK builds.
set(_app_test_import_root "${GPLATFORM_UI_IMPORT_ROOT}")
if(NOT _app_test_import_root)
    set(_app_test_import_root "${CMAKE_BINARY_DIR}/imports")
endif()
add_executable(FloatingPrintConfigurationCheck
    FloatingPrintConfigurationCheck.cpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION})
target_compile_features(FloatingPrintConfigurationCheck PRIVATE cxx_std_17)
target_compile_definitions(FloatingPrintConfigurationCheck PRIVATE
    POPUP_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    POPUP_IMPORTS="${_app_test_import_root}")
target_include_directories(FloatingPrintConfigurationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Application/include
    ${PROJECT_SOURCE_DIR}/src/core)
gplatform_link_registered_modules(FloatingPrintConfigurationCheck)
target_link_libraries(FloatingPrintConfigurationCheck PRIVATE Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
if(GPLATFORM_CORE_SOURCE_DIR AND TARGET Render)
    # Preserve the source-host navigator/capture fixture without exposing
    # renderer implementation headers to the independent SDK consumer.
    target_compile_definitions(FloatingPrintConfigurationCheck PRIVATE
        GPLATFORM_TEST_RENDER_HOST_COMPONENTS=1)
    target_include_directories(FloatingPrintConfigurationCheck PRIVATE
        ${GPLATFORM_CORE_SOURCE_DIR}/src/Render/components)
    target_link_libraries(FloatingPrintConfigurationCheck PRIVATE Render)
endif()
set(_floating_catalogs
    "${PROJECT_BINARY_DIR}/i18n/zh_CN/gplatform.mo"
    "${PROJECT_BINARY_DIR}/i18n/zh_CN/libslicer.mo")
set_source_files_properties(${_floating_catalogs} PROPERTIES GENERATED TRUE)
qt_add_resources(FloatingPrintConfigurationCheck "floating_config_i18n"
    PREFIX "/" BASE "${PROJECT_BINARY_DIR}" FILES ${_floating_catalogs})
add_dependencies(FloatingPrintConfigurationCheck gplatform_i18n_mo)
if(TARGET gplatform_libslicer_install)
    set(_app_test_libslicer_resources gplatform_libslicer_install)
    if(WIN32)
        # The production backend resolves Windows presets relative to the executable.
        add_custom_target(gplatform_app_test_libslicer_resources
            COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${LIBSLICER_RESOURCE_DIR}"
                "$<TARGET_FILE_DIR:FloatingPrintConfigurationCheck>/resources/libslicer"
            COMMENT "Deploying libslicer resources for App integration checks"
            VERBATIM)
        add_dependencies(gplatform_app_test_libslicer_resources gplatform_libslicer_install)
        set(_app_test_libslicer_resources gplatform_app_test_libslicer_resources)
    endif()
    if(TARGET Model3MFIntegrationCheck)
        add_dependencies(Model3MFIntegrationCheck "${_app_test_libslicer_resources}")
    endif()
    add_dependencies(FloatingPrintConfigurationCheck "${_app_test_libslicer_resources}")
endif()
add_test(NAME FloatingPrintConfigurationCheck COMMAND FloatingPrintConfigurationCheck)
add_test(NAME FloatingPrintConfigurationLayoutCheck COMMAND FloatingPrintConfigurationCheck --layout)
add_test(NAME SlicingPresetLayoutCheck COMMAND FloatingPrintConfigurationCheck --settings-layout)
add_test(NAME SlicingPresetMarkersCheck COMMAND FloatingPrintConfigurationCheck --preset-markers)
add_test(NAME SlicingSettingRejectionCheck COMMAND FloatingPrintConfigurationCheck --setting-rejection)
set_tests_properties(FloatingPrintConfigurationCheck FloatingPrintConfigurationLayoutCheck SlicingPresetLayoutCheck SlicingSettingRejectionCheck SlicingPresetMarkersCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
if(WIN32)
    # Exercise real window input routing and native font metrics on Windows.
    set_tests_properties(FloatingPrintConfigurationCheck SlicingSettingRejectionCheck SlicingPresetMarkersCheck PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=windows;QT_QUICK_BACKEND=software")
endif()

add_executable(PrintCommandBarLayoutCheck PrintCommandBarLayoutCheck.cpp)
target_compile_features(PrintCommandBarLayoutCheck PRIVATE cxx_std_17)
target_compile_definitions(PrintCommandBarLayoutCheck PRIVATE
    PRINTER_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    PRINTER_TEST_IMPORTS="${_app_test_import_root}")
target_link_libraries(PrintCommandBarLayoutCheck PRIVATE
    Interaction
    Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
add_test(NAME PrintCommandBarLayoutCheck COMMAND PrintCommandBarLayoutCheck)
add_test(NAME PrintPlateLockActionCheck COMMAND PrintCommandBarLayoutCheck --plate-lock-only)
add_test(NAME PrintPlateRenameActionCheck COMMAND PrintCommandBarLayoutCheck --plate-rename-only)
add_test(NAME PrintPlateMoveFrontActionCheck COMMAND PrintCommandBarLayoutCheck --plate-move-front-only)
add_test(NAME PrintPlateDeleteCompactActionCheck COMMAND PrintCommandBarLayoutCheck --plate-delete-compact-only)
add_test(NAME PrintPlateMoveFrontSupportCheck COMMAND PrintCommandBarLayoutCheck --support-plate-replay-only)
add_test(NAME PrintPlateMoveFrontSupportHighCheck COMMAND PrintCommandBarLayoutCheck --support-plate-replay-high)
set_tests_properties(PrintPlateLockActionCheck PrintPlateRenameActionCheck PrintPlateMoveFrontActionCheck
    PrintPlateDeleteCompactActionCheck PrintPlateMoveFrontSupportCheck
    PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
set_tests_properties(PrintPlateMoveFrontSupportHighCheck PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
set_tests_properties(PrintCommandBarLayoutCheck PROPERTIES
    # The 192 layout variants spend over 30 seconds settling even without
    # rendering overhead. Allow headroom for Rosetta and concurrent workloads.
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

if(WIN32)
    set_tests_properties(FloatingPrintConfigurationCheck FloatingPrintConfigurationLayoutCheck SlicingPresetLayoutCheck
        PrintCommandBarLayoutCheck PrintPlateLockActionCheck PrintPlateRenameActionCheck PrintPlateMoveFrontActionCheck
        PrintPlateDeleteCompactActionCheck PrintPlateMoveFrontSupportCheck PrintPlateMoveFrontSupportHighCheck
        SlicingSettingRejectionCheck SlicingPresetMarkersCheck PROPERTIES
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    if(GPLATFORM_ENABLE_LIBSLICER)
        add_dependencies(FloatingPrintConfigurationCheck gplatform_app_test_libslicer_resources)
    endif()
endif()

# App model relation checks follow their production types and shared fixture.
add_executable(PrintBedRelationCheck
    PrintBedRelationCheck.cpp
)
set_target_properties(PrintBedRelationCheck PROPERTIES AUTOMOC ON)
target_compile_features(PrintBedRelationCheck PRIVATE cxx_std_17)
target_include_directories(PrintBedRelationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Document/include
    ${PROJECT_SOURCE_DIR}/src/DBRelations
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
    "$<TARGET_PROPERTY:TransDB,INTERFACE_INCLUDE_DIRECTORIES>"
)
target_link_libraries(PrintBedRelationCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    DBRelations
    Document
    Foundation
    spdlog::spdlog
)
gplatform_link_registered_modules(
    PrintBedRelationCheck DBRelations)
add_test(NAME PrintBedRelationCheck COMMAND PrintBedRelationCheck)
add_test(NAME PrintPlateLockPropertyCheck COMMAND PrintBedRelationCheck --plate-lock-only)
add_test(NAME PrintPlateNamePropertyCheck COMMAND PrintBedRelationCheck --plate-name-only)
set_tests_properties(PrintPlateLockPropertyCheck PrintPlateNamePropertyCheck PROPERTIES TIMEOUT 30)

add_executable(ModelWidgetRelationCheck
    ModelWidgetRelationCheck.cpp
)
set_target_properties(ModelWidgetRelationCheck PROPERTIES AUTOMOC ON)
target_compile_features(ModelWidgetRelationCheck PRIVATE cxx_std_17)
target_include_directories(ModelWidgetRelationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Document/include
    ${PROJECT_SOURCE_DIR}/src/DBRelations
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
    "$<TARGET_PROPERTY:TransDB,INTERFACE_INCLUDE_DIRECTORIES>"
)
target_link_libraries(ModelWidgetRelationCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    DBRelations
    Document
    Foundation
    spdlog::spdlog
)
gplatform_link_registered_modules(
    ModelWidgetRelationCheck DBRelations)
add_test(NAME ModelWidgetRelationCheck COMMAND ModelWidgetRelationCheck)

add_executable(ModelSurfaceColorRelationCheck
    ModelSurfaceColorRelationCheck.cpp
)
set_target_properties(ModelSurfaceColorRelationCheck PROPERTIES AUTOMOC ON)
target_compile_features(ModelSurfaceColorRelationCheck PRIVATE cxx_std_17)
target_include_directories(ModelSurfaceColorRelationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Document/include
    ${PROJECT_SOURCE_DIR}/src/DBRelations
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
    "$<TARGET_PROPERTY:TransDB,INTERFACE_INCLUDE_DIRECTORIES>"
)
target_link_libraries(ModelSurfaceColorRelationCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    DBRelations
    Document
    Foundation
    spdlog::spdlog
)
gplatform_link_registered_modules(
    ModelSurfaceColorRelationCheck DBRelations)
add_test(NAME ModelSurfaceColorRelationCheck COMMAND ModelSurfaceColorRelationCheck)

add_executable(ManualSupportRelationCheck
    ManualSupportRelationCheck.cpp
)
set_target_properties(ManualSupportRelationCheck PROPERTIES AUTOMOC ON)
target_compile_features(ManualSupportRelationCheck PRIVATE cxx_std_17)
target_include_directories(ManualSupportRelationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Document/include
    ${PROJECT_SOURCE_DIR}/src/DBRelations
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
    "$<TARGET_PROPERTY:TransDB,INTERFACE_INCLUDE_DIRECTORIES>"
)
target_link_libraries(ManualSupportRelationCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    DBRelations
    Document
    Foundation
    spdlog::spdlog
)
gplatform_link_registered_modules(
    ManualSupportRelationCheck DBRelations)
add_test(NAME ManualSupportRelationCheck COMMAND ManualSupportRelationCheck)

# Backend integration uses private host implementations when available.
if(GPLATFORM_CORE_SOURCE_DIR AND TARGET RendererBackendVtk)
    add_executable(VtkPickIntegrationCheck
        VtkPickIntegrationCheck.cpp)
    target_compile_features(VtkPickIntegrationCheck PRIVATE cxx_std_20)
    target_include_directories(VtkPickIntegrationCheck PRIVATE
        ${GPLATFORM_CORE_SOURCE_DIR}/RendererBackends/Vtk/src
        ${GPLATFORM_CORE_SOURCE_DIR}/RendererBackends/Vtk/src/private
        ${GPLATFORM_CORE_SOURCE_DIR}/RendererBackends/Vtk/src/private/DBSync)
    target_link_libraries(VtkPickIntegrationCheck PRIVATE
        RendererBackendVtk
        GPlatform::RendererBackendSDK
        Qt6::Gui
        Qt6::OpenGL Qt6::Svg Qt6::Test)
    qt_add_resources(VtkPickIntegrationCheck "plate_toolbar_open"
        PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/res/images/print-bed-lock.svg")
    qt_add_resources(VtkPickIntegrationCheck "plate_toolbar_closed"
        PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/res/images/print-bed-locked.svg")
    gplatform_link_self_registering_modules(
        VtkPickIntegrationCheck RendererBackendVtk)
    if(COMMAND vtk_module_autoinit)
        vtk_module_autoinit(
            TARGETS VtkPickIntegrationCheck
            MODULES ${VTK_LIBRARIES})
    endif()
    add_test(NAME VtkPickIntegrationCheck COMMAND VtkPickIntegrationCheck)
    add_test(NAME VtkFirstFrameCameraCheck COMMAND VtkPickIntegrationCheck --first-frame)
    add_test(NAME PrintPlateLockVtkCheck COMMAND VtkPickIntegrationCheck --plate-lock)
    add_test(NAME PrintPlateLockMissingOpenCheck COMMAND VtkPickIntegrationCheck --plate-lock --missing-open)
    add_test(NAME PrintPlateLockMissingClosedCheck COMMAND VtkPickIntegrationCheck --plate-lock --missing-closed)
    add_test(NAME PrintPlateNameVtkCheck COMMAND VtkPickIntegrationCheck --plate-name)
    set_tests_properties(PrintPlateLockVtkCheck PrintPlateLockMissingOpenCheck PrintPlateLockMissingClosedCheck
        PrintPlateNameVtkCheck PROPERTIES TIMEOUT 30)
    set_tests_properties(VtkPickIntegrationCheck VtkFirstFrameCameraCheck PROPERTIES
        TIMEOUT "$<IF:$<PLATFORM_ID:Darwin>,0,20>")
endif()

if(GPLATFORM_CORE_SOURCE_DIR AND TARGET RendererBackendFilament)
    add_executable(FilamentOpenGLIntegrationCheck
        FilamentOpenGLIntegrationCheck.cpp)
    target_compile_features(FilamentOpenGLIntegrationCheck PRIVATE cxx_std_20)
    target_include_directories(FilamentOpenGLIntegrationCheck PRIVATE
        ${GPLATFORM_CORE_SOURCE_DIR}/RendererBackends/Filament/src/private)
    target_link_libraries(FilamentOpenGLIntegrationCheck PRIVATE
        RendererBackendFilament
        GPlatform::RendererBackendSDK
        DBRelations
        Qt6::Gui
        Qt6::OpenGL)
    gplatform_link_registered_modules(
        FilamentOpenGLIntegrationCheck DBRelations)
    add_test(NAME FilamentOpenGLIntegrationCheck
        COMMAND FilamentOpenGLIntegrationCheck)
    set_tests_properties(FilamentOpenGLIntegrationCheck PROPERTIES
        TIMEOUT 20)
endif()

foreach(_app_render_check VtkPickIntegrationCheck FilamentOpenGLIntegrationCheck)
    if(TARGET ${_app_render_check})
        target_include_directories(${_app_render_check} PRIVATE
            "${PROJECT_SOURCE_DIR}/src/Rendering/Vtk"
            "${PROJECT_SOURCE_DIR}/src/Rendering/Filament"
            "${PROJECT_SOURCE_DIR}/src/Rendering/Common")
        target_link_libraries(${_app_render_check} PRIVATE AppRendering DBRelations)
        gplatform_link_self_registering_modules(${_app_render_check} AppRendering)
    endif()
endforeach()

if(WIN32)
    foreach(_app_check PrintBedRelationCheck PrintPlateLockPropertyCheck PrintPlateNamePropertyCheck ModelWidgetRelationCheck
            ModelSurfaceColorRelationCheck ManualSupportRelationCheck
            VtkPickIntegrationCheck VtkFirstFrameCameraCheck FilamentOpenGLIntegrationCheck
            PrintPlateLockVtkCheck PrintPlateLockMissingOpenCheck PrintPlateLockMissingClosedCheck PrintPlateNameVtkCheck)
        if(TEST ${_app_check})
            set_tests_properties(${_app_check} PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    endforeach()
endif()

foreach(_switch_test FloatingPrintConfigurationCheck Model3MFIntegrationCheck)
    if(TARGET ${_switch_test})
        qt_add_resources(${_switch_test} "printer_switch_dialog"
            PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
            FILES "${PROJECT_SOURCE_DIR}/qml/dialogs/PrinterSwitchDialog.qml")
    endif()
endforeach()
