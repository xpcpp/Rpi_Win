/*
 * rpiwifi.c - M5b skeleton: KMDF + NetAdapterCx + WiFiCx client driver for the Pi 4/400 CYW43455.
 * Only the framework plumbing for now (device, station adapter, empty datapath, every WiFiCx command
 * completed as "not supported"). The SDIO/firmware transport (sdioprobe.c) gets wired in later (M5c).
 */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <wificx.h>

typedef struct _RPIWIFI_DEV {
    ULONG Reserved;
} RPIWIFI_DEV, *PRPIWIFI_DEV;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RPIWIFI_DEV, GetDevCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WIFI_DEVICE_SEND_COMMAND EvtWifiSendCommand;
EVT_WIFI_DEVICE_CREATE_ADAPTER EvtWifiCreateAdapter;
EVT_WIFI_DEVICE_CREATE_WIFIDIRECTDEVICE EvtWifiCreateWfdDevice;
EVT_NET_ADAPTER_CREATE_TXQUEUE EvtAdapterCreateTxQueue;
EVT_NET_ADAPTER_CREATE_RXQUEUE EvtAdapterCreateRxQueue;
EVT_PACKET_QUEUE_ADVANCE EvtQueueAdvance;
EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED EvtQueueSetNotificationEnabled;
EVT_PACKET_QUEUE_CANCEL EvtQueueCancel;

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS EvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS st;
    WDFDEVICE dev;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WIFI_DEVICE_CONFIG wcfg;
    UNREFERENCED_PARAMETER(Driver);

    st = NetDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(st)) return st;
    st = WifiDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(st)) return st;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RPIWIFI_DEV);
    st = WdfDeviceCreate(&DeviceInit, &attr, &dev);
    if (!NT_SUCCESS(st)) return st;

    WIFI_DEVICE_CONFIG_INIT(&wcfg, WDI_VERSION_LATEST, EvtWifiSendCommand, EvtWifiCreateAdapter, EvtWifiCreateWfdDevice);
    return WifiDeviceInitialize(dev, &wcfg);
}

NTSTATUS EvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Resources, _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Resources); UNREFERENCED_PARAMETER(ResourcesTranslated);
    return STATUS_SUCCESS;                                            /* device/band/PHY/station capabilities come with M5c */
}

VOID EvtWifiSendCommand(_In_ WDFDEVICE Device, _In_ WIFIREQUEST Request)
{
    UNREFERENCED_PARAMETER(Device);
    WifiRequestComplete(Request, STATUS_NOT_SUPPORTED, 0);
}

NTSTATUS EvtWifiCreateWfdDevice(_In_ WDFDEVICE Device, _In_ WIFIDIRECT_DEVICE_INIT *WifiDirectDeviceInit)
{
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(WifiDirectDeviceInit);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS EvtWifiCreateAdapter(_In_ WDFDEVICE Device, _Inout_ NETADAPTER_INIT *AdapterInit)
{
    NET_ADAPTER_DATAPATH_CALLBACKS dp;
    WDF_OBJECT_ATTRIBUTES attr;
    NETADAPTER adapter;
    UNREFERENCED_PARAMETER(Device);

    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dp, EvtAdapterCreateTxQueue, EvtAdapterCreateRxQueue);
    NetAdapterInitSetDatapathCallbacks(AdapterInit, &dp);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    return NetAdapterCreate(AdapterInit, &attr, &adapter);
}

NTSTATUS EvtAdapterCreateTxQueue(_In_ NETADAPTER Adapter, _Inout_ NETTXQUEUE_INIT *TxQueueInit)
{
    NET_PACKET_QUEUE_CONFIG qcfg;
    WDF_OBJECT_ATTRIBUTES attr;
    NETPACKETQUEUE q;
    UNREFERENCED_PARAMETER(Adapter);
    NET_PACKET_QUEUE_CONFIG_INIT(&qcfg, EvtQueueAdvance, EvtQueueSetNotificationEnabled, EvtQueueCancel);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    return NetTxQueueCreate(TxQueueInit, &attr, &qcfg, &q);
}

NTSTATUS EvtAdapterCreateRxQueue(_In_ NETADAPTER Adapter, _Inout_ NETRXQUEUE_INIT *RxQueueInit)
{
    NET_PACKET_QUEUE_CONFIG qcfg;
    WDF_OBJECT_ATTRIBUTES attr;
    NETPACKETQUEUE q;
    UNREFERENCED_PARAMETER(Adapter);
    NET_PACKET_QUEUE_CONFIG_INIT(&qcfg, EvtQueueAdvance, EvtQueueSetNotificationEnabled, EvtQueueCancel);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    return NetRxQueueCreate(RxQueueInit, &attr, &qcfg, &q);
}

VOID EvtQueueAdvance(_In_ NETPACKETQUEUE Queue) { UNREFERENCED_PARAMETER(Queue); }
VOID EvtQueueSetNotificationEnabled(_In_ NETPACKETQUEUE Queue, _In_ BOOLEAN NotificationEnabled) { UNREFERENCED_PARAMETER(Queue); UNREFERENCED_PARAMETER(NotificationEnabled); }
VOID EvtQueueCancel(_In_ NETPACKETQUEUE Queue) { UNREFERENCED_PARAMETER(Queue); }
