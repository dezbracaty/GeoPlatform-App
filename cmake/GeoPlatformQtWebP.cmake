include_guard(GLOBAL)

function(geoplatform_macos_webp)
    if(EXISTS "${QT_SDK_DIR}/plugins/imageformats/libqwebp.dylib"
            OR NOT Qt6_VERSION VERSION_EQUAL "6.9.3")
        return()
    endif()

    # Build the optional SDK component for the selected macOS architecture.
    # Installing it into the SDK remains explicit.
    include(ExternalProject)
    ExternalProject_Add(geoplatform_macos_qt_webp
        EXCLUDE_FROM_ALL TRUE
        PREFIX "${CMAKE_CURRENT_BINARY_DIR}/qt-webp"
        URL "https://download.qt.io/archive/qt/6.9/6.9.3/submodules/qtimageformats-everywhere-src-6.9.3.tar.xz"
        URL_HASH "SHA256=4fb26bdbfbd4b8e480087896514e11c33aba7b6b39246547355ea340c4572ffe"
        CMAKE_ARGS
            "-DQt6_DIR:PATH=${Qt6_DIR}"
            "-DCMAKE_BUILD_TYPE:STRING=${CMAKE_BUILD_TYPE}"
            "-DCMAKE_OSX_ARCHITECTURES:STRING=${CMAKE_OSX_ARCHITECTURES}"
            "-DCMAKE_OSX_DEPLOYMENT_TARGET:STRING=${CMAKE_OSX_DEPLOYMENT_TARGET}"
            "-DINPUT_webp:STRING=qt"
            "-DINPUT_tiff:STRING=no"
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --target QWebpPlugin
        INSTALL_COMMAND "")
endfunction()

function(geoplatform_windows_webp app output notices)
    set(plugin_name qwebp)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        string(APPEND plugin_name d)
    endif()
    set(plugin "${QT_SDK_DIR}/plugins/imageformats/${plugin_name}.dll")
    if(NOT EXISTS "${plugin}")
        # The Windows 6.11.2 SDK may ship without Qt Image Formats. Build just
        # the official plugin against the selected SDK and MSVC configuration.
        if(NOT Qt6_VERSION VERSION_EQUAL "6.11.2")
            message(FATAL_ERROR
                "Qt ${Qt6_VERSION} WebP plugin is missing. Add Qt Image Formats to the selected Qt SDK.")
        endif()
        include(ExternalProject)
        set(plugin_root "${CMAKE_CURRENT_BINARY_DIR}/qt-webp")
        set(plugin "${plugin_root}/build/plugins/imageformats/${plugin_name}.dll")
        ExternalProject_Add(geoplatform_qt_webp
            PREFIX "${plugin_root}"
            BINARY_DIR "${plugin_root}/build"
            URL "https://download.qt.io/official_releases/qt/6.11/6.11.2/submodules/qtimageformats-everywhere-src-6.11.2.tar.xz"
            URL_HASH "SHA256=cecd8900f34b6550076309bc94f62f828008b633a4239e0a08c86788f41001f8"
            CMAKE_ARGS
                "-DQt6_DIR:PATH=${Qt6_DIR}"
                "-DCMAKE_BUILD_TYPE:STRING=${CMAKE_BUILD_TYPE}"
                "-DCMAKE_C_COMPILER:FILEPATH=${CMAKE_C_COMPILER}"
                "-DCMAKE_CXX_COMPILER:FILEPATH=${CMAKE_CXX_COMPILER}"
                "-DINPUT_webp:STRING=qt"
                "-DINPUT_tiff:STRING=no"
            BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --target QWebpPlugin
            BUILD_BYPRODUCTS "${plugin}"
            INSTALL_COMMAND "")
        add_dependencies(${app} geoplatform_qt_webp)
        ExternalProject_Get_Property(geoplatform_qt_webp SOURCE_DIR)
        set(${notices}
            "${SOURCE_DIR}/LICENSES/LGPL-3.0-only.txt"
            "${SOURCE_DIR}/src/3rdparty/libwebp/COPYING"
            "${SOURCE_DIR}/src/3rdparty/libwebp/PATENTS"
            PARENT_SCOPE)
    endif()
    set_property(TARGET ${app} APPEND PROPERTY LINK_DEPENDS "${plugin}")
    set(${output} "${plugin}" PARENT_SCOPE)
endfunction()
