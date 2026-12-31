cmake_minimum_required(VERSION 3.24)
include(cmake/GeoPlatformBuildInputs.cmake)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    if(GEOPLATFORM_BUILD_INSTALLER)
        # The preset supplies the current environment value. CMake gives -D
        # priority, and the saved file selection is used only without a new
        # path. SDK_REF is resolved below without updating that selection.
        if(NOT GEOPLATFORM_SDK_ROOT OR NOT "$ENV{SDK_REF}" STREQUAL "")
            if(EXISTS "${CMAKE_BINARY_DIR}/CMakeCache.txt")
                load_cache("${CMAKE_BINARY_DIR}" READ_WITH_PREFIX _previous_sdk_ GEOPLATFORM_SDK_ROOT)
            endif()
            set(GEOPLATFORM_SDK_ROOT "${_previous_sdk_GEOPLATFORM_SDK_ROOT}")
        endif()
        if(GEOPLATFORM_SDK_ROOT)
            get_filename_component(GEOPLATFORM_SDK_ROOT "${GEOPLATFORM_SDK_ROOT}" ABSOLUTE)
        endif()
        set(GEOPLATFORM_SDK_ROOT "${GEOPLATFORM_SDK_ROOT}" CACHE PATH "Selected SDK package" FORCE)
    elseif(NOT DEFINED GEOPLATFORM_SDK_ROOT AND NOT "$ENV{GEOPLATFORM_SDK_ROOT}" STREQUAL "")
        set(GEOPLATFORM_SDK_ROOT "$ENV{GEOPLATFORM_SDK_ROOT}" CACHE PATH "Selected SDK package")
    endif()
    if(GEOPLATFORM_SDK_ROOT)
        get_filename_component(GEOPLATFORM_SDK_ROOT "${GEOPLATFORM_SDK_ROOT}" ABSOLUTE)
    endif()
    geoplatform_initialize_sources()
    # Local thin installers and Mac regression dispatch to the Release product tree.
    if(NOT _geoplatform_selected_app AND
            ((GEOPLATFORM_BUILD_INSTALLER AND NOT GEOPLATFORM_UNIVERSAL_BUILD) OR
             (CMAKE_HOST_APPLE AND GEOPLATFORM_PRESET STREQUAL "regression")))
        file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}" _geoplatform_selected_app)
    endif()
    if(_geoplatform_selected_app)
        project(GeoPlatform LANGUAGES NONE)
        geoplatform_configure_selected_app()
        return()
    endif()
endif()
if(GEOPLATFORM_UNIVERSAL_BUILD)
    include(cmake/GeoPlatformUniversal.cmake)
    return()
endif()
if("$ENV{GEOPLATFORM_CI_TASK_KEY}" MATCHES "^[0-9]+-[0-9]+-[0-9]+-(regression|installer)$")
    file(REAL_PATH "${CMAKE_BINARY_DIR}" _geoplatform_task_build)
    message(STATUS "GEOPLATFORM_TASK_BUILD_DIRECTORY=${_geoplatform_task_build}")
endif()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    if(CMAKE_HOST_APPLE)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS deployment version")
    endif()
endif()
project(GeoPlatform VERSION 0.0.7)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    geoplatform_validate_build_inputs()
endif()
if(APPLE AND NOT CMAKE_OBJCXX_COMPILER_LOADED)
    enable_language(OBJCXX)
endif()
include(cmake/GeoPlatformMsvcDependencies.cmake)
if(NOT TARGET Foundation)
    include(cmake/GeoPlatformSDKConsumer.cmake)
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(cmake/ApplicationFoundation.cmake)

include(cmake/GeoPlatformProduct.cmake)
set(PROJECT_COMPANY "${PROJECT_APP_NAME}")
set(PROJECT_COPYRIGHT "Copyright (c) 2024 ${PROJECT_COMPANY}. All rights reserved.")
# Keep the existing install and Qt data directories independent of branding.
set(PROJECT_DATA_NAME "GeoPlatform")
set(PROJECT_DOMAIN "com.geoplatform.app")
set(PROJECT_WEBSITE "https://github.com/dezbracaty/GeoPlatform-App")
set(PROJECT_PACKAGE_NAME "geoplatform")
set(PROJECT_DESCRIPTION "A versatile platform currently focused on 3D printing management with plans for future expansion.")

