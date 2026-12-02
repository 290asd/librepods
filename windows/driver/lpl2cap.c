/*
 * LibrePods L2CAP bridge driver (KMDF Bluetooth profile driver).
 *
 * Opens outgoing L2CAP channels through bthport's BRB interface and exposes
 * them to user mode as file handles. See lpl2cap_public.h for the contract.
 *
 * The driver is bound to the PDO that BTHENUM creates for a local service
 * registered with BluetoothSetLocalServiceInfo() (see windows/setup), so it
 * is loaded once per radio and can reach any paired device.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <bthdef.h>
#include <bthguid.h>
#include <bthioctl.h>
#include <sdpnode.h>
#include <bthddi.h>
#include <bthsdpddi.h>
#include <bthsdpdef.h>

#include "lpl2cap_public.h"

#define LP_POOL_TAG        'PL2L'
#define LP_RING_SIZE       32
#define LP_DEFAULT_TIMEOUT 10000   /* ms, channel open */
#define LP_WRITE_TIMEOUT   5000    /* ms */

#define LP_LOG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "lpl2cap: " fmt "\n", __VA_ARGS__)

typedef struct _LP_PACKET {
    ULONG Length;
    UCHAR Data[LPL2CAP_MAX_SDU];
} LP_PACKET, *PLP_PACKET;

typedef struct _DEVICE_CONTEXT {
    WDFDEVICE                      Device;
    WDFIOTARGET                    IoTarget;
    WDFQUEUE                       ReadQueue;   /* manual, pending ReadFile()s */
    BTH_PROFILE_DRIVER_INTERFACE   Profile;
    BOOLEAN                        ProfileValid;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

typedef struct _FILE_CONTEXT {
    WDFFILEOBJECT          FileObject;
    PDEVICE_CONTEXT        Dev;
    WDFSPINLOCK            Lock;

    /* channel state */
    BOOLEAN                ChannelOpen;     /* handle valid, must be closed */
    volatile LONG          Connected;       /* remote still there */
    BTH_ADDR               BtAddress;
    L2CAP_CHANNEL_HANDLE   ChannelHandle;
    struct _BRB_L2CA_OPEN_CHANNEL OpenBrb;

    /* continuous reader */
    WDFREQUEST             ReaderRequest;
    WDFMEMORY              ReaderBrbMemory;
    struct _BRB_L2CA_ACL_TRANSFER ReaderBrb;
    UCHAR                  ReaderBuffer[LPL2CAP_MAX_SDU];
    BOOLEAN                ReaderActive;
    volatile LONG          Stopping;
    KEVENT                 ReaderStopped;

    /* received SDUs not yet read by user mode */
    WDFMEMORY              RingMemory;
    PLP_PACKET             Ring;
    ULONG                  RingHead;
    ULONG                  RingCount;
} FILE_CONTEXT, *PFILE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FILE_CONTEXT, GetFileContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD LpEvtDeviceAdd;
EVT_WDF_DEVICE_FILE_CREATE LpEvtFileCreate;
EVT_WDF_FILE_CLEANUP LpEvtFileCleanup;
EVT_WDF_IO_QUEUE_IO_READ LpEvtIoRead;
EVT_WDF_IO_QUEUE_IO_WRITE LpEvtIoWrite;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL LpEvtIoDeviceControl;
EVT_WDF_REQUEST_COMPLETION_ROUTINE LpReaderCompletion;

static VOID LpIndicationCallback(
    _In_ PVOID Context,
    _In_ INDICATION_CODE Indication,
    _In_ PINDICATION_PARAMETERS Parameters);

/* ------------------------------------------------------------------------ */

static NTSTATUS
LpSendBrbSync(_In_ PDEVICE_CONTEXT Dev, _In_ PBRB Brb, _In_ ULONG BrbSize, _In_ ULONG TimeoutMs)
{
    WDF_MEMORY_DESCRIPTOR desc;
    WDF_REQUEST_SEND_OPTIONS options;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, Brb, BrbSize);
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, 0);
    if (TimeoutMs != 0) {
        WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(TimeoutMs));
    }

    return WdfIoTargetSendInternalIoctlOthersSynchronously(
        Dev->IoTarget, NULL, IOCTL_INTERNAL_BTH_SUBMIT_BRB,
        &desc, NULL, NULL, &options, NULL);
}

