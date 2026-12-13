# SPDX-License-Identifier: AGPL-3.0-or-later
# EZM Voice Strip (VST3). Added from app/CMakeLists.txt, where JUCE is available.
juce_add_plugin(EZMVoiceStrip
    PRODUCT_NAME "EZM Voice Strip"
    COMPANY_NAME "Deep Media"
    BUNDLE_ID "nl.dpmd.ezm.voicestrip"
    PLUGIN_MANUFACTURER_CODE Dpmd
    PLUGIN_CODE Vstr
    FORMATS VST3
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    VST3_CATEGORIES Fx Restoration Dynamics EQ
    COPY_PLUGIN_AFTER_BUILD FALSE)
ezm_refresh_version_resource(EZMVoiceStrip)

target_include_directories(EZMVoiceStrip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common)
target_sources(EZMVoiceStrip PRIVATE VoiceStripPlugin.cpp)
target_compile_definitions(EZMVoiceStrip PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(EZMVoiceStrip PRIVATE
    ezm_fx
    juce::juce_audio_utils
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)
