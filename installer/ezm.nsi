; SPDX-License-Identifier: AGPL-3.0-or-later
; Copyright (C) 2026 Deep Media
;
; EZM installer (NSIS 3, Modern UI 2, x64). Built by installer/build-installer.sh, which
; collects the Release artefacts into a staging tree and passes:
;   VERSION     "0.2.23" (EZM.exe's version: 0.2.<number of commits>)
;   BUILD       "2026-12-11 10:00 abc1234" (commit date and hash), may be empty
;   STAGE       the staging tree: app\ (EZM.exe, EZMCamera.dll, browser-extension\,
;               ezm-driver-install.exe), vst3\ (the bundles), docs\, ezm.ico, *.bmp,
;               optionally driver\ (EZMVirtualAudio.inf/.sys/.cat, package.cer)
;   OUTFILE     the installer to write
;   HAVE_DRIVER defined when STAGE\driver holds the driver package
;
; Installs per machine:
;   %ProgramFiles%\Deep Media\EZM          EZM.exe, EZMCamera.dll, browser-extension\, docs
;                                          (Camera\ is created by the camera registration)
;   %CommonProgramFiles%\VST3              EZM Voice Strip.vst3, EZM Arena Voice.vst3, EZM Reverb.vst3
;   HKLM\SOFTWARE\Deep Media\EZM           InstallDir, Version, Build, VST3Dir, InstalledComponents
;   ...\Uninstall\EZM                      Apps & Features entry
; Command line (silent installs): /S, /CAMERA=0|1, /DRIVER=0|1, /DESKTOP=0|1, /LEGACY=0|1.
; Uninstaller: /S, /REMOVESETTINGS=1 (also remove the settings of the user running it).

Unicode true
Target amd64-unicode
ManifestDPIAware true
RequestExecutionLevel admin
SetCompressor /SOLID lzma

!include MUI2.nsh
!include LogicLib.nsh
!include FileFunc.nsh
!include Sections.nsh
!include nsDialogs.nsh
!include WinVer.nsh

!ifndef VERSION
  !error "VERSION not defined (use installer/build-installer.sh)"
!endif
!ifndef STAGE
  !error "STAGE not defined (use installer/build-installer.sh)"
!endif
!ifndef BUILD
  !define BUILD ""
!endif
!ifndef OUTFILE
  !define OUTFILE "EZM-Setup-${VERSION}.exe"
!endif

!define PRODUCT "EZM"
!define PUBLISHER "Deep Media"
!define URL "https://github.com/bruijnes/ezm"
!define REGKEY "SOFTWARE\Deep Media\EZM"
!define UNINSTKEY "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\EZM"
!define CAMERA_CLSID "SOFTWARE\Classes\CLSID\{08F3E5FA-C731-4385-8264-40E2E175AEA4}"
!define UNINSTALLER "Uninstall EZM.exe"
!define BUNDLE1 "EZM Voice Strip.vst3"
!define BUNDLE2 "EZM Arena Voice.vst3"
!define BUNDLE3 "EZM Reverb.vst3"

Name "${PRODUCT}"
Caption "$(^Name) ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\Deep Media\EZM"
BrandingText "${PUBLISHER}"
ShowInstDetails show
ShowUninstDetails show

VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=0 "ProductName" "${PRODUCT}"
VIAddVersionKey /LANG=0 "CompanyName" "${PUBLISHER}"
VIAddVersionKey /LANG=0 "FileDescription" "EZM Setup"
VIAddVersionKey /LANG=0 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "ProductVersion" "${VERSION} ${BUILD}"
VIAddVersionKey /LANG=0 "LegalCopyright" "Copyright (C) 2026 Deep Media. AGPL-3.0-or-later."

Var VST3Dir
Var Components     ; "camera;driver;desktop" as installed
Var TestSigning    ; 1 when Windows runs in test mode
Var RemoveSettings ; uninstaller: 1 to remove the user's settings
Var DriverRemoved  ; uninstaller: 1 when the driver was removed

;--------------------------------------------------------------------------------------------
; Interface

!define MUI_ICON "${STAGE}\ezm.ico"
!define MUI_UNICON "${STAGE}\ezm.ico"
!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_SMALLDESC
!if /FileExists "${STAGE}\wizard.bmp"
  !define MUI_WELCOMEFINISHPAGE_BITMAP "${STAGE}\wizard.bmp"
  !define MUI_UNWELCOMEFINISHPAGE_BITMAP "${STAGE}\wizard.bmp"
!endif
!if /FileExists "${STAGE}\header.bmp"
  !define MUI_HEADERIMAGE
  !define MUI_HEADERIMAGE_RIGHT
  !define MUI_HEADERIMAGE_BITMAP "${STAGE}\header.bmp"
  !define MUI_HEADERIMAGE_UNBITMAP "${STAGE}\header.bmp"
!endif

!define MUI_WELCOMEPAGE_TEXT "$(WelcomeText)"
!insertmacro MUI_PAGE_WELCOME
!define MUI_LICENSEPAGE_TEXT_TOP "$(LicenseTop)"
!define MUI_LICENSEPAGE_TEXT_BOTTOM "$(LicenseBottom)"
!define MUI_LICENSEPAGE_BUTTON "$(^NextBtn)"
!insertmacro MUI_PAGE_LICENSE "${STAGE}\docs\LICENSE"
!insertmacro MUI_PAGE_COMPONENTS
!ifdef HAVE_DRIVER
Page custom DriverPageShow
!endif
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "$(RunEzm)"
!define MUI_FINISHPAGE_RUN_FUNCTION RunEzmAsUser
!define MUI_FINISHPAGE_TEXT "$(FinishText)"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_COMPONENTS
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Dutch"

!include "strings.nsh" ; makensis works in the script's folder

;--------------------------------------------------------------------------------------------
; Shared helpers

; Is any EZM.exe running? Sets $R0 to 1 or 0. tasklist prints a CSV line starting with a
; quote for a match, a (localised) message otherwise.
!macro IsEzmRunning un
Function ${un}IsEzmRunning
  nsExec::ExecToStack '"$SYSDIR\tasklist.exe" /FI "IMAGENAME eq EZM.exe" /FO CSV /NH'
  Pop $R1
  Pop $R2
  StrCpy $R2 $R2 1
  ${If} $R2 == '"'
    StrCpy $R0 1
  ${Else}
    StrCpy $R0 0
  ${EndIf}
FunctionEnd
!macroend
!insertmacro IsEzmRunning ""
!insertmacro IsEzmRunning "un."

; Closes EZM (every copy, also an old portable one) after asking: first the way the window's
; close button does (EZM saves its session), after 30 s by force (asked again).
!macro CloseEzm un
Function ${un}CloseEzm
  Call ${un}IsEzmRunning
  ${If} $R0 == 0
    Return
  ${EndIf}
  MessageBox MB_OKCANCEL|MB_ICONINFORMATION "$(CloseEzmAsk)" /SD IDOK IDOK +2
    Abort "$(CloseEzmCancelled)"
  DetailPrint "$(CloseEzmDetail)"
  nsExec::Exec '"$SYSDIR\taskkill.exe" /IM EZM.exe'
  Pop $R1
  StrCpy $R3 0
  ${Do}
    Sleep 1000
    IntOp $R3 $R3 + 1
    Call ${un}IsEzmRunning
    ${IfThen} $R0 == 0 ${|} ${Break} ${|}
  ${LoopUntil} $R3 >= 30
  ${If} $R0 == 1
    MessageBox MB_YESNO|MB_ICONEXCLAMATION "$(CloseEzmForce)" /SD IDYES IDYES +2
      Abort "$(CloseEzmCancelled)"
    nsExec::Exec '"$SYSDIR\taskkill.exe" /F /IM EZM.exe'
    Pop $R1
    Sleep 1500
  ${EndIf}
  ; Reload helpers (copies of EZM in %TEMP%) that may still wait for it.
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /FI "IMAGENAME eq ezm-reload-*"'
  Pop $R1
FunctionEnd
!macroend
!insertmacro CloseEzm ""
!insertmacro CloseEzm "un."

; Deletes a file; when it is in use (e.g. EZMCamera.dll loaded by the camera service), it is
; renamed out of the way and deleted at the next restart.
!macro RemoveOrPark path
  Delete "${path}"
  ${If} ${FileExists} "${path}"
    System::Call "kernel32::GetTickCount()i.r9"
    Rename "${path}" "${path}.$9.old"
    Delete /REBOOTOK "${path}.$9.old"
  ${EndIf}
!macroend

; The same for a VST3 bundle (folder `dir`\`name`): its DLL, which a plugin host may still
; have loaded, is parked first (a loaded DLL can be renamed, its folder cannot).
!macro RemoveBundleOrPark dir name
  !insertmacro RemoveOrPark "${dir}\${name}\Contents\x86_64-win\${name}"
  RMDir /r "${dir}\${name}"
  ${If} ${FileExists} "${dir}\${name}\*.*"
    System::Call "kernel32::GetTickCount()i.r9"
    Rename "${dir}\${name}" "${dir}\${name}.$9.old"
    RMDir /r /REBOOTOK "${dir}\${name}.$9.old"
  ${EndIf}
!macroend

; Test mode (bcdedit /set testsigning on): needed for the test-signed driver.
Function DetectTestSigning
  StrCpy $TestSigning 0
  ReadRegStr $R0 HKLM "SYSTEM\CurrentControlSet\Control" "SystemStartOptions"
  StrLen $R1 $R0
  StrCpy $R2 0
  ${While} $R2 < $R1
    StrCpy $R3 $R0 11 $R2
    ${If} $R3 == "TESTSIGNING" ; StrCmp is case-insensitive
      StrCpy $TestSigning 1
      ${Break}
    ${EndIf}
    IntOp $R2 $R2 + 1
  ${EndWhile}
FunctionEnd

; Starts EZM as the signed-in user, not elevated like this installer.
Function RunEzmAsUser
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\EZM.exe"'
FunctionEnd

;--------------------------------------------------------------------------------------------
; Sections

Section "EZM" SecApp
  SectionIn RO
  Call CloseEzm
  SetRegView 64
  SetShellVarContext all

  ; Program files (an upgrade replaces them; settings in %APPDATA% are not touched).
  SetOutPath "$INSTDIR"
  !insertmacro RemoveOrPark "$INSTDIR\EZM.exe"
  !insertmacro RemoveOrPark "$INSTDIR\EZMCamera.dll"
  Delete "$INSTDIR\EZM.previous.exe"
  Delete "$INSTDIR\EZM.failed.exe"
  File "${STAGE}\app\EZM.exe"
  File "${STAGE}\app\EZMCamera.dll"
  RMDir /r "$INSTDIR\browser-extension"
  File /r "${STAGE}\app\browser-extension"
  File "${STAGE}\docs\LICENSE"
  File "${STAGE}\docs\README.md"
  File "${STAGE}\docs\NOTICE.md"

  ; Plugins in the standard VST3 folder.
  StrCpy $VST3Dir "$COMMONFILES64\VST3"
  CreateDirectory "$VST3Dir"
  !insertmacro RemoveBundleOrPark "$VST3Dir" "${BUNDLE1}"
  !insertmacro RemoveBundleOrPark "$VST3Dir" "${BUNDLE2}"
  !insertmacro RemoveBundleOrPark "$VST3Dir" "${BUNDLE3}"
  SetOutPath "$VST3Dir"
  File /r "${STAGE}\vst3\${BUNDLE1}"
  File /r "${STAGE}\vst3\${BUNDLE2}"
  File /r "${STAGE}\vst3\${BUNDLE3}"
  SetOutPath "$INSTDIR"

  ; Where EZM finds its installation (InstallInfo.h).
  WriteRegStr HKLM "${REGKEY}" "InstallDir" "$INSTDIR"
  WriteRegStr HKLM "${REGKEY}" "Version" "${VERSION}"
  WriteRegStr HKLM "${REGKEY}" "Build" "${BUILD}"
  WriteRegStr HKLM "${REGKEY}" "VST3Dir" "$VST3Dir"

  CreateShortCut "$SMPROGRAMS\EZM.lnk" "$INSTDIR\EZM.exe" "" "$INSTDIR\EZM.exe" 0 "" "" "EZM - Easy Mixer"
  WriteUninstaller "$INSTDIR\${UNINSTALLER}"

SectionEnd

Section "$(SecLegacyName)" SecLegacy
  ; Leftovers of versions before this installer (app/src/Legacy.h): old portable copies
  ; (only EZM's own files), C:\EZM-driver (only the old driver package), the old camera
  ; folder %ProgramFiles%\EZM and HKLM\SOFTWARE\EZM. Settings and sessions stay.
  DetailPrint "$(LegacyDetail)"
  nsExec::ExecToLog '"$INSTDIR\EZM.exe" --ezm-remove-legacy'
  Pop $R0
SectionEnd

Section /o "$(SecDesktopName)" SecDesktop
  SetShellVarContext all
  CreateShortCut "$DESKTOP\EZM.lnk" "$INSTDIR\EZM.exe" "" "$INSTDIR\EZM.exe" 0 "" "" "EZM - Easy Mixer"
SectionEnd

Section "$(SecCameraName)" SecCamera
  ; Machine-wide registration of the camera's media source (copies EZMCamera.dll to
  ; %ProgramFiles%\Deep Media\EZM\Camera). The camera itself is created per user by EZM.
  DetailPrint "$(CameraDetail)"
  ExecWait '"$INSTDIR\EZM.exe" --ezm-register-camera' $R0
  ${If} $R0 != 0
    DetailPrint "$(CameraFailed) ($R0)"
  ${EndIf}
SectionEnd

!ifdef HAVE_DRIVER
Section /o "$(SecDriverName)" SecDriver
  Call DetectTestSigning
  ${If} $TestSigning != 1
    DetailPrint "$(DriverSkipped)"
    MessageBox MB_OK|MB_ICONINFORMATION "$(DriverSkippedBox)" /SD IDOK
    Return
  ${EndIf}
  SetOutPath "$INSTDIR\driver"
  File "${STAGE}\driver\EZMVirtualAudio.inf"
  File "${STAGE}\driver\EZMVirtualAudio.sys"
  File "${STAGE}\driver\EZMVirtualAudio.cat"
  File "${STAGE}\driver\package.cer"
  File "${STAGE}\driver\LICENSE"
  File "${STAGE}\app\ezm-driver-install.exe"
  SetOutPath "$INSTDIR"
  DetailPrint "$(DriverDetail)"
  nsExec::ExecToLog '"$SYSDIR\certutil.exe" -f -addstore Root "$INSTDIR\driver\package.cer"'
  Pop $R0
  nsExec::ExecToLog '"$SYSDIR\certutil.exe" -f -addstore TrustedPublisher "$INSTDIR\driver\package.cer"'
  Pop $R0
  nsExec::ExecToLog '"$INSTDIR\driver\ezm-driver-install.exe" install "$INSTDIR\driver\EZMVirtualAudio.inf"'
  Pop $R0
  ${If} $R0 == 3010
    SetRebootFlag true
  ${ElseIf} $R0 != 0
    DetailPrint "$(DriverFailed) ($R0)"
    MessageBox MB_OK|MB_ICONEXCLAMATION "$(DriverFailed) ($R0)" /SD IDOK
  ${EndIf}
SectionEnd
!endif

; Bookkeeping after the components: what is installed, the camera without its component,
; the Apps & Features entry.
Section "-Finish"
  SetRegView 64
  StrCpy $Components ""
  ${If} ${SectionIsSelected} ${SecCamera}
    StrCpy $Components "camera"
  ${Else}
    ; Not wanted (any more): remove a registration from earlier.
    ReadRegStr $R0 HKLM "${CAMERA_CLSID}\InprocServer32" ""
    ${If} $R0 != ""
      DetailPrint "$(CameraRemoveDetail)"
      ExecWait '"$INSTDIR\EZM.exe" --ezm-unregister-camera' $R1
    ${EndIf}
  ${EndIf}
!ifdef HAVE_DRIVER
  ${If} ${SectionIsSelected} ${SecDriver}
  ${AndIf} $TestSigning == 1
    StrCpy $Components "$Components;driver"
  ${Else}
    ; Installed earlier and still there: keep it listed (and removable by the uninstaller).
    ${If} ${FileExists} "$INSTDIR\driver\ezm-driver-install.exe"
      StrCpy $Components "$Components;driver"
    ${EndIf}
  ${EndIf}
!endif
  ${If} ${SectionIsSelected} ${SecDesktop}
    StrCpy $Components "$Components;desktop"
  ${Else}
    SetShellVarContext all
    Delete "$DESKTOP\EZM.lnk"
  ${EndIf}
  StrCpy $R0 $Components 1
  ${If} $R0 == ";"
    StrCpy $Components $Components "" 1
  ${EndIf}
  WriteRegStr HKLM "${REGKEY}" "InstalledComponents" "$Components"

  ${GetSize} "$INSTDIR" "/S=0K" $R0 $R1 $R2
  ${GetSize} "$VST3Dir\${BUNDLE1}" "/S=0K" $R3 $R1 $R2
  IntOp $R0 $R0 + $R3
  ${GetSize} "$VST3Dir\${BUNDLE2}" "/S=0K" $R3 $R1 $R2
  IntOp $R0 $R0 + $R3
  ${GetSize} "$VST3Dir\${BUNDLE3}" "/S=0K" $R3 $R1 $R2
  IntOp $R0 $R0 + $R3
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayName" "EZM - Easy Mixer"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINSTKEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayIcon" "$INSTDIR\EZM.exe,0"
  WriteRegStr HKLM "${UNINSTKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINSTKEY}" "URLInfoAbout" "${URL}"
  WriteRegStr HKLM "${UNINSTKEY}" "UninstallString" '"$INSTDIR\${UNINSTALLER}"'
  WriteRegStr HKLM "${UNINSTKEY}" "QuietUninstallString" '"$INSTDIR\${UNINSTALLER}" /S'
  WriteRegDWORD HKLM "${UNINSTKEY}" "EstimatedSize" $R0
  WriteRegDWORD HKLM "${UNINSTKEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINSTKEY}" "NoRepair" 1
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecApp} "$(SecAppDesc)"
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} "$(SecDesktopDesc)"
  !insertmacro MUI_DESCRIPTION_TEXT ${SecCamera} "$(SecCameraDesc)"
  !insertmacro MUI_DESCRIPTION_TEXT ${SecLegacy} "$(SecLegacyDesc)"