/* Completes queued reads for this file with Status. IRQL <= DISPATCH_LEVEL. */
static VOID
LpFailPendingReads(_In_ PFILE_CONTEXT Ctx, _In_ NTSTATUS Status)
{
    WDFREQUEST request;

    while (NT_SUCCESS(WdfIoQueueRetrieveRequestByFileObject(
               Ctx->Dev->ReadQueue, Ctx->FileObject, &request))) {
        WdfRequestComplete(request, Status);
    }
}

static VOID
LpCompleteReadWithData(_In_ WDFREQUEST Request, _In_reads_bytes_(Length) const UCHAR *Data, _In_ ULONG Length)
{
    PVOID out;
    size_t outLen;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request, 1, &out, &outLen);

    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (Length > outLen) {
        Length = (ULONG)outLen;   /* truncated; user mode reads LPL2CAP_MAX_SDU */
    }
    RtlCopyMemory(out, Data, Length);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, Length);
}

static NTSTATUS
LpSubmitReader(_In_ PFILE_CONTEXT Ctx)
{
    PDEVICE_CONTEXT dev = Ctx->Dev;
    NTSTATUS status;
    WDF_REQUEST_REUSE_PARAMS reuse;

    WDF_REQUEST_REUSE_PARAMS_INIT(&reuse, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
    status = WdfRequestReuse(Ctx->ReaderRequest, &reuse);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    dev->Profile.BthReuseBrb((PBRB)&Ctx->ReaderBrb, BRB_L2CA_ACL_TRANSFER);
    Ctx->ReaderBrb.BtAddress = Ctx->BtAddress;
    Ctx->ReaderBrb.ChannelHandle = Ctx->ChannelHandle;
    Ctx->ReaderBrb.TransferFlags = ACL_TRANSFER_DIRECTION_IN | ACL_SHORT_TRANSFER_OK;
    Ctx->ReaderBrb.BufferMDL = NULL;
    Ctx->ReaderBrb.Buffer = Ctx->ReaderBuffer;
    Ctx->ReaderBrb.BufferSize = sizeof(Ctx->ReaderBuffer);

    status = WdfIoTargetFormatRequestForInternalIoctlOthers(
        dev->IoTarget, Ctx->ReaderRequest, IOCTL_INTERNAL_BTH_SUBMIT_BRB,
        Ctx->ReaderBrbMemory, NULL, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WdfRequestSetCompletionRoutine(Ctx->ReaderRequest, LpReaderCompletion, Ctx);
    if (!WdfRequestSend(Ctx->ReaderRequest, dev->IoTarget, WDF_NO_SEND_OPTIONS)) {
        return WdfRequestGetStatus(Ctx->ReaderRequest);
    }
    return STATUS_SUCCESS;
}

static VOID
LpReaderStopped(_In_ PFILE_CONTEXT Ctx, _In_ NTSTATUS Reason)
{
    LP_LOG("reader stopped, status 0x%08X", Reason);
    InterlockedExchange(&Ctx->Connected, 0);

    WdfSpinLockAcquire(Ctx->Lock);
    LpFailPendingReads(Ctx, STATUS_DEVICE_NOT_CONNECTED);
    WdfSpinLockRelease(Ctx->Lock);

    KeSetEvent(&Ctx->ReaderStopped, IO_NO_INCREMENT, FALSE);
}

VOID
LpReaderCompletion(
    _In_ WDFREQUEST Request,
    _In_ WDFIOTARGET Target,
    _In_ PWDF_REQUEST_COMPLETION_PARAMS Params,
    _In_ WDFCONTEXT Context)
{
    PFILE_CONTEXT ctx = (PFILE_CONTEXT)Context;
    NTSTATUS status = Params->IoStatus.Status;
    WDFREQUEST pending = NULL;
    ULONG length;

    UNREFERENCED_PARAMETER(Request);
    UNREFERENCED_PARAMETER(Target);

    if (!NT_SUCCESS(status) || ctx->Stopping) {
        LpReaderStopped(ctx, status);
        return;
    }

    length = ctx->ReaderBrb.BufferSize;
    if (length > LPL2CAP_MAX_SDU) {
        length = LPL2CAP_MAX_SDU;
    }

    if (length > 0) {
        WdfSpinLockAcquire(ctx->Lock);
        if (!NT_SUCCESS(WdfIoQueueRetrieveRequestByFileObject(
                ctx->Dev->ReadQueue, ctx->FileObject, &pending))) {
            ULONG slot;
            pending = NULL;
            if (ctx->RingCount == LP_RING_SIZE) {
                /* user mode is not keeping up: drop the oldest SDU */
                ctx->RingHead = (ctx->RingHead + 1) % LP_RING_SIZE;
                ctx->RingCount--;
            }
            slot = (ctx->RingHead + ctx->RingCount) % LP_RING_SIZE;
            ctx->Ring[slot].Length = length;
            RtlCopyMemory(ctx->Ring[slot].Data, ctx->ReaderBuffer, length);
            ctx->RingCount++;
        }
        WdfSpinLockRelease(ctx->Lock);

        if (pending != NULL) {
            LpCompleteReadWithData(pending, ctx->ReaderBuffer, length);
        }
    }

    status = LpSubmitReader(ctx);
    if (!NT_SUCCESS(status)) {
        LpReaderStopped(ctx, status);
    }
}

static VOID
LpIndicationCallback(
    _In_ PVOID Context,
    _In_ INDICATION_CODE Indication,
    _In_ PINDICATION_PARAMETERS Parameters)
{
    PFILE_CONTEXT ctx = (PFILE_CONTEXT)Context;

    UNREFERENCED_PARAMETER(Parameters);

    if (Indication == IndicationRemoteDisconnect) {
        LP_LOG("%s", "remote disconnect");
        InterlockedExchange(&ctx->Connected, 0);
        /* The pending IN transfer fails next, which stops the reader and
           fails queued reads. The channel itself is closed on cleanup. */
    }
}

static VOID
LpCloseChannel(_In_ PFILE_CONTEXT Ctx)
{
    struct _BRB_L2CA_CLOSE_CHANNEL brb;
    NTSTATUS status;

    if (!Ctx->ChannelOpen) {
        return;
    }

    Ctx->Dev->Profile.BthInitializeBrb((PBRB)&brb, BRB_L2CA_CLOSE_CHANNEL);
    brb.BtAddress = Ctx->BtAddress;
    brb.ChannelHandle = Ctx->ChannelHandle;

    status = LpSendBrbSync(Ctx->Dev, (PBRB)&brb, sizeof(brb), 0);
    LP_LOG("close channel: 0x%08X", status);

    Ctx->ChannelOpen = FALSE;
    InterlockedExchange(&Ctx->Connected, 0);
}

static NTSTATUS
LpConnect(_In_ PFILE_CONTEXT Ctx, _In_ const LPL2CAP_CONNECT_IN *In)
{
    PDEVICE_CONTEXT dev = Ctx->Dev;
    struct _BRB_L2CA_OPEN_CHANNEL *brb = &Ctx->OpenBrb;
    NTSTATUS status;

    if (Ctx->ChannelOpen || Ctx->ReaderActive) {
        return STATUS_DEVICE_BUSY;
    }
    if (In->BtAddress == 0 || In->Psm == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    dev->Profile.BthInitializeBrb((PBRB)brb, BRB_L2CA_OPEN_CHANNEL);
    brb->BtAddress = In->BtAddress;
    brb->Psm = In->Psm;
    brb->ChannelFlags = CF_ROLE_EITHER;

    brb->ConfigOut.Flags = CFG_MTU;
    brb->ConfigOut.Mtu.Max = L2CAP_DEFAULT_MTU;
    brb->ConfigOut.Mtu.Min = L2CAP_MIN_MTU;
    brb->ConfigOut.Mtu.Preferred = L2CAP_DEFAULT_MTU;

    brb->ConfigIn.Flags = CFG_MTU;
    brb->ConfigIn.Mtu.Max = L2CAP_DEFAULT_MTU;
    brb->ConfigIn.Mtu.Min = L2CAP_MIN_MTU;
    brb->ConfigIn.Mtu.Preferred = L2CAP_DEFAULT_MTU;

    brb->CallbackFlags = CALLBACK_DISCONNECT;
    brb->Callback = &LpIndicationCallback;
    brb->CallbackContext = Ctx;
    brb->ReferenceObject = (PVOID)WdfDeviceWdmGetDeviceObject(dev->Device);
    brb->IncomingQueueDepth = 50;

    status = LpSendBrbSync(dev, (PBRB)brb, sizeof(*brb),
                           In->TimeoutMs ? In->TimeoutMs : LP_DEFAULT_TIMEOUT);
    LP_LOG("open channel %012I64X psm 0x%04X: 0x%08X", In->BtAddress, In->Psm, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Ctx->BtAddress = In->BtAddress;
    Ctx->ChannelHandle = brb->ChannelHandle;
    Ctx->ChannelOpen = TRUE;
    InterlockedExchange(&Ctx->Connected, 1);

    InterlockedExchange(&Ctx->Stopping, 0);
    KeClearEvent(&Ctx->ReaderStopped);
    Ctx->ReaderActive = TRUE;
    status = LpSubmitReader(Ctx);
    if (!NT_SUCCESS(status)) {
        Ctx->ReaderActive = FALSE;
        KeSetEvent(&Ctx->ReaderStopped, IO_NO_INCREMENT, FALSE);
        LpCloseChannel(Ctx);
        return status;
    }
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------------ */

VOID
LpEvtFileCreate(_In_ WDFDEVICE Device, _In_ WDFREQUEST Request, _In_ WDFFILEOBJECT FileObject)
{
    PDEVICE_CONTEXT dev = GetDeviceContext(Device);
    PFILE_CONTEXT ctx = GetFileContext(FileObject);
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;

    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->FileObject = FileObject;
    ctx->Dev = dev;
    KeInitializeEvent(&ctx->ReaderStopped, NotificationEvent, TRUE);

    if (!dev->ProfileValid) {
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = FileObject;
    status = WdfSpinLockCreate(&attributes, &ctx->Lock);

    if (NT_SUCCESS(status)) {
        status = WdfMemoryCreate(&attributes, NonPagedPoolNx, LP_POOL_TAG,
                                 sizeof(LP_PACKET) * LP_RING_SIZE,
                                 &ctx->RingMemory, (PVOID *)&ctx->Ring);
    }
    if (NT_SUCCESS(status)) {
        status = WdfRequestCreate(&attributes, dev->IoTarget, &ctx->ReaderRequest);
    }
    if (NT_SUCCESS(status)) {
        status = WdfMemoryCreatePreallocated(&attributes, &ctx->ReaderBrb,
                                             sizeof(ctx->ReaderBrb), &ctx->ReaderBrbMemory);
    }

    WdfRequestComplete(Request, status);
}

VOID
LpEvtFileCleanup(_In_ WDFFILEOBJECT FileObject)
{
    PFILE_CONTEXT ctx = GetFileContext(FileObject);

    if (ctx->Dev == NULL || !ctx->Dev->ProfileValid) {
        return;
    }

    InterlockedExchange(&ctx->Stopping, 1);

    /* Closing the channel fails the outstanding IN transfer. */
    LpCloseChannel(ctx);

    if (ctx->ReaderActive) {
        WdfRequestCancelSentRequest(ctx->ReaderRequest);
        KeWaitForSingleObject(&ctx->ReaderStopped, Executive, KernelMode, FALSE, NULL);
        ctx->ReaderActive = FALSE;
    }

    if (ctx->Lock != NULL) {
        WdfSpinLockAcquire(ctx->Lock);
        LpFailPendingReads(ctx, STATUS_CANCELLED);
        WdfSpinLockRelease(ctx->Lock);
    }
}

VOID
LpEvtIoRead(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t Length)
{
    PDEVICE_CONTEXT dev = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    PFILE_CONTEXT ctx = GetFileContext(WdfRequestGetFileObject(Request));
    NTSTATUS status;
    PVOID out;
    size_t outLen;

    UNREFERENCED_PARAMETER(Length);

    status = WdfRequestRetrieveOutputBuffer(Request, 1, &out, &outLen);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    WdfSpinLockAcquire(ctx->Lock);

    if (ctx->RingCount > 0) {
        PLP_PACKET packet = &ctx->Ring[ctx->RingHead];
        ULONG copy = packet->Length;
        if (copy > outLen) {
            copy = (ULONG)outLen;
        }
        RtlCopyMemory(out, packet->Data, copy);
        ctx->RingHead = (ctx->RingHead + 1) % LP_RING_SIZE;
        ctx->RingCount--;
        WdfSpinLockRelease(ctx->Lock);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, copy);
        return;
    }

    if (!ctx->Connected) {
        WdfSpinLockRelease(ctx->Lock);
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_CONNECTED);
        return;
    }

    status = WdfRequestForwardToIoQueue(Request, dev->ReadQueue);
    WdfSpinLockRelease(ctx->Lock);

    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
    }
}

VOID
LpEvtIoWrite(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t Length)
{
    PDEVICE_CONTEXT dev = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    PFILE_CONTEXT ctx = GetFileContext(WdfRequestGetFileObject(Request));
    struct _BRB_L2CA_ACL_TRANSFER brb;
    NTSTATUS status;
    PVOID in;
    size_t inLen;

    UNREFERENCED_PARAMETER(Length);

    if (!ctx->ChannelOpen || !ctx->Connected) {
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_CONNECTED);
        return;
    }

    status = WdfRequestRetrieveInputBuffer(Request, 1, &in, &inLen);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (inLen > LPL2CAP_MAX_SDU) {
        WdfRequestComplete(Request, STATUS_INVALID_BUFFER_SIZE);
        return;
    }

    dev->Profile.BthInitializeBrb((PBRB)&brb, BRB_L2CA_ACL_TRANSFER);
    brb.BtAddress = ctx->BtAddress;
    brb.ChannelHandle = ctx->ChannelHandle;
    brb.TransferFlags = ACL_TRANSFER_DIRECTION_OUT;
    brb.BufferMDL = NULL;
    brb.Buffer = in;
    brb.BufferSize = (ULONG)inLen;

    status = LpSendBrbSync(dev, (PBRB)&brb, sizeof(brb), LP_WRITE_TIMEOUT);
    if (NT_SUCCESS(status)) {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, inLen);
    } else {
        LP_LOG("write failed: 0x%08X", status);
        WdfRequestComplete(Request, status);
    }
}

VOID
LpEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    PFILE_CONTEXT ctx = GetFileContext(WdfRequestGetFileObject(Request));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(Queue);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_LPL2CAP_CONNECT: {
        LPL2CAP_CONNECT_IN *in;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
        if (NT_SUCCESS(status)) {
            LPL2CAP_CONNECT_IN copy = *in;
            status = LpConnect(ctx, &copy);
        }
        break;
    }
    case IOCTL_LPL2CAP_GET_INFO: {
        LPL2CAP_INFO *out;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(status)) {
            RtlZeroMemory(out, sizeof(*out));
            out->Version = LPL2CAP_INTERFACE_VERSION;
            out->Connected = (ctx->ChannelOpen && ctx->Connected) ? 1 : 0;
            out->BtAddress = ctx->BtAddress;
            info = sizeof(*out);
        }
        break;
    }
    default:
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

