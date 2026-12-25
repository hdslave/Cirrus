# SPDX-License-Identifier: MIT
#
# hdslave Cirrus, a granular texture effect for sp16plugins (SPEC 0.2).
#
#   Desktop:  cmake -S . -B build && cmake --build build && ctest --test-dir build
#   The unit: cmake -S . -B build-unit -DCMAKE_TOOLCHAIN_FILE=cmake/sp16plugins-unit.cmake && cmake --build build-unit
#   Its ZIP:  cmake --build build-unit --target sp16-zip
cmake_minimum_required(VERSION 3.16)
project(Cirrus VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(cmake/sp16plugins.cmake)

set(CIRRUS_DSP
  src/dsp/delay.cpp
  src/dsp/engine.cpp
  src/dsp/fx.cpp
  src/dsp/grains.cpp
  src/dsp/players.cpp
  src/dsp/source.cpp
  src/dsp/spectral.cpp
  src/dsp/tape.cpp
  src/dsp/triggers.cpp
  src/dsp/waves.cpp
  src/dsp/waves_data.cpp)
# No fused multiply-adds: they would move the last bit between builds and tools.
set_source_files_properties(${CIRRUS_DSP} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

# The file name is part of what a project may store (SPEC 1.5): keep it in every release.
sp16plugins_add_plugin(Cirrus
  ${CIRRUS_DSP}
  src/canvas.cpp
  src/entry.cpp
  src/cirrus.cpp
  src/packing.cpp
  src/params.cpp
  src/plugin_base.cpp
  src/presets.cpp
  src/screen.cpp
  src/weather.cpp)
target_compile_definitions(Cirrus PRIVATE CIRRUS_VERSION="${PROJECT_VERSION}")
target_compile_options(Cirrus PRIVATE -Wall -Wextra -Wno-unused-parameter)

if(SP16PLUGINS_UNIT)
  # Leave the full symbol table out of the release: clap_entry is in the dynamic one.
  target_link_options(Cirrus PRIVATE "LINKER:--strip-all")
  add_custom_target(sp16-zip
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/package.sh" "$<TARGET_FILE:Cirrus>" "${CMAKE_CURRENT_SOURCE_DIR}/release-docs"
            "${CMAKE_CURRENT_BINARY_DIR}/Cirrus-${PROJECT_VERSION}-SP-16.zip"
    VERBATIM)
  add_dependencies(sp16-zip Cirrus)
endif()

enable_testing()

add_executable(cirrus-dsp-test tests/dsp_test.cpp src/packing.cpp src/canvas.cpp src/weather.cpp ${CIRRUS_DSP})
target_include_directories(cirrus-dsp-test PRIVATE src)
# With the checks inside the engine.
target_compile_options(cirrus-dsp-test PRIVATE -Wall -Wextra -UNDEBUG)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # Variables nobody set hold NaN instead of whatever was there, so using one shows.
  target_compile_options(cirrus-dsp-test PRIVATE -ftrivial-auto-var-init=pattern)
endif()
add_test(NAME dsp COMMAND cirrus-dsp-test)

# Measures the sound: distortion, noise, images, levels and clicks. Prints tables, and fails where one got worse.
add_executable(cirrus-quality tests/quality.cpp ${CIRRUS_DSP})
target_include_directories(cirrus-quality PRIVATE src)
target_compile_options(cirrus-quality PRIVATE -Wall -Wextra)
add_test(NAME quality COMMAND cirrus-quality)

add_executable(cirrus-plugin-test tests/plugin_test.cpp)
target_include_directories(cirrus-plugin-test SYSTEM PRIVATE "${CLAP_INCLUDE_DIR}")
target_include_directories(cirrus-plugin-test PRIVATE "${SP16PLUGINS_INCLUDE_DIR}")
find_package(Threads REQUIRED)
target_link_libraries(cirrus-plugin-test PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
target_compile_options(cirrus-plugin-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(cirrus-plugin-test PRIVATE CIRRUS_VERSION="${PROJECT_VERSION}")
add_dependencies(cirrus-plugin-test Cirrus)
add_test(NAME plugin COMMAND cirrus-plugin-test $<TARGET_FILE:Cirrus>)

# ctest can also run the conformance kit's checker on the plug-in when you tell CMake where it is:
#   cmake -S . -B build -DSP16PLUGINS_CHECK=/path/to/sp16plugins-check
set(SP16PLUGINS_CHECK "" CACHE FILEPATH "The conformance kit's sp16plugins-check, to run it with ctest")
if(SP16PLUGINS_CHECK)
  if(APPLE)
    set(_clap "$<TARGET_BUNDLE_DIR:Cirrus>")
  else()
    set(_clap "$<TARGET_FILE:Cirrus>")
  endif()
  add_test(NAME sp16plugins-check COMMAND ${SP16PLUGINS_CHECK} -j 3 ${_clap})
endif()
