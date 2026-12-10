# SPDX-License-Identifier: AGPL-3.0-or-later
# Tests for the shared plugin editor (EzmPluginUi.h). Added from app/CMakeLists.txt,
# where JUCE is available.
juce_add_console_app(ezm_plugin_ui_tests PRODUCT_NAME "ezm_plugin_ui_tests")
target_sources(ezm_plugin_ui_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/tests/TestMain.cpp
    tests/EzmPluginUiTests.cpp)
target_include_directories(ezm_plugin_ui_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(ezm_plugin_ui_tests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)
target_link_libraries(ezm_plugin_ui_tests PRIVATE
    juce::juce_audio_utils
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
