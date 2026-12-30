/*
 * tfa9894.c - KMDF driver for the OnePlus 6T (fajita) TFA9894 smart amplifier (ACPI\SPBT3403).
 *
 * - EvtDevicePrepareHardware: acquire \_SB.I2C5 connection id (RESHUB) and open SPB target.
 * - EvtDeviceD0Entry: enqueue init work item (PASSIVE) + start 60 ms coupling timer.
 * - Init work: pinmux GPIO58..61 -> qua_mi2s, tfa98xx init sequence (NXP-derived):
 *     tfa_init_9894, device/profile bitfields, INIT_CF, coldboot, DSP patch download,
 *     DSP messages (speaker model / excursion filter / vstep), operating + unmute,
 *     boot-safe volume (-9 dB = VOL code 0x12). Stays muted if any step fails.
 * - Coupling work (runs from timer at PASSIVE via WDFWORKITEM): reads TFA reg 0x10 CLKS bit6:
 *     CLKS=1 (I2S clock present -> playing)  -> unmute (CFSM=0, AMPE=1)
 *     CLKS=0 for 8 consecutive polls (~0.5s) -> mute   (CFSM=1, AMPE=0)
 * - EvtDeviceD0Exit: stop timer, flush work items, mute, close target.
 * - IOCTLs (METHOD_BUFFERED, device symlink \DosDevices\Tfa9894 and device interface GUID):
 *     IOCTL_TFA9894_SET_VOLUME  in: ULONG code(0..255)   (0xFE=-127dB, 0xFF=mute)
 *     IOCTL_TFA9894_SET_MUTE    in: ULONG mute(0/1)
 *     IOCTL_TFA9894_GET_STATUS  out: TFA9894_STATUS
 */
#include <ntddk.h>
#include <wdf.h>

#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>

#include "tfa9894_data.h"

#define TFA_POOL_TAG '4aTf'   /* 'fTa4' reversed */

#define IOCTL_TFA9894_SET_VOLUME \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFA9894_SET_MUTE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TFA9894_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* Device interface GUID: {4f2d3c81-9a7b-4e55-b1c3-6d0e8f7a5b21} */
static const GUID GUID_DEVINTERFACE_TFA9894 =
    { 0x4f2d3c81, 0x9a7b, 0x4e55, { 0xb1, 0xc3, 0x6d, 0x0e, 0x8f, 0x7a, 0x5b, 0x21 } };

typedef struct _TFA9894_STATUS {
    ULONG Ready;
    ULONG InitFailed;
    ULONG Powered;
    ULONG VolCode;
    ULONG Muted;
    ULONG Reg00;
    ULONG Reg10;
    ULONG Reg51;
} TFA9894_STATUS;

/* bitfield constants (TFA9894_BF_* preferred over TFA2_BF_* where they differ) */
#define BF_PWDN     0x0000
#define BF_AMPE     0x0030
#define BF_SBSL     0x0050
#define BF_MANSCONF 0x0120
#define BF_MANAOOSC 0x0140
#define BF_AUDFS    0x0203
#define BF_FRACTDEL 0x0255
#define BF_CLKS     0x1060
#define BF_ACS      0x1090
#define BF_CFSM     0x5130
#define BF_VOL      0x5187
#define BF_RST      0x9000
#define BF_DMEM     0x9011
#define BF_AIF      0x9030
#define BF_CFINT    0x9040
#define BF_REQCMD   0x9080
#define BF_ACK      0x9387
#define BF_SWPROFIL 0xE00F
#define BF_SWVSTEP  0xE10F

#define TFA_BOOT_VOL_CODE  0x12   /* -9 dB until the volume service takes over */
#define TFA_I2C_TIMEOUT_S  5
#define TFA_GPIO_PINMUX_CTL 0x2C4u
/* TLMM NORTH tile base 0x03900000, REG_SIZE 0x1000: GPIO57 ctl=0x03939000, GPIO58 ctl=0x0393A000
 * (upstream pinctrl-sdm845.c: ctl_reg = NORTH + REG_SIZE*id; GPIO69 EAST = 0x03545000 confirmed). */
#define TFA_PINMUX57_PHYS  0x03939000ULL
#define TFA_PINMUX_PHYS    0x0393A000ULL  /* GPIO58 ctl page; 58..61 at +0x1000 each (ULONG idx 0x400) */
#define TFA_PINMUX_LEN     0x4000u

#define IOCTL_TFA9894_GET_PINS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

typedef struct _TFA9894_PINS {
    ULONG Ctl[5];   /* GPIO57..61 ctl */
    ULONG Io[5];    /* GPIO57..61 io  */
} TFA9894_PINS;

typedef struct _DEVICE_CONTEXT {
    WDFDEVICE Device;
    WDFIOTARGET IoTarget;
    LARGE_INTEGER I2cConnectionId;
    BOOLEAN HasI2c;

    WDFWAITLOCK Lock;
    WDFTIMER Timer;
    WDFWORKITEM InitWork;
    WDFWORKITEM CouplingWork;

    BOOLEAN D0Active;
    BOOLEAN Ready;
    BOOLEAN InitFailed;
    BOOLEAN WaitClock;     /* init reached PWDN=0 but I2S clock (CLKS) not present yet */
    BOOLEAN Powered;
    BOOLEAN Muted;
    ULONG IdleCount;
    ULONG VolCode;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

#define TFA_INIT_FAIL    0
#define TFA_INIT_OK      1
#define TFA_INIT_NOCLK   2   /* deferred: waiting for I2S clock (CLKS=1) */

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD TfaEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE TfaEvtPrepareHardware;
EVT_WDF_DEVICE_D0_ENTRY TfaEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT TfaEvtD0Exit;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL TfaEvtIoDeviceControl;
static VOID TfaTimerFunc(WDFTIMER Timer);
static VOID TfaInitWorkItem(WDFWORKITEM WorkItem);
static VOID TfaCouplingWorkItem(WDFWORKITEM WorkItem);

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, TfaEvtDeviceAdd)
#pragma alloc_text(PAGE, TfaEvtPrepareHardware)
#endif

