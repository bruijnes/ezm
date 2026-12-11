// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

// "EZM Camera": what EZM, EZMCamera.dll and the probe tool agree on.

// The media source's COM class: {08F3E5FA-C731-4385-8264-40E2E175AEA4}
#define EZM_CAMERA_CLSID_STRING L"{08F3E5FA-C731-4385-8264-40E2E175AEA4}"
#define EZM_CAMERA_CLSID_INIT { 0x08f3e5fa, 0xc731, 0x4385, { 0x82, 0x64, 0x40, 0xe2, 0xe1, 0x75, 0xae, 0xa4 } }

// The name apps show.
#define EZM_CAMERA_FRIENDLY_NAME L"EZM Camera"

// The DLL's file name, next to EZM.exe in a build, and where the elevated registration
// copies it: a folder only administrators can write to, because the Frame Server
// services (Local Service, Local System) load it.
// With the installer's default folder this is <install dir>\Camera.
#define EZM_CAMERA_DLL_NAME L"EZMCamera.dll"
#define EZM_CAMERA_INSTALL_SUBDIR L"Deep Media\\EZM\\Camera" // under %ProgramFiles%

// Machine-wide settings of the camera (HKLM, 64-bit view), e.g. the string value TraceFile.
#define EZM_CAMERA_REGISTRY_KEY L"SOFTWARE\\Deep Media\\EZM\\Camera"

// Where versions before the installer put the DLL and its settings; moved and removed by
// the elevated registration (VirtualCamera::removeOldInstallation).
#define EZM_CAMERA_OLD_INSTALL_SUBDIR L"EZM\\Camera" // under %ProgramFiles%
#define EZM_CAMERA_OLD_REGISTRY_KEY L"SOFTWARE\\EZM\\Camera"
#define EZM_CAMERA_OLD_REGISTRY_PARENT L"SOFTWARE\\EZM"
