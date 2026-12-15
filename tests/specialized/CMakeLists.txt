find_package(spdlog CONFIG REQUIRED)
include_directories("${PROJECT_SOURCE_DIR}/tests")
set(GPLATFORM_TEST_ASSETS_DIR "${PROJECT_SOURCE_DIR}/tests/TestAssets")

add_executable(AppModuleProductRegistrationCheck AppModuleProductRegistrationCheck.cpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION})
target_compile_features(AppModuleProductRegistrationCheck PRIVATE cxx_std_17)
target_include_directories(AppModuleProductRegistrationCheck PRIVATE
    "${PROJECT_SOURCE_DIR}/src/Application/include" "${PROJECT_SOURCE_DIR}/src/core")
target_link_libraries(AppModuleProductRegistrationCheck PRIVATE Qt6::Core Qt6::Qml)
gplatform_link_registered_modules(AppModuleProductRegistrationCheck)
add_test(NAME AppModuleProductRegistrationCheck COMMAND AppModuleProductRegistrationCheck)

add_executable(JournalRestartProbe ../journal/JournalRestartProbe.cpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION})
target_compile_features(JournalRestartProbe PRIVATE cxx_std_17)
target_include_directories(JournalRestartProbe PRIVATE
    "${PROJECT_SOURCE_DIR}/src/Application/include" "${PROJECT_SOURCE_DIR}/src/core")
target_link_libraries(JournalRestartProbe PRIVATE JournalSystem Qt6::Quick Qt6::Network)
gplatform_link_registered_modules(JournalRestartProbe)
add_test(NAME JournalRestartIntegrationCheck
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/journal/test_python_client.py"
        JournalPythonClientCheck.test_application_restart_handoff)
set_tests_properties(JournalRestartIntegrationCheck PROPERTIES
    ENVIRONMENT "JOURNAL_RESTART_PROBE=$<TARGET_FILE:JournalRestartProbe>"
    TIMEOUT "$<IF:$<PLATFORM_ID:Darwin>,0,60>")

add_executable(OrcaViewNavigatorCheck OrcaViewNavigatorCheck.cpp)
target_compile_features(OrcaViewNavigatorCheck PRIVATE cxx_std_20)
target_link_libraries(OrcaViewNavigatorCheck PRIVATE Renderplugin Qt6::Quick Qt6::Test)
add_test(NAME OrcaViewNavigatorCheck COMMAND OrcaViewNavigatorCheck)
set_tests_properties(OrcaViewNavigatorCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)

if(TARGET RendererBackendFilament AND GPLATFORM_ENABLE_FILAMENT)
    add_executable(FilamentAppSceneRegistrationCheck FilamentAppSceneRegistrationCheck.cpp)
    target_compile_features(FilamentAppSceneRegistrationCheck PRIVATE cxx_std_20)
    target_link_libraries(FilamentAppSceneRegistrationCheck PRIVATE
        AppRendering RendererBackendFilament GPlatform::RendererBackendSDK)
    gplatform_link_self_registering_modules(FilamentAppSceneRegistrationCheck AppRendering)
    add_test(NAME FilamentAppSceneRegistrationCheck COMMAND FilamentAppSceneRegistrationCheck)
endif()