/* ------------------------------------------------------------------ */
/* low level helpers                                                    */
/* ------------------------------------------------------------------ */

static VOID TfaDelayMs(ULONG ms)
{
    LARGE_INTEGER iv;
    iv.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &iv);
}

static NTSTATUS TfaOpenTarget(PDEVICE_CONTEXT dc)
{
    NTSTATUS status;
    DECLARE_UNICODE_STRING_SIZE(devicePath, RESOURCE_HUB_PATH_SIZE);
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_TARGET_OPEN_PARAMS openParams;

    if (dc->IoTarget != NULL) return STATUS_SUCCESS;
    if (!dc->HasI2c) return STATUS_RESOURCE_DATA_NOT_FOUND;

    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&devicePath,
        dc->I2cConnectionId.LowPart, dc->I2cConnectionId.HighPart);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = dc->Device;
    status = WdfIoTargetCreate(dc->Device, &attrs, &dc->IoTarget);
    if (!NT_SUCCESS(status)) { dc->IoTarget = NULL; return status; }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &devicePath,
        GENERIC_READ | GENERIC_WRITE);
    openParams.ShareAccess = 0;
    openParams.CreateDisposition = FILE_OPEN;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    status = WdfIoTargetOpen(dc->IoTarget, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(dc->IoTarget);
        dc->IoTarget = NULL;
    }
    return status;
}

static VOID TfaCloseTarget(PDEVICE_CONTEXT dc)
{
    if (dc->IoTarget != NULL) {
        WdfIoTargetClose(dc->IoTarget);
        WdfObjectDelete(dc->IoTarget);
        dc->IoTarget = NULL;
    }
}

static NTSTATUS TfaSpbSend(PDEVICE_CONTEXT dc, PVOID list, ULONG listSize, PULONG_PTR bytesOut)
{
    WDF_MEMORY_DESCRIPTOR desc;
    WDF_REQUEST_SEND_OPTIONS opts;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, list, listSize);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_SEC(TFA_I2C_TIMEOUT_S));
    return WdfIoTargetSendIoctlSynchronously(dc->IoTarget, NULL,
        IOCTL_SPB_EXECUTE_SEQUENCE, &desc, NULL, &opts, bytesOut);
}

static NTSTATUS TfaRegRead(PDEVICE_CONTEXT dc, UCHAR addr, USHORT *val)
{
    NTSTATUS status;
    UCHAR sub = addr;
    UCHAR rx[2] = { 0, 0 };
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    ULONG_PTR bytes = 0;

    if (dc->IoTarget == NULL) return STATUS_DEVICE_NOT_CONNECTED;
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &sub, 1);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, rx, 2);
    status = TfaSpbSend(dc, &seq, sizeof(seq), &bytes);
    if (NT_SUCCESS(status)) *val = (USHORT)((rx[0] << 8) | rx[1]);
    return status;
}

static NTSTATUS TfaRegWrite(PDEVICE_CONTEXT dc, UCHAR addr, USHORT val)
{
    NTSTATUS status;
    UCHAR buf[3];
    SPB_TRANSFER_LIST_AND_ENTRIES(1) seq;
    ULONG_PTR bytes = 0;

    if (dc->IoTarget == NULL) return STATUS_DEVICE_NOT_CONNECTED;
    buf[0] = addr;
    buf[1] = (UCHAR)(val >> 8);
    buf[2] = (UCHAR)(val & 0xFF);
    SPB_TRANSFER_LIST_INIT(&seq.List, 1);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, buf, 3);
    status = TfaSpbSend(dc, &seq, sizeof(seq), &bytes);
    return status;
}

/* burst write: [sub, data...] in one I2C write */
static NTSTATUS TfaBurstWrite(PDEVICE_CONTEXT dc, UCHAR sub, const UCHAR *data, ULONG len)
{
    NTSTATUS status;
    ULONG total = 1 + len;
    PUCHAR buf;
    SPB_TRANSFER_LIST_AND_ENTRIES(1) seq;
    ULONG_PTR bytes = 0;

    if (dc->IoTarget == NULL) return STATUS_DEVICE_NOT_CONNECTED;
    if (total > 8192) return STATUS_INVALID_PARAMETER;
    buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, total, TFA_POOL_TAG);
    if (buf == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    buf[0] = sub;
    if (len) RtlCopyMemory(buf + 1, data, len);
    SPB_TRANSFER_LIST_INIT(&seq.List, 1);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, buf, total);
    status = TfaSpbSend(dc, &seq, sizeof(seq), &bytes);
    ExFreePoolWithTag(buf, TFA_POOL_TAG);
    return status;
}

/* burst read: write sub then read len bytes */
static NTSTATUS TfaBurstRead(PDEVICE_CONTEXT dc, UCHAR sub, UCHAR *out, ULONG len)
{
    NTSTATUS status;
    UCHAR s = sub;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    ULONG_PTR bytes = 0;

    if (dc->IoTarget == NULL) return STATUS_DEVICE_NOT_CONNECTED;
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &s, 1);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, out, len);
    status = TfaSpbSend(dc, &seq, sizeof(seq), &bytes);
    return status;
}

