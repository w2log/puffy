cmake_minimum_required(VERSION 3.24)
project(PuffyCompanion VERSION 0.4.1 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
  message(FATAL_ERROR "Puffy Companion is Windows only for now.")
endif()

# No Visual C++ runtime to install.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
add_compile_definitions(_WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)

# No Windows Runtime in here.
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
  src/device/battery_learner.cpp
  src/config/config.cpp
)
target_include_directories(puffycore PUBLIC src)
target_link_libraries(puffycore PUBLIC bcrypt)

add_library(puffyble STATIC
  src/transport/ble_link.cpp
  src/transfer/phone_link.cpp
)
target_compile_options(puffyble PRIVATE /bigobj)
target_link_libraries(puffyble PUBLIC puffycore puffytransfer windowsapp)

add_library(puffytransfer STATIC
  src/transfer/transfer.cpp
  src/transfer/saved_profiles.cpp
  src/transfer/battery_file.cpp
)
target_link_libraries(puffytransfer PUBLIC puffycore windowsapp)

add_library(puffyupdate STATIC src/update/release.cpp)
target_include_directories(puffyupdate PUBLIC src)
target_link_libraries(puffyupdate PUBLIC bcrypt windowsapp)

add_executable(puffy-probe tools/probe.cpp)
target_link_libraries(puffy-probe PRIVATE puffyble)

add_library(puffydeck STATIC src/deck/zip.cpp src/deck/layout.cpp)
target_include_directories(puffydeck PUBLIC src)

add_library(puffyipc STATIC src/ipc/pipe.cpp)
target_include_directories(puffyipc PUBLIC src)
target_compile_definitions(puffyipc PRIVATE UNICODE _UNICODE)
target_link_libraries(puffyipc PUBLIC advapi32 shell32 ole32)

# The companion offers a plugin update when the installed version differs from this one.
set(PUFFY_PLUGIN_VERSION "0.4.0.0")

configure_file(app/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h @ONLY)

add_library(puffysystem STATIC app/system.cpp)
target_include_directories(puffysystem PUBLIC app ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(puffysystem PRIVATE UNICODE _UNICODE)
target_link_libraries(puffysystem PUBLIC advapi32 shell32 ole32 uuid)

add_executable(puffy-companion WIN32 app/main.cpp app/plugin_link.cpp app/receive.cpp app/updater.cpp app/companion.rc)
target_include_directories(puffy-companion PRIVATE app ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(puffy-companion PRIVATE puffyble puffytransfer puffyipc puffydeck puffysystem puffyupdate winhttp comdlg32 comctl32 version rpcrt4 gdiplus)
target_compile_options(puffy-companion PRIVATE /bigobj)
target_compile_definitions(puffy-companion PRIVATE UNICODE _UNICODE PUFFY_PLUGIN_VERSION="${PUFFY_PLUGIN_VERSION}")

add_executable(puffy-plugin WIN32 streamdeck/plugin.cpp)
target_link_libraries(puffy-plugin PRIVATE puffyipc winhttp windowsapp)
target_compile_options(puffy-plugin PRIVATE /bigobj)
target_compile_definitions(puffy-plugin PRIVATE UNICODE _UNICODE)

# The companion opens this bundle to install the plugin, so it has to sit next to it.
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

# The installer carries the companion and the plugin as resources.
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
  tests/transfer_tests.cpp
  tests/battery_tests.cpp
  tests/config_tests.cpp
  tests/update_tests.cpp
  app/plugin_link.cpp
)
target_include_directories(puffy-tests PRIVATE app)
target_compile_options(puffy-tests PRIVATE /bigobj)
target_link_libraries(puffy-tests PRIVATE puffycore puffytransfer puffyipc puffydeck puffyupdate windowsapp)
add_test(NAME puffy-tests COMMAND puffy-tests)