/* ------------------------------------------------------------------------ */

NTSTATUS
LpEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_FILEOBJECT_CONFIG fileConfig;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFDEVICE device;
    PDEVICE_CONTEXT dev;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_FILEOBJECT_CONFIG_INIT(&fileConfig, LpEvtFileCreate, WDF_NO_EVENT_CALLBACK, LpEvtFileCleanup);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, FILE_CONTEXT);
    WdfDeviceInitSetFileObjectConfig(DeviceInit, &fileConfig, &attributes);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    dev = GetDeviceContext(device);
    dev->Device = device;
    dev->IoTarget = WdfDeviceGetIoTarget(device);

    status = WdfFdoQueryForInterface(
        device, &GUID_BTHDDI_PROFILE_DRIVER_INTERFACE,
        (PINTERFACE)&dev->Profile, sizeof(dev->Profile),
        BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI, NULL);
    if (!NT_SUCCESS(status)) {
        LP_LOG("profile driver interface query failed: 0x%08X", status);
        return status;
    }
    dev->ProfileValid = TRUE;

    /* Default queue: passive level so that synchronous BRB sends are allowed. */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoRead = LpEvtIoRead;
    queueConfig.EvtIoWrite = LpEvtIoWrite;
    queueConfig.EvtIoDeviceControl = LpEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &queueConfig, &attributes, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &dev->ReadQueue);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_LIBREPODS_L2CAP, NULL);
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, LpEvtDeviceAdd);
    config.DriverPoolTag = LP_POOL_TAG;

    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
