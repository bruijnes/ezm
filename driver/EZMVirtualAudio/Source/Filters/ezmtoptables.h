/*++
EZM Virtual Audio (MS-PL, derived from Microsoft's Simple Audio Sample).

Topology tables for the EZM Virtual 1..8 render endpoints: the speaker topology, with a
distinct pin Name GUID per endpoint. Windows names speaker endpoints after their category
("Speakers") whatever the pin name, so EZM renames them to "EZM Virtual n" through the
endpoint property store (PKEY_Device_DeviceDesc), as the Sound control panel does.

Also the EZM Virtual Mic 1..8 capture endpoints: a microphone (KSNODETYPE_MICROPHONE) wired
straight to the bridge pin, without volume or mute nodes: Windows then provides the
level control in software. Their filter answers only the jack descriptions (not the mic
array geometry of the sample's mic array, which it is not).
--*/
#ifndef _EZM_TOPTABLES_H_
#define _EZM_TOPTABLES_H_

#include "speakertoptable.h"

#define EZM_TOPO_PINS(n)                                                                  \
static PCPIN_DESCRIPTOR EzmTopoPins##n[] =                                                \
{                                                                                         \
  { 0, 0, 0, NULL, { 0, NULL, 0, NULL,                                                    \
      SIZEOF_ARRAY(SpeakerTopoPinDataRangePointersBridge), SpeakerTopoPinDataRangePointersBridge, \
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },        \
  { 0, 0, 0, NULL, { 0, NULL, 0, NULL,                                                    \
      SIZEOF_ARRAY(SpeakerTopoPinDataRangePointersBridge), SpeakerTopoPinDataRangePointersBridge, \
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, &EzmVirtualName##n, 0 } } \
};                                                                                        \
static PCFILTER_DESCRIPTOR EzmTopoFilterDescriptor##n =                                   \
{                                                                                         \
  0, &AutomationSpeakerTopoFilter, sizeof(PCPIN_DESCRIPTOR),                              \
  SIZEOF_ARRAY(EzmTopoPins##n), EzmTopoPins##n,                                           \
  sizeof(PCNODE_DESCRIPTOR), SIZEOF_ARRAY(SpeakerTopologyNodes), SpeakerTopologyNodes,    \
  SIZEOF_ARRAY(SpeakerTopoMiniportConnections), SpeakerTopoMiniportConnections, 0, NULL   \
};

// {6e5a0000-0000-4000-8000-000000000001}
static const GUID EzmVirtualName1 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01 } };
EZM_TOPO_PINS(1)

// {6e5a0000-0000-4000-8000-000000000002}
static const GUID EzmVirtualName2 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02 } };
EZM_TOPO_PINS(2)

// {6e5a0000-0000-4000-8000-000000000003}
static const GUID EzmVirtualName3 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03 } };
EZM_TOPO_PINS(3)

// {6e5a0000-0000-4000-8000-000000000004}
static const GUID EzmVirtualName4 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04 } };
EZM_TOPO_PINS(4)

// {6e5a0000-0000-4000-8000-000000000005}
static const GUID EzmVirtualName5 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05 } };
EZM_TOPO_PINS(5)

// {6e5a0000-0000-4000-8000-000000000006}
static const GUID EzmVirtualName6 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06 } };
EZM_TOPO_PINS(6)

// {6e5a0000-0000-4000-8000-000000000007}
static const GUID EzmVirtualName7 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07 } };
EZM_TOPO_PINS(7)

// {6e5a0000-0000-4000-8000-000000000008}
static const GUID EzmVirtualName8 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08 } };
EZM_TOPO_PINS(8)

//=============================================================================
// EZM Virtual Mic 1..8
//=============================================================================
#include "micarraytopo.h"
#include "micarray1toptable.h"

static PCPROPERTY_ITEM EzmMicPropertiesTopoFilter[] =
{
    { &KSPROPSETID_Jack, KSPROPERTY_JACK_DESCRIPTION, KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_BASICSUPPORT, PropertyHandler_MicArrayTopoFilter },
    { &KSPROPSETID_Jack, KSPROPERTY_JACK_DESCRIPTION2, KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_BASICSUPPORT, PropertyHandler_MicArrayTopoFilter },
};
DEFINE_PCAUTOMATION_TABLE_PROP(AutomationEzmMicTopoFilter, EzmMicPropertiesTopoFilter);

static PCCONNECTION_DESCRIPTOR EzmMicTopoConnections[] =
{
    //  FromNode,       FromPin,                  ToNode,         ToPin
    {   PCFILTER_NODE,  KSPIN_TOPO_MIC_ELEMENTS,  PCFILTER_NODE,  KSPIN_TOPO_BRIDGE }
};

#define EZM_MIC_TOPO_PINS(n)                                                              \
static PCPIN_DESCRIPTOR EzmMicTopoPins##n[] =                                             \
{                                                                                         \
  { 0, 0, 0, NULL, { 0, NULL, 0, NULL,                                                    \
      SIZEOF_ARRAY(MicArray1TopoPinDataRangePointersBridge), MicArray1TopoPinDataRangePointersBridge, \
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MICROPHONE, &EzmMicName##n, 0 } }, \
  { 0, 0, 0, NULL, { 0, NULL, 0, NULL,                                                    \
      SIZEOF_ARRAY(MicArray1TopoPinDataRangePointersBridge), MicArray1TopoPinDataRangePointersBridge, \
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } }        \
};                                                                                        \
static PCFILTER_DESCRIPTOR EzmMicTopoFilterDescriptor##n =                                \
{                                                                                         \
  0, &AutomationEzmMicTopoFilter, sizeof(PCPIN_DESCRIPTOR),                               \
  SIZEOF_ARRAY(EzmMicTopoPins##n), EzmMicTopoPins##n,                                     \
  sizeof(PCNODE_DESCRIPTOR), 0, NULL,                                                     \
  SIZEOF_ARRAY(EzmMicTopoConnections), EzmMicTopoConnections, 0, NULL                     \
};

// {6e5a0000-0000-4000-8000-000000000101}
static const GUID EzmMicName1 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01 } };
EZM_MIC_TOPO_PINS(1)

// {6e5a0000-0000-4000-8000-000000000102}
static const GUID EzmMicName2 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02 } };
EZM_MIC_TOPO_PINS(2)

// {6e5a0000-0000-4000-8000-000000000103}
static const GUID EzmMicName3 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x03 } };
EZM_MIC_TOPO_PINS(3)

// {6e5a0000-0000-4000-8000-000000000104}
static const GUID EzmMicName4 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x04 } };
EZM_MIC_TOPO_PINS(4)

// {6e5a0000-0000-4000-8000-000000000105}
static const GUID EzmMicName5 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x05 } };
EZM_MIC_TOPO_PINS(5)

// {6e5a0000-0000-4000-8000-000000000106}
static const GUID EzmMicName6 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x06 } };
EZM_MIC_TOPO_PINS(6)

// {6e5a0000-0000-4000-8000-000000000107}
static const GUID EzmMicName7 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x07 } };
EZM_MIC_TOPO_PINS(7)

// {6e5a0000-0000-4000-8000-000000000108}
static const GUID EzmMicName8 = { 0x6e5a0000, 0x0000, 0x4000, { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x08 } };
EZM_MIC_TOPO_PINS(8)

#endif // _EZM_TOPTABLES_H_
