cmake_minimum_required(VERSION 3.20)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" MINIEXPAND_RELEASE LIMIT_COUNT 1)
project(miniexpand VERSION ${MINIEXPAND_RELEASE} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CTest)

option(MINIEXPAND_BUILD_FCITX5 "Build Fcitx5 native addon" ON)
option(MINIEXPAND_BUILD_TRAY "Build Qt6 system tray and management UI" ON)
option(MINIEXPAND_GENERATE_PNG_ICONS "Generate PNG app icons from SVG using rsvg-convert" ON)

find_package(nlohmann_json 3.11 REQUIRED)
find_package(ICU 70 REQUIRED COMPONENTS uc)
find_package(Threads REQUIRED)

# Shared C++20 core (strictly NO Qt and NO Fcitx5 dependencies)
add_library(miniexpand_core STATIC
    src/core/unicode.cpp
    src/core/paths.cpp
    src/core/config.cpp
    src/core/resolve.cpp
    src/core/matcher.cpp
    src/core/state.cpp
    src/core/nix_export.cpp
    src/core/process.cpp
)
target_include_directories(miniexpand_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(miniexpand_core PUBLIC
    nlohmann_json::nlohmann_json
    ICU::uc
    Threads::Threads
)
target_compile_definitions(miniexpand_core PUBLIC
    MINIEXPAND_VERSION="${PROJECT_VERSION}"
)
target_compile_options(miniexpand_core PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)

# CLI binary (strictly NO Qt and NO Fcitx5 dependencies)
add_executable(miniexpand
    src/cli/main.cpp
)
target_link_libraries(miniexpand PRIVATE miniexpand_core)
target_compile_options(miniexpand PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
install(TARGETS miniexpand RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Fcitx5 native addon (strictly NO Qt dependencies)
if(MINIEXPAND_BUILD_FCITX5)
    find_package(Fcitx5Core 5.1.0 REQUIRED)
    find_package(Fcitx5Config 5.1.0 REQUIRED)
    find_package(Fcitx5Utils 5.1.0 REQUIRED)

    # Always install relative to CMAKE_INSTALL_PREFIX unless user explicitly overrides
    set(_fcitx_addon_dir "${CMAKE_INSTALL_FULL_LIBDIR}/fcitx5")
    set(_fcitx_pkgdata_dir "${CMAKE_INSTALL_FULL_DATADIR}/fcitx5")

    add_fcitx5_addon(miniexpand_fcitx5
        src/fcitx5/addon.cpp
        src/fcitx5/context.cpp
        src/fcitx5/candidates.cpp
    )
    set_target_properties(miniexpand_fcitx5 PROPERTIES
        OUTPUT_NAME miniexpand
        PREFIX "lib"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    target_include_directories(miniexpand_fcitx5 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(miniexpand_fcitx5 PRIVATE
        miniexpand_core
        Fcitx5::Core
        Fcitx5::Config
        Fcitx5::Utils
    )
    target_compile_options(miniexpand_fcitx5 PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
    install(TARGETS miniexpand_fcitx5 LIBRARY DESTINATION "${_fcitx_addon_dir}")

    set(FCITX5_CORE_VERSION "${Fcitx5Core_VERSION}")
    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/data/miniexpand-addon.conf.in
        ${CMAKE_CURRENT_BINARY_DIR}/miniexpand.conf
        @ONLY
    )
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/miniexpand.conf
            DESTINATION "${_fcitx_pkgdata_dir}/addon")
endif()

# Qt6 system tray & management window
if(MINIEXPAND_BUILD_TRAY)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Svg DBus)

    add_executable(miniexpand-tray
        src/tray/main.cpp
        src/tray/model.cpp
        src/tray/window.cpp
        src/tray/dbus.cpp
        src/tray/resources.qrc
    )
    set_target_properties(miniexpand-tray PROPERTIES
        AUTOMOC ON
        AUTORCC ON
    )
    target_include_directories(miniexpand-tray PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(miniexpand-tray PRIVATE
        miniexpand_core
        Qt6::Widgets
        Qt6::Svg
        Qt6::DBus
    )
    target_compile_options(miniexpand-tray PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
    install(TARGETS miniexpand-tray RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# Desktop entry
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/data/miniexpand.desktop.in
    ${CMAKE_CURRENT_BINARY_DIR}/io.github.dkchw.MiniExpand.desktop
    @ONLY
)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/io.github.dkchw.MiniExpand.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")

# Scalable SVG icons
install(FILES data/icons/hicolor/scalable/apps/miniexpand.svg
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
install(CODE "
    file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps\")
    execute_process(COMMAND \"${CMAKE_COMMAND}\" -E create_symlink
        miniexpand.svg
        \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps/io.github.dkchw.MiniExpand.svg\")
")
install(FILES
    data/icons/hicolor/scalable/status/miniexpand-symbolic.svg
    data/icons/hicolor/scalable/status/miniexpand-paused-symbolic.svg
    data/icons/hicolor/scalable/status/miniexpand-pending-symbolic.svg
    DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/status"
)

# Rasterized PNG app icons from miniexpand.svg
if(MINIEXPAND_GENERATE_PNG_ICONS)
    find_program(RSVG_CONVERT rsvg-convert)
    if(RSVG_CONVERT)
        set(_icon_png_targets)
        foreach(_sz 16 24 32 48 64 128 256 512)
            set(_out_png "${CMAKE_CURRENT_BINARY_DIR}/icons/${_sz}x${_sz}/miniexpand.png")
            add_custom_command(
                OUTPUT "${_out_png}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/icons/${_sz}x${_sz}"
                COMMAND "${RSVG_CONVERT}" -w ${_sz} -h ${_sz}
                    "${CMAKE_CURRENT_SOURCE_DIR}/data/icons/hicolor/scalable/apps/miniexpand.svg"
                    -o "${_out_png}"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/icons/hicolor/scalable/apps/miniexpand.svg"
                COMMENT "Generating ${_sz}x${_sz} PNG app icon from miniexpand.svg"
            )
            list(APPEND _icon_png_targets "${_out_png}")
            install(FILES "${_out_png}"
                    DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_sz}x${_sz}/apps")
            install(CODE "
                execute_process(COMMAND \"${CMAKE_COMMAND}\" -E create_symlink
                    miniexpand.png
                    \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_sz}x${_sz}/apps/io.github.dkchw.MiniExpand.png\")
            ")
        endforeach()
        add_custom_target(miniexpand_png_icons ALL DEPENDS ${_icon_png_targets})
    else()
        message(WARNING "rsvg-convert not found; PNG app icons will not be generated")
    endif()
endif()

# Unit and integration tests
if(BUILD_TESTING)
    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE miniexpand_core)
    add_test(NAME core_unit COMMAND test_core)

    add_executable(test_nix_export tests/test_nix_export.cpp)
    target_link_libraries(test_nix_export PRIVATE miniexpand_core)
    add_test(NAME nix_export_unit COMMAND test_nix_export)

    add_executable(test_state_concurrency tests/test_state_concurrency.cpp)
    target_link_libraries(test_state_concurrency PRIVATE miniexpand_core)
    add_test(NAME state_concurrency COMMAND test_state_concurrency)

    add_test(
        NAME cli_integration
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.sh $<TARGET_FILE:miniexpand>
    )

    # Parsing and evaluating exported literals needs no store. Avoid concurrent
    # SQLite initialization when CTest runs both suites in a fresh sandbox.
    set_tests_properties(nix_export_unit cli_integration PROPERTIES
        ENVIRONMENT "NIX_REMOTE=dummy://"
    )

    if(MINIEXPAND_BUILD_FCITX5)
        find_package(Fcitx5ModuleTestFrontend REQUIRED)
        find_package(Fcitx5ModuleTestIM REQUIRED)
        # Stage addon conf for fcitx::setupTestingEnvironmentPath
        add_custom_command(
            OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/test_fcitx5_data/addon/miniexpand.conf
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/test_fcitx5_data/addon
            COMMAND ${CMAKE_COMMAND} -E copy
                ${CMAKE_CURRENT_BINARY_DIR}/miniexpand.conf
                ${CMAKE_CURRENT_BINARY_DIR}/test_fcitx5_data/addon/miniexpand.conf
            DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/miniexpand.conf
        )
        add_custom_target(stage_test_fcitx5_addon ALL
            DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/test_fcitx5_data/addon/miniexpand.conf
        )

        add_executable(test_fcitx5_addon tests/test_fcitx5_addon.cpp)
        add_dependencies(test_fcitx5_addon miniexpand_fcitx5 stage_test_fcitx5_addon)
        target_link_libraries(test_fcitx5_addon PRIVATE
            miniexpand_core
            Fcitx5::Core
            Fcitx5::Utils
            Fcitx5::Module::TestFrontend
            Fcitx5::Module::TestIM
        )
        target_compile_definitions(test_fcitx5_addon PRIVATE
            MINIEXPAND_TEST_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
            MINIEXPAND_TEST_ADDON_DIR="$<TARGET_FILE_DIR:miniexpand_fcitx5>"
            MINIEXPAND_TEST_DATA_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_fcitx5_data"
            FCITX5_SYSTEM_ADDON_DIR="${Fcitx5Core_DIR}/../../../lib/fcitx5"
            FCITX5_SYSTEM_DATA_DIR="${Fcitx5Core_DIR}/../../../share/fcitx5"
        )
        add_test(NAME fcitx5_addon_integration COMMAND test_fcitx5_addon)
    endif()
endif()
