/*++
EZM Virtual Audio (MS-PL, derived from Microsoft's Simple Audio Sample).
See ezmsharedmemory.h.
--*/
#pragma warning (disable : 4127)

#include <ntifs.h> // SeExports, RtlCreateAcl, RtlAddAccessAllowedAce (before portcls/wdm)
#include "definitions.h"
#include "ezmsharedmemory.h"

#define EZM_POOLTAG 'MZMV'
#define EZM_MIC_BLOCK_ALIGN (EZM_MIC_CHANNELS * 4) // stereo, 32-bit

// A named section, locked and mapped into system space.
typedef struct EZM_SECTION
{
    HANDLE handle;
    PVOID object;
    PVOID view;
    PMDL mdl;
    PVOID system; // usable at DISPATCH_LEVEL
} EZM_SECTION;

// The sections and the pointers the audio path uses. A pointer is published (release)
// only once its section is fully initialised, and read (acquire) once per call by the
// DISPATCH_LEVEL users; NULL means "no section (yet)": render keeps working without
// publishing, mics deliver silence. Once set, a pointer stays valid until EzmSharedCleanup,
// which runs only at driver unload (see there).
static EZM_SECTION g_EzmSection = {};
static EZM_SHARED* volatile g_EzmShared = NULL;
static EZM_SECTION g_MicSection = {};
static EZM_MIC_SHARED* volatile g_EzmMic = NULL;

// Creation. \BaseNamedObjects does not exist yet when Windows starts this root-enumerated
// device during boot (ZwCreateSection: STATUS_OBJECT_PATH_NOT_FOUND), so StartDevice never
// depends on it: what fails there is retried every second by a system thread, and once
// more when a stream is created.
// - g_EzmLock serialises creation, cleanup and the counts. PASSIVE_LEVEL: a
//   synchronization event, not a fast mutex, because ZwCreateSection and the mapping
//   need PASSIVE_LEVEL.
// - g_RetryControl serialises starting and stopping the thread; the thread itself only
//   takes g_EzmLock, so stopping it (which waits for it) never deadlocks.
static KEVENT g_EzmLock;
static KEVENT g_RetryControl;
static KEVENT g_RetryStop;           // notification: set to make the thread exit
static PKTHREAD g_RetryThread = NULL; // under g_RetryControl
static ULONG g_EndpointCount = 0;     // these four under g_EzmLock
static ULONG g_MicCount = 0;
static BOOLEAN g_WantRender = FALSE;  // EzmSharedInitialize ran: the section is wanted
static BOOLEAN g_WantMic = FALSE;

// The driver's own state per mic, in kernel memory. EZM can write anything into the mic
// section, so nothing the driver relies on lives there.
typedef struct EZM_MIC_PRIVATE
{
    LONGLONG readFrames; // frames handed to Windows since the stream started
    LONGLONG stampQpc;
    LONG seq;            // even: the published fields are consistent
    ULONG startCount;
    LONG active;
} EZM_MIC_PRIVATE;
static EZM_MIC_PRIVATE g_MicPrivate[EZM_MAX_MICS] = {};

// The same for the render endpoints: the render section is read-only for everyone but
// SYSTEM, but should someone have created a section under that name before the driver
// (OPENIF keeps its owner's DACL), its contents could be anything. So the driver never
// reads back what it publishes there either.
typedef struct EZM_RENDER_PRIVATE
{
    LONGLONG writeFrames; // frames copied to the ring since the driver started
    ULONG blockAlign;     // the current stream's, 0: not published
} EZM_RENDER_PRIVATE;
static EZM_RENDER_PRIVATE g_RenderPrivate[EZM_MAX_ENDPOINTS] = {};

