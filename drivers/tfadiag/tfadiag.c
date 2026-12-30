/*
 * tfadiag.c — TFA9894 stage-1 diagnostic driver for OnePlus 6T (ACPI\SPBT3403 @ I2C5 0x34).
 *
 * IOCTLs (METHOD_BUFFERED, in/out struct TFADIAG_REG_XFER):
 *   IOCTL_TFADIAG_READ_REG  : write 1-byte reg pointer + read 2 bytes (big-endian value)
 *   IOCTL_TFADIAG_WRITE_REG : write [reg, data_hi, data_lo] (3 bytes)
 *   IOCTL_TFADIAG_GPIO69    : read/control TLMM GPIO69 (TFA9894 reset line) via TLMM page
 *                             Op: 0=query, 1=drive low, 2=drive high, 3=release(ctl=0), 4=raw write(CtlArg/IoArg)
 *
 * GPIO69 TLMM: GPIO69 is in the EAST tile (offset 0x100000 from TLMM 0x03400000)
 *   -> phys 0x03400000 + 0x100000 + 0x1000*69 = 0x03545000 (ctl @+0, io @+4).
 *   (Do NOT use NORTH+69*0x1000: that address is invalid and crashed the SoC on 12-23.)
 */
#include <ntddk.h>
#include <wdf.h>

#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>

#define TFADIAG_POOL_TAG 'dafT'

#define IOCTL_TFADIAG_READ_REG \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFADIAG_WRITE_REG \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFADIAG_GPIO69 \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFADIAG_SAMPLE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFADIAG_WRITE_BURST \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFADIAG_READ_BURST \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFADIAG_PINMUX \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define TLMM_GPIO69_PHYS 0x03545000ULL  /* EAST tile (0x100000) + 0x1000*69; GPIO69 is NOT in NORTH */

typedef struct _TFADIAG_REG_XFER {
    ULONG Reg;        /* in  */
    ULONG Value;      /* in (write) / out (read, 16-bit big-endian value) */
    LONG  SpbStatus;  /* out */
    ULONG Bytes;      /* out */
    UCHAR Raw[4];     /* out raw rx bytes */
    ULONG Reserved;
} TFADIAG_REG_XFER;

typedef struct _TFADIAG_GPIO_XFER {
    ULONG Op;         /* in: 0=query 1=low 2=high 3=release-input */
    LONG  Status;     /* out */
    ULONG CtlBefore;
    ULONG IoBefore;
    ULONG CtlAfter;
    ULONG IoAfter;
    ULONG CtlArg;     /* in for Op 4 (raw write): ctl value */
    ULONG IoArg;      /* in for Op 4 (raw write): io value */
} TFADIAG_GPIO_XFER;

typedef struct _TFADIAG_SAMPLE_XFER {
    ULONG PinFirst;   /* in: sample pins PinFirst..PinFirst+3 (must be in NORTH tile) */
    ULONG Loops;      /* in: iterations (<= 2000000) */
    ULONG Ones[4];    /* out: count of io bit0 == 1 for each pin */
    ULONG Ctl[4];     /* out: ctl snapshot */
    ULONG Io[4];      /* out: io snapshot */
    LONG  Status;     /* out */
} TFADIAG_SAMPLE_XFER;

typedef struct _TFADIAG_BURST_RESULT {
    LONG  SpbStatus;
    ULONG Bytes;
} TFADIAG_BURST_RESULT, *PTFADIAG_BURST_RESULT;

typedef struct _DEVICE_CONTEXT {
    WDFDEVICE     Device;
    LARGE_INTEGER I2cConnectionId;
    BOOLEAN       HasI2cResource;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD TfaDiagEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE TfaDiagEvtPrepareHardware;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL TfaDiagEvtIoDeviceControl;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, TfaDiagEvtDeviceAdd)
#pragma alloc_text(PAGE, TfaDiagEvtPrepareHardware)
#endif