/* ------------------------------------------------------------------ */
/* bitfields                                                           */
/* ------------------------------------------------------------------ */

static USHORT TfaBfSetVal(USHORT bf, USHORT value, USHORT regval)
{
    ULONG pos = (bf >> 4) & 0xF;
    ULONG ln = (bf & 0xF) + 1;
    USHORT msk = (USHORT)((((1u << ln) - 1u) << pos) & 0xFFFF);
    return (USHORT)((regval & ~msk) | (USHORT)((value << pos) & msk));
}

static NTSTATUS TfaBfGet(PDEVICE_CONTEXT dc, USHORT bf, USHORT *value)
{
    NTSTATUS status;
    USHORT regval;
    ULONG pos = (bf >> 4) & 0xF;
    ULONG ln = (bf & 0xF) + 1;
    USHORT msk;

    status = TfaRegRead(dc, (UCHAR)((bf >> 8) & 0xFF), &regval);
    if (!NT_SUCCESS(status)) return status;
    msk = (USHORT)((((1u << ln) - 1u) << pos) & 0xFFFF);
    *value = (USHORT)((regval & msk) >> pos);
    return STATUS_SUCCESS;
}

static NTSTATUS TfaBfSetEx(PDEVICE_CONTEXT dc, USHORT bf, USHORT value, BOOLEAN always)
{
    NTSTATUS status;
    USHORT regval;
    UCHAR addr = (UCHAR)((bf >> 8) & 0xFF);
    USHORT nv;

    status = TfaRegRead(dc, addr, &regval);
    if (!NT_SUCCESS(status)) return status;
    nv = TfaBfSetVal(bf, value, regval);
    if (!always && nv == regval) return STATUS_SUCCESS;
    return TfaRegWrite(dc, addr, nv);
}

static NTSTATUS TfaBfSet(PDEVICE_CONTEXT dc, USHORT bf, USHORT value)
{
    return TfaBfSetEx(dc, bf, value, FALSE);
}

static NTSTATUS TfaBfSetVol(PDEVICE_CONTEXT dc, USHORT bf, USHORT value)
{
    return TfaBfSetEx(dc, bf, value, TRUE);
}

/* ------------------------------------------------------------------ */
/* DSP mailbox (CF registers 0x90..0x93) / XMEM                        */
/* ------------------------------------------------------------------ */

static INT TfaSign24(const UCHAR *b)
{
    INT v = ((INT)b[0] << 16) | ((INT)b[1] << 8) | (INT)b[2];
    if (b[0] & 0x80) v -= (1 << 24);
    return v;
}

static VOID TfaData2Bytes(INT val, UCHAR b[3])
{
    ULONG d;
    if (val >= 0) d = (ULONG)(val > ((1 << 23) - 1) ? ((1 << 23) - 1) : val);
    else { INT a = -val; if (a > (1 << 23)) a = 1 << 23; d = (ULONG)((1 << 24) - a); }
    b[0] = (UCHAR)((d >> 16) & 0xFF);
    b[1] = (UCHAR)((d >> 8) & 0xFF);
    b[2] = (UCHAR)(d & 0xFF);
}

static NTSTATUS TfaWaitResult(PDEVICE_CONTEXT dc, ULONG retries, BOOLEAN *ackOk)
{
    ULONG tries = 0;
    USHORT cf = 0;
    NTSTATUS status;

    do {
        status = TfaBfGet(dc, BF_ACK, &cf);
        if (!NT_SUCCESS(status)) { *ackOk = FALSE; return status; }
        tries++;
    } while ((cf & 1) == 0 && tries < retries);
    *ackOk = (tries < retries);
    return STATUS_SUCCESS;
}

static NTSTATUS TfaCheckRpcStatus(PDEVICE_CONTEXT dc, INT *rpc)
{
    NTSTATUS status;
    UCHAR buf[4] = { 0x00, 0x02, 0x00, 0x00 };
    UCHAR rx[3];
    ULONG dmem;

    status = TfaBurstWrite(dc, 0x90, buf, 4);
    if (!NT_SUCCESS(status)) return status;
    dmem = 1;
    status = TfaBfSet(dc, BF_DMEM, (USHORT)dmem);
    if (!NT_SUCCESS(status)) return status;
    status = TfaRegWrite(dc, 0x91, 0);
    if (!NT_SUCCESS(status)) return status;
    status = TfaBurstRead(dc, 0x92, rx, 3);
    if (!NT_SUCCESS(status)) return status;
    *rpc = TfaSign24(rx);
    return STATUS_SUCCESS;
}

static NTSTATUS TfaDspMsgWrite(PDEVICE_CONTEXT dc, const UCHAR *buf, ULONG len)
{
    NTSTATUS status;
    USHORT cfctl = 0;
    ULONG off = 0;

    status = TfaRegRead(dc, 0x90, &cfctl);
    if (!NT_SUCCESS(status)) return status;
    cfctl = TfaBfSetVal(BF_DMEM, 1, cfctl);
    cfctl = TfaBfSetVal(BF_AIF, 0, cfctl);
    status = TfaRegWrite(dc, 0x90, cfctl);
    if (!NT_SUCCESS(status)) return status;
    status = TfaRegWrite(dc, 0x91, 1);
    if (!NT_SUCCESS(status)) return status;

    while (off < len) {
        ULONG n = len - off;
        if (n > 8190) n = 8190;
        status = TfaBurstWrite(dc, 0x92, buf + off, n);
        if (!NT_SUCCESS(status)) return status;
        off += n;
    }
    cfctl = TfaBfSetVal(BF_REQCMD, 1, cfctl);
    cfctl = TfaBfSetVal(BF_CFINT, 1, cfctl);
    return TfaRegWrite(dc, 0x90, cfctl);
}