!ifdef HAVE_DRIVER
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDriver} "$(SecDriverDesc)"
!endif
!insertmacro MUI_FUNCTION_DESCRIPTION_END

;--------------------------------------------------------------------------------------------
; Driver explanation page (only when the driver is ticked)

!ifdef HAVE_DRIVER
Function DriverPageShow
  ${IfNot} ${SectionIsSelected} ${SecDriver}
    Abort
  ${EndIf}
  Call DetectTestSigning
  !insertmacro MUI_HEADER_TEXT "$(DriverPageTitle)" "$(DriverPageSubtitle)"
  nsDialogs::Create 1018
  Pop $R0
  ${NSD_CreateLabel} 0 0 100% 60u "$(DriverPageText)"
  Pop $R1
  ${If} $TestSigning == 1
    ${NSD_CreateLabel} 0 70u 100% 40u "$(DriverPageOn)"
  ${Else}
    ${NSD_CreateLabel} 0 70u 100% 60u "$(DriverPageOff)"
  ${EndIf}
  Pop $R1
  nsDialogs::Show
FunctionEnd
!endif

;--------------------------------------------------------------------------------------------
; Start

Function .onInit
  ${IfNot} ${AtLeastWin10}
    MessageBox MB_OK|MB_ICONSTOP "$(NeedWin10)" /SD IDOK
    Abort
  ${EndIf}
  SetRegView 64
  ; Always the fixed folder in Program Files (no directory page, /D is ignored): only
  ; administrators can change files there, which EZM's elevated steps rely on.
  StrCpy $INSTDIR "$PROGRAMFILES64\Deep Media\EZM"
  ; An upgrade keeps the components chosen then.
  ReadRegStr $R0 HKLM "${REGKEY}" "InstallDir"
  ${If} $R0 != ""
    ReadRegStr $R1 HKLM "${REGKEY}" "InstalledComponents"
    StrCpy $R1 ";$R1;"
    Push $R1
    Push ";camera;"
    Call StrContains
    Pop $R2
    ${If} $R2 == 0
      !insertmacro UnselectSection ${SecCamera}
    ${EndIf}
    Push $R1
    Push ";desktop;"
    Call StrContains
    Pop $R2
    ${If} $R2 == 1
      !insertmacro SelectSection ${SecDesktop}
    ${EndIf}