#pragma code_seg("PAGE")
static VOID EzmSectionClose(_Inout_ EZM_SECTION* s)
{
    PAGED_CODE();
    s->system = NULL;
    if (s->mdl != NULL)
    {
        MmUnlockPages(s->mdl);
        IoFreeMdl(s->mdl);
        s->mdl = NULL;
    }
    if (s->view != NULL)
    {
        MmUnmapViewInSystemSpace(s->view);
        s->view = NULL;
    }
    if (s->object != NULL)
    {
        ObDereferenceObject(s->object);
        s->object = NULL;
    }
    if (s->handle != NULL)
    {
        ZwClose(s->handle);
        s->handle = NULL;
    }
}

// SYSTEM gets full access, everyone else `worldAccess` (EZM runs as the logged-on user).
// On success s->system points at `size` zeroed, locked bytes.
#pragma code_seg("PAGE")
static NTSTATUS EzmSectionCreate(_Inout_ EZM_SECTION* s, _In_ PCWSTR kernelName, _In_ SIZE_T size, _In_ ACCESS_MASK worldAccess)
{
    PAGED_CODE();
    PSID system = SeExports->SeLocalSystemSid, world = SeExports->SeWorldSid;
    ULONG aclSize = sizeof(ACL) + 2 * (sizeof(ACCESS_ALLOWED_ACE) - sizeof(ULONG)) + RtlLengthSid(system) + RtlLengthSid(world);
    PACL acl = (PACL)ExAllocatePool2(POOL_FLAG_PAGED, aclSize, EZM_POOLTAG);
    if (acl == NULL) return STATUS_INSUFFICIENT_RESOURCES;

    NTSTATUS status;
    SECURITY_DESCRIPTOR sd;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    LARGE_INTEGER sectionSize;
    SIZE_T viewSize = 0;
    RtlInitUnicodeString(&name, kernelName);

    status = RtlCreateAcl(acl, aclSize, ACL_REVISION);
    if (!NT_SUCCESS(status)) goto Done;
    status = RtlAddAccessAllowedAce(acl, ACL_REVISION, SECTION_ALL_ACCESS, system);
    if (!NT_SUCCESS(status)) goto Done;
    status = RtlAddAccessAllowedAce(acl, ACL_REVISION, worldAccess, world);
    if (!NT_SUCCESS(status)) goto Done;
    status = RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    if (!NT_SUCCESS(status)) goto Done;
    status = RtlSetDaclSecurityDescriptor(&sd, TRUE, acl, FALSE);
    if (!NT_SUCCESS(status)) goto Done;

    // OPENIF: EZM may still hold the section from before a driver restart.
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_OPENIF, NULL, &sd);
    sectionSize.QuadPart = (LONGLONG)size;
    status = ZwCreateSection(&s->handle, SECTION_ALL_ACCESS, &attributes, &sectionSize, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(status)) goto Done;

    status = ObReferenceObjectByHandle(s->handle, SECTION_MAP_READ | SECTION_MAP_WRITE, NULL, KernelMode, &s->object, NULL);
    if (!NT_SUCCESS(status)) goto Done;
    status = MmMapViewInSystemSpace(s->object, &s->view, &viewSize);
    if (!NT_SUCCESS(status)) goto Done;
    // A section someone else created under this name may be smaller: never lock past its end.
    if (viewSize < size) { status = STATUS_INVALID_VIEW_SIZE; goto Done; }

    // Lock the pages: the position timer touches them at DISPATCH_LEVEL, where a page
    // fault is fatal.
    s->mdl = IoAllocateMdl(s->view, (ULONG)size, FALSE, FALSE, NULL);
    if (s->mdl == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; goto Done; }
    __try
    {
        MmProbeAndLockPages(s->mdl, KernelMode, IoWriteAccess);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        IoFreeMdl(s->mdl);
        s->mdl = NULL;
        status = GetExceptionCode();
        goto Done;
    }
    s->system = MmGetSystemAddressForMdlSafe(s->mdl, NormalPagePriority | MdlMappingNoExecute);
    if (s->system == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; goto Done; }
    RtlZeroMemory(s->system, size);

