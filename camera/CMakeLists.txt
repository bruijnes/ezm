# SPDX-License-Identifier: AGPL-3.0-or-later
# EZMCamera.dll: the media source of the "EZM Camera" virtual camera (Windows 11,
# MFCreateVirtualCamera). An in-process COM server that the Windows Camera Frame Server
# loads; it serves the frames EZM shares (core/include/ezm/CameraFrame.h).
# Needs a Windows SDK with mfvirtualcamera.h (10.0.22000 or later).

add_library(EZMCamera SHARED
    src/Dll.cpp
    src/FrameSource.cpp
    src/MediaSource.cpp
    src/MediaStream.cpp
    # Compiled in rather than linked from ezm_core: the DLL uses the static C++ runtime.
    ${PROJECT_SOURCE_DIR}/core/src/CameraFrame.cpp
    EZMCamera.def)
target_include_directories(EZMCamera PRIVATE include ${PROJECT_SOURCE_DIR}/core/include)
target_link_libraries(EZMCamera PRIVATE mfplat mfuuid mf mfsensorgroup advapi32 ole32 propsys)
target_compile_definitions(EZMCamera PRIVATE UNICODE _UNICODE)
ezm_add_version_resource(EZMCamera "EZM Camera media source")
if(MSVC)
    target_compile_options(EZMCamera PRIVATE /W4 /permissive- /EHsc)
    # Loaded into system services: no dependency on the VC++ runtime being installed.
    set_property(TARGET EZMCamera PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# EZM ships it next to EZM.exe; the elevated registration copies it from there.
add_library(ezm_camera_ids INTERFACE)
target_include_directories(ezm_camera_ids INTERFACE include)