!ifdef HAVE_DRIVER
    Push $R1
    Push ";driver;"
    Call StrContains
    Pop $R2
    ${If} $R2 == 1
      !insertmacro SelectSection ${SecDriver}
    ${EndIf}
!endif
  ${Else}
    !insertmacro UnselectSection ${SecDesktop}
  ${EndIf}

  ; Silent installs choose with /CAMERA= /DRIVER= /DESKTOP= (0 or 1).
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/CAMERA=" $R1
  ${IfNot} ${Errors}
    ${If} $R1 == 0
      !insertmacro UnselectSection ${SecCamera}
    ${Else}
      !insertmacro SelectSection ${SecCamera}
    ${EndIf}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/DESKTOP=" $R1
  ${IfNot} ${Errors}
    ${If} $R1 == 0
      !insertmacro UnselectSection ${SecDesktop}
    ${Else}
      !insertmacro SelectSection ${SecDesktop}
    ${EndIf}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/LEGACY=" $R1
  ${IfNot} ${Errors}
  ${AndIf} $R1 == 0
    !insertmacro UnselectSection ${SecLegacy}
  ${EndIf}
!ifdef HAVE_DRIVER
  ClearErrors
  ${GetOptions} $R0 "/DRIVER=" $R1
  ${IfNot} ${Errors}
    ${If} $R1 == 0
      !insertmacro UnselectSection ${SecDriver}
    ${Else}
      !insertmacro SelectSection ${SecDriver}
    ${EndIf}
  ${EndIf}