/* send a DSP message and wait for RPC status; returns rpc (0 = done) or negative on transport error */
static INT TfaDspMsg(PDEVICE_CONTEXT dc, const UCHAR *buf, ULONG len)
{
    NTSTATUS status;
    INT rpc = 0;
    ULONG k;

    status = TfaDspMsgWrite(dc, buf, len);
    if (!NT_SUCCESS(status)) return -100;

    for (k = 0; k < 500; k++) {
        BOOLEAN ack = FALSE;
        status = TfaWaitResult(dc, 2, &ack);
        if (!NT_SUCCESS(status)) return -100;
        if (!ack) {
            rpc = -1;                    /* Not_Running: retry */
        } else {
            status = TfaCheckRpcStatus(dc, &rpc);
            if (!NT_SUCCESS(status)) return -100;
        }
        if (rpc == 0) break;
        if (rpc != 1 && rpc != -1) break;   /* Busy / Not_Running retriable */
        TfaDelayMs(10);
    }
    return rpc;
}

static NTSTATUS TfaReadMem(PDEVICE_CONTEXT dc, ULONG start, ULONG words, INT *out)
{
    NTSTATUS status;
    ULONG dmem = (start >> 16) & 0xF;
    ULONG off = start & 0xFFFF;
    UCHAR b[48];
    ULONG i;
    ULONG n;

    if (words == 0 || words > 16) return STATUS_INVALID_PARAMETER;
    if (dmem == 0) dmem = 1;
    status = TfaBfSet(dc, BF_DMEM, (USHORT)dmem);
    if (!NT_SUCCESS(status)) return status;
    status = TfaRegWrite(dc, 0x91, (USHORT)off);
    if (!NT_SUCCESS(status)) return status;
    n = words * 3;
    status = TfaBurstRead(dc, 0x92, b, n);
    if (!NT_SUCCESS(status)) return status;
    for (i = 0; i < words; i++) out[i] = TfaSign24(&b[i * 3]);
    return STATUS_SUCCESS;
}

static NTSTATUS TfaWriteMem(PDEVICE_CONTEXT dc, ULONG addr, INT val, USHORT memtype)
{
    NTSTATUS status;
    UCHAR b[3];

    status = TfaBfSet(dc, BF_DMEM, memtype);
    if (!NT_SUCCESS(status)) return status;
    status = TfaRegWrite(dc, 0x91, (USHORT)(addr & 0xFFFF));
    if (!NT_SUCCESS(status)) return status;
    TfaData2Bytes(val, b);
    return TfaBurstWrite(dc, 0x92, b, 3);
}