Done:
    ExFreePoolWithTag(acl, EZM_POOLTAG); // the section keeps its own copy of the descriptor
    if (!NT_SUCCESS(status)) EzmSectionClose(s);
    return status;
}

#pragma code_seg("PAGE")
static VOID EzmLock()
{
    PAGED_CODE();
    KeWaitForSingleObject(&g_EzmLock, Executive, KernelMode, FALSE, NULL);
}

#pragma code_seg("PAGE")
static VOID EzmUnlock()
{
    PAGED_CODE();
    KeSetEvent(&g_EzmLock, IO_NO_INCREMENT, FALSE);
}

// Under g_EzmLock. Creates the render section if it is wanted and missing.
#pragma code_seg("PAGE")
static NTSTATUS EzmCreateRenderLocked()
{
    PAGED_CODE();
    if (g_EzmShared != NULL || !g_WantRender) return STATUS_SUCCESS;

    NTSTATUS status = EzmSectionCreate(&g_EzmSection, EZM_SHARED_NAME_KERNEL, sizeof(EZM_SHARED), SECTION_MAP_READ | SECTION_QUERY);
    if (!NT_SUCCESS(status)) return status;
    EZM_SHARED* shared = (EZM_SHARED*)g_EzmSection.system;
    // No DISPATCH_LEVEL user touches g_RenderPrivate before it sees the pointer below.
    RtlZeroMemory(g_RenderPrivate, sizeof(g_RenderPrivate));

    LARGE_INTEGER frequency;
    KeQueryPerformanceCounter(&frequency);
    shared->version = EZM_SHARED_VERSION;
    shared->endpointCount = g_EndpointCount;
    shared->ringFrames = EZM_RING_FRAMES;
    shared->qpcFrequency = frequency.QuadPart;
    for (ULONG e = 0; e < EZM_MAX_ENDPOINTS; ++e) shared->endpoints[e].periodFrames = EZM_PERIOD_FRAMES;
    KeMemoryBarrier();
    shared->magic = EZM_SHARED_MAGIC; // last: readers check it
    // Publish: a full barrier, so every store above is visible before the pointer is.
    InterlockedExchangePointer((PVOID volatile*)&g_EzmShared, shared);
    return STATUS_SUCCESS;
}

// Under g_EzmLock. Creates the mic section if it is wanted and missing.
#pragma code_seg("PAGE")
static NTSTATUS EzmCreateMicLocked()
{
    PAGED_CODE();
    if (g_EzmMic != NULL || !g_WantMic) return STATUS_SUCCESS;

    // Everyone may map it for writing: EZM, running as the logged-on user, is the writer.
    NTSTATUS status = EzmSectionCreate(&g_MicSection, EZM_MIC_NAME_KERNEL, sizeof(EZM_MIC_SHARED),
                                       SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY);
    if (!NT_SUCCESS(status)) return status;
    EZM_MIC_SHARED* mic = (EZM_MIC_SHARED*)g_MicSection.system;
    // No DISPATCH_LEVEL user touches g_MicPrivate before it sees the pointer below.
    RtlZeroMemory(g_MicPrivate, sizeof(g_MicPrivate));

    LARGE_INTEGER frequency;
    KeQueryPerformanceCounter(&frequency);
    mic->version = EZM_MIC_VERSION;
    mic->micCount = g_MicCount;
    mic->ringFrames = EZM_MIC_RING_FRAMES;
    mic->qpcFrequency = frequency.QuadPart;
    for (ULONG m = 0; m < EZM_MAX_MICS; ++m) mic->mics[m].periodFrames = EZM_PERIOD_FRAMES;
    KeMemoryBarrier();
    mic->magic = EZM_MIC_MAGIC; // last: EZM checks it
    InterlockedExchangePointer((PVOID volatile*)&g_EzmMic, mic);
    return STATUS_SUCCESS;
}

