add_library(PrinterCore INTERFACE)

target_compile_features(PrinterCore INTERFACE cxx_std_17)

target_include_directories(PrinterCore INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_subdirectory(Moonraker)

set(PRINTER_SOURCES
    include/Printer/PrinterDeviceModel.hpp
    include/Printer/PrinterQtFacade.hpp
    include/Printer/PrinterRegistration.hpp
    src/PrinterDeviceModel.cpp
    src/PrinterQtFacade.cpp
    src/PrinterRegistration.cpp
    src/FixturePrinterAgent.hpp
    src/FixturePrinterAgent.cpp
    src/Flashforge/FlashforgePrinterAgent.hpp
    src/Flashforge/FlashforgePrinterAgent.cpp
)

set(FLASHNETWORK_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/FlashNetwork")

add_library(Printer STATIC ${PRINTER_SOURCES})

target_include_directories(Printer PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_include_directories(Printer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Flashforge
    ${FLASHNETWORK_SDK_DIR}
)

target_link_libraries(Printer PUBLIC
    PrinterCore
    Qt6::Core
    Foundation::QmlRegistration
)
target_link_libraries(Printer PRIVATE MoonrakerPrinter miniz)

if(TARGET boost_libs AND TARGET nlohmann_json)
    target_sources(Printer PRIVATE
        src/Bambu/BBLNetworkPlugin.cpp
        src/Bambu/BBLCloudServiceAgent.cpp
        src/Bambu/WebUserLoginDialog.cpp
        src/Bambu/BambuLanSession.cpp
        src/Bambu/OrcaBambuDevice.cpp
        src/Bambu/OrcaBambuJsonDiff.cpp
        src/Bambu/BambuPrinterAgent.cpp
        src/Bambu/BambuPrinterAgent.hpp
    )
    target_include_directories(Printer SYSTEM PRIVATE "${GPLATFORM_LIBSLICER_SOURCE_DIR}/deps_src")
    target_link_libraries(Printer PRIVATE boost_libs nlohmann_json Qt6::Network Qt6::Gui ${CMAKE_DL_LIBS})
    # OrcaSlicer v2.5.3's printer tables serve both model lookup and firmware overlays.
    qt_add_resources(Printer bambu_printer_models
        PREFIX "/gplatform/bambu"
        BASE "resources/bambu"
        FILES
            resources/bambu/printers/BL-P001.json
            resources/bambu/printers/BL-P002.json
            resources/bambu/printers/C11.json
            resources/bambu/printers/C12.json
            resources/bambu/printers/C13.json
            resources/bambu/printers/N1.json
            resources/bambu/printers/N2S.json
            resources/bambu/printers/N6.json
            resources/bambu/printers/N7.json
            resources/bambu/printers/N9.json
            resources/bambu/printers/O1C.json
            resources/bambu/printers/O1C2.json
            resources/bambu/printers/O1D.json
            resources/bambu/printers/O1E.json
            resources/bambu/printers/O1S.json
            resources/bambu/printers/version.txt
    )
    if(GPLATFORM_HAS_BAMBU_WEBENGINE)
        target_compile_definitions(Printer PRIVATE GPLATFORM_HAS_BAMBU_WEBENGINE)
    endif()
endif()

gplatform_register_module(
    TARGET Printer
    HEADER Printer/PrinterRegistration.hpp
    FUNCTION GPlatform::Printer::registerModule
)

if(GPLATFORM_BUILD_TESTS)
    add_executable(PrinterQtFacadeCheck
        tests/PrinterQtFacadeCheck.cpp
    )
    target_compile_features(PrinterQtFacadeCheck PRIVATE cxx_std_17)
    target_link_libraries(PrinterQtFacadeCheck PRIVATE Printer Qt6::Core)
    gplatform_link_registered_modules(
        PrinterQtFacadeCheck Printer)
    add_test(NAME PrinterQtFacadeCheck COMMAND PrinterQtFacadeCheck)
endif()

if(GPLATFORM_BUILD_TESTS)
    set_tests_properties(PrinterQtFacadeCheck PROPERTIES TIMEOUT 15)
    if(WIN32)
        set_tests_properties(PrinterQtFacadeCheck PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>")
    endif()
endif()

if(GPLATFORM_BUILD_TESTS AND TARGET boost_libs AND TARGET nlohmann_json)
    add_executable(BambuLoginCheck tests/BambuLoginCheck.cpp)
    target_compile_features(BambuLoginCheck PRIVATE cxx_std_17)
    target_include_directories(BambuLoginCheck PRIVATE src)
    target_include_directories(BambuLoginCheck SYSTEM PRIVATE "${GPLATFORM_LIBSLICER_SOURCE_DIR}/deps_src")
    target_link_libraries(BambuLoginCheck PRIVATE Printer nlohmann_json Qt6::Core Qt6::Gui Qt6::Network)
    gplatform_link_registered_modules(BambuLoginCheck Printer)

    set(_bambu_fixture_root "${CMAKE_CURRENT_BINARY_DIR}/bambu-login-fixture")
    add_library(BambuNetworkFixture SHARED tests/BambuNetworkFixture.cpp)
    target_compile_features(BambuNetworkFixture PRIVATE cxx_std_17)
    set_target_properties(BambuNetworkFixture PROPERTIES
        OUTPUT_NAME bambu_networking_02.08.04.99
        RUNTIME_OUTPUT_DIRECTORY "${_bambu_fixture_root}/plugins"
        LIBRARY_OUTPUT_DIRECTORY "${_bambu_fixture_root}/plugins"
        WINDOWS_EXPORT_ALL_SYMBOLS ON
    )
    add_dependencies(BambuLoginCheck BambuNetworkFixture)
    add_test(NAME BambuLoginCheck COMMAND BambuLoginCheck "${_bambu_fixture_root}")
    set_tests_properties(BambuLoginCheck PROPERTIES TIMEOUT 15)
    if(GPLATFORM_HAS_BAMBU_WEBENGINE)
        add_test(NAME BambuLanCheck COMMAND BambuLoginCheck "${_bambu_fixture_root}" --lan)
        set_tests_properties(BambuLanCheck PROPERTIES TIMEOUT 15 RUN_SERIAL TRUE)
        if(WIN32)
            set_tests_properties(BambuLanCheck PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>")
        endif()
    endif()
    if(GPLATFORM_HAS_BAMBU_WEBENGINE)
        find_program(GPLATFORM_BAMBU_TEST_OPENSSL openssl)
        if(GPLATFORM_BAMBU_TEST_OPENSSL)
            find_package(Qt6 REQUIRED COMPONENTS Test)
            target_sources(BambuLoginCheck PRIVATE tests/BambuWebFixture.hpp)
            target_compile_definitions(BambuLoginCheck PRIVATE GPLATFORM_TEST_BAMBU_WEBENGINE)
            target_link_libraries(BambuLoginCheck PRIVATE Qt6::Network Qt6::Test Qt6::WebEngineQuick Qt6::WebChannelQuick)
            add_test(NAME BambuWebLoginCheck COMMAND BambuLoginCheck "${_bambu_fixture_root}"
                --web "${PROJECT_SOURCE_DIR}/qml/dialogs/BambuLoginWindow.qml" "${GPLATFORM_BAMBU_TEST_OPENSSL}")
            set_tests_properties(BambuLoginCheck BambuWebLoginCheck PROPERTIES RUN_SERIAL TRUE)
            set_tests_properties(BambuWebLoginCheck PROPERTIES TIMEOUT 45)
            if(WIN32)
                set_tests_properties(BambuWebLoginCheck PROPERTIES ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>")
            endif()
        endif()
    endif()
    if(WIN32)
        set_tests_properties(BambuLoginCheck PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GPlatform>")
    endif()
endif()
