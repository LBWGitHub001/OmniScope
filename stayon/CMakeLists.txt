cmake_minimum_required(VERSION 3.16)
project(stayon VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt5 REQUIRED COMPONENTS Widgets Network)

include(GNUInstallDirs)

add_executable(stayon
    src/main.cpp
    src/app.cpp
    src/cli.cpp
    src/config.cpp
    src/control_server.cpp
    src/core.cpp
    src/presence.cpp
    src/recipes.cpp
    src/settings_window.cpp
    include/stayon/app.hpp
    include/stayon/cli.hpp
    include/stayon/config.hpp
    include/stayon/control_server.hpp
    include/stayon/core.hpp
    include/stayon/presence.hpp
    include/stayon/recipes.hpp
    include/stayon/settings_window.hpp
    assets/stayon.qrc
)

target_include_directories(stayon PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(stayon PRIVATE
    STAYON_VERSION="${PROJECT_VERSION}"
    STAYON_DATADIR="${CMAKE_INSTALL_FULL_DATADIR}/stayon"
)

target_link_libraries(stayon PRIVATE
    Qt5::Widgets
    Qt5::Network
)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/assets/stayon.desktop.in
    ${CMAKE_CURRENT_BINARY_DIR}/stayon.desktop
    @ONLY
)

install(TARGETS stayon
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(FILES
    assets/logo.png
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/256x256/apps
    RENAME stayon.png
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/stayon.desktop
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/stayon.desktop
    DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/xdg/autostart
)

install(FILES
    config/stayon.json
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/stayon
)

install(FILES
    DESIGN.md
    README.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)