static NTSTATUS TfaRunColdboot(PDEVICE_CONTEXT dc, USHORT state)
{
    NTSTATUS status;
    USHORT acs = 0;
    int t;

    for (t = 0; t < 10; t++) {
        status = TfaBfGet(dc, BF_ACS, &acs);
        if (!NT_SUCCESS(status)) return status;
        if (acs == state) return STATUS_SUCCESS;
        status = TfaWriteMem(dc, 0x8100, state, 3);   /* IOMEM */
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_UNSUCCESSFUL;
}

static INT TfaDspPatch(PDEVICE_CONTEXT dc, const UCHAR *ph, ULONG len)
{
    NTSTATUS status;
    INT checkrev, checkaddress, checkvalue;
    ULONG idx;

    if (len < 6) return -2;
    checkrev = ph[0];
    if (checkrev != 0xFF && checkrev != 0x94) return -2;
    checkaddress = (ph[1] << 8) + ph[2];
    checkvalue = (ph[3] << 16) + (ph[4] << 8) + ph[5];
    if (checkaddress != 0xFFFF) {
        USHORT clks = 0;
        INT val = 0;
        status = TfaBfGet(dc, BF_CLKS, &clks);
        if (!NT_SUCCESS(status) || clks != 1) return -3;
        status = TfaReadMem(dc, (ULONG)checkaddress, 1, &val);
        if (!NT_SUCCESS(status)) return -100;
        if ((val & 0xFFFFFF) != checkvalue) return -2;
    } else if (checkvalue != 0xFFFFFF && checkvalue != 0) {
        INT revid = (ph[5] << 8) | ph[0];
        if (revid != 0x1A94) return -2;
    }
    status = TfaRunColdboot(dc, 1);
    if (!NT_SUCCESS(status)) return -3;

    idx = 6;
    while (idx < len) {
        ULONG size = ph[idx] + (ph[idx + 1] * 256);
        idx += 2;
        if (idx + size > len) return -2;
        if (size >= 1) {
            status = TfaBurstWrite(dc, ph[idx], &ph[idx + 1], size - 1);
            if (!NT_SUCCESS(status)) return -100;
        }
        idx += size;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* TFA9894 init sequence                                               */
/* ------------------------------------------------------------------ */

/* pinmux GPIO58..61 -> qua_mi2s (func 1, 8 mA, oe=1, no pull): ctl=0x2C4; io 58/59=2 (out-high), 60/61=0.
 * Restores GPIO57 (MCLK, untouched by Linux) to its boot default 0x1/0. Returns FALSE if readback fails. */
static BOOLEAN TfaPinmux(void)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *regs;
    ULONG i, pin;
    BOOLEAN ok = TRUE;

    pa.QuadPart = TFA_PINMUX57_PHYS;
    regs = (volatile ULONG *)MmMapIoSpace(pa, 0x5000u, MmNonCached);
    if (regs == NULL) return FALSE;
    /* GPIO57 -> default input (ctl=0x1, io=0) */
    regs[1] = 0u;
    KeMemoryBarrier();
    regs[0] = 0x1u;
    /* GPIO58..61: index stride 0x400 ULONGs = 0x1000 bytes */
    for (i = 0; i < 4; i++) {
        pin = 58 + i;
        regs[(i + 1) * 0x400 + 1] = (pin == 58 || pin == 59) ? 2u : 0u;
        KeMemoryBarrier();
        regs[(i + 1) * 0x400] = TFA_GPIO_PINMUX_CTL;
    }
    KeMemoryBarrier();
    for (i = 0; i < 4; i++) {
        if (regs[(i + 1) * 0x400] != TFA_GPIO_PINMUX_CTL) ok = FALSE;
    }
    MmUnmapIoSpace((PVOID)regs, 0x5000u);
    return ok;
}

static VOID TfaReadPins(TFA9894_PINS *pins)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *regs;
    ULONG k;

    RtlZeroMemory(pins, sizeof(*pins));
    pa.QuadPart = TFA_PINMUX57_PHYS;
    regs = (volatile ULONG *)MmMapIoSpace(pa, 0x5000u, MmNonCached);
    if (regs == NULL) return;
    for (k = 0; k < 5; k++) {
        pins->Ctl[k] = regs[k * 0x400];
        pins->Io[k] = regs[k * 0x400 + 1];
    }
    MmUnmapIoSpace((PVOID)regs, 0x5000u);
}

static NTSTATUS TfaInit9894(PDEVICE_CONTEXT dc)
{
    static const USHORT seq[][2] = {
        {0x00, 0xA245}, {0x01, 0x15DA}, {0x02, 0x5288}, {0x52, 0xBE17}, {0x53, 0x0DBE},
        {0x56, 0x05C3}, {0x57, 0x0344}, {0x61, 0x0032}, {0x71, 0x00CF}, {0x72, 0x34A9},
        {0x73, 0x38C8}, {0x76, 0x0067}, {0x80, 0x0000}, {0x81, 0x5799}, {0x82, 0x0104}
    };
    NTSTATUS status;
    USHORT v = 0;
    ULONG i;

    status = TfaRegWrite(dc, 0x0F, 0x5A6B);
    if (!NT_SUCCESS(status)) return status;
    status = TfaRegRead(dc, 0xFB, &v);
    if (!NT_SUCCESS(status)) return status;
    status = TfaRegWrite(dc, 0xA0, (USHORT)(v ^ 0x005A));
    if (!NT_SUCCESS(status)) return status;
    for (i = 0; i < RTL_NUMBER_OF(seq); i++) {
        status = TfaRegWrite(dc, (UCHAR)seq[i][0], seq[i][1]);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN TfaVstepMax2(PDEVICE_CONTEXT dc, const UCHAR *vp, ULONG len)
{
    BOOLEAN ok = TRUE;
    ULONG off = 40;
    ULONG nrreg, mi, nmsg, p, j, k;
    BOOLEAN needsReset;
    USHORT acs = 0;

    if (len < 41) return FALSE;
    nrreg = vp[off];
    mi = off + 1 + nrreg * 4;
    if (mi >= len) return FALSE;
    nmsg = vp[mi];
    p = mi;
    if (!NT_SUCCESS(TfaBfGet(dc, BF_ACS, &acs))) return FALSE;
    needsReset = (acs == 1);

    for (j = 0; j < nmsg; j++) {
        ULONG typ, ln, L;
        UCHAR cmd[3];
        PUCHAR buf;
        INT r;
        if (p + 4 > len) { ok = FALSE; break; }
        typ = vp[p + 1];
        ln = ((ULONG)vp[p + 2] << 16) | ((ULONG)vp[p + 3] << 8) | vp[p + 4];
        if (typ != 3) {
            L = (ln - 1) * 3;
            if (p + 8 + L > len) { ok = FALSE; break; }
            cmd[0] = vp[p + 5]; cmd[1] = vp[p + 6]; cmd[2] = vp[p + 7];
            if (needsReset) {
                if (typ == 0) cmd[2] = 0x00;
                else if (typ == 2) cmd[2] = 0x07;
            }
            buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 3 + L, TFA_POOL_TAG);
            if (buf == NULL) { ok = FALSE; break; }
            RtlCopyMemory(buf, cmd, 3);
            RtlCopyMemory(buf + 3, vp + p + 8, L);
            r = TfaDspMsg(dc, buf, 3 + L);
            ExFreePoolWithTag(buf, TFA_POOL_TAG);
            if (r != 0) ok = FALSE;
        }
        p = p + 4 + (typ == 3 ? ln : ln * 3);
    }

    for (k = 0; k < nrreg; k++) {
        ULONG o = off + 1 + k * 4;
        USHORT w0, w1, field, value;
        if (o + 4 > len) { ok = FALSE; break; }
        w0 = (USHORT)(vp[o] | (vp[o + 1] << 8));
        w1 = (USHORT)(vp[o + 2] | (vp[o + 3] << 8));
        field = (USHORT)((w0 >> 8) | (w0 << 8));
        value = (USHORT)(w1 >> 8);
        if (!NT_SUCCESS(TfaBfSet(dc, field, value))) ok = FALSE;
    }
    return ok;
}

/* full init; called from PASSIVE work item with lock held.
 * returns TFA_INIT_OK / TFA_INIT_FAIL / TFA_INIT_NOCLK (deferred until CLKS=1) */
static ULONG TfaRunInit(PDEVICE_CONTEXT dc)
{
    NTSTATUS status;
    USHORT rev = 0, audfs = 0, fractdel = 0, v = 0;
    ULONG i;
    BOOLEAN stable = FALSE, ok;
    INT e, api = 0;

    if (!TfaPinmux()) return TFA_INIT_FAIL;

    status = TfaRegRead(dc, 0x03, &rev);
    if (!NT_SUCCESS(status) || rev != 0x1A94) return TFA_INIT_FAIL;

    if (!NT_SUCCESS(TfaBfGet(dc, BF_AUDFS, &audfs))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfGet(dc, BF_FRACTDEL, &fractdel))) return TFA_INIT_FAIL;

    if (!NT_SUCCESS(TfaRegWrite(dc, 0x00, 0x0002))) return TFA_INIT_FAIL;   /* I2CR */
    if (!NT_SUCCESS(TfaBfSetVol(dc, BF_RST, 1))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaInit9894(dc))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_AUDFS, audfs))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_FRACTDEL, fractdel))) return TFA_INIT_FAIL;

    for (i = 0; i < RTL_NUMBER_OF(TFA_DEV_BF); i += 2)
        if (!NT_SUCCESS(TfaBfSet(dc, TFA_DEV_BF[i], TFA_DEV_BF[i + 1]))) return TFA_INIT_FAIL;
    for (i = 0; i < RTL_NUMBER_OF(TFA_PROF_BF); i += 2)
        if (!NT_SUCCESS(TfaBfSet(dc, TFA_PROF_BF[i], TFA_PROF_BF[i + 1]))) return TFA_INIT_FAIL;

    if (!NT_SUCCESS(TfaBfSet(dc, BF_SBSL, 0))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_MANSCONF, 1))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_PWDN, 0))) return TFA_INIT_FAIL;
    /* hold muted while waiting for clocks */
    if (!NT_SUCCESS(TfaBfSet(dc, BF_CFSM, 1))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_AMPE, 0))) return TFA_INIT_FAIL;
    for (i = 0; i < 50; i++) {
        if (!dc->D0Active) return TFA_INIT_FAIL;
        if (NT_SUCCESS(TfaBfGet(dc, BF_CLKS, &v)) && v == 1) { stable = TRUE; break; }
        TfaDelayMs(10);
    }
    if (!stable) return TFA_INIT_NOCLK;   /* I2S clock not running yet: retry when CLKS=1 */

    if (!NT_SUCCESS(TfaRunColdboot(dc, 1))) return TFA_INIT_FAIL;

    e = TfaDspPatch(dc, TFA_PATCH, sizeof(TFA_PATCH));
    if (e != 0) return TFA_INIT_FAIL;

    if (!NT_SUCCESS(TfaWriteMem(dc, 512, 0, 1))) return TFA_INIT_FAIL;  /* XMEM count_boot */
    if (!NT_SUCCESS(TfaBfSetVol(dc, BF_RST, 0))) return TFA_INIT_FAIL;
    TfaDelayMs(50);

    status = TfaReadMem(dc, 521, 1, &api);
    ok = NT_SUCCESS(status) && (api != 0);

    for (i = 0; i < RTL_NUMBER_OF(TFA_CMDS); i++) {
        if (!dc->D0Active) return TFA_INIT_FAIL;
        if (TfaDspMsg(dc, TFA_CMDS[i], TFA_CMD_LEN[i]) != 0) ok = FALSE;
    }
    if (TfaDspMsg(dc, TFA_SPEAKER_MSG, sizeof(TFA_SPEAKER_MSG)) != 0) ok = FALSE;
    if (TfaDspMsg(dc, TFA_EXC_MSG, sizeof(TFA_EXC_MSG)) != 0) ok = FALSE;
    if (!TfaVstepMax2(dc, TFA_VSTEP, sizeof(TFA_VSTEP))) ok = FALSE;

    if (!NT_SUCCESS(TfaBfSetVol(dc, BF_SWPROFIL, 1))) ok = FALSE;
    if (!NT_SUCCESS(TfaBfSetVol(dc, BF_SWVSTEP, 1))) ok = FALSE;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_MANAOOSC, 0))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_PWDN, 0))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_MANSCONF, 1))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_SBSL, 1))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_CFSM, 1))) return TFA_INIT_FAIL;
    if (!NT_SUCCESS(TfaBfSet(dc, BF_AMPE, 0))) return TFA_INIT_FAIL;   /* OPERATING | MUTE */

    if (ok) {
        if (!NT_SUCCESS(TfaBfSet(dc, BF_VOL, TFA_BOOT_VOL_CODE))) return TFA_INIT_FAIL;
        dc->VolCode = TFA_BOOT_VOL_CODE;
        /* The amp stays muted here: the coupling poll (CLKS=1) unmutes it, the
         * volume service owns VOL afterwards. */
        return TFA_INIT_OK;
    }
    return TFA_INIT_FAIL;
}