static
NTSTATUS
TfaOpenTarget(
    _In_ PDEVICE_CONTEXT devCtx,
    _Out_ WDFIOTARGET *ppTarget
    )
{
    NTSTATUS status;
    DECLARE_UNICODE_STRING_SIZE(devicePath, RESOURCE_HUB_PATH_SIZE);
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_TARGET_OPEN_PARAMS openParams;

    *ppTarget = NULL;
    if (!devCtx->HasI2cResource) {
        return STATUS_RESOURCE_DATA_NOT_FOUND;
    }
    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(
        &devicePath,
        devCtx->I2cConnectionId.LowPart,
        devCtx->I2cConnectionId.HighPart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = devCtx->Device;
    status = WdfIoTargetCreate(devCtx->Device, &attrs, ppTarget);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(
        &openParams, &devicePath, (GENERIC_READ | GENERIC_WRITE));
    openParams.ShareAccess = 0;
    openParams.CreateDisposition = FILE_OPEN;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    status = WdfIoTargetOpen(*ppTarget, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(*ppTarget);
        *ppTarget = NULL;
    }
    return status;
}

static
VOID
TfaDoReadReg(
    _In_ PDEVICE_CONTEXT devCtx,
    _Inout_ TFADIAG_REG_XFER *x
    )
{
    NTSTATUS status;
    WDFIOTARGET ioTarget = NULL;
    UCHAR regPtr;
    UCHAR rxBuf[2] = { 0, 0 };
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inputDesc;
    WDF_REQUEST_SEND_OPTIONS sendOpts;
    ULONG_PTR bytesTransferred = 0;

    regPtr = (UCHAR)(x->Reg & 0xFF);
    status = TfaOpenTarget(devCtx, &ioTarget);
    if (!NT_SUCCESS(status)) {
        x->SpbStatus = status;
        return;
    }
    SPB_TRANSFER_LIST_INIT(&(seq.List), 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, &regPtr, 1);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, rxBuf, 2);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inputDesc, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&sendOpts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&sendOpts, WDF_REL_TIMEOUT_IN_SEC(5));

    status = WdfIoTargetSendIoctlSynchronously(
        ioTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &inputDesc, NULL, &sendOpts, &bytesTransferred);
    x->SpbStatus = (LONG)status;
    x->Bytes = (ULONG)bytesTransferred;
    x->Raw[0] = rxBuf[0];
    x->Raw[1] = rxBuf[1];
    x->Value = ((ULONG)rxBuf[0] << 8) | (ULONG)rxBuf[1];

    WdfIoTargetClose(ioTarget);
    WdfObjectDelete(ioTarget);
}

static
VOID
TfaDoWriteReg(
    _In_ PDEVICE_CONTEXT devCtx,
    _Inout_ TFADIAG_REG_XFER *x
    )
{
    NTSTATUS status;
    WDFIOTARGET ioTarget = NULL;
    UCHAR wrBuf[3];
    SPB_TRANSFER_LIST_AND_ENTRIES(1) seq;
    WDF_MEMORY_DESCRIPTOR inputDesc;
    WDF_REQUEST_SEND_OPTIONS sendOpts;
    ULONG_PTR bytesTransferred = 0;

    wrBuf[0] = (UCHAR)(x->Reg & 0xFF);
    wrBuf[1] = (UCHAR)((x->Value >> 8) & 0xFF);
    wrBuf[2] = (UCHAR)(x->Value & 0xFF);
    status = TfaOpenTarget(devCtx, &ioTarget);
    if (!NT_SUCCESS(status)) {
        x->SpbStatus = status;
        return;
    }
    SPB_TRANSFER_LIST_INIT(&(seq.List), 1);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, wrBuf, sizeof(wrBuf));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inputDesc, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&sendOpts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&sendOpts, WDF_REL_TIMEOUT_IN_SEC(5));

    status = WdfIoTargetSendIoctlSynchronously(
        ioTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &inputDesc, NULL, &sendOpts, &bytesTransferred);
    x->SpbStatus = (LONG)status;
    x->Bytes = (ULONG)bytesTransferred;

    WdfIoTargetClose(ioTarget);
    WdfObjectDelete(ioTarget);
}

