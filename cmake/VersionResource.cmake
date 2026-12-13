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

# A version resource (ProductName "EZM", the project's version) for a Windows target that
# JUCE does not build, e.g. EZMCamera.dll and ezm-driver-install.exe: code signing checks
# the product name and version of every binary it signs (docs/CODE_SIGNING.md).
function(ezm_add_version_resource target description)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
        return()
    endif()
    get_target_property(type ${target} TYPE)
    set(EZM_RC_NAME ${target})
    set(EZM_RC_DESCRIPTION "${description}")
    if(type STREQUAL "SHARED_LIBRARY")
        set(EZM_RC_FILETYPE VFT_DLL)
        set(EZM_RC_FILENAME ${target}.dll)
    else()
        set(EZM_RC_FILETYPE VFT_APP)
        set(EZM_RC_FILENAME ${target}.exe)
    endif()
    configure_file("${PROJECT_SOURCE_DIR}/cmake/VersionInfo.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc" @ONLY)
    target_sources(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
endfunction()