add_test(NAME OrcaGCodeRegressionRunnerCheck COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/orca/test_orca_gcode_regression.py")
add_test(NAME OrcaCandidateComparisonCheck COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/orca/test_orca_candidate_comparison.py")
set_tests_properties(OrcaGCodeRegressionRunnerCheck OrcaCandidateComparisonCheck PROPERTIES TIMEOUT 60)

if(TARGET libslicer::libslicer)
    add_executable(OrcaGCodeRegressionProbe ../orca/OrcaGCodeRegressionProbe.cpp)
    target_compile_features(OrcaGCodeRegressionProbe PRIVATE cxx_std_17)
    target_link_libraries(OrcaGCodeRegressionProbe PRIVATE libslicer::libslicer Qt6::Core ${CMAKE_DL_LIBS})
endif()

# This private harness includes the production implementation, rather than linking Printer twice.
add_executable(FlashforgePrinterAgentShutdownCheck FlashforgePrinterAgentShutdownCheck.cpp)
target_compile_features(FlashforgePrinterAgentShutdownCheck PRIVATE cxx_std_17)
target_include_directories(FlashforgePrinterAgentShutdownCheck PRIVATE
    "${PROJECT_SOURCE_DIR}/src/Printer/include"
    "${PROJECT_SOURCE_DIR}/src/Printer/src/Flashforge"
    "$<TARGET_PROPERTY:Foundation,INTERFACE_INCLUDE_DIRECTORIES>"
    "${PROJECT_SOURCE_DIR}/src/Printer/third_party/FlashNetwork")
target_link_libraries(FlashforgePrinterAgentShutdownCheck PRIVATE Qt6::Core spdlog::spdlog miniz)
add_test(NAME FlashforgePrinterAgentShutdownCheck COMMAND FlashforgePrinterAgentShutdownCheck)
set_tests_properties(FlashforgePrinterAgentShutdownCheck PROPERTIES TIMEOUT 15)

if(TARGET Qt6::qmltestrunner)
    add_test(
        NAME VerticalPushRangeSliderCheck
        COMMAND ${CMAKE_COMMAND} -E env
            QT_QPA_PLATFORM=offscreen
            $<TARGET_FILE:Qt6::qmltestrunner>
            -input ${CMAKE_CURRENT_SOURCE_DIR}/qml
            -o -,txt
            -o "${CMAKE_CURRENT_BINARY_DIR}/VerticalPushRangeSliderCheck.txt,txt")
endif()

add_executable(PrintBedViewPolicyCheck PrintBedViewPolicyCheck.cpp)
target_compile_features(PrintBedViewPolicyCheck PRIVATE cxx_std_17)
target_include_directories(PrintBedViewPolicyCheck PRIVATE
    "${PROJECT_SOURCE_DIR}/src/Rendering/Common")
add_test(NAME PrintBedViewPolicyCheck COMMAND PrintBedViewPolicyCheck)


add_test(NAME OrcaFlattenSourceCheck COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/src/Interaction/tests/check_flatten_source.py")


add_executable(KeyboardShortcutRegistrationCheck
    KeyboardShortcutRegistrationCheck.cpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION})
target_compile_features(KeyboardShortcutRegistrationCheck PRIVATE cxx_std_17)
target_include_directories(KeyboardShortcutRegistrationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Application/include)
gplatform_link_registered_modules(KeyboardShortcutRegistrationCheck)
qt_add_resources(KeyboardShortcutRegistrationCheck "shortcut_defaults"
    PREFIX "/qt/qml/GPlatform"
    BASE "${PROJECT_SOURCE_DIR}"
    FILES "${PROJECT_SOURCE_DIR}/config/default_shortcuts.json")
add_test(NAME KeyboardShortcutRegistrationCheck COMMAND KeyboardShortcutRegistrationCheck)
add_test(NAME KeyboardShortcutUserOverrideCheck COMMAND KeyboardShortcutRegistrationCheck --user-override)
set_tests_properties(KeyboardShortcutRegistrationCheck KeyboardShortcutUserOverrideCheck
    PROPERTIES TIMEOUT "$<IF:$<PLATFORM_ID:Darwin>,0,30>")
if(WIN32)
    # Prepend operations run in order: Qt must be last so its original DLLs
    # retain the SDK plugin/QML prefix instead of the App deployment's prefix.
    set_tests_properties(FlashforgePrinterAgentShutdownCheck KeyboardShortcutRegistrationCheck KeyboardShortcutUserOverrideCheck
        PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(ModelSTLImportCheck
    ModelSTLImportCheck.cpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION})
target_compile_features(ModelSTLImportCheck PRIVATE cxx_std_17)
target_include_directories(ModelSTLImportCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Application/include)
target_compile_definitions(ModelSTLImportCheck PRIVATE
    STL_IMPORT_FIXTURES="${GPLATFORM_TEST_ASSETS_DIR}/models/basic"
    STL_IMPORT_QML="${PROJECT_SOURCE_DIR}/qml"
    STL_IMPORT_MENUS="${PROJECT_SOURCE_DIR}/config/app_menus.json")
target_link_libraries(ModelSTLImportCheck PRIVATE Utils Qt6::Test)
gplatform_link_registered_modules(ModelSTLImportCheck)
add_test(NAME ModelSTLImportCheck COMMAND ModelSTLImportCheck)
add_test(NAME ModelSTLFailureRecoveryCheck COMMAND ModelSTLImportCheck --integration)
add_test(NAME ModelFlattenIntegrationCheck COMMAND ModelSTLImportCheck --flatten)
add_test(NAME ModelFlattenRoundIntegrationCheck COMMAND ModelSTLImportCheck --flatten-round)
set_tests_properties(ModelSTLImportCheck ModelSTLFailureRecoveryCheck ModelFlattenIntegrationCheck
    ModelFlattenRoundIntegrationCheck PROPERTIES FIXTURES_REQUIRED TestAssets)
set_tests_properties(ModelSTLImportCheck ModelSTLFailureRecoveryCheck ModelFlattenIntegrationCheck PROPERTIES TIMEOUT 45)
set_tests_properties(ModelFlattenIntegrationCheck PROPERTIES ENVIRONMENT "QT_QUICK_BACKEND=software")
set_tests_properties(ModelFlattenRoundIntegrationCheck PROPERTIES
    ENVIRONMENT "QT_QUICK_BACKEND=software" TIMEOUT 60)
if(WIN32)
    set_tests_properties(ModelSTLImportCheck ModelSTLFailureRecoveryCheck ModelFlattenIntegrationCheck ModelFlattenRoundIntegrationCheck
        PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(BasicModelOperationsCheck
    BasicModelOperationsCheck.cpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION})
target_compile_features(BasicModelOperationsCheck PRIVATE cxx_std_17)
target_include_directories(BasicModelOperationsCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Application/include)
gplatform_link_registered_modules(BasicModelOperationsCheck)
foreach(operation IN ITEMS translate rotate-x-90 rotate-y-90 rotate-z-90
        scale-uniform-2 scale-axis mirror-x mirror-y mirror-z
        align-to-bed center-xy smart-place smart-place-group smart-place-rejection
        transform-compound transform-tool-lifecycle transform-world-scale-frame)
    add_test(NAME BasicModelOperationCheck_${operation}
        COMMAND BasicModelOperationsCheck ${operation})
    set_tests_properties(BasicModelOperationCheck_${operation} PROPERTIES
        TIMEOUT 30)
    if(WIN32)
        set_tests_properties(BasicModelOperationCheck_${operation}
            PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endforeach()


add_executable(EnvironmentHandlerRoutingCheck
    EnvironmentHandlerRoutingCheck.cpp
)
target_compile_features(EnvironmentHandlerRoutingCheck PRIVATE cxx_std_17)
target_link_libraries(EnvironmentHandlerRoutingCheck PRIVATE
    BaseInteraction
    TransDB
    Qt6::Gui
)
add_test(NAME EnvironmentHandlerRoutingCheck COMMAND EnvironmentHandlerRoutingCheck)

add_executable(EnvironmentSceneIsolationCheck
    EnvironmentSceneIsolationCheck.cpp
    # The production module finalizer also initializes shortcut configuration.
    # Keep this private source-subset harness consistent with that dependency.
    ${PROJECT_SOURCE_DIR}/src/Interaction/include/KeyboardShortcutManager.hpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/src/KeyboardShortcutManager.cpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/include/EnvironmentSwitchHandler.hpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/include/StandardActionHandler.hpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/src/EnvironmentSwitchHandler.cpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/src/InteractionRegistration.cpp
)
target_compile_features(EnvironmentSceneIsolationCheck PRIVATE cxx_std_17)
target_include_directories(EnvironmentSceneIsolationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Interaction/include
)
target_link_libraries(EnvironmentSceneIsolationCheck PRIVATE
    BaseInteraction
    AppDB
    Document
    DBRelations
    Foundation
    SmoothUIImpl
    Qt6::Core
)
add_test(NAME EnvironmentSceneIsolationCheck COMMAND EnvironmentSceneIsolationCheck)

add_executable(UserGuideTourCheck UserGuideTourCheck.cpp)
target_compile_features(UserGuideTourCheck PRIVATE cxx_std_17)
target_compile_definitions(UserGuideTourCheck PRIVATE
    SMOOTHUI_TEST_IMPORTS="${_app_test_import_root}")
target_link_libraries(UserGuideTourCheck PRIVATE
    GPlatform::Core Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
add_test(NAME UserGuideTourCheck COMMAND UserGuideTourCheck)
set_tests_properties(UserGuideTourCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)

add_executable(UserGuideFirstRunCheck UserGuideFirstRunCheck.cpp)
target_compile_features(UserGuideFirstRunCheck PRIVATE cxx_std_17)
target_compile_definitions(UserGuideFirstRunCheck PRIVATE
    APP_UI_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    SMOOTHUI_TEST_IMPORTS="${_app_test_import_root}")
target_link_libraries(UserGuideFirstRunCheck PRIVATE
    GPlatform::Core Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
foreach(scenario fresh handled failed late_ready reload complete engine_teardown)
    add_test(NAME UserGuideFirstRun_${scenario} COMMAND UserGuideFirstRunCheck ${scenario})
    set_tests_properties(UserGuideFirstRun_${scenario} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
endforeach()

add_executable(ToolpathGCodePanelCheck ToolpathGCodePanelCheck.cpp)
target_compile_features(ToolpathGCodePanelCheck PRIVATE cxx_std_17)
target_compile_definitions(ToolpathGCodePanelCheck PRIVATE
    PANEL_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    PANEL_FIXTURES="${GPLATFORM_TEST_ASSETS_DIR}/models/basic"
    PANEL_IMPORTS="${_app_test_import_root}")
target_link_libraries(ToolpathGCodePanelCheck PRIVATE
    Interaction Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
gplatform_link_registered_modules(ToolpathGCodePanelCheck AppDB DBRelations)
add_test(NAME ToolpathGCodePanelCheck COMMAND ToolpathGCodePanelCheck)
set_tests_properties(ToolpathGCodePanelCheck PROPERTIES FIXTURES_REQUIRED TestAssets)
set_tests_properties(ToolpathGCodePanelCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

add_executable(PreviewGCodeInspectionCheck
    PreviewGCodeInspectionCheck.cpp ToolpathPreviewPreparationCheck.cpp)
target_compile_features(PreviewGCodeInspectionCheck PRIVATE cxx_std_17)
target_link_libraries(PreviewGCodeInspectionCheck PRIVATE Interaction Qt6::Test)
target_compile_definitions(PreviewGCodeInspectionCheck PRIVATE
    PREVIEW_QML_COMPONENTS="${PROJECT_SOURCE_DIR}/qml/components"
    PREPARATION_RESOURCE_ROOT="${PROJECT_SOURCE_DIR}/ThirdParty/OrcaSlicer/resources")
add_test(NAME PreviewGCodeInspectionCheck COMMAND PreviewGCodeInspectionCheck)
set_tests_properties(PreviewGCodeInspectionCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)

add_executable(SnapFrameworkCheck SnapFrameworkCheck.cpp)
target_compile_features(SnapFrameworkCheck PRIVATE cxx_std_17)
target_link_libraries(SnapFrameworkCheck PRIVATE Interaction)
add_test(NAME SnapFrameworkCheck COMMAND SnapFrameworkCheck)

add_executable(ViewportCameraGestureCheck ViewportCameraGestureCheck.cpp)
target_compile_features(ViewportCameraGestureCheck PRIVATE cxx_std_17)
target_link_libraries(ViewportCameraGestureCheck PRIVATE Interaction Utils DBRelations)
add_test(NAME ViewportCameraGestureCheck COMMAND ViewportCameraGestureCheck)
add_test(NAME WorkspaceCameraProjectionCheck COMMAND ViewportCameraGestureCheck --projection)

add_executable(GlbDBImportCheck
    GlbDBImportCheck.cpp
)
target_compile_features(GlbDBImportCheck PRIVATE cxx_std_17)
target_link_libraries(GlbDBImportCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    Document
    GPlatform::Services
    Utils
)
add_test(NAME GlbDBImportCheck COMMAND GlbDBImportCheck)

add_executable(ModelPreviewThumbnailCheck ModelPreviewThumbnailCheck.cpp)
target_compile_features(ModelPreviewThumbnailCheck PRIVATE cxx_std_17)
target_compile_definitions(ModelPreviewThumbnailCheck PRIVATE
    MODEL_PREVIEW_FIXTURES="${GPLATFORM_TEST_ASSETS_DIR}/fixtures/model_preview")
target_link_libraries(ModelPreviewThumbnailCheck PRIVATE GPlatform::Services miniz)
add_test(NAME ModelPreviewThumbnailCheck COMMAND ModelPreviewThumbnailCheck)
set_tests_properties(ModelPreviewThumbnailCheck PROPERTIES FIXTURES_REQUIRED TestAssets)
set_tests_properties(ModelPreviewThumbnailCheck PROPERTIES TIMEOUT 40)
if(WIN32)
    set_tests_properties(ModelPreviewThumbnailCheck PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(PreviewPresentationIsolationCheck
    PreviewPresentationIsolationCheck.cpp
)
target_compile_features(PreviewPresentationIsolationCheck PRIVATE cxx_std_17)
target_link_libraries(PreviewPresentationIsolationCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    Bridge
    DBRelations
    Document
    GPlatform::Services
)
gplatform_link_registered_modules(
    PreviewPresentationIsolationCheck DBRelations)
add_test(
    NAME PreviewPresentationIsolationCheck
    COMMAND PreviewPresentationIsolationCheck)

add_executable(ModelColorPaintAsyncCommitCheck
    ModelColorPaintAsyncCommitCheck.cpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/include/ModelColorPaintComputeCoordinator.hpp
    ${PROJECT_SOURCE_DIR}/src/Interaction/src/ModelColorPaintComputeCoordinator.cpp
)
target_compile_features(ModelColorPaintAsyncCommitCheck PRIVATE cxx_std_17)
target_include_directories(ModelColorPaintAsyncCommitCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Interaction/include
)
target_link_libraries(ModelColorPaintAsyncCommitCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    DBRelations
    FacetPaintingCore
    BaseRender
    Foundation
)
gplatform_link_registered_modules(
    ModelColorPaintAsyncCommitCheck DBRelations)
add_test(NAME ModelColorPaintAsyncCommitCheck COMMAND ModelColorPaintAsyncCommitCheck)

add_executable(ModelColorPaintToolsCheck
    ModelColorPaintToolsCheck.cpp
)
target_compile_features(ModelColorPaintToolsCheck PRIVATE cxx_std_17)
target_include_directories(ModelColorPaintToolsCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Interaction/include
)
target_link_libraries(ModelColorPaintToolsCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    Foundation
    FacetPaintingCore
)
add_test(NAME ModelColorPaintToolsCheck COMMAND ModelColorPaintToolsCheck)

add_executable(ModelColorPaintRoundMeshCheck ModelColorPaintRoundMeshCheck.cpp)
target_compile_features(ModelColorPaintRoundMeshCheck PRIVATE cxx_std_17)
target_compile_definitions(ModelColorPaintRoundMeshCheck PRIVATE
    ROUND_MESH_ASSET_DIR="${GPLATFORM_TEST_ASSETS_DIR}/models/round")
target_link_libraries(ModelColorPaintRoundMeshCheck PRIVATE
    Qt6::Core Qt6::Gui AppDB DBRelations FacetPaintingCore FlattenGeometry)
gplatform_link_registered_modules(ModelColorPaintRoundMeshCheck DBRelations)
add_test(NAME ModelColorPaintRoundMeshCheck COMMAND ModelColorPaintRoundMeshCheck)
set_tests_properties(ModelColorPaintRoundMeshCheck PROPERTIES FIXTURES_REQUIRED TestAssets)
set_tests_properties(ModelColorPaintRoundMeshCheck PROPERTIES TIMEOUT 60)

add_executable(SurfaceColorProjectionServiceCheck
    SurfaceColorProjectionServiceCheck.cpp
)
target_compile_features(SurfaceColorProjectionServiceCheck PRIVATE cxx_std_17)
target_link_libraries(SurfaceColorProjectionServiceCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    FacetPaintingCore
)
add_test(
    NAME SurfaceColorProjectionServiceCheck
    COMMAND SurfaceColorProjectionServiceCheck)


add_executable(ProjectImportCheck
    ProjectImportCheck.cpp
)
target_compile_features(ProjectImportCheck PRIVATE cxx_std_17)
target_compile_definitions(ProjectImportCheck PRIVATE
    PROJECT_IMPORT_TEST_3MF="${PROJECT_SOURCE_DIR}/ThirdParty/OrcaSlicer/resources/calib/pressure_advance/pa_pattern.3mf"
)
target_link_libraries(ProjectImportCheck PRIVATE
    libslicer::libslicer
)
add_test(NAME ProjectImportCheck COMMAND ProjectImportCheck)


add_executable(SliceVertexWelderCheck
    SliceVertexWelderCheck.cpp
)
target_compile_features(SliceVertexWelderCheck PRIVATE cxx_std_17)
target_link_libraries(SliceVertexWelderCheck PRIVATE
    Slicing
)
add_test(NAME SliceVertexWelderCheck COMMAND SliceVertexWelderCheck)

add_executable(FilamentColorProjectionCheck
    FilamentColorProjectionCheck.cpp
)
target_compile_features(FilamentColorProjectionCheck PRIVATE cxx_std_17)
target_link_libraries(FilamentColorProjectionCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Test
    AppDB
    Bridge
    DBRelations
    Document
    AppRendering
    GPlatform::ModelSlicingPolicy
)
gplatform_link_registered_modules(
    FilamentColorProjectionCheck DBRelations)
add_test(NAME FilamentColorProjectionCheck COMMAND FilamentColorProjectionCheck)

add_executable(FiberFillDebugConfigCheck FiberFillDebugConfigCheck.cpp)
target_compile_features(FiberFillDebugConfigCheck PRIVATE cxx_std_17)
target_link_libraries(FiberFillDebugConfigCheck PRIVATE
    Qt6::Core Qt6::Test AppDB Bridge DBRelations Document Slicing)
gplatform_link_registered_modules(FiberFillDebugConfigCheck DBRelations)
add_test(NAME FiberFillDebugConfigCheck COMMAND FiberFillDebugConfigCheck)
foreach(target IN ITEMS FilamentColorProjectionCheck FiberFillDebugConfigCheck)
    target_sources("${target}" PRIVATE ${GENERATED_APPLICATION_MODULE_REGISTRATION})
    target_include_directories("${target}" PRIVATE "${PROJECT_SOURCE_DIR}/src/Application/include")
    target_compile_definitions("${target}" PRIVATE PRINTER_TEST_IMPORTS="${_app_test_import_root}")
    target_link_libraries("${target}" PRIVATE Qt6::QuickControls2
        SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
    gplatform_link_registered_modules("${target}")
    qt_add_resources("${target}" "printer_switch_dialog" PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/qml/dialogs/PrinterSwitchDialog.qml")
    set_tests_properties("${target}" PROPERTIES ENVIRONMENT "QT_QUICK_BACKEND=software" TIMEOUT 70)
endforeach()


add_executable(CameraViewAnimationCheck CameraViewAnimationCheck.cpp)
target_compile_features(CameraViewAnimationCheck PRIVATE cxx_std_17)
target_compile_definitions(CameraViewAnimationCheck PRIVATE
    CAMERA_ANIMATION_QML="${PROJECT_SOURCE_DIR}/qml/components/CameraViewAnimation.qml")
target_link_libraries(CameraViewAnimationCheck PRIVATE Bridge Qt6::Test Qt6::Quick)
add_test(NAME CameraViewAnimationCheck COMMAND CameraViewAnimationCheck)
set_tests_properties(CameraViewAnimationCheck PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)

add_executable(ToolbarLocaleCheck ToolbarLocaleCheck.cpp)
target_compile_features(ToolbarLocaleCheck PRIVATE cxx_std_17)
# Compile the production component, including its delegates, with qmlcachegen just
# like the packaged app. Interpreted-only tests can miss translation binding bugs.
set(_toolbar_locale_qml)
foreach(_file IN ITEMS
        workspaces/normal/components/LeftPrintToolbar.qml
        components/HoverExpandableButton.qml
        components/ToolbarSurface.qml
        components/PopoverSurface.qml
        components/AppSurface.qml)
    set(_source "${PROJECT_SOURCE_DIR}/qml/${_file}")
    set_source_files_properties("${_source}" PROPERTIES QT_RESOURCE_ALIAS "qml/${_file}")
    list(APPEND _toolbar_locale_qml "${_source}")
endforeach()
qt_add_qml_module(ToolbarLocaleCheck
    URI ToolbarLocaleFixture VERSION 1.0
    RESOURCE_PREFIX /tests
    QML_FILES ${_toolbar_locale_qml})

target_compile_definitions(ToolbarLocaleCheck PRIVATE
    TOOLBAR_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    TOOLBAR_IMPORTS="${_app_test_import_root}"
    TOOLBAR_MENU_CONFIG="${PROJECT_SOURCE_DIR}/config/app_menus.json")
target_link_libraries(ToolbarLocaleCheck PRIVATE
    GPlatform::Core GPlatform::Tr Bridge Interaction Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
gplatform_link_registered_modules(ToolbarLocaleCheck BaseUI)
set(_toolbar_locale_catalogs
    "${PROJECT_BINARY_DIR}/i18n/zh_CN/gplatform.mo"
    "${PROJECT_BINARY_DIR}/i18n/zh_CN/libslicer.mo")
set_source_files_properties(${_toolbar_locale_catalogs} PROPERTIES GENERATED TRUE)
qt_add_resources(ToolbarLocaleCheck "toolbar_locale_i18n"
    PREFIX "/" BASE "${PROJECT_BINARY_DIR}"
    FILES ${_toolbar_locale_catalogs})
add_dependencies(ToolbarLocaleCheck gplatform_i18n_mo)
add_test(NAME ToolbarLocaleCheck COMMAND ToolbarLocaleCheck en_US)
add_test(NAME ToolbarLocaleChineseStartupCheck COMMAND ToolbarLocaleCheck zh_CN)
set_tests_properties(ToolbarLocaleCheck ToolbarLocaleChineseStartupCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

add_executable(PrinterSendConfirmationCheck PrinterSendConfirmationCheck.cpp)
target_compile_features(PrinterSendConfirmationCheck PRIVATE cxx_std_17)
target_compile_definitions(PrinterSendConfirmationCheck PRIVATE
    PRINTER_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    PRINTER_TEST_IMPORTS="${_app_test_import_root}")
target_link_libraries(PrinterSendConfirmationCheck PRIVATE
    Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
add_test(NAME PrinterSendConfirmationCheck COMMAND PrinterSendConfirmationCheck)
set_tests_properties(PrinterSendConfirmationCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

add_executable(FiberMaskCheck FiberMaskCheck.cpp)
target_compile_features(FiberMaskCheck PRIVATE cxx_std_17)
target_compile_definitions(FiberMaskCheck PRIVATE
    FIBER_MODELS_DIR="${PROJECT_SOURCE_DIR}/ThirdParty/OrcaSlicer/models/continuous_fiber")
target_link_libraries(FiberMaskCheck PRIVATE Interaction Qt6::Gui AppRendering)
gplatform_link_registered_modules(FiberMaskCheck AppDB DBRelations Interaction)
add_test(NAME FiberMaskCheck COMMAND FiberMaskCheck)
set_tests_properties(FiberMaskCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

add_executable(FiberMaskPanelCheck FiberMaskPanelCheck.cpp)
target_compile_features(FiberMaskPanelCheck PRIVATE cxx_std_17)
target_compile_definitions(FiberMaskPanelCheck PRIVATE
    FIBER_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    FIBER_TEST_IMPORTS="${_app_test_import_root}")
target_link_libraries(FiberMaskPanelCheck PRIVATE
    Bridge Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
gplatform_link_registered_modules(FiberMaskPanelCheck AppDB DBRelations)
add_test(NAME FiberMaskPanelCheck COMMAND FiberMaskPanelCheck)
set_tests_properties(FiberMaskPanelCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)


add_executable(ToolpathLifecycleCheck
    ToolpathResultLifecycleCheck.cpp ToolpathHandlerLifecycleCheck.cpp)
add_executable(CalibrationWorkflowCheck CalibrationWorkflowCheck.cpp)
target_compile_features(CalibrationWorkflowCheck PRIVATE cxx_std_17)
target_compile_definitions(CalibrationWorkflowCheck PRIVATE
    CALIBRATION_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    CALIBRATION_IMPORTS="${_app_test_import_root}")
target_link_libraries(CalibrationWorkflowCheck PRIVATE Interaction Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
gplatform_link_registered_modules(CalibrationWorkflowCheck DBRelations AppDB Interaction)
qt_add_resources(CalibrationWorkflowCheck "printer_switch_dialog" PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
    FILES "${PROJECT_SOURCE_DIR}/qml/dialogs/PrinterSwitchDialog.qml")
add_test(NAME CalibrationWorkflowCheck COMMAND CalibrationWorkflowCheck)
set_tests_properties(CalibrationWorkflowCheck PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 180)
target_compile_features(ToolpathLifecycleCheck PRIVATE cxx_std_17)
target_link_libraries(ToolpathLifecycleCheck PRIVATE Interaction GPlatform::Core Qt6::Test)
gplatform_link_registered_modules(ToolpathLifecycleCheck DBRelations AppDB)
add_test(NAME ToolpathResultLifecycleCheck COMMAND ToolpathLifecycleCheck)
add_test(NAME ToolpathResultHelperExitCheck COMMAND ToolpathLifecycleCheck --output-helper-exit)
add_test(NAME ToolpathSliceQtExitCheck COMMAND ToolpathLifecycleCheck --slice-qt-exit)
add_test(NAME ToolpathSliceHelperExitCheck COMMAND ToolpathLifecycleCheck --slice-helper-exit)
add_test(NAME ToolpathImportQtExitCheck COMMAND ToolpathLifecycleCheck --import-qt-exit)
add_test(NAME ToolpathImportHelperExitCheck COMMAND ToolpathLifecycleCheck --import-helper-exit)
set_tests_properties(ToolpathResultLifecycleCheck ToolpathResultHelperExitCheck
    ToolpathSliceQtExitCheck ToolpathSliceHelperExitCheck
    ToolpathImportQtExitCheck ToolpathImportHelperExitCheck PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 40)


add_executable(ToolpathPreviewRelationCheck
    ToolpathPreviewRelationCheck.cpp
)
set_target_properties(ToolpathPreviewRelationCheck PROPERTIES AUTOMOC ON)
target_compile_features(ToolpathPreviewRelationCheck PRIVATE cxx_std_17)
target_include_directories(ToolpathPreviewRelationCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Document/include
    ${PROJECT_SOURCE_DIR}/src/DBRelations
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
)
target_link_libraries(ToolpathPreviewRelationCheck PRIVATE
    Qt6::Core
    Qt6::Gui
    AppDB
    DBRelations
    Document
    Foundation
    spdlog::spdlog
)
gplatform_link_registered_modules(
    ToolpathPreviewRelationCheck DBRelations)
add_test(NAME ToolpathPreviewRelationCheck COMMAND ToolpathPreviewRelationCheck)

add_executable(ToolpathArtifactOwnershipCheck
    ToolpathArtifactOwnershipCheck.cpp
)
target_compile_features(ToolpathArtifactOwnershipCheck PRIVATE cxx_std_17)
target_include_directories(ToolpathArtifactOwnershipCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
)
target_link_libraries(ToolpathArtifactOwnershipCheck PRIVATE
    AppDB
    Foundation
    spdlog::spdlog
)
add_test(NAME ToolpathArtifactOwnershipCheck COMMAND ToolpathArtifactOwnershipCheck)

add_executable(ToolpathStepVisibilityCheck
    ToolpathStepVisibilityCheck.cpp
)
target_compile_features(ToolpathStepVisibilityCheck PRIVATE cxx_std_17)
target_include_directories(ToolpathStepVisibilityCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
)
target_link_libraries(ToolpathStepVisibilityCheck PRIVATE
    AppDB
    Foundation
    spdlog::spdlog
)
add_test(NAME ToolpathStepVisibilityCheck COMMAND ToolpathStepVisibilityCheck)

add_library(ToolpathPreviewColorModeBoundary OBJECT
    ToolpathPreviewColorModeBoundary.cpp)
target_link_libraries(ToolpathPreviewColorModeBoundary PRIVATE AppDB)
# Match the module that compiles ToolpathPreviewDBSync in both source and SDK builds.
foreach(_visibility_property IN ITEMS CXX_VISIBILITY_PRESET VISIBILITY_INLINES_HIDDEN)
    get_property(_visibility_set TARGET AppRendering PROPERTY "${_visibility_property}" SET)
    if(NOT _visibility_set)
        message(FATAL_ERROR
            "ToolpathPreviewColorModeBoundary requires AppRendering to set ${_visibility_property}.")
    endif()
    get_property(_visibility_value TARGET AppRendering PROPERTY "${_visibility_property}")
    set_property(TARGET ToolpathPreviewColorModeBoundary PROPERTY "${_visibility_property}" "${_visibility_value}")
endforeach()

add_executable(ToolpathPreviewColorModeCheck
    ToolpathPreviewColorModeCheck.cpp
    $<TARGET_OBJECTS:ToolpathPreviewColorModeBoundary>
)
target_compile_features(ToolpathPreviewColorModeCheck PRIVATE cxx_std_17)
target_include_directories(ToolpathPreviewColorModeCheck PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Base/BaseDB/include
    ${PROJECT_SOURCE_DIR}/src/Bridge/include
    ${PROJECT_SOURCE_DIR}/src/AppDB/include
)
target_link_libraries(ToolpathPreviewColorModeCheck PRIVATE
    AppDB
    Foundation
    Qt6::Core
    spdlog::spdlog
)
add_test(NAME ToolpathPreviewColorModeCheck COMMAND ToolpathPreviewColorModeCheck)

foreach(target IN ITEMS ProjectImportCheck FilamentColorProjectionCheck FiberFillDebugConfigCheck
        FiberMaskCheck ToolpathGCodePanelCheck ToolpathLifecycleCheck CalibrationWorkflowCheck)
    if(TARGET gplatform_app_test_libslicer_resources)
        add_dependencies("${target}" gplatform_app_test_libslicer_resources)
    elseif(TARGET gplatform_libslicer_install)
        add_dependencies("${target}" gplatform_libslicer_install)
    endif()
endforeach()

foreach(target IN ITEMS FiberMaskCheck FilamentColorProjectionCheck)
    target_include_directories("${target}" PRIVATE "${PROJECT_SOURCE_DIR}/src/Rendering/Common")
    gplatform_link_self_registering_modules("${target}" AppRendering)
endforeach()

add_executable(PlaneGroupingCheck
    PlaneGroupingCheck.cpp
)
target_compile_features(PlaneGroupingCheck PRIVATE cxx_std_17)
target_link_libraries(PlaneGroupingCheck PRIVATE
    FlattenGeometry
)
add_test(NAME PlaneGroupingCheck COMMAND PlaneGroupingCheck)

add_executable(PickServiceContractCheck
    PickServiceContractCheck.cpp
)
target_compile_features(PickServiceContractCheck PRIVATE cxx_std_17)
target_link_libraries(PickServiceContractCheck PRIVATE
    GPlatform::InteractionPick
)
add_test(NAME PickServiceContractCheck COMMAND PickServiceContractCheck)

# Product fiber pixels use only the SDK session interface and App's DBSyncs.
if(TARGET RendererBackendComposition)
    foreach(target IN ITEMS FiberMaskRenderCheck FiberMaskVtkRenderCheck ToolpathFiberVtkRenderCheck)
        if(target STREQUAL "FiberMaskRenderCheck")
            set(backend Filament)
        else()
            set(backend Vtk)
        endif()
        if(NOT TARGET RendererBackend${backend})
            continue()
        endif()
        add_executable("${target}" "${target}.cpp")
        target_compile_features("${target}" PRIVATE cxx_std_20)
        target_include_directories("${target}" PRIVATE
            "${PROJECT_SOURCE_DIR}/src/Rendering/Vtk" "${PROJECT_SOURCE_DIR}/src/Rendering/Common")
        target_link_libraries("${target}" PRIVATE RendererBackendComposition RendererBackend${backend}
            GPlatform::RendererBackendSDK AppRendering Interaction DBRelations Qt6::OpenGL)
        gplatform_link_registered_modules("${target}" AppDB DBRelations Interaction)
        gplatform_link_self_registering_modules("${target}" AppRendering)
        add_test(NAME "${target}" COMMAND "${target}")
        set_tests_properties("${target}" PROPERTIES TIMEOUT 40)
    endforeach()
    if(TARGET ToolpathFiberVtkRenderCheck)
        add_test(NAME ToolpathFiberVtkOverlapCheck COMMAND ToolpathFiberVtkRenderCheck --overlap)
        set_tests_properties(ToolpathFiberVtkOverlapCheck PROPERTIES TIMEOUT 40)
    endif()
endif()
if(TARGET RendererBackendVtk)
    target_compile_definitions(FiberMaskCheck PRIVATE FIBER_TEST_VTK=1)
    target_include_directories(FiberMaskCheck PRIVATE "${PROJECT_SOURCE_DIR}/src/Rendering/Vtk")
    target_link_libraries(FiberMaskCheck PRIVATE RendererBackendVtk)
endif()

add_custom_target(gplatform_app_specialized_checks)
get_property(app_specialized_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS app_specialized_targets)
    get_target_property(kind "${target}" TYPE)
    if(kind STREQUAL "EXECUTABLE")
        set_target_properties("${target}" PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/tests")
        add_dependencies(gplatform_app_specialized_checks "${target}")
    endif()
endforeach()
if(WIN32)
    get_property(app_specialized_tests DIRECTORY PROPERTY TESTS)
    foreach(test IN LISTS app_specialized_tests)
        set_tests_properties("${test}" PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endforeach()
endif()