!endif
FunctionEnd

; Push haystack, push needle, call; pops 1 when the needle occurs in the haystack, else 0.
Function StrContains
  Exch $R9 ; needle
  Exch
  Exch $R8 ; haystack
  Push $R7
  Push $R6
  Push $R5
  StrLen $R7 $R9
  StrLen $R6 $R8
  StrCpy $R5 0
  ${Do}
    ${If} $R5 > $R6
      StrCpy $R9 0
      ${Break}
    ${EndIf}
    StrCpy $R4 $R8 $R7 $R5
    ${If} $R4 == $R9
      StrCpy $R9 1
      ${Break}
    ${EndIf}
    IntOp $R5 $R5 + 1
  ${Loop}
  Pop $R5
  Pop $R6
  Pop $R7
  Pop $R8
  Exch $R9
FunctionEnd

;--------------------------------------------------------------------------------------------
; Uninstaller

Section "-un.EZM" UnSecApp
  Call un.CloseEzm
  SetRegView 64
  ReadRegStr $VST3Dir HKLM "${REGKEY}" "VST3Dir"
  ${If} $VST3Dir == ""
    StrCpy $VST3Dir "$COMMONFILES64\VST3"
  ${EndIf}

  ; The camera: the signed-in user's camera and the machine-wide registration.
  ${If} ${FileExists} "$INSTDIR\EZM.exe"
    DetailPrint "$(CameraRemoveDetail)"
    ExecWait '"$INSTDIR\EZM.exe" --ezm-unregister-camera' $R0
  ${EndIf}

  SetShellVarContext all
  Delete "$SMPROGRAMS\EZM.lnk"
  Delete "$DESKTOP\EZM.lnk"

  !insertmacro RemoveBundleOrPark "$VST3Dir" "${BUNDLE1}"
  !insertmacro RemoveBundleOrPark "$VST3Dir" "${BUNDLE2}"
  !insertmacro RemoveBundleOrPark "$VST3Dir" "${BUNDLE3}"
  RMDir "$VST3Dir"

  !insertmacro RemoveOrPark "$INSTDIR\EZM.exe"
  !insertmacro RemoveOrPark "$INSTDIR\EZMCamera.dll"
  Delete "$INSTDIR\EZM.previous.exe"
  Delete "$INSTDIR\EZM.failed.exe"
  Delete "$INSTDIR\update-log.txt"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\NOTICE.md"
  RMDir /r "$INSTDIR\browser-extension"
  ; Leftovers of Reload (entries set aside) and of files parked while in use.
  RMDir /r "$INSTDIR\browser-extension.reload-old"
  Delete "$INSTDIR\*.reload-old"
  Delete /REBOOTOK "$INSTDIR\*.old"
  RMDir /r /REBOOTOK "$INSTDIR\Camera" ; normally gone already (the unregistration), or in use
  Delete "$INSTDIR\${UNINSTALLER}"

  DeleteRegKey HKLM "${UNINSTKEY}"
