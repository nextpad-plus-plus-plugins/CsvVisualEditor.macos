cmake_minimum_required(VERSION 3.20)

set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Universal binary")

project(CsvVisualEditor VERSION 1.0.0 LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Host headers (read-only) — the sibling checkout of the Nextpad++ host.
set(NPP_MACOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../notepad-plus-plus-macos"
    CACHE PATH "Path to the notepad-plus-plus-macos checkout")

# ── Core (host-independent) ──────────────────────────────────────────────────
add_library(csv_core STATIC
    src/core/CsvUtf8.cpp
    src/core/CsvCore.cpp
    src/core/CsvTable.cpp
    src/core/CsvText.cpp
    src/core/CsvEdit.cpp
    src/core/CsvApply.cpp
    src/core/CsvClipboard.cpp)
target_compile_options(csv_core PRIVATE -Wall -Wextra)
target_link_libraries(csv_core PUBLIC "-framework CoreFoundation")
set_target_properties(csv_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ── Plugin ───────────────────────────────────────────────────────────────────
add_library(CsvVisualEditor MODULE
    src/plugin/CsvVisualEditorPlugin.mm
    src/plugin/CsvGridPanel.mm
    src/plugin/CsvDialogs.mm
    src/plugin/CsvL10n.mm)
set_target_properties(CsvVisualEditor PROPERTIES
    SUFFIX ".dylib"
    PREFIX "")
target_include_directories(CsvVisualEditor PRIVATE
    "${NPP_MACOS_ROOT}/src"
    "${NPP_MACOS_ROOT}/scintilla/include"
    src/core)
target_compile_options(CsvVisualEditor PRIVATE -fobjc-arc -Wall)
target_link_libraries(CsvVisualEditor PRIVATE csv_core "-framework Cocoa")
target_link_options(CsvVisualEditor PRIVATE "-Wl,-current_version,${PROJECT_VERSION}")

# Install layout: plugins/CsvVisualEditor/CsvVisualEditor.dylib (+ resources).
install(TARGETS CsvVisualEditor DESTINATION CsvVisualEditor)
install(DIRECTORY resources/l10n DESTINATION CsvVisualEditor/resources)
install(FILES LICENSE DESTINATION CsvVisualEditor/resources)

# ── Offline tests ────────────────────────────────────────────────────────────
enable_testing()
add_executable(core_tests tests/core_tests.cpp tests/core_tests2.cpp)
target_link_libraries(core_tests PRIVATE csv_core)
add_test(NAME core_tests COMMAND core_tests)