static VOID TfaSetPowerCtl(PDEVICE_CONTEXT dc, BOOLEAN on)
{
    USHORT r51 = 0, r0 = 0;

    if (NT_SUCCESS(TfaRegRead(dc, 0x51, &r51))) {
        USHORT nv = on ? (USHORT)(r51 & ~0x0008) : (USHORT)(r51 | 0x0008);  /* CFSM */
        if (nv != r51) TfaRegWrite(dc, 0x51, nv);
    }
    if (NT_SUCCESS(TfaRegRead(dc, 0x00, &r0))) {
        USHORT nv = on ? (USHORT)(r0 | 0x0008) : (USHORT)(r0 & ~0x0008);    /* AMPE */
        if (nv != r0) TfaRegWrite(dc, 0x00, nv);
    }
}

static VOID TfaCouplingPoll(PDEVICE_CONTEXT dc)
{
    USHORT r10 = 0;

    if (!NT_SUCCESS(TfaRegRead(dc, 0x10, &r10))) return;
    if ((r10 >> 6) & 1) {          /* CLKS: I2S clock present -> playing */
        dc->IdleCount = 0;
        if (!dc->Powered) { TfaSetPowerCtl(dc, TRUE); dc->Powered = TRUE; }
    } else if (dc->Powered) {
        dc->IdleCount++;
        if (dc->IdleCount >= 8) { TfaSetPowerCtl(dc, FALSE); dc->Powered = FALSE; dc->IdleCount = 0; }
    }
}