if(WIN32)
    set(APPLICATION_DIR_PATH ${CMAKE_CURRENT_BINARY_DIR})
    set(APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/res/icons/favicon/favicon.ico")
elseif(APPLE)
    set(APPLICATION_DIR_PATH ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_APP_NAME}.app/Contents/MacOS)
    set(APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/res/icons/favicon/favicon.icns")
else()
    set(APPLICATION_DIR_PATH ${CMAKE_CURRENT_BINARY_DIR})
    set(APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/res/icons/favicon/favicon.png")
endif()

set(VERSION_STR "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH}")

set(GEOPLATFORM_QML_IMPORT_ROOTS "${GEOPLATFORM_UI_IMPORT_ROOT}" "${CMAKE_BINARY_DIR}/qt/qml" "${CMAKE_BINARY_DIR}")
list(REMOVE_DUPLICATES GEOPLATFORM_QML_IMPORT_ROOTS)
set(QML_IMPORT_PATH "${GEOPLATFORM_QML_IMPORT_ROOTS}" CACHE STRING "QML module import roots" FORCE)

if(CMAKE_HOST_WIN32)
    find_package(Qt6 CONFIG REQUIRED COMPONENTS Core Quick QuickControls2 Network Quick3D Concurrent Multimedia Widgets Svg
        PATHS "${Qt6_DIR}" NO_DEFAULT_PATH)
else()
    find_package(Qt6 COMPONENTS Core Quick QuickControls2 Network Quick3D Concurrent Multimedia Widgets Svg REQUIRED)
endif()

# Find spdlog package
find_package(spdlog REQUIRED)

# Add cmake module path
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ApplicationModuleComposition)
include(cmake/RendererBackendModules.cmake)
option(GEOPLATFORM_BUILD_SDK_CHECKS "Verify application extensions against the binary SDK" OFF)
if(GEOPLATFORM_BUILD_TESTS OR GEOPLATFORM_BUILD_SDK_CHECKS)
    enable_testing()
endif()

set(QT_SDK_DIR "${Qt6_DIR}/../../..")
cmake_path(SET QT_SDK_DIR NORMALIZE ${QT_SDK_DIR})

set(QML_FILES
    qml/global/App.qml
    qml/window/MainWindow.qml
    qml/window/JournalReplayControl.qml
    qml/components/JournalTutorialOverlay.qml
    qml/components/JournalTutorialCompletion.qml
    qml/dialogs/TutorialCatalog.qml
    qml/window/PageWindow.qml
    qml/window/MainScreen.qml
    qml/startup/StartupLoadingContent.qml
    qml/startup/LoadingGlyph.qml
    qml/components/LoftMotion.qml
    qml/components/TaskProgressBar.qml
    qml/pages/DashboardPage.qml
    qml/pages/ModelCenterPage.qml
    qml/pages/ModelLibraryPage.qml
    qml/pages/DownloadedModelsPage.qml
    qml/pages/MultiView3DPage.qml
    qml/pages/AboutPage.qml
    qml/pages/SettingsPage.qml
    qml/pages/TransactionDebugPage.qml
    qml/pages/3DPrintPage.qml
    qml/pages/PrintWorkspacePage.qml
    qml/pages/Prepare3DPrintPage.qml
    qml/pages/Preview3DPrintPage.qml
    qml/pages/Realistic3DPrintPage.qml
    qml/pages/Generate3DPage.qml
    qml/pages/generate3d/TopBanner.qml
    qml/pages/generate3d/LeftPart.qml
    qml/pages/generate3d/RightPart.qml
    qml/dialogs/VerificationFailureDialog.qml
    qml/dialogs/SliceConfigurationErrorDialog.qml
    qml/dialogs/ThreeMfImportDialog.qml
    qml/dialogs/ExternalDownloadDialog.qml
    qml/dialogs/PrinterSwitchDialog.qml
    qml/dialogs/ImportUnitDialog.qml
    qml/dialogs/ZoomableImageViewer.qml
    qml/dialogs/ModelDetailPopup.qml
    qml/dialogs/PrinterControlPopup.qml
    qml/dialogs/PrinterDeviceDetails.qml
    qml/dialogs/PrinterStopDialog.qml
    qml/dialogs/PrinterDeviceControls.qml
    qml/dialogs/AccountCenterPopup.qml
    qml/components/DraggablePanel.qml
    qml/components/UserGuide.qml
    qml/components/PrinterStatusBar.qml
    qml/components/MachineSelectionBar.qml
    qml/components/PreviewInspectionHint.qml
    qml/components/GlobalPrintCommandBar.qml
    qml/components/CalibrationPanel.qml
    qml/components/ControlMouseArea.qml
    qml/components/NotificationOverlay.qml
    qml/components/FPSDisplay.qml
    qml/components/DownloadedModels.qml
    qml/components/HoverExpandableButton.qml
    qml/components/LabeledSlider.qml
    qml/components/InspectorSection.qml
    qml/components/InspectorRow.qml
    qml/components/InspectorNumberField.qml
    qml/components/AxisField.qml
    qml/components/LocalProcessParameterRow.qml
    qml/components/PresetSearchComboBox.qml
    qml/components/FloatingPrintConfiguration.qml
    qml/components/SlicingSettingsContent.qml
    qml/components/SettingsDetailPopup.qml
    qml/components/ToolpathGCodePanel.qml
    qml/components/ToolpathPreviewLegendPanel.qml
    qml/components/ToolpathPreviewSummaryContent.qml
    qml/components/ToolpathPreviewFeatureTable.qml
    qml/components/ToolpathPreviewFilamentTable.qml
    qml/components/ToolpathPreviewRangeContent.qml
    qml/components/ToolpathPreviewLayerSlider.qml
    qml/components/VerticalPushRangeSlider.qml
    qml/components/AppSurface.qml
    qml/components/FiberMaskCreationGuide.qml
    qml/components/ToolbarSurface.qml
    qml/components/PrintToolbar.qml
    qml/components/PopoverSurface.qml
    qml/components/PrintPopoverHeader.qml
    qml/components/AppPopup.qml
    qml/components/PanelSurface.qml
    qml/components/FloatingSettingsPanel.qml
    qml/components/SceneSettingsPanel.qml
    qml/components/AIAssistantPanel.qml
    qml/components/AIAssistantToggleButton.qml
    qml/components/FeatureHeaderLogo.qml
    qml/workspaces/normal/components/LeftPrintToolbar.qml
    qml/workspaces/normal/components/ModelColorPaintPanel.qml
    qml/workspaces/normal/components/FiberMaskPanel.qml
    qml/workspaces/normal/components/FiberMaskListPanel.qml
    qml/workspaces/normal/components/CutToolPanel.qml
    qml/workspaces/normal/components/ModelTransformPanel.qml
    qml/workspaces/normal/centralPart.qml
    qml/workspaces/slicing/centralPart.qml
    qml/workspaces/realistic/centralPart.qml
)

set(QML_SINGLETONS
    qml/global/Global.qml
    qml/global/PrintWorkspaceStyle.qml
)

list(APPEND QML_FILES qml/dialogs/PrinterVideoPlayer.qml)

file(GLOB_RECURSE TUTORIAL_RESOURCES CONFIGURE_DEPENDS
    RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "resources/tutorials/*")

set(RESOURCES_FILES
    ${TUTORIAL_RESOURCES}
    res/images/loft-motion/Light/Launch-512.webp
    res/images/loft-motion/Light/Wait-512.webp
    res/images/loft-motion/Dark/Launch-512.webp
    res/images/loft-motion/Dark/Wait-512.webp
    res/images/logo.png
    res/images/logo@2x.png
    res/images/logo@3x.png
    res/images/logo-dark.png
    res/images/logo-dark@2x.png
    res/images/logo-dark@3x.png
    res/images/startup-logo.png
    res/images/startup-logo@2x.png
    res/images/startup-logo@3x.png
    res/images/startup-logo-dark.png
    res/images/startup-logo-dark@2x.png
    res/images/startup-logo-dark@3x.png
    res/images/print-bed-add.svg
    res/images/print-bed-delete.svg
    res/images/print-bed-orient.svg
    res/images/print-bed-lock.svg
    res/images/print-bed-locked.svg
    res/images/print-bed-edit-name.svg
    res/images/print-bed-move-front.svg
    res/icons/favicon/favicon.ico
    res/icons/favicon/favicon.png
    res/icons/favicon/LoftTemplate.png
    res/icons/favicon/LoftTemplate@2x.png
    res/icons/favicon/LoftTemplate@3x.png
    qml/js/PrinterManager.js
    config/default_shortcuts.json
    config/app_menus.json
    config/ai_provider.json
    config/ai_system_prompt.json
    config/slice_settings.schema.json
)

# 打印机模型文件 - 作为 Bundle Resources 分发
set(PRINTER_MODEL_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/models/blackbelt_platform.STL")

if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_subdirectory(src/Base/BaseUI/desktop)
endif()

# Upper-layer features, exported with the App subtree.
add_subdirectory(src/Utils)
add_subdirectory(src/Parametric)
add_subdirectory(src/AI)
add_subdirectory(src/Slicing)
add_subdirectory(src/ModelSlicing)
add_subdirectory(src/DBRelations)
add_subdirectory(src/core)
add_subdirectory(src/services)
add_subdirectory(src/Printer)
add_subdirectory(src/Bridge)
add_subdirectory(src/Interaction)
add_subdirectory(src/Rendering)
geoplatform_has_app_filament(has_app_filament)

set(GENERATED_APPLICATION_MODULE_REGISTRATION
    "${CMAKE_CURRENT_BINARY_DIR}/GeneratedApplicationModuleRegistration.cpp")
geoplatform_generate_application_module_registration(
    "${GENERATED_APPLICATION_MODULE_REGISTRATION}")

set(SOURCE_FILES
    src/Application/src/main.cpp
    src/Application/src/RenderViewBindingService.cpp
    src/Application/include/RenderViewBindingService.hpp
    src/Application/src/StartupCoordinator.cpp
    src/Application/src/ExternalOpenRequest.cpp
    src/Application/include/ExternalOpenRequest.hpp
    src/Application/src/ExternalOpenCoordinator.cpp
    src/Application/include/ExternalOpenCoordinator.hpp
    src/Application/src/LocalInstanceEndpoint.cpp
    src/Application/include/LocalInstanceEndpoint.hpp
    src/Application/include/StartupCoordinator.hpp
    src/Application/include/ApplicationModuleRegistration.hpp
    ${GENERATED_APPLICATION_MODULE_REGISTRATION}
)

# Only application startup embeds the product version. Other modules read it
# through QCoreApplication so a release bump does not invalidate their objects.
set_property(SOURCE src/Application/src/main.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS PROJECT_VERSION="${PROJECT_VERSION}" PROJECT_DATA_NAME="${PROJECT_DATA_NAME}")


set_source_files_properties(qml/startup/StartupWindow.qml PROPERTIES QT_RESOURCE_ALIAS StartupWindow.qml)

set_source_files_properties(${QML_SINGLETONS} PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

if (WIN32)
    set(_installer_stage "${CMAKE_BINARY_DIR}/installer-stage")
    set(GEOPLATFORM_PACKAGE_STAGE "${_installer_stage}/package" CACHE INTERNAL "Installer package staging")
    set(GEOPLATFORM_DIST_STAGE "${_installer_stage}/dist" CACHE INTERNAL "Installer distribution staging")
    foreach(_installer_path IN ITEMS "${_installer_stage}" "${GEOPLATFORM_PACKAGE_STAGE}" "${GEOPLATFORM_DIST_STAGE}")
        if(EXISTS "${_installer_path}" OR IS_SYMLINK "${_installer_path}")
            file(REAL_PATH "${_installer_path}" _installer_real_path)
            if(IS_SYMLINK "${_installer_path}" OR NOT _installer_real_path STREQUAL _installer_path
                OR NOT IS_DIRECTORY "${_installer_path}")
                message(FATAL_ERROR "Installer staging is redirected: ${_installer_path}")
            endif()
        endif()
    endforeach()
    configure_file(.cmake/win_app.rc.in ${CMAKE_CURRENT_BINARY_DIR}/win_app.rc)
    configure_file(.cmake/InstallerScript.iss.in "${GEOPLATFORM_PACKAGE_STAGE}/InstallerScript.iss")
    set(APP_ICON_RESOURCE_WINDOWS ${CMAKE_CURRENT_BINARY_DIR}/win_app.rc)
    set_source_files_properties("${APP_ICON_RESOURCE_WINDOWS}" PROPERTIES OBJECT_DEPENDS "${APP_ICON}")
    qt_add_executable(${PROJECT_NAME} ${SOURCE_FILES} ${APP_ICON_RESOURCE_WINDOWS})
    target_link_libraries(${PROJECT_NAME} PRIVATE dwmapi)
elseif(APPLE)
    list(APPEND SOURCE_FILES src/Application/src/MacMainWindowSwapInterval.mm
        src/Application/src/MacReplayWindowActivation.mm)
    set(MACOSX_BUNDLE_GUI_IDENTIFIER ${PROJECT_DOMAIN})
    set(MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
    set(MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})
    set(MACOSX_BUNDLE_BUNDLE_NAME ${PROJECT_APP_NAME})
    set(MACOSX_BUNDLE_COPYRIGHT ${PROJECT_COPYRIGHT})
    set(MACOSX_BUNDLE_DEVELOPMENT_REGION "Chinese")
    set(MACOSX_BUNDLE_EXECUTABLE_NAME ${PROJECT_APP_NAME})
    set(MACOSX_BUNDLE_ICON_FILE favicon)
    configure_file(.cmake/MacOSXBundleInfo.plist.in ${CMAKE_CURRENT_BINARY_DIR}/Info.plist)
    set_source_files_properties(${APP_ICON} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    # 打印机模型作为 Bundle Resource
    set_source_files_properties(${PRINTER_MODEL_FILE} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/models")
    qt_add_executable(${PROJECT_NAME} ${SOURCE_FILES} ${APP_ICON} ${PRINTER_MODEL_FILE})
    set_target_properties(${PROJECT_NAME} PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
    find_library(GEOPLATFORM_APPKIT_FRAMEWORK AppKit REQUIRED)
    target_link_libraries(${PROJECT_NAME} PRIVATE "${GEOPLATFORM_APPKIT_FRAMEWORK}")
elseif(UNIX)
    configure_file(.cmake/linux_control.in ${CMAKE_SOURCE_DIR}/package/DEBIAN/control)
    configure_file(.cmake/linux_postinst.in ${CMAKE_SOURCE_DIR}/package/DEBIAN/postinst)
    configure_file(.cmake/linux_postrm.in ${CMAKE_SOURCE_DIR}/package/DEBIAN/postrm)
    configure_file(.cmake/linux.desktop.in ${CMAKE_SOURCE_DIR}/package/opt/${PROJECT_PACKAGE_NAME}/${PROJECT_PACKAGE_NAME}.desktop)
    configure_file(.cmake/geoplatform-mime.xml.in ${CMAKE_SOURCE_DIR}/package/usr/share/mime/packages/${PROJECT_PACKAGE_NAME}.xml COPYONLY)
    qt_add_executable(${PROJECT_NAME} ${SOURCE_FILES})
else()
    qt_add_executable(${PROJECT_NAME} ${SOURCE_FILES})
endif()

if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(${PROJECT_NAME} PRIVATE BaseUIDesktop Qt6::Widgets)
    target_compile_definitions(${PROJECT_NAME} PRIVATE GEOPLATFORM_DESKTOP_USES_WIDGETS=1)
endif()

geoplatform_add_app_renderer_resources(${PROJECT_NAME})

qt_add_resources(${PROJECT_NAME} startup_resources
    PREFIX "/geoplatform/startup"
    FILES qml/startup/StartupWindow.qml)

qt_add_qml_module(${PROJECT_NAME}
    URI "GeoPlatform"
    VERSION "1.0"
    IMPORT_PATH ${GEOPLATFORM_QML_IMPORT_ROOTS}
    QML_FILES ${QML_FILES} ${QML_SINGLETONS}
    RESOURCES ${RESOURCES_FILES}
    RESOURCE_PREFIX /qt/qml
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qt/qml/GeoPlatform
)

# English is the source language and needs no catalog. Compile the two Chinese
# gettext domains and embed them under :/i18n/zh_CN/.
if(GEOPLATFORM_PYTHON)
    set(Python3_EXECUTABLE "${GEOPLATFORM_PYTHON}")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(GEOPLATFORM_PYTHON "${Python3_EXECUTABLE}")
set(GEOPLATFORM_I18N_DOMAINS geoplatform libslicer calibration)
set(GEOPLATFORM_I18N_MO_FILES)
foreach(domain IN LISTS GEOPLATFORM_I18N_DOMAINS)
    set(_po "${CMAKE_CURRENT_SOURCE_DIR}/resources/i18n/zh_CN/${domain}.po")
    if(domain STREQUAL "calibration")
        set(_po "${GEOPLATFORM_LIBSLICER_SOURCE_DIR}/resources/i18n/zh_CN/calibration.po")
    endif()
    set(_mo "${CMAKE_CURRENT_BINARY_DIR}/i18n/zh_CN/${domain}.mo")
    add_custom_command(
        OUTPUT "${_mo}"
        COMMAND ${GEOPLATFORM_PYTHON} "${TR_PO2MO_SCRIPT}" "${_po}" "${_mo}"
        DEPENDS "${_po}" "${TR_PO2MO_SCRIPT}"
        COMMENT "Compiling Chinese gettext domain ${domain}"
        VERBATIM
    )
    list(APPEND GEOPLATFORM_I18N_MO_FILES "${_mo}")
endforeach()
add_custom_target(geoplatform_i18n_mo DEPENDS ${GEOPLATFORM_I18N_MO_FILES})
qt_add_resources(${PROJECT_NAME} "geoplatform_i18n"
    PREFIX "/"
    BASE "${CMAKE_CURRENT_BINARY_DIR}"
    FILES ${GEOPLATFORM_I18N_MO_FILES}
)
add_dependencies(${PROJECT_NAME} geoplatform_i18n_mo)

set(_menu_messages "${CMAKE_CURRENT_BINARY_DIR}/menu_messages.hpp")
add_custom_target(i18n_update
    COMMAND ${GEOPLATFORM_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/tools/extract_menu_messages.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/config/app_menus.json" "${_menu_messages}"
    COMMAND ${GEOPLATFORM_PYTHON} "${TR_EXTRACT_SCRIPT}"
            --src "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                  "${CMAKE_CURRENT_SOURCE_DIR}/src"
                  "${_menu_messages}"
                  ${GEOPLATFORM_I18N_EXTRA_SOURCES}
            --source-language en
            --augment-po "${CMAKE_CURRENT_SOURCE_DIR}/resources/i18n/zh_CN/geoplatform.po"
    COMMENT "Updating the Chinese application catalog from English source strings"
    VERBATIM
    USES_TERMINAL
)

# Configure common libraries (excluding Render which needs special linking)
set(COMMON_LIBRARIES
    Qt6::Quick
    Qt6::Network
    Qt6::Concurrent
    GeoPlatform::Tr
    Utils
    miniz
    Foundation
    Renderplugin
)

list(APPEND COMMON_LIBRARIES Qt6::Multimedia)

if(GEOPLATFORM_ENABLE_LIBSLICER)
    if(NOT TARGET libslicer::libslicer)
        message(FATAL_ERROR "GEOPLATFORM_ENABLE_LIBSLICER is ON, but libslicer::libslicer is unavailable")
    endif()
    list(APPEND COMMON_LIBRARIES libslicer::libslicer)
endif()

if (SMOOTHUI_BUILD_STATIC_LIB)
    # Static build configuration
    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${COMMON_LIBRARIES}
        AppDB               # AppDB library (includes BaseDB, TransDB, and spdlog via transitive dependencies)
        Parametric          # Parametric modeling system
        Render              # Render library
        GeoPlatform::UI
        JournalSystem       # JournalSystem library
        $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:breakpad>  # Google Breakpad if enabled
    )

    target_compile_definitions(${PROJECT_NAME} PRIVATE
        SMOOTHUI_BUILD_STATIC_LIB
    )
else()
    # Shared/dynamic build configuration
    set(SHARED_LIBRARIES
        ${COMMON_LIBRARIES}
        Parametric          # Parametric modeling system
        Render              # Render library
        Qt6::Quick3D
        GeoPlatform::UI
        JournalSystem
    )

    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${SHARED_LIBRARIES}
        $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:breakpad>  # Google Breakpad if enabled
    )

endif()

geoplatform_link_registered_modules(${PROJECT_NAME})

geoplatform_assert_registered_renderer_application_boundary(${PROJECT_NAME})

target_compile_definitions(${PROJECT_NAME} PRIVATE
    QT_MESSAGELOGCONTEXT
    PROJECT_NAME="${PROJECT_NAME}"
    PROJECT_APP_NAME="${PROJECT_APP_NAME}"
    PROJECT_DOMAIN="${PROJECT_DOMAIN}"
	PROJECT_DESCRIPTION="${PROJECT_DESCRIPTION}"
    $<$<BOOL:${HOTLOAD_ENABLED}>:PROJECT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}">
    $<$<NOT:$<BOOL:${HOTLOAD_ENABLED}>>:PROJECT_SOURCE_DIR="">
    PROJECT_HOTLOAD_ENABLED="${HOTLOAD_ENABLED}"
    JOURNALSYSTEM_ENABLED
    $<$<BOOL:${VTK_FOUND}>:VTK_FOUND>
    $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:HAS_BREAKPAD>
    # Enable DEBUG level logs in Debug builds
    $<$<CONFIG:Debug>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_DEBUG>
    # Journal playback directory mode
    $<$<CONFIG:Debug>:JOURNAL_DEBUG_MODE>
    $<$<NOT:$<CONFIG:Debug>>:JOURNAL_RELEASE_MODE>
)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Application/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Printer/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Bridge/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Interaction
    $<$<AND:$<BOOL:${ENABLE_BREAKPAD}>,$<BOOL:${BREAKPAD_FOUND}>>:${BREAKPAD_INCLUDE_DIRS}>
)

# MSVC specific linker options to handle VTK inline function duplicates
if(MSVC)
    target_link_options(${PROJECT_NAME} PRIVATE
        /FORCE:MULTIPLE  # Allow multiple symbol definitions (VTK inline functions)
    )
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_BINARY_DIR}/Info.plist
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME ${PROJECT_APP_NAME}
)

if(GEOPLATFORM_ENABLE_LIBSLICER)
    if(APPLE)
        set(_geoplatform_libslicer_runtime_dir
            "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Frameworks")
        set(_geoplatform_libslicer_resource_dir
            "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/libslicer")
        set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY
            BUILD_RPATH "@executable_path/../Frameworks")
        set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY
            INSTALL_RPATH "@executable_path/../Frameworks")
    else()
        set(_geoplatform_libslicer_runtime_dir
            "$<TARGET_FILE_DIR:${PROJECT_NAME}>")
        set(_geoplatform_libslicer_resource_dir
            "$<TARGET_FILE_DIR:${PROJECT_NAME}>/resources/libslicer")
        if(UNIX)
            set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY
                BUILD_RPATH "$ORIGIN")
            set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY
                INSTALL_RPATH "$ORIGIN")
        endif()
    endif()

    # A resource-only edit also refreshes the existing runnable application.
    set(_geoplatform_libslicer_resource_stamp
        "${CMAKE_CURRENT_BINARY_DIR}/libslicer-runtime-resources.stamp")
    if(WIN32)
        set(_geoplatform_libslicer_runtime_copy
            COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${GEOPLATFORM_LIBSLICER_RUNTIME_DIR}" "${_geoplatform_libslicer_runtime_dir}")
    else()
        set(_geoplatform_libslicer_runtime_copy
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:libslicer::libslicer>"
                "${_geoplatform_libslicer_runtime_dir}/$<TARGET_FILE_NAME:libslicer::libslicer>")
    endif()
    add_custom_command(
        OUTPUT "${_geoplatform_libslicer_resource_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E remove_directory
            "${_geoplatform_libslicer_resource_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${LIBSLICER_RESOURCE_DIR}" "${_geoplatform_libslicer_resource_dir}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_geoplatform_libslicer_runtime_dir}"
        ${_geoplatform_libslicer_runtime_copy}
        COMMAND "${CMAKE_COMMAND}" -E touch "${_geoplatform_libslicer_resource_stamp}"
        DEPENDS geoplatform_libslicer_install "${GEOPLATFORM_LIBSLICER_INSTALL_STAMP}"
        COMMENT "Deploying updated libslicer runtime and preset resources"
        VERBATIM)
    add_custom_target(${PROJECT_NAME}_libslicer_resources
        DEPENDS "${_geoplatform_libslicer_resource_stamp}")
    add_dependencies(${PROJECT_NAME} ${PROJECT_NAME}_libslicer_resources)

    if(APPLE)
        install(FILES "${GEOPLATFORM_LIBSLICER_INSTALL_DIR}/${CMAKE_INSTALL_LIBDIR}/$<TARGET_FILE_NAME:libslicer::libslicer>"
            DESTINATION "${PROJECT_APP_NAME}.app/Contents/Frameworks")
        install(DIRECTORY "${LIBSLICER_RESOURCE_DIR}/"
            DESTINATION "${PROJECT_APP_NAME}.app/Contents/Resources/libslicer")
    else()
        if(WIN32)
            install(DIRECTORY "${GEOPLATFORM_LIBSLICER_RUNTIME_DIR}/"
                DESTINATION "." FILES_MATCHING PATTERN "*.dll")
        else()
            install(FILES "${GEOPLATFORM_LIBSLICER_INSTALL_DIR}/${CMAKE_INSTALL_LIBDIR}/$<TARGET_FILE_NAME:libslicer::libslicer>"
                DESTINATION ".")
        endif()
        install(DIRECTORY "${LIBSLICER_RESOURCE_DIR}/"
            DESTINATION "resources/libslicer")
    endif()
endif()

target_compile_definitions(${PROJECT_NAME} PRIVATE $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:QT_QML_DEBUG>)

# Build and dist deploy from the same selected packages, never from an old bundle.
if(WIN32)
    include(cmake/GeoPlatformQtWebP.cmake)
    geoplatform_windows_webp(${PROJECT_NAME} _geoplatform_webp_plugin _geoplatform_webp_notices)
    unset(WINDEPLOYQT_EXECUTABLE CACHE)
    unset(WINDEPLOYQT_EXECUTABLE)
    find_program(WINDEPLOYQT_EXECUTABLE NAMES windeployqt
        PATHS "${QT_SDK_DIR}/bin" NO_DEFAULT_PATH REQUIRED)
    if(TARGET rttr_core)
        get_target_property(RTTR_DLL_LOCATION rttr_core IMPORTED_LOCATION)
    endif()

    function(_geoplatform_windows_deploy_commands destination compiler_runtime output)
        set(commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_RUNTIME_DLLS:${PROJECT_NAME}>" "${destination}")
        if(RTTR_DLL_LOCATION)
            list(APPEND commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${RTTR_DLL_LOCATION}" "${destination}")
        endif()
        if(GEOPLATFORM_ENABLE_LIBSLICER)
            list(APPEND commands COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${GEOPLATFORM_LIBSLICER_RUNTIME_DIR}" "${destination}")
        endif()
        if(COMMAND geoplatform_get_sdk_runtime_files)
            geoplatform_get_sdk_runtime_files(sdk_runtime)
            foreach(library IN LISTS sdk_runtime)
                list(APPEND commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${library}" "${destination}")
            endforeach()
        endif()
        set(qt_deploy "${WINDEPLOYQT_EXECUTABLE}")
        if(compiler_runtime STREQUAL "--no-compiler-runtime"
            AND CMAKE_RC_COMPILER MATCHES "^(.+)/[Bb][Ii][Nn]/([^/]+/)?[^/]+/[Rr][Cc][.]exe$")
            set(windows_sdk_dir "${CMAKE_MATCH_1}")
            if(IS_DIRECTORY "${windows_sdk_dir}/Redist/D3D")
                # Qt uses WindowsSdkDir to find the SDK's redistributable D3D helpers.
                list(PREPEND qt_deploy "${CMAKE_COMMAND}" -E env "WindowsSdkDir=${windows_sdk_dir}/" --)
            endif()
        endif()
        # Use the same QML module roots as the build-time import scanner.
        set(qml_import_arguments)
        foreach(import_root IN LISTS GEOPLATFORM_QML_IMPORT_ROOTS)
            list(APPEND qml_import_arguments --qmlimport "${import_root}")
        endforeach()
        # Deploy the selected Qt SDK's runtime before adding the WebP plugin.
        list(APPEND commands COMMAND ${qt_deploy}
            --qmldir "${CMAKE_CURRENT_SOURCE_DIR}" --qmlimporttimeout 300000
            ${qml_import_arguments}
            --no-translations "${compiler_runtime}"
            "${destination}/$<TARGET_FILE_NAME:${PROJECT_NAME}>")
        list(APPEND commands
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${destination}/imageformats"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${_geoplatform_webp_plugin}" "${destination}/imageformats/")
        if(_geoplatform_webp_notices)
            list(APPEND commands
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${destination}/licenses/qt-webp"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    ${_geoplatform_webp_notices} "${destination}/licenses/qt-webp/")
        endif()
        set(${output} "${commands}" PARENT_SCOPE)
    endfunction()

    _geoplatform_windows_deploy_commands("$<TARGET_FILE_DIR:${PROJECT_NAME}>"
        --compiler-runtime _geoplatform_build_deploy_commands)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        ${_geoplatform_build_deploy_commands}
        COMMAND_EXPAND_LISTS VERBATIM
        COMMENT "Deploying Windows runtime dependencies")
endif()
if(WIN32)
    set(DIST_PATH "${GEOPLATFORM_DIST_STAGE}")
else()
    set(DIST_PATH ${CMAKE_SOURCE_DIR}/dist)
endif()

file(WRITE ${CMAKE_BINARY_DIR}/remove_build_files.cmake
    "file(GLOB_RECURSE REMOVE_FILES
        \"${DIST_PATH}/*.qml\"
        \"${DIST_PATH}/*.debug\"
        \"${DIST_PATH}/*opengl32sw*\"
        \"${DIST_PATH}/*dxcompiler*\"
        \"${DIST_PATH}/*d3dcompiler_47*\"
        \"${DIST_PATH}/*vc_redist*\"
        \"${DIST_PATH}/*dxil*\"
        \"${DIST_PATH}/*Qt6Pdf*\"
        \"${DIST_PATH}/*Qt6VirtualKeyboard*\"
        \"${DIST_PATH}/*Qt6QuickControls2ImagineStyleImpl*\"
        \"${DIST_PATH}/*Qt6QuickControls2Universal*\"
        \"${DIST_PATH}/*Qt6QuickControls2UniversalStyleImpl*\"
        \"${DIST_PATH}/*Qt6QuickControls2WindowsStyleImpl*\"
        \"${DIST_PATH}/*Qt6QuickControls2Fusion*\"
        \"${DIST_PATH}/*Qt6QuickControls2FusionStyleImpl*\"
        \"${DIST_PATH}/*Qt6QuickControls2Imagine*\"
        \"${DIST_PATH}/*Qt6Quick3DUtils*\"
        \"${DIST_PATH}/*Qt63DAnimation*\"
        \"${DIST_PATH}/*Qt63DCore*\"
        \"${DIST_PATH}/*Qt63DExtras*\"
        \"${DIST_PATH}/*Qt63DInput*\"
        \"${DIST_PATH}/*Qt63DLogic*\"
        \"${DIST_PATH}/*Qt63DQuickScene2D*\"
        \"${DIST_PATH}/*Qt63DRender*\"
    )
    file(REMOVE \${REMOVE_FILES})
    "
)

if (CMAKE_BUILD_TYPE MATCHES "Release")
    if(WIN32)
        file(REAL_PATH "${CMAKE_BINARY_DIR}" _dist_build_dir)
        set(_dist_real_path "${_dist_build_dir}/installer-stage/dist")
        if(EXISTS "${DIST_PATH}")
            file(REAL_PATH "${DIST_PATH}" _dist_real_path)
        endif()
        file(REAL_PATH "${CMAKE_CURRENT_BINARY_DIR}" _dist_binary_dir)
        cmake_path(IS_PREFIX _dist_real_path "${_dist_binary_dir}" NORMALIZE
            _dist_contains_app_output)
        if(IS_SYMLINK "${DIST_PATH}" OR
           NOT _dist_real_path STREQUAL "${_dist_build_dir}/installer-stage/dist" OR
           _dist_contains_app_output)
            message(FATAL_ERROR "dist must be inside the build's installer staging directory")
        endif()
        set(_geoplatform_dist_resource_commands "")
        if(GEOPLATFORM_ENABLE_LIBSLICER)
            list(APPEND _geoplatform_dist_resource_commands
                COMMAND "${CMAKE_COMMAND}" -E copy_directory
                    "${LIBSLICER_RESOURCE_DIR}" "${DIST_PATH}/resources/libslicer")
        endif()
        set(GEOPLATFORM_VC_REDIST_X64 "" CACHE FILEPATH
            "Microsoft Visual C++ v14 x64 Redistributable installer (optional override)")
        set(_installer_dist_script "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ResetInstallerDist.cmake")
        _geoplatform_windows_deploy_commands("${DIST_PATH}"
            --no-compiler-runtime _geoplatform_dist_deploy_commands)
        add_custom_target(${PROJECT_NAME}_dist
            COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIRECTORY=${CMAKE_BINARY_DIR}"
                "-DGEOPLATFORM_VC_REDIST_X64=${GEOPLATFORM_VC_REDIST_X64}"
                "-DCOMPILER=${CMAKE_CXX_COMPILER}"
                "-DCOMPILER_VERSION=${CMAKE_CXX_COMPILER_VERSION}"
                "-DCOMPILER_ARCH=${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}"
                "-DGENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE}"
                -P "${_installer_dist_script}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:${PROJECT_NAME}>" "${DIST_PATH}"
            ${_geoplatform_dist_resource_commands}
            ${_geoplatform_dist_deploy_commands}
            COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIRECTORY=${CMAKE_BINARY_DIR}"
                -DSTAGE_REDIST=ON -P "${_installer_dist_script}"
            COMMAND_EXPAND_LISTS VERBATIM
            COMMENT "Preparing complete Windows distribution"
        )
        add_dependencies(${PROJECT_NAME}_dist ${PROJECT_NAME})

        find_program(ISCC_EXECUTABLE NAMES ISCC
            HINTS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 7"
                  "$ENV{ProgramFiles}/Inno Setup 7")
        if(ISCC_EXECUTABLE AND EXISTS "${ISCC_EXECUTABLE}")
            add_custom_target(${PROJECT_NAME}_installer
                COMMAND "${CMAKE_COMMAND}" "-DISCC=${ISCC_EXECUTABLE}"
                    "-DPACKAGE_DIRECTORY=${GEOPLATFORM_PACKAGE_STAGE}"
                    "-DPACKAGE_BASENAME=${PROJECT_APP_NAME}-${PROJECT_VERSION}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallerTask.cmake"
                DEPENDS "${GEOPLATFORM_PACKAGE_STAGE}/InstallerScript.iss"
                        "${CMAKE_CURRENT_SOURCE_DIR}/config/GeoPlatform.defaults.ini"
                VERBATIM
                COMMENT "Building Windows installer with Inno Setup")
            add_dependencies(${PROJECT_NAME}_installer ${PROJECT_NAME}_dist)
            add_custom_target(${PROJECT_NAME}_installer_cleanup
                COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIRECTORY=${CMAKE_BINARY_DIR}" -DCLEANUP_ONLY=ON
                    -P "${_installer_dist_script}"
                VERBATIM
            )
        else()
            add_custom_target(${PROJECT_NAME}_installer
                COMMAND "${CMAKE_COMMAND}" -E echo
                    "Inno Setup compiler ISCC.exe was not found. Install Inno Setup 7 or set ISCC_EXECUTABLE to its full path, then configure again."
                COMMAND "${CMAKE_COMMAND}" -E false
                VERBATIM)
        endif()
endif()
if (APPLE)
    include(cmake/GeoPlatformQtWebP.cmake)
    geoplatform_macos_webp()
    # The Universal builder reads the actual target path from each thin build.
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/geoplatform-app-bundle.txt"
        CONTENT "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>\n")
    set(_geoplatform_deploy_architectures ${CMAKE_OSX_ARCHITECTURES})
    if(NOT _geoplatform_deploy_architectures)
        set(_geoplatform_deploy_architectures "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    add_custom_target(${PROJECT_NAME}_dist
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/deploy_macos.py"
            --source-bundle "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>"
            --build-dir "${CMAKE_BINARY_DIR}" --qt-dir "${Qt6_DIR}"
            --qml-dir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
            --output-dir "${DIST_PATH}" --architectures ${_geoplatform_deploy_architectures} --dmg
        DEPENDS ${PROJECT_NAME}
        COMMENT "Deploy, sign, audit and package the macOS application"
        USES_TERMINAL VERBATIM
    )
    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND CMAKE_BUILD_TYPE STREQUAL "Release")
        file(REAL_PATH "${CMAKE_BINARY_DIR}" _mac_installer_build)
        add_custom_target(GeoPlatform_installer
            COMMAND "${CMAKE_COMMAND}" -DBUILD_DIRECTORY=${_mac_installer_build}
                -DTHIN=ON -DMODE=prepare -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MacInstallerTask.cmake"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/deploy_macos.py"
                --source-bundle "$<TARGET_BUNDLE_DIR:GeoPlatform>"
                --build-dir "${CMAKE_BINARY_DIR}" --qt-dir "${Qt6_DIR}"
                --qml-dir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                --output-dir "${CMAKE_BINARY_DIR}/installer-stage"
                --architectures ${_geoplatform_deploy_architectures} --dmg
            COMMAND "${CMAKE_COMMAND}" -DBUILD_DIRECTORY=${_mac_installer_build}
                -DTHIN=ON -DMODE=record -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MacInstallerTask.cmake"
            DEPENDS GeoPlatform
            COMMENT "Package the compiled macOS Release application"
            USES_TERMINAL VERBATIM)
        add_custom_target(GeoPlatform_installer_cleanup
            COMMAND "${CMAKE_COMMAND}" -DBUILD_DIRECTORY=${_mac_installer_build}
                -DTHIN=ON -DMODE=cleanup -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MacInstallerTask.cmake"
            VERBATIM)
    endif()

endif()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(LINUXDEPLOY_URL "https://github.com/probonopd/linuxdeployqt/releases/download/continuous/linuxdeployqt-continuous-x86_64.AppImage")
    set(LINUXDEPLOY_DEST "${CMAKE_BINARY_DIR}/linuxdeploy")
    if(NOT EXISTS ${LINUXDEPLOY_DEST})
        file(DOWNLOAD ${LINUXDEPLOY_URL} ${LINUXDEPLOY_DEST} SHOW_PROGRESS)
        if(UNIX)
            execute_process(COMMAND chmod +x ${LINUXDEPLOY_DEST})
        endif()
        message(STATUS "Downloaded linuxdeploy to: ${LINUXDEPLOY_DEST}")
    else()
        message(STATUS "linuxdeploy already exists at: ${LINUXDEPLOY_DEST}")
    endif()
    find_program(QT_DEPLOY NAMES linuxdeploy PATHS ${CMAKE_BINARY_DIR})
    add_custom_target(${PROJECT_NAME}_dist
        COMMAND ${CMAKE_COMMAND} -E remove_directory ${DIST_PATH}
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_APP_NAME} ${DIST_PATH}/${PROJECT_APP_NAME}
        COMMAND ${CMAKE_COMMAND} -E copy ${APP_ICON} ${DIST_PATH}/${PROJECT_APP_NAME}.png
        COMMAND ${CMAKE_COMMAND} -E env "PATH=${QT_SDK_DIR}/bin:$ENV{PATH}" ${QT_DEPLOY}
            "${DIST_PATH}/${PROJECT_APP_NAME}" "-qmldir=${CMAKE_SOURCE_DIR}"
            -extra-plugins=imageformats/libqwebp.so -unsupported-allow-new-glibc
        COMMAND ${CMAKE_COMMAND} -P ${CMAKE_BINARY_DIR}/remove_build_files.cmake
        COMMAND test -f "${DIST_PATH}/plugins/imageformats/libqwebp.so"
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${DIST_PATH} ${CMAKE_SOURCE_DIR}/package/opt/${PROJECT_PACKAGE_NAME}
        COMMAND chmod 775 ${CMAKE_SOURCE_DIR}/package/DEBIAN/postinst
        COMMAND chmod 775 ${CMAKE_SOURCE_DIR}/package/DEBIAN/postrm
        DEPENDS ${PROJECT_NAME}
        COMMENT "LINUX Deploying Qt Dependencies After Build........."
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        VERBATIM
    )
endif()
endif()

# ============================================================================
# TBB DLL Auto-Copy for Windows
# ============================================================================
# TBB is built as a shared library on Windows, so we need to copy the DLL files
# to the output directory after build. This ensures the executable can run without
# manual DLL copying.
# ============================================================================
if(WIN32 AND TARGET TBB::tbb)
    # Find TBB DLL files in the build directory
    # TBB builds DLLs in a subdirectory like: build/msvc_19.44_cxx_64_md_debug/
    get_target_property(TBB_IMPORTED_LOCATION TBB::tbb IMPORTED_LOCATION)
    if(TBB_IMPORTED_LOCATION)
        get_filename_component(TBB_LIB_DIR ${TBB_IMPORTED_LOCATION} DIRECTORY)
        get_filename_component(TBB_BUILD_DIR ${TBB_LIB_DIR} DIRECTORY)

        # Find TBB DLL files
        file(GLOB_RECURSE TBB_DLL_FILES
            "${TBB_BUILD_DIR}/*tbb*.dll"
        )

        if(TBB_DLL_FILES)
            message(STATUS "📦 Configuring TBB DLL auto-copy:")
            foreach(TBB_DLL ${TBB_DLL_FILES})
                get_filename_component(TBB_DLL_NAME ${TBB_DLL} NAME)
                message(STATUS "  → ${TBB_DLL_NAME}")
            endforeach()

            # Add post-build command to copy TBB DLLs to output directory
            add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${TBB_DLL_FILES}
                    $<TARGET_FILE_DIR:${PROJECT_NAME}>
                COMMENT "📦 Copying TBB DLLs to output directory..."
                VERBATIM
            )
        else()
            message(WARNING "⚠️  TBB DLL files not found in ${TBB_BUILD_DIR}")
            message(WARNING "   You may need to manually copy TBB DLLs to the output directory")
        endif()
    else()
        message(WARNING "⚠️  TBB imported location not found, skipping DLL auto-copy")
    endif()
