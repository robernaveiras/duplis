cmake_minimum_required(VERSION 3.21)
project(duplis LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Svg Test)
find_package(SQLite3 REQUIRED)

# Optional ONNX Runtime C API header: loaded dynamically at runtime via dlopen
# so the binary never requires libonnxruntime.so to launch or pass tests.
find_path(DUPLIS_ONNX_INCLUDE_DIR
  NAMES onnxruntime_c_api.h
  PATHS
    /usr/include/onnxruntime
    /usr/include/onnxruntime/core/session
    "$ENV{HOME}/.local/share/duplis/runtime/include"
)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB duplis_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM duplis_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(duplis_core STATIC ${duplis_sources})
target_include_directories(duplis_core PUBLIC src)
target_link_libraries(duplis_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Svg
  SQLite3::SQLite3 ${CMAKE_DL_LIBS})
target_compile_options(duplis_core PUBLIC -Wall -Wextra)

if(DUPLIS_ONNX_INCLUDE_DIR)
  target_include_directories(duplis_core PRIVATE ${DUPLIS_ONNX_INCLUDE_DIR})
  target_compile_definitions(duplis_core PRIVATE DUPLIS_HAS_ONNX_HEADER=1)
endif()

add_executable(duplis src/main.cpp src/resources.qrc)
target_link_libraries(duplis PRIVATE duplis_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(duplis_tests tests/duplis_tests.cpp src/resources.qrc)
target_link_libraries(duplis_tests PRIVATE duplis_core Qt6::Test)
add_test(NAME duplis_tests COMMAND duplis_tests)
set_tests_properties(duplis_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS duplis RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/duplis.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/duplis.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/duplis)