static
VOID
TfaDoGpio69(
    _Inout_ TFADIAG_GPIO_XFER *x
    )
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *regs;

    pa.QuadPart = TLMM_GPIO69_PHYS;
    regs = (volatile ULONG *)MmMapIoSpace(pa, 0x1000, MmNonCached);
    if (regs == NULL) {
        x->Status = (LONG)STATUS_ACCESS_DENIED;
        return;
    }
    x->CtlBefore = regs[0];
    x->IoBefore = regs[1];
    switch (x->Op) {
    case 1:                 /* drive low: preload io out bit=0, then oe=1 */
        regs[1] = 0x0u;
        KeMemoryBarrier();
        regs[0] = 0x200u;   /* mux=gpio(0), pull=0, drv=0, oe=1 */
        break;
    case 2:                 /* drive high */
        regs[1] = 0x2u;
        KeMemoryBarrier();
        regs[0] = 0x200u;
        break;
    case 3:                 /* release: input, restore ctl=0/io=0 */
        regs[0] = 0x0u;
        KeMemoryBarrier();
        regs[1] = 0x0u;
        break;
    case 4:                 /* raw write from CtlArg/IoArg (restore original state) */
        regs[1] = x->IoArg;
        KeMemoryBarrier();
        regs[0] = x->CtlArg;
        break;
    default:                /* 0 = query only */
        break;
    }
    KeMemoryBarrier();
    x->CtlAfter = regs[0];
    x->IoAfter = regs[1];
    MmUnmapIoSpace((PVOID)regs, 0x1000);
    x->Status = 0;
}

static
VOID
TfaDoSamples(
    _Inout_ TFADIAG_SAMPLE_XFER *x
    )
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *regs;
    ULONG i, k;

    if (x->PinFirst < 57 || x->PinFirst > 62 || x->Loops == 0 || x->Loops > 2000000) {
        x->Status = (LONG)STATUS_INVALID_PARAMETER;
        return;
    }
    pa.QuadPart = 0x03900000ULL + 0x1000ULL * x->PinFirst;
    regs = (volatile ULONG *)MmMapIoSpace(pa, 0x1000u * 4, MmNonCached);
    if (regs == NULL) { x->Status = (LONG)STATUS_ACCESS_DENIED; return; }
    for (i = 0; i < 4; i++) {
        x->Ctl[i] = regs[i * 0x400];
        x->Io[i] = regs[i * 0x400 + 1];
        x->Ones[i] = 0;
    }
    for (k = 0; k < x->Loops; k++) {
        for (i = 0; i < 4; i++) {
            if (regs[i * 0x400 + 1] & 1u) x->Ones[i]++;
        }
    }
    for (i = 0; i < 4; i++) {
        x->Ctl[i] = regs[i * 0x400];
        x->Io[i] = regs[i * 0x400 + 1];
    }
    MmUnmapIoSpace((PVOID)regs, 0x1000u * 4);
    x->Status = 0;
}


static
VOID
TfaDoReadBurst(
    _In_ PDEVICE_CONTEXT devCtx,
    _In_ UCHAR subAddr,
    _Out_ UCHAR *data,
    _In_ ULONG len,
    _Out_ LONG *spbStatus,
    _Out_ ULONG *bytesOut
    )
{
    NTSTATUS status;
    WDFIOTARGET ioTarget = NULL;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inputDesc;
    WDF_REQUEST_SEND_OPTIONS sendOpts;
    ULONG_PTR bytesTransferred = 0;

    status = TfaOpenTarget(devCtx, &ioTarget);
    if (!NT_SUCCESS(status)) { *spbStatus = status; return; }
    SPB_TRANSFER_LIST_INIT(&(seq.List), 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, &subAddr, 1);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, data, len);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inputDesc, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&sendOpts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&sendOpts, WDF_REL_TIMEOUT_IN_SEC(5));
    status = WdfIoTargetSendIoctlSynchronously(ioTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE,
        &inputDesc, NULL, &sendOpts, &bytesTransferred);
    *spbStatus = (LONG)status;
    *bytesOut = (ULONG)bytesTransferred;
    WdfIoTargetClose(ioTarget);
    WdfObjectDelete(ioTarget);
}

