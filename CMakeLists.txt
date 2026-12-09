cmake_minimum_required(VERSION 3.21)

project(fooyin-dvda
    VERSION 0.1.0
    DESCRIPTION "DVD-Audio input plugin for fooyin"
    LANGUAGES CXX
)

option(DVDA_BUILD_BUNDLE "Build .fyplugin bundle (overrides target INSTALL_RPATH)" OFF)
option(DVDA_BUILD_TESTS "Build unit tests" ON)

find_package(Fooyin 0.15.1 REQUIRED)
set(DVDA_PLUGIN_INSTALL_DIR "${FOOYIN_PLUGIN_INSTALL_DIR}" CACHE STRING "Plugin install dir")

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBAVCODEC REQUIRED IMPORTED_TARGET libavcodec>=60)
pkg_check_modules(LIBAVUTIL REQUIRED IMPORTED_TARGET libavutil>=58)
pkg_check_modules(LIBDVDREAD REQUIRED IMPORTED_TARGET dvdread>=6.1)
find_package(pugixml REQUIRED)

add_library(dvda_core STATIC
    src/core/dvda_types.h
    src/core/endian.h
    src/core/dvda_media.h
    src/core/dvda_media.cpp
    src/core/dvda_udf.h
    src/core/dvda_udf.cpp
    src/core/dvda_ifo.h
    src/core/dvda_ifo.cpp
    src/core/dvda_ps1.h
    src/core/dvda_ps1.cpp
    src/core/dvda_lpcm.h
    src/core/dvda_lpcm.cpp
    src/core/dvda_mlp.h
    src/core/dvda_mlp.cpp
    src/core/dvda_cpxm.h
    src/core/dvda_cpxm.cpp
    src/core/dvda_metabase.h
    src/core/dvda_metabase.cpp
    src/core/dvda_disc.h
    src/core/dvda_disc.cpp
)

target_compile_features(dvda_core PUBLIC cxx_std_23)
set_target_properties(dvda_core PROPERTIES
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(dvda_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_options(dvda_core
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)
if(LIBDVDREAD_VERSION VERSION_GREATER_EQUAL "7.0")
    target_compile_definitions(dvda_core PRIVATE DVDA_HAVE_DVDOPENSTREAMAUDIO=1)
endif()
target_link_libraries(dvda_core
    PRIVATE
        PkgConfig::LIBAVCODEC
        PkgConfig::LIBAVUTIL
        PkgConfig::LIBDVDREAD
        pugixml::pugixml
)

add_library(dvda_logic STATIC
    src/plugin/dvdasettings.h
    src/plugin/dvdasettings.cpp
    src/plugin/qiodevice_media.h
    src/plugin/qiodevice_media.cpp
    src/plugin/dvdareader.h
    src/plugin/dvdareader.cpp
    src/plugin/dvdadecoder.h
    src/plugin/dvdadecoder.cpp
)

target_compile_features(dvda_logic PUBLIC cxx_std_23)
set_target_properties(dvda_logic PROPERTIES
    AUTOMOC ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_definitions(dvda_logic
    PRIVATE
        QT_USE_QSTRINGBUILDER
)
target_compile_options(dvda_logic
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)
target_link_libraries(dvda_logic
    PUBLIC
        dvda_core
        Fooyin::Core
        Fooyin::Utils
)

set(DVDA_GUI_SOURCES
    src/gui/dvdaplugin.h
    src/gui/dvdaplugin.cpp
    src/gui/dvdasettingswidget.h
    src/gui/dvdasettingswidget.cpp
    src/gui/dvdasettingspage.h
    src/gui/dvdasettingspage.cpp
    src/gui/dvdapluginconfig.h
    src/gui/dvdapluginconfig.cpp
)

create_fooyin_plugin(
    dvda
    NO_INSTALL
    JSON_IN src/gui/dvda.json.in
    DEPENDS
        dvda_logic
        Fooyin::Core
        Fooyin::Gui
        Fooyin::Utils
    SOURCES
        ${DVDA_GUI_SOURCES}
)

target_compile_features(dvda PRIVATE cxx_std_23)
set_target_properties(dvda PROPERTIES
    CXX_EXTENSIONS OFF
)
target_compile_options(dvda
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

if(NOT CMAKE_SKIP_INSTALL_RULES)
    install(
        TARGETS dvda
        RUNTIME DESTINATION "${DVDA_PLUGIN_INSTALL_DIR}"
        LIBRARY DESTINATION "${DVDA_PLUGIN_INSTALL_DIR}"
    )
endif()

if(DVDA_BUILD_BUNDLE)
    create_fooyin_plugin_bundle(dvda NAME dvda LICENSE_FILES LICENSE)
endif()

if(DVDA_BUILD_TESTS)
    include(CTest)
    find_package(GTest REQUIRED)
    include(GoogleTest)

    add_executable(dvda_core_tests
        tests/core/test_endian_ifo.cpp
        tests/core/test_ps1_lpcm.cpp
        tests/core/test_mlp_parity.cpp
        tests/core/test_udf_media_disc.cpp
        tests/core/test_cpxm.cpp
        tests/core/test_metabase.cpp
    )
    target_compile_features(dvda_core_tests PRIVATE cxx_std_23)
    target_include_directories(dvda_core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    set_target_properties(dvda_core_tests PROPERTIES
        CXX_EXTENSIONS OFF
    )
    target_compile_options(dvda_core_tests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
    target_link_libraries(dvda_core_tests
        PRIVATE
            dvda_core
            GTest::gtest_main
    )
    gtest_discover_tests(dvda_core_tests)

    add_executable(dvda_plugin_tests
        tests/plugin/test_dvda_plugin.cpp
    )
    target_compile_features(dvda_plugin_tests PRIVATE cxx_std_23)
    target_include_directories(dvda_plugin_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    set_target_properties(dvda_plugin_tests PROPERTIES
        CXX_EXTENSIONS OFF
    )
    target_compile_definitions(dvda_plugin_tests
        PRIVATE
            QT_USE_QSTRINGBUILDER
    )
    target_compile_options(dvda_plugin_tests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
    target_link_libraries(dvda_plugin_tests
        PRIVATE
            dvda_logic
            Fooyin::Core
            Fooyin::Utils
            GTest::gtest_main
    )
    gtest_discover_tests(dvda_plugin_tests
        PROPERTIES
            ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0"
    )

    add_executable(dvda_gui_tests
        tests/gui/test_dvda_gui.cpp
        ${DVDA_GUI_SOURCES}
    )
    target_compile_features(dvda_gui_tests PRIVATE cxx_std_23)
    set_target_properties(dvda_gui_tests PROPERTIES
        AUTOMOC ON
        CXX_EXTENSIONS OFF
    )
    target_include_directories(dvda_gui_tests
        PRIVATE
            "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_compile_definitions(dvda_gui_tests
        PRIVATE
            QT_USE_QSTRINGBUILDER
    )
    target_compile_options(dvda_gui_tests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
    target_link_libraries(dvda_gui_tests
        PRIVATE
            dvda_logic
            Fooyin::Core
            Fooyin::Gui
            Fooyin::Utils
            GTest::gtest_main
    )
    gtest_discover_tests(dvda_gui_tests
        PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;ASAN_OPTIONS=detect_leaks=0"
    )
endif()
