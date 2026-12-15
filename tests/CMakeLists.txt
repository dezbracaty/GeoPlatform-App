find_package(Qt6 REQUIRED COMPONENTS Test Svg)
find_package(Python3 QUIET COMPONENTS Interpreter)

if(GPLATFORM_BUILD_TESTS AND GPLATFORM_LOCAL_REGRESSION AND (WIN32 OR APPLE))
    add_test(NAME GPlatformJournalRegression
        COMMAND "${CMAKE_COMMAND}" -E env
            "GPLATFORM_OUTPUT_ROOT=${CMAKE_SOURCE_DIR}/output"
            "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../tools/journal/journal_server.py"
            --regression --port 0 --application "$<TARGET_FILE:GPlatform>"
            --assets "${CMAKE_CURRENT_SOURCE_DIR}/TestAssets")
    set_tests_properties(GPlatformJournalRegression PROPERTIES
        FIXTURES_REQUIRED TestAssets RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    add_custom_target(GPlatform_regression
        COMMAND "${CMAKE_COMMAND}" "-DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}"
            "-DTESTING_DIRECTORY=${CMAKE_BINARY_DIR}/Testing"
            "-DAPP_RUNTIME_DIRECTORY=$<TARGET_FILE_DIR:GPlatform>"
            "-DQT_RUNTIME_DIRECTORY=$<TARGET_FILE_DIR:Qt6::Core>"
            -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/RunRegression.cmake"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        USES_TERMINAL VERBATIM)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME JournalPythonClientCheck
        COMMAND "${Python3_EXECUTABLE}" -m unittest -v test_python_client
            test_owned_termination_priority test_display_profile test_workbench
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/journal")
endif()

if(NOT GPLATFORM_BUILD_TESTS)
    return()
endif()

# The full Journal and selected specialist tests still use this fixture.
gplatform_add_test_assets_fixture("${PROJECT_SOURCE_DIR}")
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_custom_target(gplatform_basic_checks DEPENDS GPlatform)
function(gplatform_add_basic_test name target timeout)
    add_test(NAME "Basic.${name}" COMMAND ${target} ${ARGN})
    set_tests_properties("Basic.${name}" PROPERTIES LABELS gplatform-basic TIMEOUT "${timeout}")
    if(WIN32)
        # Qt's location must win over the application's deployed DLLs.
        set_tests_properties("Basic.${name}" PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endfunction()

set(_app_test_import_root "${GPLATFORM_UI_IMPORT_ROOT}")
if(NOT _app_test_import_root)
    set(_app_test_import_root "${CMAKE_BINARY_DIR}/imports")
endif()

add_executable(AppCheck AppCheck.cpp ${GENERATED_APPLICATION_MODULE_REGISTRATION}
    ../src/Application/src/ExternalOpenRequest.cpp
    ../src/Application/src/LocalInstanceEndpoint.cpp
    ../src/Application/include/LocalInstanceEndpoint.hpp)
target_compile_features(AppCheck PRIVATE cxx_std_20)
target_include_directories(AppCheck PRIVATE
    "${PROJECT_SOURCE_DIR}/src/Application/include" "${PROJECT_SOURCE_DIR}/src/core")
target_compile_definitions(AppCheck PRIVATE
    FILE_IMPORT_MENU_CONFIG="${PROJECT_SOURCE_DIR}/config/app_menus.json"
    SHARED_3MF_MENUS="${PROJECT_SOURCE_DIR}/config/app_menus.json"
    POPUP_QML_ROOT="${PROJECT_SOURCE_DIR}/qml"
    POPUP_IMPORTS="${_app_test_import_root}")
target_link_libraries(AppCheck PRIVATE Interaction Utils miniz TransDB BaseTypes Qt6::Test Qt6::Network Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
gplatform_link_registered_modules(AppCheck)
add_dependencies(gplatform_basic_checks AppCheck)

set(_test_catalogs "${PROJECT_BINARY_DIR}/i18n/zh_CN/gplatform.mo" "${PROJECT_BINARY_DIR}/i18n/zh_CN/libslicer.mo")
set_source_files_properties(${_test_catalogs} PROPERTIES GENERATED TRUE)
qt_add_resources(AppCheck "app_check_i18n" PREFIX "/" BASE "${PROJECT_BINARY_DIR}" FILES ${_test_catalogs})
qt_add_resources(AppCheck "printer_switch_dialog" PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
    FILES "${PROJECT_SOURCE_DIR}/qml/dialogs/PrinterSwitchDialog.qml")
add_dependencies(AppCheck gplatform_i18n_mo)

if(TARGET gplatform_libslicer_install)
    add_dependencies(AppCheck gplatform_libslicer_install)
    if(WIN32)
        # The production backend looks beside the executable on Windows.
        add_custom_target(gplatform_app_test_libslicer_resources
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${LIBSLICER_RESOURCE_DIR}"
                "$<TARGET_FILE_DIR:AppCheck>/resources/libslicer"
            COMMENT "Deploying libslicer resources for AppCheck" VERBATIM)
        add_dependencies(gplatform_app_test_libslicer_resources gplatform_libslicer_install)
        add_dependencies(AppCheck gplatform_app_test_libslicer_resources)
    endif()
endif()


foreach(contract IN ITEMS document project temporary geometry ownership widget surface support)
    gplatform_add_basic_test("App.${contract}" AppCheck 30 "${contract}")
endforeach()
gplatform_add_basic_test(App.plate-relations AppCheck 30 plate-relations)
gplatform_add_basic_test(App.plate-lock-property AppCheck 30 --plate-lock-only)
gplatform_add_basic_test(App.plate-name-property AppCheck 30 --plate-name-only)
foreach(case IN ITEMS modifier-interaction selection-single selection-additive selection-invalid
        copy-empty copy-single copy-transformed copy-multiple copy-cross-plate copy-shared copy-shared-subset
        copy-stale copy-mixed-stale delete-single delete-multiple delete-empty delete-shared
        delete-last-shared clear-models clear-empty history-sequence history-branch)
    gplatform_add_basic_test("App.${case}" AppCheck 30 editing "${case}")
endforeach()

foreach(contract IN ITEMS open-request ipc download import-completion import-routing)
    gplatform_add_basic_test("App.${contract}" AppCheck 30 "${contract}")
endforeach()
gplatform_add_basic_test(App.import-3mf AppCheck 90 import-3mf)
if(GPLATFORM_ENABLE_LIBSLICER)
    gplatform_add_basic_test(App.slice-export AppCheck 70 slice-export)
    set_tests_properties(Basic.App.slice-export PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
if(WIN32)
    gplatform_add_basic_test(App.startup AppCheck 160 startup
        "$<TARGET_FILE:GPlatform>" "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/startup/run_window_checks.py")
else()
    gplatform_add_basic_test(App.startup AppCheck 80 startup "$<TARGET_FILE:GPlatform>")
endif()
gplatform_add_basic_test(App.configuration AppCheck 60 configuration)
foreach(case IN ITEMS settings-layout preset-markers setting-rejection)
    gplatform_add_basic_test("App.${case}" AppCheck 60 configuration "--${case}")
endforeach()
set_tests_properties(Basic.App.configuration Basic.App.settings-layout Basic.App.preset-markers Basic.App.setting-rejection
    PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
if(WIN32)
    set_tests_properties(Basic.App.configuration Basic.App.preset-markers Basic.App.setting-rejection
        PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows;QT_QUICK_BACKEND=software")
endif()
foreach(case IN ITEMS printer-plate-layout alpha500-tool-area)
    gplatform_add_basic_test("App.${case}" AppCheck 90 configuration "--${case}")
    set_tests_properties("Basic.App.${case}" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    if(WIN32)
        set_tests_properties("Basic.App.${case}" PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=windows;QT_QUICK_BACKEND=software")
    endif()
endforeach()
foreach(case IN ITEMS plate-lock-only plate-rename-only plate-move-front-only plate-delete-compact-only
        support-plate-replay-only support-plate-replay-high plate-output preview-plates-only orientation-only)
    gplatform_add_basic_test("App.${case}" AppCheck 90 plate "--${case}")
    set_tests_properties("Basic.App.${case}" PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endforeach()

gplatform_add_basic_test(Journal "${Python3_EXECUTABLE}" 45 -u
    "${CMAKE_CURRENT_SOURCE_DIR}/journal/test_journal_contract.py")

# App owns the concrete DBSync inputs. The host's private renderer checks are
# conditional on the same renderer targets that supply those implementations.
add_executable(DesktopCheck DesktopCheck.cpp)
target_compile_features(DesktopCheck PRIVATE cxx_std_20)
target_compile_definitions(DesktopCheck PRIVATE DESKTOP_UI
    SMOOTHUI_TEST_IMPORTS="${_app_test_import_root}")
target_link_libraries(DesktopCheck PRIVATE Interaction BaseUI GPlatform::Core Qt6::Test Qt6::QuickControls2
    SmoothUIplugin SmoothUIControlsplugin SmoothUIImplplugin)
if(APPLE)
    target_link_libraries(DesktopCheck PRIVATE "-framework CoreFoundation")
endif()
add_dependencies(gplatform_basic_checks DesktopCheck)
foreach(case IN ITEMS popup theme notifications)
    gplatform_add_basic_test("Desktop.${case}" DesktopCheck 45 "${case}")
    set_tests_properties("Basic.Desktop.${case}" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
endforeach()

if(TARGET RendererBackendVtk AND TARGET RendererBackendComposition)
    target_compile_definitions(DesktopCheck PRIVATE DESKTOP_PLATE)
    target_include_directories(DesktopCheck PRIVATE "${PROJECT_SOURCE_DIR}/src/PrintWorkspace")
    target_link_libraries(DesktopCheck PRIVATE AppRendering DBRelations RendererBackendComposition
        GPlatform::RendererBackendSDK Qt6::OpenGL Qt6::Svg)
    gplatform_link_registered_modules(DesktopCheck AppDB DBRelations)
    gplatform_link_self_registering_modules(DesktopCheck AppRendering)
    # The missing-icon cases remove one resource from the production toolbar.
    qt_add_resources(DesktopCheck "plate_toolbar_companions" PREFIX "/qt/qml/GPlatform"
        BASE "${PROJECT_SOURCE_DIR}" FILES
            "${PROJECT_SOURCE_DIR}/res/images/print-bed-add.svg"
            "${PROJECT_SOURCE_DIR}/res/images/print-bed-delete.svg"
            "${PROJECT_SOURCE_DIR}/res/images/print-bed-orient.svg"
            "${PROJECT_SOURCE_DIR}/res/images/print-bed-edit-name.svg"
            "${PROJECT_SOURCE_DIR}/res/images/print-bed-move-front.svg")
    qt_add_resources(DesktopCheck "plate_toolbar_open" PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/res/images/print-bed-lock.svg")
    qt_add_resources(DesktopCheck "plate_toolbar_closed" PREFIX "/qt/qml/GPlatform" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/res/images/print-bed-locked.svg")
    gplatform_add_basic_test(Desktop.vtk-plate-lock DesktopCheck 45 plate)
    gplatform_add_basic_test(Desktop.vtk-plate-no-open-icon DesktopCheck 45 plate --missing-open)
    gplatform_add_basic_test(Desktop.vtk-plate-no-closed-icon DesktopCheck 45 plate --missing-closed)
    gplatform_add_basic_test(Desktop.vtk-plate-name DesktopCheck 45 plate --names)
endif()

if(TARGET RendererBackendFilament AND TARGET RendererBackendComposition)
    target_compile_definitions(DesktopCheck PRIVATE DESKTOP_FILAMENT_APP)
    target_include_directories(DesktopCheck PRIVATE "${PROJECT_SOURCE_DIR}/src/Rendering/Common")
    target_link_libraries(DesktopCheck PRIVATE AppRendering DBRelations RendererBackendComposition
        GPlatform::RendererBackendSDK Render Qt6::OpenGL)
    gplatform_link_registered_modules(DesktopCheck DBRelations)
    gplatform_link_self_registering_modules(DesktopCheck AppRendering)
    gplatform_add_basic_test(Desktop.filament-pick DesktopCheck 30 filament)
    set_tests_properties(Basic.Desktop.filament-pick PROPERTIES
        ENVIRONMENT "GP_GRAPHICS_API=opengl;GP_LOG_CONSOLE=1;GP_LOG_FILE=0")
endif()

if(TARGET RendererBackendVtk AND TARGET RendererBackendFilament AND TARGET Filament::Filament)
    target_compile_definitions(DesktopCheck PRIVATE DESKTOP_THEME_SYNC)
    target_include_directories(DesktopCheck PRIVATE
        "${PROJECT_SOURCE_DIR}/src/Rendering/Vtk"
        "${PROJECT_SOURCE_DIR}/src/Rendering/Common")
    target_link_libraries(DesktopCheck PRIVATE RendererBackendVtk RendererBackendFilament
        GPlatform::RendererBackendSDK AppDB Document AppRendering Filament::Filament)
    gplatform_link_self_registering_modules(DesktopCheck AppRendering)
    # Use the resources of the already composed App. The shared recipe is a
    # no-op for providers whose resources already come from the binary SDK.
    gplatform_add_renderer_resources(DesktopCheck)
    if(COMMAND vtk_module_autoinit)
        vtk_module_autoinit(TARGETS DesktopCheck MODULES ${VTK_LIBRARIES})
    endif()
    gplatform_add_basic_test(Desktop.theme-sync DesktopCheck 30 theme-sync)
endif()

add_subdirectory(specialized)
