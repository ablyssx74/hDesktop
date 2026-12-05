cmake_minimum_required(VERSION 3.16)
project(hdesktop-frames LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui)
find_package(KDecoration3 CONFIG REQUIRED)
find_package(KF6CoreAddons CONFIG REQUIRED)

# the window decoration for KWin (Plasma 6)
add_library(org.kde.hdesktop.frames MODULE FrameDecoration.cpp FrameRenderer.cpp XfwmTheme.cpp)
target_include_directories(org.kde.hdesktop.frames PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(org.kde.hdesktop.frames PRIVATE Qt6::Core Qt6::Gui KDecoration3::KDecoration KF6::CoreAddons)
set_target_properties(org.kde.hdesktop.frames PROPERTIES PREFIX "")
# the factory macro carries the plugin's metadata (framedecoration.json), which moc has to see
set_property(TARGET org.kde.hdesktop.frames APPEND PROPERTY AUTOMOC_MACRO_NAMES "K_PLUGIN_FACTORY_WITH_JSON")
# where Qt looks for plugins on this system (/usr/lib/qt6/plugins), from Qt itself: no KDE build tools needed
install(TARGETS org.kde.hdesktop.frames DESTINATION "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS}/org.kde.kdecoration3")
