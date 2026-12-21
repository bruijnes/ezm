# Code signing

EZM's Windows binaries and installer are built on GitHub Actions
(`.github/workflows/build.yml`) and code-signed through SignPath.io with a certificate
issued to the SignPath Foundation, which signs open-source projects free of charge.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by
[SignPath Foundation](https://signpath.org/).

Only binaries built from the sources in this repository are signed, and only when GitHub's
hosted runners built them with `.github/workflows/build.yml`: SignPath checks that each
signing request comes from that workflow run. Every release (a tag `v0.2.<build>`) is
signed only after an approver approves the signing request on SignPath.io. Other builds
(`main`) are signed with a test certificate that Windows does not trust; they are for
testing the pipeline, not for distribution.

### Team roles

EZM is maintained by one person, who owns the repository.

| Role | Members |
|---|---|
| Committers (may change the sources without further review) | Vincent Bruijnes |
| Reviewers (review every change from others, e.g. pull requests, before it is merged) | Vincent Bruijnes |
| Approvers (approve every release signing request) | Vincent Bruijnes |

Everyone in these roles uses multi-factor authentication for the source repository and for
SignPath.

### What is signed

| File | What it is |
|---|---|
| `EZM.exe` | the application |
| `EZMCamera.dll` | the media source of the EZM Camera virtual camera |
| `ezm-driver-install.exe` | the installer's tool for the optional EZM Virtual Audio driver (see below) |
| `EZM Voice Strip.vst3`, `EZM Arena Voice.vst3`, `EZM Reverb.vst3` | EZM's VST3 plugins (the binary in each bundle, `Contents\x86_64-win\`) |
| `EZM-Setup-<version>.exe` | the installer, built from the signed files above |

Each signed file carries product name `EZM` (the plugins: their own names), company
`Deep Media` and the version `0.2.<build>` in its version resource; SignPath refuses files
that do not (`.signpath/artifact-configurations/`).

Not signed:

- `Uninstall EZM.exe`: NSIS writes the uninstaller on the user's computer during setup.
- The browser extension (`browser-extension\`): scripts that the user loads into Chrome or
  Edge.
- The EZM Virtual Audio driver (`driver/EZMVirtualAudio`): a kernel driver must be signed
  by Microsoft (attestation signing through the Windows Hardware Dev Center), which SignPath
  cannot do. The driver is test-signed and built separately; the installers from GitHub
  Actions leave out its optional component (`installer/build-installer.sh` without
  `--driver-dir`), and with it `ezm-driver-install.exe`, which is signed all the same.

Compiled into the signed binaries are, besides EZM's own code: JUCE (AGPLv3), the VST3 SDK
(MIT, part of JUCE), RNNoise (BSD-3-Clause), the Steinberg ASIO SDK (GPLv3 option) and
parts of VCamSample (MIT, see `camera/NOTICE.md`). No third-party binaries are shipped.

## Privacy policy

EZM does not collect or send usage data, has no telemetry and does not check for updates
over the network. It connects to other systems only where the user sets this up:

- **Ticker (EZM Camera)**: when the user turns the ticker on and enters an access token in
  Ticker settings, EZM asks the portal at the address in those settings for messages every
  10 seconds (`GET <portal>/api/ticker` with the token). It sends nothing else: no audio,
  no video, no information about the computer. The address field starts with the portal of
  EZM's maintainer; the user can enter any other. Without a token EZM makes no request.
  The portal's operator receives the token and the computer's IP address, as with any web
  request.
- **Browser video (EZM Camera)**: EZM listens on `127.0.0.1` (this computer only) for EZM's
  own browser extension, which sends it the frames of a video the user picks in a browser
  tab. Nothing leaves the computer; connections from other computers are not accepted.
- **VST3 plugins** of other makers that the user loads into EZM run inside EZM and may
  make their own connections; their own privacy policies apply.

The installer makes no network connections. EZM keeps its settings, sessions and
recordings on the computer (`%APPDATA%\Deep Media\EZM`, `Documents\EZM\Recordings`); the
uninstaller removes the settings when asked to.

## How the pipeline signs

`.github/workflows/build.yml`:

1. **build** (Windows, GitHub-hosted): builds EZM with the ASIO SDK (downloaded from
   Steinberg, SHA-256 checked), runs the tests, uploads `ezm-unsigned` (the layout of
   `installer/build-installer.sh --from-dir`) and `ezm-sign-request` (the six binaries; the
   plugins' binaries as `EZMVoiceStrip.dll`, `EZMArenaVoice.dll` and `EZMReverb.dll`, since SignPath knows
   PE files by extension).
2. **sign-binaries**: signing request with artifact configuration `binaries`
   (`.signpath/artifact-configurations/binaries.xml`); puts the signed files back into the
   build and uploads `ezm-signed`.
3. **installer** (Linux): `installer/build-installer.sh` with NSIS, from `ezm-signed`.
4. **sign-installer**: signing request with artifact configuration `installer`
   (`installer.xml`); uploads `EZM-Setup-<version>`.
5. **release** (tags only): a GitHub pre-release with the signed installer.

Signing policy: `release-signing` for tags (manual approval), `test-signing` otherwise.
Pull requests are never signed. Without the settings below the workflow builds the same
files unsigned (artefact `EZM-Setup-<version>`, and an unsigned pre-release for a tag).

A tag must be named after the version of the commit it points at: `v0.2.<number of
commits>` (`git rev-list --count <commit>`); the workflow stops otherwise.

## Setup

On SignPath.io (after the SignPath Foundation accepted the project):

- Project with slug `ezm` (or another, see below), with the Trusted Build System
  **GitHub.com** linked to it; the SignPath GitHub App installed on the repository.
- Signing policies `test-signing` and `release-signing` (the Foundation creates these);
  `release-signing` with Vincent Bruijnes as approver.
- Artifact configurations with slugs `binaries` and `installer`, with the contents of the
  files in `.signpath/artifact-configurations/`.
- A CI user with submitter rights on both policies, and its API token.

On GitHub (repository settings, Secrets and variables, Actions):

| Kind | Name | Value |
|---|---|---|
| Secret | `SIGNPATH_API_TOKEN` | the CI user's API token |
| Variable | `SIGNPATH_ORGANIZATION_ID` | the SignPath organization ID |
| Variable | `SIGNPATH_PROJECT_SLUG` | the project's slug, e.g. `ezm` |