/* ------------------------------------------------------------------ */
/* WDF callbacks                                                       */
/* ------------------------------------------------------------------ */

static VOID TfaTimerFunc(WDFTIMER Timer)
{
    WDFDEVICE dev = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PDEVICE_CONTEXT dc = GetDeviceContext(dev);
    WdfWorkItemEnqueue(dc->CouplingWork);
}

static VOID TfaInitWorkItem(WDFWORKITEM WorkItem)
{
    PDEVICE_CONTEXT dc = GetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    ULONG r = TFA_INIT_FAIL;

    if (!dc->D0Active) return;
    WdfWaitLockAcquire(dc->Lock, NULL);
    if (dc->D0Active && !dc->Ready && !dc->InitFailed) {
        dc->WaitClock = FALSE;
        if (NT_SUCCESS(TfaOpenTarget(dc))) {
            r = TfaRunInit(dc);
        }
        if (r == TFA_INIT_OK) {
            dc->Ready = TRUE;
            dc->InitFailed = FALSE;
            dc->Powered = FALSE;       /* muted after init until CLKS=1 */
            dc->IdleCount = 0;
        } else if (r == TFA_INIT_NOCLK) {
            dc->WaitClock = TRUE;      /* I2S clock absent: retry from coupling timer */
        } else {
            dc->InitFailed = TRUE;
            dc->Ready = FALSE;
        }
    }
    WdfWaitLockRelease(dc->Lock);
}

static VOID TfaCouplingWorkItem(WDFWORKITEM WorkItem)
{
    PDEVICE_CONTEXT dc = GetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    BOOLEAN reinit = FALSE;

    if (!dc->D0Active) return;
    WdfWaitLockAcquire(dc->Lock, NULL);
    if (dc->D0Active && dc->Ready) {
        TfaCouplingPoll(dc);
    } else if (dc->D0Active && dc->WaitClock) {
        USHORT r10 = 0;
        if (NT_SUCCESS(TfaRegRead(dc, 0x10, &r10)) && ((r10 >> 6) & 1)) reinit = TRUE;
    }
    WdfWaitLockRelease(dc->Lock);
    if (reinit) WdfWorkItemEnqueue(dc->InitWork);
    if (dc->D0Active) {
        WdfTimerStart(dc->Timer, WDF_REL_TIMEOUT_IN_MS(60));
    }
}

static VOID TfaFillStatus(PDEVICE_CONTEXT dc, TFA9894_STATUS *st)
{
    USHORT r = 0;

    RtlZeroMemory(st, sizeof(*st));
    st->Ready = dc->Ready ? 1u : 0u;
    st->InitFailed = dc->InitFailed ? 1u : 0u;
    st->Powered = dc->Powered ? 1u : 0u;
    st->VolCode = dc->VolCode;
    st->Muted = dc->Muted ? 1u : 0u;
    if (dc->IoTarget != NULL) {
        if (NT_SUCCESS(TfaRegRead(dc, 0x00, &r))) st->Reg00 = r;
        if (NT_SUCCESS(TfaRegRead(dc, 0x10, &r))) st->Reg10 = r;
        if (NT_SUCCESS(TfaRegRead(dc, 0x51, &r))) st->Reg51 = r;
    }
}

/* write VOL field (reg 0x51 bits 8..15), keeping low byte (CFSM) */
static NTSTATUS TfaWriteVolField(PDEVICE_CONTEXT dc, UCHAR code)
{
    USHORT r51 = 0;
    USHORT nv;
    NTSTATUS status;

    status = TfaRegRead(dc, 0x51, &r51);
    if (!NT_SUCCESS(status)) return status;
    nv = (USHORT)((r51 & 0x00FF) | ((USHORT)code << 8));
    if (nv == r51) return STATUS_SUCCESS;
    return TfaRegWrite(dc, 0x51, nv);
}