SectionEnd

Section "un.$(UnSecDriverName)" UnSecDriver
  ${If} ${FileExists} "$INSTDIR\driver\ezm-driver-install.exe"
    DetailPrint "$(DriverRemoveDetail)"
    nsExec::ExecToLog '"$INSTDIR\driver\ezm-driver-install.exe" remove'
    Pop $R0
    ${If} $R0 == 3010
      SetRebootFlag true
    ${ElseIf} $R0 != 0
      ; Keep the tool, package and certificate for another try.
      DetailPrint "$(DriverRemoveFailed) ($R0)"
      Return
    ${EndIf}
    StrCpy $DriverRemoved 1
    ; The test certificate this installer added.
    nsExec::ExecToLog `"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -Command "$$c = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2 (,[IO.File]::ReadAllBytes('$INSTDIR\driver\package.cer')); foreach ($$s in 'Root','TrustedPublisher') { $$st = New-Object System.Security.Cryptography.X509Certificates.X509Store($$s, 'LocalMachine'); $$st.Open('ReadWrite'); $$st.Remove($$c); $$st.Close() }"`
    Pop $R0
  ${EndIf}
SectionEnd

Section /o "un.$(UnSecSettingsName)" UnSecSettings
  StrCpy $RemoveSettings 1
SectionEnd

