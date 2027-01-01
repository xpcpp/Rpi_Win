// K1/K2: WDM SDIO function driver for CYW43455 F1. No network objects.
// WDM (not KMDF) on purpose: see the header comment in drivers/sdio-probe/sdioprobe.c.
#include <ntddk.h>
#include <initguid.h>
#include <ntddsd.h>
#include "wlan.h"

struct DevCtx {
    PDEVICE_OBJECT Lower;
    PDEVICE_OBJECT Pdo;
    SDBUS_INTERFACE_STANDARD Bus;
    BOOLEAN BusOpen;
    PKTHREAD Worker;
    Wlan W;
};

static UNICODE_STRING g_Params;   // <service key>\Parameters
static WCHAR g_ParamsBuf[300];

static void Crumb(PCWSTR name, ULONG value)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, g_ParamsBuf, name, REG_DWORD, &value, sizeof(value));
}

// One-shot gate: Armed=1 lets exactly one start touch the bus.
static BOOLEAN TakeArm()
{
    ULONG armed = 0, zero = 0;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    InitializeObjectAttributes(&oa, &g_Params, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_READ | KEY_WRITE, &oa))) return FALSE;

    UNICODE_STRING name = RTL_CONSTANT_STRING(L"Armed");
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG len = 0;
    auto info = reinterpret_cast<PKEY_VALUE_PARTIAL_INFORMATION>(buf);
    if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, info, sizeof(buf), &len)) &&
        info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
        armed = *reinterpret_cast<ULONG *>(info->Data);
    }
    // Disarm must reach the disk before the bus is touched.
    if (armed == 1 && (!NT_SUCCESS(ZwSetValueKey(key, &name, 0, REG_DWORD, &zero, sizeof(zero))) ||
                       !NT_SUCCESS(ZwFlushKey(key)))) {
        armed = 0;
    }
    ZwClose(key);
    return armed == 1;
}

static void CloseBus(DevCtx *c)
{
    // The worker uses the bus: stop and wait for it first.
    InterlockedExchange(&c->W.Stop, 1);
    if (c->Worker) {
        KeWaitForSingleObject(c->Worker, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->Worker);
        c->Worker = NULL;
    }
    if (c->BusOpen && c->Bus.InterfaceDereference) c->Bus.InterfaceDereference(c->Bus.Context);
    c->BusOpen = FALSE;
}

static NTSTATUS OpenBus(DevCtx *c)
{
    RtlZeroMemory(&c->Bus, sizeof(c->Bus));
    NTSTATUS st = SdBusOpenInterface(c->Pdo, &c->Bus, sizeof(c->Bus), SDBUS_INTERFACE_VERSION);
    if (!NT_SUCCESS(st)) return st;
    c->BusOpen = TRUE;

    SDBUS_INTERFACE_PARAMETERS ip;
    RtlZeroMemory(&ip, sizeof(ip));
    ip.Size = sizeof(ip);
    ip.TargetObject = c->Lower;
    st = c->Bus.InitializeInterface ? c->Bus.InitializeInterface(c->Bus.Context, &ip) : STATUS_NOT_SUPPORTED;
    if (!NT_SUCCESS(st)) CloseBus(c);
    return st;
}

static void Worker(PVOID context)
{
    WlanRun(&static_cast<DevCtx *>(context)->W);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// Firmware boot takes seconds, so it runs on its own thread, not inside the PnP IRP.
static void Start(DevCtx *c)
{
    if (!TakeArm()) { Crumb(L"Stage", 1); return; }   // device starts, bus untouched
    Crumb(L"Build", 2);
    Crumb(L"Done", 0);

    NTSTATUS st = OpenBus(c);
    Crumb(L"Open_St", (ULONG)st);
    if (!NT_SUCCESS(st)) return;

    RtlZeroMemory(&c->W, sizeof(c->W));
    c->W.Bus = c->Bus;
    c->W.Params = g_ParamsBuf;

    HANDLE thread;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    st = PsCreateSystemThread(&thread, THREAD_ALL_ACCESS, &oa, NULL, NULL, Worker, c);
    if (!NT_SUCCESS(st)) { Crumb(L"Thread_St", (ULONG)st); return; }
    ObReferenceObjectByHandle(thread, THREAD_ALL_ACCESS, NULL, KernelMode,
                              reinterpret_cast<PVOID *>(&c->Worker), NULL);
    ZwClose(thread);
}

static NTSTATUS PassDown(PDEVICE_OBJECT dev, PIRP irp)
{
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(static_cast<DevCtx *>(dev->DeviceExtension)->Lower, irp);
}

static NTSTATUS DispatchPower(PDEVICE_OBJECT dev, PIRP irp)
{
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(static_cast<DevCtx *>(dev->DeviceExtension)->Lower, irp);
}

static NTSTATUS DispatchPnp(PDEVICE_OBJECT dev, PIRP irp)
{
    auto c = static_cast<DevCtx *>(dev->DeviceExtension);
    switch (IoGetCurrentIrpStackLocation(irp)->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        NTSTATUS st = IoForwardIrpSynchronously(c->Lower, irp) ? irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
        if (NT_SUCCESS(st)) Start(c);   // bus errors stay in crumbs, never fail PnP
        irp->IoStatus.Status = st;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        CloseBus(c);
        irp->IoStatus.Status = STATUS_SUCCESS;
        return PassDown(dev, irp);
    case IRP_MN_REMOVE_DEVICE: {
        CloseBus(c);
        irp->IoStatus.Status = STATUS_SUCCESS;
        NTSTATUS st = PassDown(dev, irp);
        IoDetachDevice(c->Lower);
        IoDeleteDevice(dev);
        return st;
    }
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        irp->IoStatus.Status = STATUS_SUCCESS;
        return PassDown(dev, irp);
    default:
        return PassDown(dev, irp);
    }
}

static NTSTATUS AddDevice(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDevice(drv, sizeof(DevCtx), NULL, FILE_DEVICE_UNKNOWN,
                                 FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    auto c = static_cast<DevCtx *>(dev->DeviceExtension);
    RtlZeroMemory(c, sizeof(*c));
    c->Pdo = pdo;
    c->Lower = IoAttachDeviceToDeviceStack(dev, pdo);
    if (!c->Lower) { IoDeleteDevice(dev); return STATUS_NO_SUCH_DEVICE; }
    dev->Flags |= DO_POWER_PAGABLE;
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static void Unload(PDRIVER_OBJECT) {}

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING regPath)
{
    static const WCHAR suffix[] = L"\\Parameters";
    if (regPath->Length + sizeof(suffix) > sizeof(g_ParamsBuf)) return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(g_ParamsBuf, regPath->Buffer, regPath->Length);
    RtlCopyMemory(reinterpret_cast<PUCHAR>(g_ParamsBuf) + regPath->Length, suffix, sizeof(suffix));
    RtlInitUnicodeString(&g_Params, g_ParamsBuf);

    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) drv->MajorFunction[i] = PassDown;
    drv->MajorFunction[IRP_MJ_PNP] = DispatchPnp;
    drv->MajorFunction[IRP_MJ_POWER] = DispatchPower;
    drv->DriverExtension->AddDevice = AddDevice;
    drv->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
