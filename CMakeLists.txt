# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.22)
project(EZM VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(EZM_BUILD_TESTS "Build the core unit tests" ON)
option(EZM_BUILD_APP "Build the JUCE application (Windows: ASIO/WASAPI/VST3/MIDI/GUI)" OFF)

add_library(ezm_core STATIC
    core/src/RoutingGraph.cpp
    core/src/MixEngine.cpp
    core/src/FaderInterlock.cpp
    core/src/Resampling.cpp
    core/src/ClockBridge.cpp
    core/src/VirtualMicWriter.cpp
    core/src/VirtualEndpointReader.cpp
    core/src/CameraFrame.cpp
    core/src/WebSocket.cpp
    core/src/mcu/McuProtocol.cpp
    core/src/mcu/McuSurface.cpp
)
# EzmShared.h: the layout of the EZM Virtual Audio driver's shared memory (MIT).
target_include_directories(ezm_core PUBLIC core/include driver/EZMVirtualAudio/Source/Inc)

# Effect DSP for EZM's own plugins: plain C++, tested with the core.
include(cmake/RNNoise.cmake)
add_library(ezm_fx STATIC
    plugins/arena-voice/ArenaVoiceDsp.cpp
    plugins/voice-clean/VoiceCleanDsp.cpp
    plugins/voice-strip/VoiceStripDsp.cpp)
target_include_directories(ezm_fx PUBLIC plugins/arena-voice plugins/voice-clean plugins/voice-strip)
target_link_libraries(ezm_fx PUBLIC ezm_rnnoise)
if(MSVC)
    target_compile_options(ezm_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(ezm_core PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

if(EZM_BUILD_TESTS)
    enable_testing()
    add_executable(ezm_tests
        tests/TestMain.cpp
        tests/RoutingGraphTests.cpp
        tests/MixEngineTests.cpp
        tests/McuTests.cpp
        tests/FaderInterlockTests.cpp
        tests/ClockBridgeTests.cpp
        tests/VirtualEndpointReaderTests.cpp
        tests/VirtualMicWriterTests.cpp
        tests/CameraFrameTests.cpp
        tests/WebSocketTests.cpp
        tests/ArenaVoiceTests.cpp
        tests/VoiceCleanTests.cpp
        tests/VoiceStripTests.cpp
    )
    target_link_libraries(ezm_tests PRIVATE ezm_core ezm_fx)
    add_test(NAME ezm_tests COMMAND ezm_tests)
endif()

if(EZM_BUILD_APP)
    add_subdirectory(app)
endif()

# Diagnostic tool for the EZM Virtual Audio driver (Windows only).
if(WIN32)
    add_executable(ezm-virtual-probe tools/virtual-probe/VirtualProbe.cpp)
    target_link_libraries(ezm-virtual-probe PRIVATE ezm_core)
    add_executable(ezm-virtual-mic-probe tools/virtual-mic-probe/VirtualMicProbe.cpp)
    target_link_libraries(ezm-virtual-mic-probe PRIVATE ezm_core)
    # The installer's driver step (installer/ezm.nsi): creates the device, installs/removes the package.
    add_executable(ezm-driver-install tools/driver-install/DriverInstall.cpp)
    target_compile_definitions(ezm-driver-install PRIVATE UNICODE _UNICODE)
    if(MSVC)
        set_property(TARGET ezm-driver-install PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
endif()

# Windows installer (NSIS): see installer/README.md. `cmake --build . --target installer`
# runs installer/build-installer.sh where makensis and bash are available.
find_program(EZM_MAKENSIS makensis)
find_program(EZM_BASH bash)
if(EZM_BUILD_APP AND EZM_MAKENSIS AND EZM_BASH)
    add_custom_target(installer
        COMMAND ${EZM_BASH} ${PROJECT_SOURCE_DIR}/installer/build-installer.sh --build-dir ${CMAKE_BINARY_DIR}
                --config $<CONFIG> --out ${CMAKE_BINARY_DIR}/installer
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
        COMMENT "Building the EZM installer (NSIS)"
        VERBATIM)
endif()

# "EZM Camera" (Windows 11 virtual camera): the media source DLL and its probe tool.
if(WIN32)
    add_subdirectory(camera)
    add_executable(ezm-camera-probe tools/camera-probe/CameraProbe.cpp)
    target_link_libraries(ezm-camera-probe PRIVATE ezm_core ezm_camera_ids)
    target_compile_definitions(ezm-camera-probe PRIVATE UNICODE _UNICODE)
endif()
