# EZM installer

`ezm.nsi` builds `EZM-Setup-<version>.exe`: a 64-bit NSIS installer (Modern UI 2, English
and Dutch) that installs EZM per machine. It needs administrator rights.

## What it installs

| Where | What |
|---|---|
| `%ProgramFiles%\Deep Media\EZM` | `EZM.exe`, `EZMCamera.dll`, `browser-extension\`, `LICENSE`, `README.md`, `NOTICE.md`, `Uninstall EZM.exe` |
| `%ProgramFiles%\Deep Media\EZM\Camera` | the registered copy of `EZMCamera.dll` (EZM Camera component; created by `EZM.exe --ezm-register-camera`) |
| `%ProgramFiles%\Deep Media\EZM\driver` | driver package, `ezm-driver-install.exe` (driver component only) |
| `%CommonProgramFiles%\VST3` | `EZM Voice Strip.vst3`, `EZM Arena Voice.vst3`, `EZM Reverb.vst3` |
| `HKLM\SOFTWARE\Deep Media\EZM` | `InstallDir`, `Version`, `Build`, `VST3Dir`, `InstalledComponents` (`camera;driver;desktop`); `Camera\` holds the camera's settings (e.g. `TraceFile`) |
| `HKLM\...\Uninstall\EZM` | Apps & Features entry |
| Start menu (all users) | `EZM`; optionally a desktop shortcut |

Per user, EZM keeps its settings and sessions in `%APPDATA%\Deep Media\EZM` (moved there
from `%APPDATA%\EZM` at its first start), recordings in `Documents\EZM\Recordings`, and
builds staged for Reload in `%LOCALAPPDATA%\Deep Media\EZM\update`.

Components: **EZM** (always), **Desktop shortcut** (off), **EZM Camera** (on: the
machine-wide registration, so EZM can turn the camera on without a UAC prompt; the camera
itself is created per user by EZM), **EZM Virtual Audio driver** (off; only in installers
built with `--driver-dir`). The driver is test-signed: setup installs it only when Windows
runs in test mode (`bcdedit /set testsigning on`, Secure Boot off) and explains this on its
own page otherwise. It is kept apart (its own section, `ezm-driver-install.exe`, the
`HAVE_DRIVER` define) so it can be dropped once a signed driver exists.

An upgrade (a newer installer over an installed EZM) installs into the same folder with
the components chosen before, closes EZM after asking (as its close button does, so it
saves its session; by force after 30 s, asked again), replaces the files (a file or bundle
still in use is renamed and deleted at the next restart) and keeps all settings.

The install folder is fixed (no directory page; `/D` is ignored): only administrators can
change files in Program Files, which the elevated steps (camera registration, Reload's
install step, the driver tool) rely on.

The component **Remove earlier EZM versions** (on) runs `EZM.exe --ezm-remove-legacy`, which
removes leftovers of versions before the installer (see `app/src/Legacy.h`): old portable
copies found through the installing account's EZM settings or in its profile (`EZM-test`,
`EZM`) — only EZM's own files, the folder only when nothing else is left in it, never a
build tree or a path through a link —, `C:\EZM-driver` (only when it holds nothing but the
old driver package) and the old camera installation (`%ProgramFiles%\EZM`,
`HKLM\SOFTWARE\EZM`, moved to `HKLM\SOFTWARE\Deep Media\EZM\Camera`).

The uninstaller removes the files, shortcuts, plugin bundles, camera registration,
registry keys and the staged Reload builds; optionally the driver (ticked when installed)
and the settings and sessions of the user running it (unticked; silent: `/REMOVESETTINGS=1`).
Recordings stay.

Silent use: `EZM-Setup-<version>.exe /S [/CAMERA=0|1] [/DRIVER=0|1] [/DESKTOP=0|1] [/LEGACY=0|1]`,
`"Uninstall EZM.exe" /S [/REMOVESETTINGS=1]`.

## Reload of an installed EZM

EZM cannot write to its Program Files folder, so builds for Reload are copied to
`%LOCALAPPDATA%\Deep Media\EZM\update` (same layout as `update\` of a portable copy:
`EZM.exe`, `EZMCamera.dll`, `browser-extension\`, `EZM *.vst3\`). The Reload button lights up;
clicking it asks for administrator permission and installs them (`app/src/Updater.h`).
An installed EZM never installs a staged build on its own at start.

## Building

NSIS 3 (`makensis`) runs on Linux and Windows (`apt install nsis`, or nsis.sourceforge.io).
ImageMagick (`convert`) is optional: it draws the wizard images from EZM's icon.

1. Build EZM on Windows (Release), as usual:

       cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DEZM_BUILD_APP=ON -DEZM_ASIO_SDK_DIR=...
       cmake --build build --config Release

2. Either run the script on the build tree (Git Bash on Windows with NSIS on the PATH, or
   `cmake --build build --target installer`, which does the same):

       installer/build-installer.sh --build-dir build [--driver-dir <driver package>]

   or copy the artefacts to another machine (e.g. Linux) and build there:

       installer/build-installer.sh --from-dir <folder> [--driver-dir <driver package>]

   The folder holds `EZM.exe`, `EZMCamera.dll`, `browser-extension\`,
   `EZM Voice Strip.vst3\`, `EZM Arena Voice.vst3\`, `EZM Reverb.vst3\`, `ezm-driver-install.exe` and
   preferably `ezm.ico` (`build\app\EZM_artefacts\JuceLibraryCode\icon.ico`).

The driver package (`--driver-dir`) is the output of the driver build
(`driver\EZMVirtualAudio\x64\Release\package\` and `package.cer`, see `driver/README.md`).
The version is EZM.exe's own (`0.2.<build>`, the build number being the number of commits:
see `CMakeLists.txt`; make the source zip for a Windows build with `tools/source-archive.sh`),
or `--version`; the build stamp comes from the checkout (`git log`) or `--build "<stamp>"`. The installer is written to
`installer/out/` (or `--out <dir>`).

A hand-built installer is not code-signed: Windows SmartScreen warns on first runs until it
is signed (or has gained reputation). GitHub Actions (`.github/workflows/build.yml`) builds
the same installer, without the driver component, and signs it and the binaries in it
through SignPath once that is set up: see `docs/CODE_SIGNING.md`.