static
VOID
TfaDoWriteBurst(
    _In_ PDEVICE_CONTEXT devCtx,
    _In_ UCHAR *data,
    _In_ ULONG len,
    _Out_ LONG *spbStatus,
    _Out_ ULONG *bytesOut
    )
{
    NTSTATUS status;
    WDFIOTARGET ioTarget = NULL;
    SPB_TRANSFER_LIST_AND_ENTRIES(1) seq;
    WDF_MEMORY_DESCRIPTOR inputDesc;
    WDF_REQUEST_SEND_OPTIONS sendOpts;
    ULONG_PTR bytesTransferred = 0;

    status = TfaOpenTarget(devCtx, &ioTarget);
    if (!NT_SUCCESS(status)) { *spbStatus = status; return; }
    SPB_TRANSFER_LIST_INIT(&(seq.List), 1);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, data, len);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inputDesc, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&sendOpts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&sendOpts, WDF_REL_TIMEOUT_IN_SEC(5));
    status = WdfIoTargetSendIoctlSynchronously(ioTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE,
        &inputDesc, NULL, &sendOpts, &bytesTransferred);
    *spbStatus = (LONG)status;
    *bytesOut = (ULONG)bytesTransferred;
    WdfIoTargetClose(ioTarget);
    WdfObjectDelete(ioTarget);
}

static
VOID
TfaDoPinmux(
    _Out_ ULONG *statusOut
    )
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *regs;
    ULONG i, pin;
    pa.QuadPart = 0x03900000ULL + 0x1000ULL * 58;   /* NORTH tile, GPIO58..61 */
    regs = (volatile ULONG *)MmMapIoSpace(pa, 0x1000u * 4, MmNonCached);
    if (regs == NULL) { *statusOut = (ULONG)STATUS_ACCESS_DENIED; return; }
    for (i = 0; i < 4; i++) {
        pin = 58 + i;
        regs[i * 0x400 + 1] = (pin == 58 || pin == 59) ? 0x2u : 0x0u; /* io out bit */
        KeMemoryBarrier();
        regs[i * 0x400] = 0x2C4u; /* mux=1 qua_mi2s, drv=3 (8mA), oe=1, no pull */
    }
    KeMemoryBarrier();
    *statusOut = 0;
    MmUnmapIoSpace((PVOID)regs, 0x1000u * 4);
}