Section "-un.Finish"
  SetRegView 64
  ; A driver that stays keeps its files (the next installer or a manual removal needs them).
  ${IfNot} ${FileExists} "$INSTDIR\driver\EZMVirtualAudio.sys"
  ${OrIf} $DriverRemoved == 1
    RMDir /r "$INSTDIR\driver"
  ${EndIf}
  RMDir "$INSTDIR"
  RMDir "$PROGRAMFILES64\Deep Media"
  ${If} ${FileExists} "$INSTDIR\driver\*.*"
    WriteRegStr HKLM "${REGKEY}" "InstalledComponents" "driver"
    DeleteRegValue HKLM "${REGKEY}" "InstallDir"
  ${Else}
    DeleteRegKey HKLM "${REGKEY}" ; with Camera (the camera's settings)
    DeleteRegKey /ifempty HKLM "SOFTWARE\Deep Media"
  ${EndIf}

  ; Per user (the user running the uninstaller): staged Reload builds and their log.
  SetShellVarContext current
  RMDir /r "$LOCALAPPDATA\Deep Media\EZM"
  RMDir "$LOCALAPPDATA\Deep Media"
  ${If} $RemoveSettings == 1
    DetailPrint "$(SettingsRemoveDetail)"
    RMDir /r "$APPDATA\Deep Media\EZM"
    RMDir "$APPDATA\Deep Media"
    RMDir /r "$APPDATA\EZM" ; of versions before the installer
  ${EndIf}
SectionEnd

!insertmacro MUI_UNFUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${UnSecDriver} "$(UnSecDriverDesc)"
  !insertmacro MUI_DESCRIPTION_TEXT ${UnSecSettings} "$(UnSecSettingsDesc)"
!insertmacro MUI_UNFUNCTION_DESCRIPTION_END

Function un.onInit
  SetRegView 64
  ; Without the driver installed there is nothing to choose for it.
  ${IfNot} ${FileExists} "$INSTDIR\driver\ezm-driver-install.exe"
    !insertmacro UnselectSection ${UnSecDriver}
    SectionSetText ${UnSecDriver} ""
  ${EndIf}
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/REMOVESETTINGS=" $R1
  ${IfNot} ${Errors}
  ${AndIf} $R1 == 1
    !insertmacro SelectSection ${UnSecSettings}
  ${EndIf}
FunctionEnd
