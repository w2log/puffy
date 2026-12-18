cmake_minimum_required(VERSION 3.24)
project(PuffyCompanion VERSION 0.3.4 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
  message(FATAL_ERROR "Puffy Companion is Windows only for now.")
endif()

# One self-contained exe: no Visual C++ runtime to install.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
add_compile_definitions(_WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)

# Protocol and request client. No Windows Runtime, so it builds and tests anywhere on Windows.
add_library(puffycore STATIC
  src/protocol/lorax.cpp
  src/protocol/cbor.cpp
  src/protocol/models.cpp
  src/protocol/fields.cpp
  src/transport/lorax_client.cpp
  src/transport/simulated_peak.cpp
  src/device/lights.cpp
  src/device/peak_pro.cpp
  src/device/cleaning.cpp
)
target_include_directories(puffycore PUBLIC src)
target_link_libraries(puffycore PUBLIC bcrypt)

# Bluetooth LE through C++/WinRT, which ships with the Windows SDK.
add_library(puffyble STATIC
  src/transport/ble_link.cpp
)
target_compile_options(puffyble PRIVATE /bigobj)
target_link_libraries(puffyble PUBLIC puffycore windowsapp)

# Command-line tool for trying the link against a real Peak Pro. Read-only.
add_executable(puffy-probe tools/probe.cpp)
target_link_libraries(puffy-probe PRIVATE puffyble)

# The layout builder: Stream Deck profiles, written as zip files.
add_library(puffydeck STATIC src/deck/zip.cpp src/deck/layout.cpp)
target_include_directories(puffydeck PUBLIC src)

# The pipe between the companion and the Stream Deck plugin.
add_library(puffyipc STATIC src/ipc/pipe.cpp)
target_include_directories(puffyipc PUBLIC src)
target_compile_definitions(puffyipc PRIVATE UNICODE _UNICODE)
target_link_libraries(puffyipc PUBLIC advapi32 shell32 ole32)

# The Stream Deck plugin's version. The companion offers an update when the installed one differs.
set(PUFFY_PLUGIN_VERSION "0.3.4.0")

# The version, for the window, the installer and Apps & features.
configure_file(app/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h @ONLY)

# Windows plumbing shared by the companion and the installer.
add_library(puffysystem STATIC app/system.cpp)
target_include_directories(puffysystem PUBLIC app ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(puffysystem PRIVATE UNICODE _UNICODE)
target_link_libraries(puffysystem PUBLIC advapi32 shell32 ole32 uuid)

# The companion window.
add_executable(puffy-companion WIN32 app/main.cpp app/plugin_link.cpp app/companion.rc)
target_include_directories(puffy-companion PRIVATE app ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(puffy-companion PRIVATE puffyble puffyipc puffydeck puffysystem comdlg32 comctl32 version rpcrt4)
target_compile_options(puffy-companion PRIVATE /bigobj)
target_compile_definitions(puffy-companion PRIVATE UNICODE _UNICODE PUFFY_PLUGIN_VERSION="${PUFFY_PLUGIN_VERSION}")

# The Stream Deck plugin: a small native exe that only talks to the companion.
add_executable(puffy-plugin WIN32 streamdeck/plugin.cpp)
target_link_libraries(puffy-plugin PRIVATE puffyipc winhttp windowsapp)
target_compile_options(puffy-plugin PRIVATE /bigobj)
target_compile_definitions(puffy-plugin PRIVATE UNICODE _UNICODE)

# dev.puffy.peak.streamDeckPlugin, next to the companion, which opens it to install.
set(PLUGIN_STAGE ${CMAKE_BINARY_DIR}/plugin)
set(PLUGIN_FOLDER ${PLUGIN_STAGE}/dev.puffy.peak.sdPlugin)
set(PLUGIN_BUNDLE ${CMAKE_BINARY_DIR}/dev.puffy.peak.streamDeckPlugin)
configure_file(streamdeck/files/manifest.json.in ${CMAKE_BINARY_DIR}/plugin-manifest.json @ONLY)
file(GLOB PLUGIN_IMAGES CONFIGURE_DEPENDS streamdeck/files/imgs/*.png)
add_custom_command(
  OUTPUT ${PLUGIN_BUNDLE}
  COMMAND ${CMAKE_COMMAND} -E rm -rf ${PLUGIN_STAGE}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${PLUGIN_FOLDER}/imgs
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:puffy-plugin> ${PLUGIN_FOLDER}/
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_BINARY_DIR}/plugin-manifest.json ${PLUGIN_FOLDER}/manifest.json
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/streamdeck/files/inspector.html ${PLUGIN_FOLDER}/
  COMMAND ${CMAKE_COMMAND} -E copy ${PLUGIN_IMAGES} ${PLUGIN_FOLDER}/imgs/
  COMMAND ${CMAKE_COMMAND} -E make_directory ${PLUGIN_FOLDER}/layouts
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/streamdeck/files/layouts/canvas.json ${PLUGIN_FOLDER}/layouts/
  COMMAND ${CMAKE_COMMAND} -E rm -f ${PLUGIN_BUNDLE}
  COMMAND ${CMAKE_COMMAND} -E chdir ${PLUGIN_STAGE} ${CMAKE_COMMAND} -E tar cf ${PLUGIN_BUNDLE} --format=zip dev.puffy.peak.sdPlugin
  DEPENDS puffy-plugin ${CMAKE_BINARY_DIR}/plugin-manifest.json streamdeck/files/inspector.html
          streamdeck/files/layouts/canvas.json ${PLUGIN_IMAGES}
  COMMENT "Packing the Stream Deck plugin"
  VERBATIM)
add_custom_target(puffy-plugin-bundle ALL DEPENDS ${PLUGIN_BUNDLE})

# PuffySetup.exe: the companion and the plugin inside one installer.
set(COMPANION_EXE ${CMAKE_BINARY_DIR}/puffy-companion.exe)
configure_file(app/setup.rc.in ${CMAKE_BINARY_DIR}/generated/setup.rc @ONLY)
set_source_files_properties(${CMAKE_BINARY_DIR}/generated/setup.rc PROPERTIES
  OBJECT_DEPENDS "${COMPANION_EXE};${PLUGIN_BUNDLE};${CMAKE_SOURCE_DIR}/app/puffy.ico")
add_executable(puffy-setup WIN32 app/setup.cpp ${CMAKE_BINARY_DIR}/generated/setup.rc)
set_target_properties(puffy-setup PROPERTIES OUTPUT_NAME PuffySetup)
target_include_directories(puffy-setup PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(puffy-setup PRIVATE UNICODE _UNICODE)
target_link_libraries(puffy-setup PRIVATE puffysystem comctl32)
add_dependencies(puffy-setup puffy-companion puffy-plugin-bundle)

enable_testing()
add_executable(puffy-tests
  tests/main.cpp
  tests/protocol_tests.cpp
  tests/cbor_tests.cpp
  tests/client_tests.cpp
  tests/peak_pro_tests.cpp
  tests/light_tests.cpp
  tests/plugin_tests.cpp
  tests/deck_tests.cpp
  tests/cleaning_tests.cpp
  app/plugin_link.cpp
)
target_include_directories(puffy-tests PRIVATE app)
target_compile_options(puffy-tests PRIVATE /bigobj)
target_link_libraries(puffy-tests PRIVATE puffycore puffyipc puffydeck windowsapp)
add_test(NAME puffy-tests COMMAND puffy-tests)
