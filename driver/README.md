# EZM Virtual Audio (Windows driver)

Virtual playback devices ("EZM Virtual 1..N") that Windows applications can play into;
EZM reads them as input channels. And virtual recording devices ("EZM Virtual Mic 1..M")
that Windows applications (Discord, OBS, Teams) record as a microphone; EZM feeds them
from its mix (an output pair "EZM Virtual Mic n" in the routing matrix). Based on Microsoft's *Simple Audio Sample* (PortCls,
WaveRT) from [Windows-driver-samples](https://github.com/microsoft/Windows-driver-samples).

**License:** this directory is a separate program under the **Microsoft Public License
(MS-PL)**, like the sample it derives from (see `EZMVirtualAudio/LICENSE`). It is not
linked with EZM: EZM only reads the shared memory the driver publishes
(`EZMVirtualAudio/Source/Inc/EzmShared.h`). The rest of EZM is AGPL-3.0-or-later.

## Build (Windows, Visual Studio 2022 with the "Windows Driver Kit" component)

    nuget restore packages.config -PackagesDirectory packages
    msbuild EZMVirtualAudio\EZMVirtualAudio.sln -p:Configuration=Release -p:Platform=x64

The WDK and SDK come from NuGet (10.0.26100.6584, the line that matches VS 2022's
MSBuild 17). The package is test-signed; it loads only with test signing enabled
(`bcdedit /set testsigning on`, Secure Boot off) until it is signed for release.

## Install (test machine, as administrator)

    certutil -addstore Root package.cer
    certutil -addstore TrustedPublisher package.cer
    devcon install EZMVirtualAudio.inf ROOT\EZMVirtualAudio

## Latency (measured in the test VM, 48 kHz)

The driver publishes what Windows plays every millisecond (high-resolution timer), and
EZM buffers two of those periods: 5.3 ms from driver to EZM. From an app's first sample
to EZM (`ezm-virtual-probe` against a WASAPI tone player):

| App                                          | Engine period | App -> EZM |
|----------------------------------------------|---------------|------------|
| Ordinary shared-mode app                     | 10 ms         | ~26 ms     |
| Low-latency app (IAudioClient3, event driven)| 2 ms          | ~10 ms     |

The endpoints advertise a 2 ms minimum engine period (DEVPKEY_KsAudio_PacketSize_Constraints2);
apps that ask for it get it, the others keep Windows' 10 ms.

Note for testing over SSH: Windows plays audio from session 0 as silence. Play from a
logged-on session (e.g. a scheduled task with /it) to see real samples.

## EZM Virtual Mic (recording devices)

`MicCount` (REG_DWORD, 0..8, default 1) in the device's hardware key sets how many there
are; EZM's Audio menu "EZM Virtual mics" changes it (elevated helper `--ezm-mic-count`,
which also restarts the driver and names the endpoints). Each mic offers one format,
stereo 32-bit PCM at 48 kHz, and a 2 ms minimum engine period.

EZM writes into a second section, `Global\EZMVirtualMic` (`EZM_MIC_SHARED` in
EzmShared.h), which every user may map read-write. The driver is the clock master: its
1 ms timer copies the next frames of the mic's ring into the capture buffer and publishes
how far it has read (QPC-stamped). EZM resamples its mix (VirtualMicWriter) to stay a
small lead ahead of those reads. Because user mode can write that section at will, the
kernel keeps its read position private and reads only EZM's `writeFrames` (once per read,
only compared) and audio bytes at offsets it computes itself; frames EZM has not written,
or that are a ring lap old, are silence.

Measured in the test VM (EZM side: `ezm-virtual-mic-probe`, 64-frame blocks, the
"interface" clock 120-200 ppm off; capture side: a kernel-streaming recorder of the mic's
pin, since the VM has no interactive session in which WASAPI capture returns real data):

| | |
|---|---|
| EZM block -> driver capture buffer | 3.2 ms lead + 0.7 ms filter (writer estimate), 3-5 ms seen by a 1 ms poller |
| SNR, 1 kHz tone, after ~10 s lock | 112-119 dB |
| Dropouts, 60 s with idle-priority busy loops on every CPU | 0 (a 5 ms stall of the whole VM caused one in another run; the lead then grows by 1 ms and shrinks back 0.25 ms per 30 s) |
| WASAPI shared capture | engine period 10 ms (default) or 2 ms (IAudioClient3), no discontinuities over 40 s under load |

For an app, add the Windows engine period (10 ms, or 2 ms for low-latency clients) to the
EZM -> driver figure.

## Start at boot

Windows starts this root-enumerated device before the session manager has created
`\BaseNamedObjects`, so the sections cannot be created in StartDevice then
(STATUS_OBJECT_PATH_NOT_FOUND; this used to fail the start with Code 10). StartDevice
therefore never depends on them: the endpoints are installed regardless, and a section
that cannot be created yet is retried every second (every 30 s after two minutes) by a system thread (stopped and joined
on device stop/removal and at unload) and once more at every stream creation. Until a
section exists, render streams play without publishing and the mics are silent; a stream
that started before its section appeared stays that way until the next stream. EZM
checks every 3 s for a section that was missing and reopens when it appears.