endif()

if(COMMAND geoplatform_deploy_sdk_runtime)
    geoplatform_deploy_sdk_runtime(${PROJECT_NAME})
endif()

if(GEOPLATFORM_BUILD_TESTS OR GEOPLATFORM_BUILD_SDK_CHECKS)
    add_subdirectory(tests)
endif()
if(GEOPLATFORM_BUILD_SDK_CHECKS)
    add_executable(FileImportFormatCheck tests/FileImportFormatCheck.cpp)
    target_include_directories(FileImportFormatCheck PRIVATE src/Interaction/include)
    target_link_libraries(FileImportFormatCheck PRIVATE Qt6::Core)
    add_test(NAME FileImportFormatCheck COMMAND FileImportFormatCheck)
    set_tests_properties(FileImportFormatCheck PROPERTIES TIMEOUT 30)
    add_executable(StartupAdmissionCheck tests/StartupAdmissionCheck.cpp)
    target_link_libraries(StartupAdmissionCheck PRIVATE BaseInteraction Qt6::Gui)
    add_test(NAME StartupAdmissionCheck COMMAND StartupAdmissionCheck)
    set_tests_properties(StartupAdmissionCheck PROPERTIES TIMEOUT 30)
    add_executable(SDKConsumerExtensionCheck tests/SDKConsumerExtensionCheck.cpp)
    target_link_libraries(SDKConsumerExtensionCheck PRIVATE BaseDB Document BaseGeometry BaseRender)
    add_test(NAME SDKConsumerExtensionCheck COMMAND SDKConsumerExtensionCheck)
    set_tests_properties(SDKConsumerExtensionCheck PROPERTIES TIMEOUT 180)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(RenderViewBindingCheck
        tests/RenderViewBindingCheck.cpp
        src/Application/src/RenderViewBindingService.cpp
        src/Application/include/RenderViewBindingService.hpp)
    target_include_directories(RenderViewBindingCheck PRIVATE src/Application/include)
    target_link_libraries(RenderViewBindingCheck PRIVATE
        GeoPlatform::Core Render Renderplugin AppDB Document
        InteractionPick Qt6::Quick Qt6::Test)
    geoplatform_link_self_registering_modules(RenderViewBindingCheck AppRendering DBRelations)
    if(COMMAND vtk_module_autoinit)
        vtk_module_autoinit(TARGETS RenderViewBindingCheck MODULES ${VTK_LIBRARIES})
    endif()
    add_test(NAME RenderViewBindingCheck COMMAND RenderViewBindingCheck)
    set_tests_properties(RenderViewBindingCheck PROPERTIES TIMEOUT 45)
    add_test(NAME RenderViewOnDemandCheck COMMAND RenderViewBindingCheck --on-demand)
    set_tests_properties(RenderViewOnDemandCheck PROPERTIES TIMEOUT 45)
    add_test(NAME RenderViewExplicitBackendCheck COMMAND RenderViewBindingCheck --explicit-backend)
    set_tests_properties(RenderViewExplicitBackendCheck PROPERTIES TIMEOUT 45)
    if(has_app_filament)
        add_test(NAME RenderViewBindingFilamentCheck COMMAND RenderViewBindingCheck --filament)
        set_tests_properties(RenderViewBindingFilamentCheck PROPERTIES TIMEOUT 45)
        add_test(NAME RenderViewOnDemandFilamentCheck COMMAND RenderViewBindingCheck --filament --on-demand)
        set_tests_properties(RenderViewOnDemandFilamentCheck PROPERTIES TIMEOUT 45)
    endif()
    add_executable(RendererDBSyncExtensionCheck
        tests/RendererDBSyncExtensionCheck.cpp tests/VtkPreviewScopeCheck.cpp)
    target_link_libraries(RendererDBSyncExtensionCheck PRIVATE
        RendererBackendVtkContract
        AppDB Document BaseRender Qt6::OpenGL Qt6::Test ${VTK_LIBRARIES})
    geoplatform_link_self_registering_modules(RendererDBSyncExtensionCheck AppRendering DBRelations)
    if(COMMAND vtk_module_autoinit)
        vtk_module_autoinit(TARGETS RendererDBSyncExtensionCheck MODULES ${VTK_LIBRARIES})
    endif()
    add_test(NAME RendererDBSyncExtensionCheck COMMAND RendererDBSyncExtensionCheck)
    set_tests_properties(RendererDBSyncExtensionCheck PROPERTIES TIMEOUT 25)
    add_test(NAME VtkPreviewScopeCheck COMMAND RendererDBSyncExtensionCheck --vtk-preview-scope)
    add_test(NAME VtkPreviewDefaultCheck COMMAND RendererDBSyncExtensionCheck --vtk-preview-default)
    set_tests_properties(VtkPreviewScopeCheck VtkPreviewDefaultCheck PROPERTIES TIMEOUT 60)
    foreach(dpr IN ITEMS 1 2)
        add_test(NAME RendererDBSyncWidgetDpr${dpr}ExtensionCheck
            COMMAND RendererDBSyncExtensionCheck --vtk-widget-dpr${dpr})
        set_tests_properties(RendererDBSyncWidgetDpr${dpr}ExtensionCheck PROPERTIES TIMEOUT 35)
    endforeach()
    if(has_app_filament)
        target_sources(RendererDBSyncExtensionCheck PRIVATE
            tests/FilamentDBSyncExtensionCheck.cpp)
        target_compile_definitions(RendererDBSyncExtensionCheck PRIVATE
            GEOPLATFORM_TEST_FILAMENT_EXTENSION)
        target_link_libraries(RendererDBSyncExtensionCheck PRIVATE
            Render RendererBackendFilamentContract Filament::Filament)
        add_test(NAME RendererDBSyncFilamentExtensionCheck
            COMMAND RendererDBSyncExtensionCheck --filament)
        add_test(NAME RendererDBSyncFilamentDefaultExtensionCheck
            COMMAND RendererDBSyncExtensionCheck --filament-default)
        add_test(NAME RendererDBSyncFilamentAppNonActorCheck
            COMMAND RendererDBSyncExtensionCheck --filament-app-non-actor)
        set_tests_properties(
            RendererDBSyncFilamentExtensionCheck
            RendererDBSyncFilamentDefaultExtensionCheck
            RendererDBSyncFilamentAppNonActorCheck PROPERTIES
            TIMEOUT 35 ENVIRONMENT "GEOPLATFORM_GRAPHICS_API=opengl")
    endif()

    add_executable(PrimitivePickCheck tests/PrimitivePickCheck.cpp)
    target_link_libraries(PrimitivePickCheck PRIVATE AppDB Qt6::Core)
    geoplatform_link_registered_modules(PrimitivePickCheck DBRelations)
    add_test(NAME PrimitivePickCheck COMMAND PrimitivePickCheck)
    set_tests_properties(PrimitivePickCheck PROPERTIES TIMEOUT 30)
    add_executable(ModelCreationCheck tests/ModelCreationCheck.cpp)
    target_link_libraries(ModelCreationCheck PRIVATE Interaction)
    geoplatform_link_registered_modules(ModelCreationCheck DBRelations)
    add_test(NAME ModelCreationCheck COMMAND ModelCreationCheck)
    set_tests_properties(ModelCreationCheck PROPERTIES TIMEOUT 60)

    add_executable(ModelImportCheck tests/ModelImportCheck.cpp)
    target_link_libraries(ModelImportCheck PRIVATE Interaction)
    geoplatform_link_registered_modules(ModelImportCheck DBRelations)
    add_test(NAME ModelImportCheck COMMAND ModelImportCheck)
    set_tests_properties(ModelImportCheck PROPERTIES TIMEOUT 60)
endif()
