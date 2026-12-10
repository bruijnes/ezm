/*++

Copyright (c) Microsoft Corporation All Rights Reserved

Module Name:

    minipairs.h

Abstract:

    Local audio endpoint filter definitions. 
--*/

#ifndef _SIMPLEAUDIOSAMPLE_MINIPAIRS_H_
#define _SIMPLEAUDIOSAMPLE_MINIPAIRS_H_

#include "speakertopo.h"
#include "speakertoptable.h"
#include "speakerwavtable.h"

#include "micarraytopo.h"
#include "micarray1toptable.h"
#include "micarraywavtable.h"
#include "ezmtoptables.h"


NTSTATUS
CreateMiniportWaveRTSimpleAudioSample
( 
    _Out_       PUNKNOWN *,
    _In_        REFCLSID,
    _In_opt_    PUNKNOWN,
    _In_        POOL_FLAGS,
    _In_        PUNKNOWN,
    _In_opt_    PVOID,
    _In_        PENDPOINT_MINIPAIR
);

NTSTATUS
CreateMiniportTopologySimpleAudioSample
( 
    _Out_       PUNKNOWN *,
    _In_        REFCLSID,
    _In_opt_    PUNKNOWN,
    _In_        POOL_FLAGS,
    _In_        PUNKNOWN,
    _In_opt_    PVOID,
    _In_        PENDPOINT_MINIPAIR
);

//
// Render miniports.
//

/*********************************************************************
* Topology/Wave bridge connection for speaker (internal)             *
*                                                                    *
*              +------+                +------+                      *
*              | Wave |                | Topo |                      *
*              |      |                |      |                      *
* System   --->|0    1|--------------->|0    1|---> Line Out         *
*              |      |                |      |                      *
*              +------+                +------+                      *
*********************************************************************/
static
PHYSICALCONNECTIONTABLE SpeakerTopologyPhysicalConnections[] =
{
    {
        KSPIN_TOPO_WAVEOUT_SOURCE,  // TopologyIn
        KSPIN_WAVE_RENDER3_SOURCE,   // WaveOut
        CONNECTIONTYPE_WAVE_OUTPUT
    }
};