VOID
TfaDiagEvtIoDeviceControl(
    _In_ WDFQUEUE   Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t     OutputBufferLength,
    _In_ size_t     InputBufferLength,
    _In_ ULONG      IoControlCode
    )
{
    NTSTATUS status;
    PDEVICE_CONTEXT devCtx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    PVOID inBuf = NULL;
    size_t inLen = 0;
    PVOID outBuf = NULL;
    size_t outLen = 0;

    if (IoControlCode == IOCTL_TFADIAG_READ_REG || IoControlCode == IOCTL_TFADIAG_WRITE_REG) {
        TFADIAG_REG_XFER x;
        if (InputBufferLength < sizeof(x) || OutputBufferLength < sizeof(x)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(x), &inBuf, &inLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        RtlCopyMemory(&x, inBuf, sizeof(x));
        if (IoControlCode == IOCTL_TFADIAG_READ_REG) {
            TfaDoReadReg(devCtx, &x);
        } else {
            TfaDoWriteReg(devCtx, &x);
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(x), &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        RtlCopyMemory(outBuf, &x, sizeof(x));
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(x));
        return;
    }
    if (IoControlCode == IOCTL_TFADIAG_GPIO69) {
        TFADIAG_GPIO_XFER g;
        if (InputBufferLength < sizeof(g) || OutputBufferLength < sizeof(g)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(g), &inBuf, &inLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        RtlCopyMemory(&g, inBuf, sizeof(g));
        TfaDoGpio69(&g);
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(g), &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        RtlCopyMemory(outBuf, &g, sizeof(g));
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(g));
        return;
    }
    if (IoControlCode == IOCTL_TFADIAG_SAMPLE) {
        TFADIAG_SAMPLE_XFER s;
        if (InputBufferLength < sizeof(s) || OutputBufferLength < sizeof(s)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(s), &inBuf, &inLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        RtlCopyMemory(&s, inBuf, sizeof(s));
        TfaDoSamples(&s);
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(s), &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        RtlCopyMemory(outBuf, &s, sizeof(s));
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(s));
        return;
    }
    if (IoControlCode == IOCTL_TFADIAG_READ_BURST) {
        PULONG req;
        ULONG subAddr, len;
        PTFADIAG_BURST_RESULT res;
        if (InputBufferLength < 8 || OutputBufferLength < 8) { WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL); return; }
        status = WdfRequestRetrieveInputBuffer(Request, 8, &inBuf, &inLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        req = (PULONG)inBuf; subAddr = req[0] & 0xFF; len = req[1];
        if (len == 0 || len > 8192 || OutputBufferLength < 8 + len) { WdfRequestComplete(Request, STATUS_INVALID_PARAMETER); return; }
        status = WdfRequestRetrieveOutputBuffer(Request, 8 + len, &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        res = (PTFADIAG_BURST_RESULT)outBuf;
        TfaDoReadBurst(devCtx, (UCHAR)subAddr, (PUCHAR)outBuf + 8, len, &res->SpbStatus, &res->Bytes);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 8 + len);
        return;
    }
    if (IoControlCode == IOCTL_TFADIAG_WRITE_BURST) {
        PTFADIAG_BURST_RESULT res;
        if (InputBufferLength < 1 || InputBufferLength > 8193 || OutputBufferLength < 8) { WdfRequestComplete(Request, STATUS_INVALID_PARAMETER); return; }
        status = WdfRequestRetrieveInputBuffer(Request, InputBufferLength, &inBuf, &inLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        status = WdfRequestRetrieveOutputBuffer(Request, 8, &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        res = (PTFADIAG_BURST_RESULT)outBuf;
        TfaDoWriteBurst(devCtx, (PUCHAR)inBuf, (ULONG)InputBufferLength, &res->SpbStatus, &res->Bytes);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 8);
        return;
    }
    if (IoControlCode == IOCTL_TFADIAG_PINMUX) {
        ULONG st = 0;
        if (OutputBufferLength < 4) { WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL); return; }
        status = WdfRequestRetrieveOutputBuffer(Request, 4, &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        TfaDoPinmux(&st);
        *(PULONG)outBuf = st;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 4);
        return;
    }
    WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
}

NTSTATUS
TfaDiagEvtPrepareHardware(
    _In_ WDFDEVICE    Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    ULONG i, count;
    PDEVICE_CONTEXT devCtx;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    PAGED_CODE();

    devCtx = GetDeviceContext(Device);
    devCtx->HasI2cResource = FALSE;
    devCtx->I2cConnectionId.QuadPart = 0;

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) continue;
        if (desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            devCtx->I2cConnectionId.LowPart = desc->u.Connection.IdLowPart;
            devCtx->I2cConnectionId.HighPart = desc->u.Connection.IdHighPart;
            devCtx->HasI2cResource = TRUE;
            break;
        }
    }
    return devCtx->HasI2cResource ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

NTSTATUS
TfaDiagEvtDeviceAdd(
    _In_    WDFDRIVER       Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;
    PDEVICE_CONTEXT devCtx;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFQUEUE queue;
    DECLARE_CONST_UNICODE_STRING(symLink, L"\\DosDevices\\TfaDiag");

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = TfaDiagEvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) return status;

    devCtx = GetDeviceContext(device);
    devCtx->Device = device;
    devCtx->HasI2cResource = FALSE;
    devCtx->I2cConnectionId.QuadPart = 0;

    status = WdfDeviceCreateSymbolicLink(device, &symLink);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TfaDiagEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &queue);
    return status;
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TfaDiagEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