static VOID TfaEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    PDEVICE_CONTEXT dc = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_SUCCESS;
    PVOID inBuf = NULL, outBuf = NULL;
    size_t inLen = 0, outLen = 0;
    TFA9894_STATUS st;
    ULONG code = 0;

    if (OutputBufferLength < sizeof(TFA9894_STATUS)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }

    if (IoControlCode == IOCTL_TFA9894_SET_VOLUME || IoControlCode == IOCTL_TFA9894_SET_MUTE) {
        if (InputBufferLength < sizeof(ULONG)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), &inBuf, &inLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        code = *(PULONG)inBuf;
        if (IoControlCode == IOCTL_TFA9894_SET_VOLUME && code > 255) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(TFA9894_STATUS), &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }

        WdfWaitLockAcquire(dc->Lock, NULL);
        if (!dc->Ready) {
            status = STATUS_DEVICE_NOT_READY;
        } else if (IoControlCode == IOCTL_TFA9894_SET_VOLUME) {
            dc->Muted = (code == 0xFF) ? TRUE : FALSE;
            if (!dc->Muted) dc->VolCode = code;
            status = TfaWriteVolField(dc, (UCHAR)code);
        } else {
            if (code != 0) {
                dc->Muted = TRUE;
                status = TfaWriteVolField(dc, 0xFF);
            } else {
                dc->Muted = FALSE;
                status = TfaWriteVolField(dc, (UCHAR)dc->VolCode);
            }
        }
        TfaFillStatus(dc, &st);
        WdfWaitLockRelease(dc->Lock);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(outBuf, &st, sizeof(st));
            WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(st));
        } else {
            WdfRequestComplete(Request, status);
        }
        return;
    }

    if (IoControlCode == IOCTL_TFA9894_GET_STATUS) {
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(TFA9894_STATUS), &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        WdfWaitLockAcquire(dc->Lock, NULL);
        TfaFillStatus(dc, &st);
        WdfWaitLockRelease(dc->Lock);
        RtlCopyMemory(outBuf, &st, sizeof(st));
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(st));
        return;
    }

    if (IoControlCode == IOCTL_TFA9894_GET_PINS) {
        TFA9894_PINS pins;
        if (OutputBufferLength < sizeof(TFA9894_PINS)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(TFA9894_PINS), &outBuf, &outLen);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        TfaReadPins(&pins);
        RtlCopyMemory(outBuf, &pins, sizeof(pins));
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(pins));
        return;
    }

    WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
}

NTSTATUS TfaEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDEVICE_CONTEXT dc = GetDeviceContext(Device);
    ULONG i, count;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    PAGED_CODE();

    dc->HasI2c = FALSE;
    dc->I2cConnectionId.QuadPart = 0;
    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d == NULL) continue;
        if (d->Type == CmResourceTypeConnection &&
            d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            dc->I2cConnectionId.LowPart = d->u.Connection.IdLowPart;
            dc->I2cConnectionId.HighPart = d->u.Connection.IdHighPart;
            dc->HasI2c = TRUE;
            break;
        }
    }
    if (dc->HasI2c) (VOID)TfaOpenTarget(dc);   /* best effort; D0Entry retries */
    return dc->HasI2c ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

NTSTATUS TfaEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PDEVICE_CONTEXT dc = GetDeviceContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    dc->D0Active = TRUE;
    dc->Ready = FALSE;
    dc->InitFailed = FALSE;
    dc->WaitClock = FALSE;
    dc->Powered = FALSE;
    dc->IdleCount = 0;
    WdfWorkItemEnqueue(dc->InitWork);
    WdfTimerStart(dc->Timer, WDF_REL_TIMEOUT_IN_MS(600));
    return STATUS_SUCCESS;
}

NTSTATUS TfaEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PDEVICE_CONTEXT dc = GetDeviceContext(Device);
    UNREFERENCED_PARAMETER(TargetState);

    dc->D0Active = FALSE;
    WdfTimerStop(dc->Timer, TRUE);
    WdfWorkItemFlush(dc->InitWork);
    WdfWorkItemFlush(dc->CouplingWork);

    WdfWaitLockAcquire(dc->Lock, NULL);
    if (dc->IoTarget != NULL && dc->Ready) {
        TfaSetPowerCtl(dc, FALSE);   /* mute before power down */
    }
    TfaCloseTarget(dc);
    WdfWaitLockRelease(dc->Lock);

    dc->Ready = FALSE;
    dc->WaitClock = FALSE;
    dc->Powered = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS TfaEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;
    PDEVICE_CONTEXT dc;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFQUEUE queue;
    WDF_WORKITEM_CONFIG wiCfg;
    WDF_TIMER_CONFIG timerCfg;
    WDF_OBJECT_ATTRIBUTES objAttrs;
    DECLARE_CONST_UNICODE_STRING(symLink, L"\\DosDevices\\Tfa9894");

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = TfaEvtPrepareHardware;
    pnp.EvtDeviceD0Entry = TfaEvtD0Entry;
    pnp.EvtDeviceD0Exit = TfaEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) return status;

    dc = GetDeviceContext(device);
    RtlZeroMemory(dc, sizeof(*dc));
    dc->Device = device;

    status = WdfDeviceCreateSymbolicLink(device, &symLink);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TFA9894, NULL);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = device;
    status = WdfWaitLockCreate(&objAttrs, &dc->Lock);
    if (!NT_SUCCESS(status)) return status;

    WDF_TIMER_CONFIG_INIT(&timerCfg, TfaTimerFunc);
    objAttrs.ParentObject = device;
    status = WdfTimerCreate(&timerCfg, &objAttrs, &dc->Timer);
    if (!NT_SUCCESS(status)) return status;

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, TfaInitWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &objAttrs, &dc->InitWork);
    if (!NT_SUCCESS(status)) return status;

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, TfaCouplingWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &objAttrs, &dc->CouplingWork);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TfaEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &queue);
    return status;
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TfaEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