static
ENDPOINT_MINIPAIR SpeakerMiniports =
{
    eSpeakerDevice,
    L"TopologySpeaker",                                     // make sure this or the template name matches with KSNAME_TopologySpeaker in the inf's [Strings] section 
    NULL,                                                   // optional template name
    CreateMiniportTopologySimpleAudioSample,
    &SpeakerTopoMiniportFilterDescriptor,
    0, NULL,                                                // Interface properties
    L"WaveSpeaker",                                         // make sure this or the template name matches with KSNAME_WaveSpeaker in the inf's [Strings] section
    NULL,                                                   // optional template name
    CreateMiniportWaveRTSimpleAudioSample,
    &SpeakerWaveMiniportFilterDescriptor,
    0,                                                      // Interface properties
    NULL,
    SPEAKER_DEVICE_MAX_CHANNELS,
    SpeakerPinDeviceFormatsAndModes,
    SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections,
    SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

//
// Capture miniports.
//

/*********************************************************************
* Topology/Wave bridge connection for mic array  1 (front)           *
*                                                                    *
*              +------+    +------+                                  *
*              | Topo |    | Wave |                                  *
*              |      |    |      |                                  *
*  Mic in  --->|0    1|===>|0    1|---> Capture Host Pin             *
*              |      |    |      |                                  *
*              +------+    +------+                                  *
*********************************************************************/
static
PHYSICALCONNECTIONTABLE MicArray1TopologyPhysicalConnections[] =
{
    {
        KSPIN_TOPO_BRIDGE,          // TopologyOut
        KSPIN_WAVE_BRIDGE,          // WaveIn
        CONNECTIONTYPE_TOPOLOGY_OUTPUT
    }
};

static
ENDPOINT_MINIPAIR MicArray1Miniports =
{
    eMicArrayDevice1,
    L"TopologyMicArray1",                   // make sure this or the template name matches with KSNAME_TopologyMicArray1 in the inf's [Strings] section 
    NULL,                                   // optional template name
    CreateMicArrayMiniportTopology,
    &MicArray1TopoMiniportFilterDescriptor,
    0, NULL,                                // Interface properties
    L"WaveMicArray1",                       // make sure this or the tempalte name matches with KSNAME_WaveMicArray1 in the inf's [Strings] section
    NULL,                                   // optional template name
    CreateMiniportWaveRTSimpleAudioSample,
    &MicArrayWaveMiniportFilterDescriptor,
    0,                                      // Interface properties
    NULL,
    MICARRAY_DEVICE_MAX_CHANNELS,
    MicArrayPinDeviceFormatsAndModes,
    SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections,
    SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};


//
// EZM Virtual 1..8: the speaker endpoint, once per virtual device. How many are installed
// is read from the registry at start (see InstallAllRenderFilters).
//
//
// EZM: low-latency support. Apps that ask for it (IAudioClient3) may run the audio engine
// on an EZM Virtual device at periods down to 2 ms, in 1 ms steps; others keep 10 ms.
//
static struct
{
    KSAUDIO_PACKETSIZE_CONSTRAINTS2 TransportPacketConstraints;
} EzmWaveRtPacketSizeConstraintsRender =
{
    {
        2 * HNSTIME_PER_MILLISECOND,                        // 2 ms minimum processing interval
        FILE_BYTE_ALIGNMENT,                                // 1 byte packet size alignment
        0,                                                  // no maximum packet size constraint
        1,                                                  // 1 processing constraint follows
        {
            STATIC_AUDIO_SIGNALPROCESSINGMODE_DEFAULT,      // default processing mode
            48,                                             // 48 samples (1 ms) per processing frame
            0,                                              // NA hns per processing frame
        },
    },
};

static
SIMPLEAUDIOSAMPLE_DEVPROPERTY EzmWaveFilterInterfacePropertiesRender[] =
{
    {
        &DEVPKEY_KsAudio_PacketSize_Constraints2,           // Key
        DEVPROP_TYPE_BINARY,                                // Type
        sizeof(EzmWaveRtPacketSizeConstraintsRender),       // BufferSize
        &EzmWaveRtPacketSizeConstraintsRender,              // Buffer
    },
};

static
ENDPOINT_MINIPAIR EzmVirtual1Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 0),
    L"TopologyEzm1", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor1,
    0, NULL,
    L"WaveEzm1", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual2Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 1),
    L"TopologyEzm2", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor2,
    0, NULL,
    L"WaveEzm2", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual3Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 2),
    L"TopologyEzm3", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor3,
    0, NULL,
    L"WaveEzm3", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual4Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 3),
    L"TopologyEzm4", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor4,
    0, NULL,
    L"WaveEzm4", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual5Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 4),
    L"TopologyEzm5", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor5,
    0, NULL,
    L"WaveEzm5", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual6Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 5),
    L"TopologyEzm6", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor6,
    0, NULL,
    L"WaveEzm6", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual7Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 6),
    L"TopologyEzm7", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor7,
    0, NULL,
    L"WaveEzm7", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmVirtual8Miniports =
{
    (eDeviceType)(eEzmVirtual1 + 7),
    L"TopologyEzm8", NULL, CreateMiniportTopologySimpleAudioSample, &EzmTopoFilterDescriptor8,
    0, NULL,
    L"WaveEzm8", NULL, CreateMiniportWaveRTSimpleAudioSample, &SpeakerWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesRender), EzmWaveFilterInterfacePropertiesRender,
    SPEAKER_DEVICE_MAX_CHANNELS, SpeakerPinDeviceFormatsAndModes, SIZEOF_ARRAY(SpeakerPinDeviceFormatsAndModes),
    SpeakerTopologyPhysicalConnections, SIZEOF_ARRAY(SpeakerTopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

//
// EZM Virtual Mic 1..8: capture endpoints fed by EZM (EzmMicRead). The mic array's wave
// filter: one format, stereo 32-bit PCM at 48 kHz, so the driver only copies bytes. How
// many are installed is read from the registry at start (see InstallAllCaptureFilters).
//
static struct
{
    KSAUDIO_PACKETSIZE_CONSTRAINTS2 TransportPacketConstraints;
    KSAUDIO_PACKETSIZE_PROCESSINGMODE_CONSTRAINT AdditionalProcessingConstraints[1];
} EzmWaveRtPacketSizeConstraintsCapture =
{
    {
        2 * HNSTIME_PER_MILLISECOND,                        // 2 ms minimum processing interval
        FILE_BYTE_ALIGNMENT,                                // 1 byte packet size alignment
        0,                                                  // no maximum packet size constraint
        2,                                                  // 2 processing constraints follow
        {
            STATIC_AUDIO_SIGNALPROCESSINGMODE_RAW,          // the only mode the pin offers
            48,                                             // 48 samples (1 ms) per processing frame
            0,                                              // NA hns per processing frame
        },
    },
    {
        {
            STATIC_AUDIO_SIGNALPROCESSINGMODE_DEFAULT,
            48,
            0,
        },
    },
};

static
SIMPLEAUDIOSAMPLE_DEVPROPERTY EzmWaveFilterInterfacePropertiesCapture[] =
{
    {
        &DEVPKEY_KsAudio_PacketSize_Constraints2,
        DEVPROP_TYPE_BINARY,
        sizeof(EzmWaveRtPacketSizeConstraintsCapture),
        &EzmWaveRtPacketSizeConstraintsCapture,
    },
};

static
ENDPOINT_MINIPAIR EzmMic1Miniports =
{
    (eDeviceType)(eEzmMic1 + 0),
    L"TopologyEzmMic1", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor1,
    0, NULL,
    L"WaveEzmMic1", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic2Miniports =
{
    (eDeviceType)(eEzmMic1 + 1),
    L"TopologyEzmMic2", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor2,
    0, NULL,
    L"WaveEzmMic2", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic3Miniports =
{
    (eDeviceType)(eEzmMic1 + 2),
    L"TopologyEzmMic3", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor3,
    0, NULL,
    L"WaveEzmMic3", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic4Miniports =
{
    (eDeviceType)(eEzmMic1 + 3),
    L"TopologyEzmMic4", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor4,
    0, NULL,
    L"WaveEzmMic4", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic5Miniports =
{
    (eDeviceType)(eEzmMic1 + 4),
    L"TopologyEzmMic5", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor5,
    0, NULL,
    L"WaveEzmMic5", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic6Miniports =
{
    (eDeviceType)(eEzmMic1 + 5),
    L"TopologyEzmMic6", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor6,
    0, NULL,
    L"WaveEzmMic6", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic7Miniports =
{
    (eDeviceType)(eEzmMic1 + 6),
    L"TopologyEzmMic7", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor7,
    0, NULL,
    L"WaveEzmMic7", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

static
ENDPOINT_MINIPAIR EzmMic8Miniports =
{
    (eDeviceType)(eEzmMic1 + 7),
    L"TopologyEzmMic8", NULL, CreateMicArrayMiniportTopology, &EzmMicTopoFilterDescriptor8,
    0, NULL,
    L"WaveEzmMic8", NULL, CreateMiniportWaveRTSimpleAudioSample, &MicArrayWaveMiniportFilterDescriptor,
    ARRAYSIZE(EzmWaveFilterInterfacePropertiesCapture), EzmWaveFilterInterfacePropertiesCapture,
    MICARRAY_DEVICE_MAX_CHANNELS, MicArrayPinDeviceFormatsAndModes, SIZEOF_ARRAY(MicArrayPinDeviceFormatsAndModes),
    MicArray1TopologyPhysicalConnections, SIZEOF_ARRAY(MicArray1TopologyPhysicalConnections),
    ENDPOINT_NO_FLAGS,
};

//=============================================================================
//
// Render miniport pairs. NOTE: the split of render and capture is arbitrary and
// unnessary, this array could contain capture endpoints.
//
static
PENDPOINT_MINIPAIR  g_RenderEndpoints[] = 
{
    &EzmVirtual1Miniports,
    &EzmVirtual2Miniports,
    &EzmVirtual3Miniports,
    &EzmVirtual4Miniports,
    &EzmVirtual5Miniports,
    &EzmVirtual6Miniports,
    &EzmVirtual7Miniports,
    &EzmVirtual8Miniports,
};

#define g_cRenderEndpoints  (SIZEOF_ARRAY(g_RenderEndpoints))

//=============================================================================
//
// Capture miniport pairs. NOTE: the split of render and capture is arbitrary and
// unnessary, this array could contain render endpoints.
//
static
PENDPOINT_MINIPAIR  g_CaptureEndpoints[] =
{
    &EzmMic1Miniports,
    &EzmMic2Miniports,
    &EzmMic3Miniports,
    &EzmMic4Miniports,
    &EzmMic5Miniports,
    &EzmMic6Miniports,
    &EzmMic7Miniports,
    &EzmMic8Miniports,
};

#define g_cCaptureEndpoints (SIZEOF_ARRAY(g_CaptureEndpoints))

//=============================================================================
//
// Total miniports = # endpoints * 2 (topology + wave).
//
#define g_MaxMiniports  ((g_cRenderEndpoints + g_cCaptureEndpoints) * 2)

#endif // _SIMPLEAUDIOSAMPLE_MINIPAIRS_H_