// Under g_EzmLock. TRUE when every wanted section exists.
#pragma code_seg("PAGE")
static BOOLEAN EzmCreateAllLocked()
{
    PAGED_CODE();
    NTSTATUS render = EzmCreateRenderLocked();
    NTSTATUS mic = EzmCreateMicLocked();
    if (!NT_SUCCESS(render)) { DPF(D_TERSE, ("[EZM] render section not created yet, 0x%x", render)); }
    if (!NT_SUCCESS(mic)) { DPF(D_TERSE, ("[EZM] mic section not created yet, 0x%x", mic)); }
    return NT_SUCCESS(render) && NT_SUCCESS(mic);
}

#pragma code_seg("PAGE")
static VOID EzmRetryThread(_In_ PVOID context)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(context);
    for (ULONG attempt = 0;; ++attempt)
    {
        // Every second for the first two minutes (at boot it succeeds within a second or
        // two); then every 30 s, for a failure that is not about boot (e.g. a section of
        // the wrong size squatting the name).
        LARGE_INTEGER interval;
        interval.QuadPart = (attempt < 120 ? -10LL : -300LL) * 1000 * 1000; // relative
        if (KeWaitForSingleObject(&g_RetryStop, Executive, KernelMode, FALSE, &interval) == STATUS_SUCCESS) break;
        EzmLock();
        BOOLEAN done = EzmCreateAllLocked();
        EzmUnlock();
        if (done)
        {
            DPF(D_TERSE, ("[EZM] shared memory created"));
            break;
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// Starts the retry thread unless it already runs (or ran: it exits by itself once every
// section exists; EzmSharedStopRetry reaps it).
#pragma code_seg("PAGE")
static VOID EzmStartRetry()
{
    PAGED_CODE();
    KeWaitForSingleObject(&g_RetryControl, Executive, KernelMode, FALSE, NULL);
    if (g_RetryThread != NULL)
    {
        // A thread that already finished (everything wanted then existed) is reaped, so a
        // section wanted since gets a new one.
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        if (KeWaitForSingleObject(g_RetryThread, Executive, KernelMode, FALSE, &zero) == STATUS_SUCCESS)
        {
            ObDereferenceObject(g_RetryThread);
            g_RetryThread = NULL;
        }
    }
    if (g_RetryThread == NULL)
    {
        HANDLE handle = NULL;
        OBJECT_ATTRIBUTES attributes;
        InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        KeClearEvent(&g_RetryStop);
        NTSTATUS status = PsCreateSystemThread(&handle, THREAD_ALL_ACCESS, &attributes, NULL, NULL, EzmRetryThread, NULL);
        if (NT_SUCCESS(status))
        {
            PVOID thread = NULL;
            status = ObReferenceObjectByHandle(handle, SYNCHRONIZE, *PsThreadType, KernelMode, &thread, NULL);
            if (NT_SUCCESS(status))
            {
                g_RetryThread = (PKTHREAD)thread;
            }
            else
            {
                // Cannot happen for a handle we just got with THREAD_ALL_ACCESS; should it,
                // the thread must not outlive the driver unwaited: stop it through the handle.
                KeSetEvent(&g_RetryStop, IO_NO_INCREMENT, FALSE);
                ZwWaitForSingleObject(handle, FALSE, NULL);
            }
            ZwClose(handle);
        }
        if (!NT_SUCCESS(status))
        {
            // No retry: the next stream creation tries again (EzmSharedEnsure).
            DPF(D_ERROR, ("[EZM] retry thread not started, 0x%x", status));
        }
    }
    KeSetEvent(&g_RetryControl, IO_NO_INCREMENT, FALSE);
}

#pragma code_seg("INIT")
VOID EzmSharedDriverInit()
{
    KeInitializeEvent(&g_EzmLock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&g_RetryControl, SynchronizationEvent, TRUE);
    KeInitializeEvent(&g_RetryStop, NotificationEvent, FALSE);
}

#pragma code_seg("PAGE")
VOID EzmSharedInitialize(_In_ ULONG endpointCount)
{
    PAGED_CODE();
    EzmLock();
    g_EndpointCount = endpointCount;
    g_WantRender = TRUE;
    EZM_SHARED* shared = g_EzmShared;
    if (shared != NULL) shared->endpointCount = endpointCount;
    BOOLEAN done = EzmCreateAllLocked();
    EzmUnlock();
    if (!done) EzmStartRetry();
}

#pragma code_seg("PAGE")
VOID EzmMicInitialize(_In_ ULONG micCount)
{
    PAGED_CODE();
    EzmLock();
    g_MicCount = micCount;
    g_WantMic = TRUE;
    EZM_MIC_SHARED* mic = g_EzmMic;
    if (mic != NULL) mic->micCount = micCount;
    BOOLEAN done = EzmCreateAllLocked();
    EzmUnlock();
    if (!done) EzmStartRetry();
}

#pragma code_seg("PAGE")
VOID EzmSharedEnsure()
{
    PAGED_CODE();
    EzmLock();
    EzmCreateAllLocked(); // usually both exist: two pointer checks
    EzmUnlock();
}

#pragma code_seg("PAGE")
VOID EzmSharedStopRetry()
{
    PAGED_CODE();
    KeWaitForSingleObject(&g_RetryControl, Executive, KernelMode, FALSE, NULL);
    PKTHREAD thread = g_RetryThread;
    g_RetryThread = NULL;
    if (thread != NULL)
    {
        KeSetEvent(&g_RetryStop, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(thread, Executive, KernelMode, FALSE, NULL); // also when it already exited
        ObDereferenceObject(thread);
    }
    KeSetEvent(&g_RetryControl, IO_NO_INCREMENT, FALSE);
}

// Only from DriverUnload, after EzmSharedStopRetry (so nothing creates a section any
// more). By then PnP has removed the device and PortCls has destroyed every stream; each
// stream's destructor deletes its timer (ExDeleteTimer, waiting for a running callback)
// and flushes queued DPCs, and pause/stop cancel the timer and flush likewise. So no
// DISPATCH_LEVEL user is left that could still hold one of the pointers cleared here.
#pragma code_seg("PAGE")
VOID EzmSharedCleanup()
{
    PAGED_CODE();
    EzmLock();
    EZM_SHARED* shared = (EZM_SHARED*)InterlockedExchangePointer((PVOID volatile*)&g_EzmShared, NULL);
    if (shared != NULL) shared->magic = 0;
    EzmSectionClose(&g_EzmSection);
    EZM_MIC_SHARED* mic = (EZM_MIC_SHARED*)InterlockedExchangePointer((PVOID volatile*)&g_EzmMic, NULL);
    if (mic != NULL) mic->magic = 0;
    EzmSectionClose(&g_MicSection);
    g_WantRender = FALSE;
    g_WantMic = FALSE;
    EzmUnlock();
}

//=============================================================================
// Render endpoints
//=============================================================================

// Any IRQL. The published section, or NULL while there is none (yet).
#pragma code_seg()
static EZM_SHARED* EzmSharedGet()
{
    return (EZM_SHARED*)ReadPointerAcquire((PVOID volatile*)&g_EzmShared);
}

#pragma code_seg()
static EZM_MIC_SHARED* EzmMicGet()
{
    return (EZM_MIC_SHARED*)ReadPointerAcquire((PVOID volatile*)&g_EzmMic);
}

#pragma code_seg()
static EZM_ENDPOINT_STATE* EzmState(_In_opt_ EZM_SHARED* shared, _In_ LONG endpoint)
{
    if (shared == NULL || endpoint < 0 || endpoint >= EZM_MAX_ENDPOINTS) return NULL;
    return &shared->endpoints[endpoint];
}

#pragma code_seg()
VOID EzmSharedSetFormat(_In_ LONG endpoint, _In_ const WAVEFORMATEX* format)
{
    // No section (yet): this stream is not published (its writes are skipped: blockAlign
    // stays 0); the next stream is.
    EZM_ENDPOINT_STATE* st = EzmState(EzmSharedGet(), endpoint);
    if (st == NULL || format == NULL) return;

    unsigned int tag = EZM_FORMAT_PCM;
    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
    {
        tag = EZM_FORMAT_FLOAT;
    }
    else if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
    {
        const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)format;
        if (IsEqualGUIDAligned(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) tag = EZM_FORMAT_FLOAT;
    }

    const ULONG block = (format->nBlockAlign > 0 && format->nBlockAlign <= EZM_MAX_BLOCK_ALIGN) ? format->nBlockAlign : 0; // 0: not published
    g_RenderPrivate[endpoint].blockAlign = block;
    InterlockedIncrement(&st->seq); // odd: changing
    KeMemoryBarrier();
    st->formatTag = tag;
    st->bitsPerSample = format->wBitsPerSample;
    st->channels = format->nChannels;
    st->blockAlign = block;
    st->sampleRate = format->nSamplesPerSec;
    KeMemoryBarrier();
    InterlockedIncrement(&st->seq); // even: consistent
}

#pragma code_seg()
VOID EzmSharedSetActive(_In_ LONG endpoint, _In_ BOOLEAN active)
{
    EZM_ENDPOINT_STATE* st = EzmState(EzmSharedGet(), endpoint);
    if (st != NULL) InterlockedExchange(&st->active, active ? 1 : 0);
}

#pragma code_seg()
VOID EzmSharedWrite(_In_ LONG endpoint, _In_reads_bytes_(bufferSize) const BYTE* buffer, _In_ ULONG bufferSize,
                    _In_ ULONG offset, _In_ ULONG bytes, _In_ LONGLONG qpc)
{
    EZM_SHARED* shared = EzmSharedGet();
    EZM_ENDPOINT_STATE* st = EzmState(shared, endpoint);
    if (st == NULL || buffer == NULL || bufferSize == 0) return;
    EZM_RENDER_PRIVATE* p = &g_RenderPrivate[endpoint];
    const ULONG block = p->blockAlign; // ours, 1..EZM_MAX_BLOCK_ALIGN (0: stream older than the section)
    if (block == 0) return;

    const ULONG frames = bytes / block; // the DMA position moves in whole frames (48 per ms)
    if (frames == 0) return;            // no new audio: the stamp of the last frames stays valid
    const LONGLONG start = p->writeFrames; // >= 0, ours
    unsigned char* ring = shared->rings[endpoint];
    const ULONG ringBytes = EZM_RING_FRAMES * block;

    ULONG src = offset % bufferSize;
    ULONG dst = (ULONG)((start % EZM_RING_FRAMES) * block);
    ULONG remaining = frames * block;
    while (remaining > 0)
    {
        // Largest run that wraps neither the DMA buffer nor the ring.
        ULONG run = min(remaining, min(bufferSize - src, ringBytes - dst));
        RtlCopyMemory(ring + dst, buffer + src, run);
        src = (src + run) % bufferSize;
        dst = (dst + run) % ringBytes;
        remaining -= run;
    }

    p->writeFrames = start + frames;
    InterlockedIncrement(&st->seq); // odd: changing
    KeMemoryBarrier();
    st->writeFrames = p->writeFrames;
    st->stampQpc = qpc;
    KeMemoryBarrier();
    InterlockedIncrement(&st->seq); // even: consistent
}

//=============================================================================
// Capture endpoints (EZM Virtual Mic n)
//
// The mic section is writable by user mode. Rules for every access below:
// - Only the driver's private state (g_MicPrivate) and constants decide sizes, indexes
//   and loop bounds.
// - The fields the driver publishes are only ever written, never read back.
// - From the section the driver reads EZM's writeFrames (once per call, into a local, and
//   only compares it) and audio bytes at ring offsets it computes from its own position.
//=============================================================================

#pragma code_seg()
static VOID EzmMicPublish(_In_ EZM_MIC_SHARED* shared, _In_ LONG mic)
{
    // Callers checked shared and mic. Single writer per mic: the stream's position lock
    // (or its state change, while the timer is stopped) serialises the calls.
    EZM_MIC_PRIVATE* p = &g_MicPrivate[mic];
    EZM_MIC_STATE* st = &shared->mics[mic];
    InterlockedExchange(&st->seq, p->seq + 1); // odd: changing (full barrier)
    st->active = p->active;
    st->readFrames = p->readFrames;
    st->stampQpc = p->stampQpc;
    st->periodFrames = EZM_PERIOD_FRAMES;
    st->startCount = p->startCount;
    p->seq += 2;
    InterlockedExchange(&st->seq, p->seq); // even: consistent
}

// The mic section if there is one and `mic` is valid, else NULL. Without a section (yet)
// a mic is silent. A stream that started before the section appeared stays silent until
// the next stream: its state reads inactive, so EZM writes nothing for it.
#pragma code_seg()
static EZM_MIC_SHARED* EzmMicValid(_In_ LONG mic)
{
    return (mic >= 0 && mic < EZM_MAX_MICS) ? EzmMicGet() : NULL;
}

#pragma code_seg()
VOID EzmMicStart(_In_ LONG mic, _In_ LONGLONG qpc)
{
    EZM_MIC_SHARED* shared = EzmMicValid(mic);
    if (shared == NULL) return;
    EZM_MIC_PRIVATE* p = &g_MicPrivate[mic];
    p->readFrames = 0;
    p->stampQpc = qpc;
    p->startCount += 1;
    p->active = 1;
    // Nothing EZM wrote for an earlier stream counts for this one: frames 0.. are unwritten
    // until EZM, which notices the new startCount, writes them afresh.
    InterlockedExchange64((volatile LONG64*)&shared->mics[mic].writeFrames, 0);
    EzmMicPublish(shared, mic);
}

#pragma code_seg()
VOID EzmMicSetActive(_In_ LONG mic, _In_ BOOLEAN active, _In_ LONGLONG qpc)
{
    EZM_MIC_SHARED* shared = EzmMicValid(mic);
    if (shared == NULL) return;
    EZM_MIC_PRIVATE* p = &g_MicPrivate[mic];
    p->active = active ? 1 : 0;
    if (active)
    {
        // Resuming from pause: the position continues from now. A new start for EZM, which
        // re-anchors its estimate of our position on it.
        p->stampQpc = qpc;
        p->startCount += 1;
    }
    EzmMicPublish(shared, mic);
}

#pragma code_seg()
static VOID EzmZeroCyclic(_Out_writes_bytes_(bufferSize) BYTE* buffer, _In_ ULONG bufferSize, _In_ ULONG dst, _In_ ULONG bytes)
{
    while (bytes > 0)
    {
        ULONG run = min(bytes, bufferSize - dst);
        RtlZeroMemory(buffer + dst, run);
        dst = (dst + run) % bufferSize;
        bytes -= run;
    }
}

#pragma code_seg()
VOID EzmMicRead(_In_ LONG mic, _Out_writes_bytes_(bufferSize) BYTE* buffer, _In_ ULONG bufferSize,
                _In_ ULONG offset, _In_ ULONG bytes, _In_ ULONG blockAlign, _In_ LONGLONG qpc)
{
    if (buffer == NULL || bufferSize == 0 || bytes == 0) return;
    ULONG dst = offset % bufferSize;
    EZM_MIC_SHARED* shared = EzmMicValid(mic);
    if (shared == NULL || blockAlign != EZM_MIC_BLOCK_ALIGN)
    {
        EzmZeroCyclic(buffer, bufferSize, dst, bytes);
        return;
    }

    EZM_MIC_PRIVATE* p = &g_MicPrivate[mic];
    const ULONG frames = bytes / EZM_MIC_BLOCK_ALIGN; // the DMA position moves in whole frames (48 per ms)

    // EZM's progress: read once, used only in comparisons with our own position.
    const LONGLONG written = ReadAcquire64((volatile LONG64*)&shared->mics[mic].writeFrames);
    const ezm_i32* ring = shared->rings[mic];

    for (ULONG i = 0; i < frames; ++i)
    {
        const LONGLONG frame = p->readFrames + (LONGLONG)i; // >= 0, ours
        BYTE sample[EZM_MIC_BLOCK_ALIGN];
        // Written by EZM and not yet overwritten by a later lap of the ring? (No overflow:
        // frame >= 0, so written - frame cannot exceed the range when written > frame. The
        // oldest slot, frame written - ringFrames, is the one EZM may be rewriting now.)
        if (written > frame && written - frame < EZM_MIC_RING_FRAMES)
        {
            RtlCopyMemory(sample, ring + (ULONG)(frame & (EZM_MIC_RING_FRAMES - 1)) * EZM_MIC_CHANNELS, EZM_MIC_BLOCK_ALIGN);
        }
        else
        {
            RtlZeroMemory(sample, EZM_MIC_BLOCK_ALIGN); // not written yet, or too old: silence
        }

        if (bufferSize - dst >= EZM_MIC_BLOCK_ALIGN)
        {
            RtlCopyMemory(buffer + dst, sample, EZM_MIC_BLOCK_ALIGN);
            dst += EZM_MIC_BLOCK_ALIGN;
            if (dst == bufferSize) dst = 0;
        }
        else
        {
            for (ULONG b = 0; b < EZM_MIC_BLOCK_ALIGN; ++b)
            {
                buffer[dst] = sample[b];
                dst = (dst + 1) % bufferSize;
            }
        }
    }
    // A partial frame (never expected: the rate is whole frames per millisecond) is silence.
    EzmZeroCyclic(buffer, bufferSize, dst, bytes - frames * EZM_MIC_BLOCK_ALIGN);

    if (frames == 0) return; // nothing new: the last stamp stays valid
    p->readFrames += frames;
    p->stampQpc = qpc;
    EzmMicPublish(shared, mic);
}

//=============================================================================
// Registry
//=============================================================================

#pragma code_seg("PAGE")
static ULONG EzmReadDeviceDword(_In_ PDEVICE_OBJECT functionalDeviceObject, _In_ PCWSTR valueName, _In_ ULONG fallback,
                                _In_ ULONG minimum, _In_ ULONG maximum)
{
    PAGED_CODE();
    ULONG value = fallback;
    PDEVICE_OBJECT pdo = NULL;
    HANDLE key = NULL;
    if (NT_SUCCESS(PcGetPhysicalDeviceObject(functionalDeviceObject, &pdo)) &&
        NT_SUCCESS(IoOpenDeviceRegistryKey(pdo, PLUGPLAY_REGKEY_DEVICE, KEY_READ, &key)))
    {
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, valueName);
        UCHAR data[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
        ULONG resultLength = 0;
        PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)data;
        if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, info, sizeof(data), &resultLength)) &&
            info->Type == REG_DWORD && info->DataLength == sizeof(ULONG))
        {
            value = *(ULONG*)info->Data;
        }
        ZwClose(key);
    }
    if (value < minimum) value = minimum;
    if (value > maximum) value = maximum;
    return value;
}

#pragma code_seg("PAGE")
ULONG EzmReadEndpointCount(_In_ PDEVICE_OBJECT functionalDeviceObject)
{
    PAGED_CODE();
    return EzmReadDeviceDword(functionalDeviceObject, L"EndpointCount", 2, 1, EZM_MAX_ENDPOINTS);
}

#pragma code_seg("PAGE")
ULONG EzmReadMicCount(_In_ PDEVICE_OBJECT functionalDeviceObject)
{
    PAGED_CODE();
    return EzmReadDeviceDword(functionalDeviceObject, L"MicCount", 1, 0, EZM_MAX_MICS);
}
