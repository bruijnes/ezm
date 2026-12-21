# SPDX-License-Identifier: AGPL-3.0-or-later
# EZM desktop application (Windows). Requires JUCE; ASIO additionally requires the
# Steinberg ASIO SDK: pass -DEZM_ASIO_SDK_DIR=<path to asiosdk>.

include(FetchContent)
set(EZM_JUCE_DIR "" CACHE PATH "Local JUCE checkout (empty: download JUCE 8.0.9)")
if(EZM_JUCE_DIR)
    add_subdirectory(${EZM_JUCE_DIR} ${CMAKE_BINARY_DIR}/juce)
else()
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.9
        GIT_SHALLOW ON)
    FetchContent_MakeAvailable(JUCE)
endif()

set(EZM_ASIO_SDK_DIR "" CACHE PATH "Steinberg ASIO SDK directory (enables ASIO)")

juce_add_gui_app(EZM
    PRODUCT_NAME "EZM"
    COMPANY_NAME "Deep Media"
    BUNDLE_ID "nl.dpmd.ezm"
    ICON_BIG "${PROJECT_SOURCE_DIR}/assets/icon/ezm.svg")
ezm_refresh_version_resource(EZM)

target_sources(EZM PRIVATE
    src/Main.cpp
    src/AudioHost.cpp
    src/BridgeInput.cpp
    src/DebugRecorder.cpp
    src/PluginInsert.cpp
    src/FxFaders.cpp
    src/Session.cpp
    src/SurfaceLink.cpp
    src/Updater.cpp
    src/InstallInfo.cpp
    src/Legacy.cpp
    src/VirtualDevices.cpp
    src/VirtualCamera.cpp
    src/Ticker.cpp
    src/TickerSettings.cpp
    src/Away.cpp
    src/AwaySettings.cpp
    src/Overlay.cpp
    src/OverlaySettings.cpp
    src/AnimatedImage.cpp
    src/GifCompose.cpp
    src/BrowserVideo.cpp
    src/Webcam.cpp
    src/WebcamCapture.cpp
    src/RealtimeProcess.cpp
    src/Watchdog.cpp
    src/LevelMeter.cpp
    src/CameraPreview.cpp
    src/CameraSwitch.cpp
    src/CameraTransition.cpp
    src/CameraProfiles.cpp
    src/ProfileSettings.cpp
    src/MainComponent.cpp)

# EzmTheme.h: the look, shared with EZM's own plugins.
target_include_directories(EZM PRIVATE ${PROJECT_SOURCE_DIR}/plugins/common)

target_compile_definitions(EZM PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:EZM,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:EZM,JUCE_VERSION>"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_WASAPI=1
    JUCE_DIRECTSOUND=0
    JUCE_PLUGINHOST_VST3=1)

if(EZM_ASIO_SDK_DIR)
    target_compile_definitions(EZM PRIVATE JUCE_ASIO=1)
    target_include_directories(EZM PRIVATE "${EZM_ASIO_SDK_DIR}/common")
else()
    message(WARNING "EZM_ASIO_SDK_DIR not set: building without ASIO support")
endif()

target_link_libraries(EZM PRIVATE
    ezm_core
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_audio_formats
    juce::juce_audio_devices
    juce::juce_gui_basics
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

# "EZM Camera": EZMCamera.dll next to EZM.exe (the elevated installer copies it from there).
if(WIN32)
    target_link_libraries(EZM PRIVATE ezm_camera_ids)
    add_dependencies(EZM EZMCamera)
    add_custom_command(TARGET EZM POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:EZMCamera> $<TARGET_FILE_DIR:EZM>)
endif()

# EZM's browser extension for "browser video" (BrowserVideo.h): next to EZM.exe, so that
# the person can load it in Chrome or Edge from there (Load unpacked).
add_custom_command(TARGET EZM POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/browser-extension $<TARGET_FILE_DIR:EZM>/browser-extension)

# Tests for the app layer (session model), built and run where the app is built.
juce_add_console_app(ezm_app_tests PRODUCT_NAME "ezm_app_tests")
target_sources(ezm_app_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/tests/TestMain.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/ChannelActivityTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/SessionTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/UpdaterTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/LegacyTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/LevelMeterTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/AnimatedImageTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/TickerTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/AwayTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/OverlayTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/WebcamTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/CameraSwitchTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/OnAirTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/WatchdogTests.cpp
    src/Watchdog.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/CameraProfileTests.cpp
    ${PROJECT_SOURCE_DIR}/tests/app/FxFaderTests.cpp
    src/Away.cpp
    src/Overlay.cpp
    src/Webcam.cpp
    src/Ticker.cpp
    src/AnimatedImage.cpp
    src/GifCompose.cpp
    src/LevelMeter.cpp
    src/CameraPreview.cpp
    src/CameraSwitch.cpp
    src/CameraTransition.cpp
    src/CameraProfiles.cpp
    src/VirtualCamera.cpp
    src/BrowserVideo.cpp
    src/WebcamCapture.cpp
    src/Session.cpp
    src/PluginInsert.cpp
    src/FxFaders.cpp
    src/Updater.cpp
    src/InstallInfo.cpp
    src/Legacy.cpp)
target_include_directories(ezm_app_tests PRIVATE src ${PROJECT_SOURCE_DIR}/plugins/common ${PROJECT_SOURCE_DIR}/camera/include)
target_compile_definitions(ezm_app_tests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_VST3=1)
target_link_libraries(ezm_app_tests PRIVATE
    ezm_core
    juce::juce_audio_processors
    juce::juce_data_structures
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

# EZM's own effect plugins.
add_subdirectory(${PROJECT_SOURCE_DIR}/plugins/arena-voice ${CMAKE_BINARY_DIR}/plugins/arena-voice)
add_subdirectory(${PROJECT_SOURCE_DIR}/plugins/voice-strip ${CMAKE_BINARY_DIR}/plugins/voice-strip)
add_subdirectory(${PROJECT_SOURCE_DIR}/plugins/reverb ${CMAKE_BINARY_DIR}/plugins/reverb)
add_subdirectory(${PROJECT_SOURCE_DIR}/plugins/common ${CMAKE_BINARY_DIR}/plugins/common)
