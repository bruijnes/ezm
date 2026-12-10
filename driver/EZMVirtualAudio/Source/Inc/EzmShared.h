// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Deep Media
// EZM Virtual Audio: memory shared between the driver and EZM.
// This interface header is MIT licensed so that both the driver (MS-PL) and EZM
// (AGPL-3.0-or-later) can include it. C, no dependencies, kernel and user mode alike.
//
// The driver creates a named section and, for every virtual endpoint, copies the bytes
// Windows plays into a ring, stamped with the QueryPerformanceCounter time at which they
// were "played". It copies only: no format conversion (and so no floating point) in the
// kernel. EZM maps the section read-only, converts to float and resamples each ring into
// its own clock (ClockBridge).
//
// The other direction, "EZM Virtual Mic n" (capture endpoints), uses a second section
// (EZM_MIC_SHARED below) that EZM maps read-write: EZM writes 32-bit stereo PCM into a
// ring per mic and the driver copies it into the capture stream. The driver is the clock
// master there; EZM resamples so that it stays a little ahead of the driver's reads.
#pragma once

#define EZM_SHARED_NAME_KERNEL L"\\BaseNamedObjects\\EZMVirtualAudio"
#define EZM_SHARED_NAME_USER L"Global\\EZMVirtualAudio"

#define EZM_SHARED_MAGIC 0x564D5A45u // "EZMV"
#define EZM_SHARED_VERSION 1u
#define EZM_MAX_ENDPOINTS 8
#define EZM_RING_FRAMES 16384          // power of two: ~341 ms at 48 kHz
#define EZM_MAX_BLOCK_ALIGN 8          // up to 2 channels x 32 bit
#define EZM_RING_BYTES (EZM_RING_FRAMES * EZM_MAX_BLOCK_ALIGN)

#define EZM_FORMAT_PCM 1   // signed integer, little endian
#define EZM_FORMAT_FLOAT 3 // IEEE 754 32-bit

#define EZM_PERIOD_FRAMES 48 // the driver publishes every millisecond (at 48 kHz)

// Fixed-width types with the same layout everywhere (the Windows kernel has no stdint.h;
// elsewhere `long` is 64 bits). The driver's Interlocked calls need `long` on Windows.
#if defined(_WIN32)
typedef long ezm_i32;
typedef long long ezm_i64;
typedef unsigned int ezm_u32;
#else
#include <stdint.h>
typedef int32_t ezm_i32;
typedef int64_t ezm_i64;
typedef uint32_t ezm_u32;
#endif

typedef struct EZM_ENDPOINT_STATE
{
    // Sequence lock: odd while the driver updates the fields below.
    volatile ezm_i32 seq;
    volatile ezm_i32 active;           // 1 while Windows streams to this endpoint
    volatile ezm_i64 writeFrames; // frames written so far (monotonic, never wraps)
    volatile ezm_i64 stampQpc;    // QPC value at which writeFrames was reached
    // Format of the current stream (set when the stream starts).
    volatile ezm_u32 formatTag;     // EZM_FORMAT_PCM or EZM_FORMAT_FLOAT
    volatile ezm_u32 bitsPerSample; // 16, 24, 32
    volatile ezm_u32 channels;
    volatile ezm_u32 blockAlign;    // bytes per frame
    volatile ezm_u32 sampleRate;
    ezm_u32 periodFrames;  // the driver publishes new frames about this often (0: unknown, assume 480)
    ezm_i64 reserved[3];
} EZM_ENDPOINT_STATE;

typedef struct EZM_SHARED
{
    ezm_u32 magic;
    ezm_u32 version;
    ezm_u32 endpointCount; // endpoints the driver exposes now
    ezm_u32 ringFrames;    // EZM_RING_FRAMES
    ezm_i64 qpcFrequency;     // ticks per second of stampQpc
    EZM_ENDPOINT_STATE endpoints[EZM_MAX_ENDPOINTS];
    // Frame i of endpoint e lives at rings[e][(i % EZM_RING_FRAMES) * blockAlign].
    unsigned char rings[EZM_MAX_ENDPOINTS][EZM_RING_BYTES];
} EZM_SHARED;

// ---------------------------------------------------------------------------------------
// EZM Virtual Mic 1..n: EZM -> driver -> Windows apps that record.
//
// Trust: anyone who may map this section can write all of it. The driver therefore never
// takes a size, an index or a loop bound from it: it keeps its own read position per mic,
// uses only its own constants, and reads nothing but (a) EZM's writeFrames, once per read
// and only to compare, and (b) audio bytes at offsets it computes itself.
#define EZM_MIC_NAME_KERNEL L"\\BaseNamedObjects\\EZMVirtualMic"
#define EZM_MIC_NAME_USER L"Global\\EZMVirtualMic"

#define EZM_MIC_MAGIC 0x4D4D5A45u // "EZMM"
#define EZM_MIC_VERSION 1u
#define EZM_MAX_MICS 8
#define EZM_MIC_RING_FRAMES 8192 // power of two: ~171 ms at 48 kHz
#define EZM_MIC_CHANNELS 2       // interleaved stereo, signed 32-bit PCM, 48 kHz
#define EZM_MIC_SAMPLE_RATE 48000

typedef struct EZM_MIC_STATE
{
    // Written by the driver (sequence lock: odd while it updates the fields below).
    volatile ezm_i32 seq;
    volatile ezm_i32 active;     // 1 while a Windows app records from this mic
    volatile ezm_i64 readFrames; // frames the driver has taken so far (0 at each stream start)
    volatile ezm_i64 stampQpc;   // QPC value at which readFrames was reached
    volatile ezm_u32 periodFrames; // the driver reads about this many frames at a time (48: 1 ms)
    volatile ezm_u32 startCount;   // incremented at every stream start (and resume from pause)
    // Written by EZM: frames written so far. Frame i lives at rings[mic][(i % ringFrames) * 2].
    // The driver uses frame i only if i < writeFrames and i > writeFrames - ringFrames;
    // anything else reads as silence. The driver resets it to 0 when a stream starts.
    volatile ezm_i64 writeFrames;
    ezm_i64 reserved[3];
} EZM_MIC_STATE;

typedef struct EZM_MIC_SHARED
{
    ezm_u32 magic;
    ezm_u32 version;
    ezm_u32 micCount;   // mics the driver exposes now
    ezm_u32 ringFrames; // EZM_MIC_RING_FRAMES
    ezm_i64 qpcFrequency;
    EZM_MIC_STATE mics[EZM_MAX_MICS];
    ezm_i32 rings[EZM_MAX_MICS][EZM_MIC_RING_FRAMES * EZM_MIC_CHANNELS];
} EZM_MIC_SHARED;

#ifdef __cplusplus
static_assert(sizeof(EZM_MIC_STATE) == 64, "EZM_MIC_STATE layout");
static_assert(sizeof(EZM_MIC_SHARED) == 24 + EZM_MAX_MICS * 64 + EZM_MAX_MICS * EZM_MIC_RING_FRAMES * EZM_MIC_CHANNELS * 4,
              "EZM_MIC_SHARED layout");
static_assert((EZM_MIC_RING_FRAMES & (EZM_MIC_RING_FRAMES - 1)) == 0, "ring size must be a power of two");
static_assert(sizeof(EZM_ENDPOINT_STATE) == 72, "EZM_ENDPOINT_STATE layout");
static_assert(sizeof(EZM_SHARED) == 24 + EZM_MAX_ENDPOINTS * 72 + EZM_MAX_ENDPOINTS * EZM_RING_BYTES, "EZM_SHARED layout");
#endif
