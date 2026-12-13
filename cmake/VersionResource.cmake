# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Deep Media
#
# JUCE writes a target's Windows version resource (<target>_resources.rc) only when it is
# missing: after a version change, an existing build tree would keep the old version in
# EZM.exe's file properties. Makes the .rc depend on JUCE's Info.txt, which holds the
# version and is rewritten at every configure. Call right after juce_add_gui_app/plugin.
function(ezm_refresh_version_resource target)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
        return()
    endif()
    get_target_property(generated ${target} JUCE_GENERATED_SOURCES_DIRECTORY)
    get_target_property(info ${target} JUCE_INFO_FILE)
    add_custom_command(OUTPUT "${generated}/${target}_resources.rc" APPEND DEPENDS "${info}")
endfunction()
