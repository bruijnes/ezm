/*++
EZM Virtual Audio (MS-PL, derived from Microsoft's Simple Audio Sample).

Two named sections shared with EZM (layouts: EzmShared.h), both locked and mapped into
system space so the stream's position timer can use them at DISPATCH_LEVEL:

- EZMVirtualAudio: what Windows plays into "EZM Virtual n". EZM maps it read-only.
- EZMVirtualMic: what EZM sends to "EZM Virtual Mic n". EZM maps it read-write, so the
  driver treats its contents as untrusted (see EzmMicRead).
--*/
#pragma once

#include "EzmShared.h"

// DriverEntry, before anything else here.
VOID EzmSharedDriverInit();
// PASSIVE_LEVEL (StartDevice). Create (or reopen) the sections; safe to call again. Never
// fails: during boot \BaseNamedObjects does not exist yet, and a section that cannot be
// created now is retried every second by a system thread until it exists. Until then the
// audio path runs without it (render publishes nothing, mics are silent).
VOID EzmSharedInitialize(_In_ ULONG endpointCount);
VOID EzmMicInitialize(_In_ ULONG micCount);
// PASSIVE_LEVEL (stream creation). One more attempt at a section that is still missing.
VOID EzmSharedEnsure();
// PASSIVE_LEVEL. Stops the retry thread and waits for it (device stop/removal, unload).
VOID EzmSharedStopRetry();
// PASSIVE_LEVEL, DriverUnload only, after EzmSharedStopRetry: no stream (timer DPC) may
// exist any more. Release both sections (EZM keeps its own mappings until it lets go).
VOID EzmSharedCleanup();

// Render endpoints. Any IRQL <= DISPATCH_LEVEL.
VOID EzmSharedSetFormat(_In_ LONG endpoint, _In_ const WAVEFORMATEX* format);
VOID EzmSharedSetActive(_In_ LONG endpoint, _In_ BOOLEAN active);
// Copies `bytes` played bytes, starting at `offset` in the cyclic DMA buffer, to the ring.
VOID EzmSharedWrite(_In_ LONG endpoint, _In_reads_bytes_(bufferSize) const BYTE* buffer, _In_ ULONG bufferSize,
                    _In_ ULONG offset, _In_ ULONG bytes, _In_ LONGLONG qpc);

// Capture endpoints (mic 0..7, or -1: not an EZM mic). Any IRQL <= DISPATCH_LEVEL.
// Start: the stream begins at frame 0 again (KSSTATE_RUN after STOP); Stop: no stream.
VOID EzmMicStart(_In_ LONG mic, _In_ LONGLONG qpc);
VOID EzmMicSetActive(_In_ LONG mic, _In_ BOOLEAN active, _In_ LONGLONG qpc);
// Fills `bytes` bytes of the cyclic DMA buffer, starting at `offset`, with the next frames
// EZM wrote for this mic (silence where it wrote none). blockAlign: the stream's; anything
// but 8 (stereo 32-bit) is filled with silence.
VOID EzmMicRead(_In_ LONG mic, _Out_writes_bytes_(bufferSize) BYTE* buffer, _In_ ULONG bufferSize,
                _In_ ULONG offset, _In_ ULONG bytes, _In_ ULONG blockAlign, _In_ LONGLONG qpc);

// PASSIVE_LEVEL. REG_DWORD values under the device's hardware key ("Device Parameters"):
// "EndpointCount" 1..8, default 2; "MicCount" 0..8, default 1.
ULONG EzmReadEndpointCount(_In_ PDEVICE_OBJECT functionalDeviceObject);
ULONG EzmReadMicCount(_In_ PDEVICE_OBJECT functionalDeviceObject);
