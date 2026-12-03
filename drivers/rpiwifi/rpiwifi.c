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

/* ---- static capability tables (placeholders for the CYW43455: 1x1 2.4/5 GHz a/b/g/n; real values come from the firmware later) ---- */
static WIFI_PHY_INFO g_PhyInfo[4];
static WDI_PHY_TYPE g_PhyList24[3] = { WDI_PHY_TYPE_HRDSSS, WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_HT };
static WDI_PHY_TYPE g_PhyList5[2]  = { WDI_PHY_TYPE_OFDM, WDI_PHY_TYPE_HT };
static WDI_CHANNEL_MAPPING_ENTRY g_Chan24[13];
static WDI_CHANNEL_MAPPING_ENTRY g_Chan5[25];
static UINT32 g_Width20[1] = { 20 };
static WIFI_BAND_INFO g_BandInfo[2];
static DOT11_AUTH_CIPHER_PAIR g_AuthCipher[2];
static const UCHAR g_Chan5List[25] = { 36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165 };
static const UCHAR g_Mac[6] = { 0xDC, 0xA6, 0x32, 0xF3, 0x4C, 0xDD };   /* placeholder = the chip MAC read in M4c; later read from firmware */

static VOID FillRates(WIFI_PHY_INFO *pi, WDI_PHY_TYPE type, const USHORT *rates, ULONG n)
{
    ULONG i;
    RtlZeroMemory(pi, sizeof(*pi));
    pi->PhyType = type;
    pi->NumberDataRateEntries = n;
    for (i = 0; i < n && i < WDI_MAX_DATA_RATE_ENTRIES; i++) {
        pi->DataRateList[i].DataRateFlag = WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE;
        pi->DataRateList[i].DataRateValue = rates[i];                  /* units of 500 kbps */
    }
}

static NTSTATUS SetCapabilities(_In_ WDFDEVICE Device)
{
    static const USHORT r11b[] = { 2, 4, 11, 22 };
    static const USHORT r11g[] = { 12, 18, 24, 36, 48, 72, 96, 108 };
    static const USHORT r11n[] = { 13, 26, 39, 52, 78, 104, 117, 130, 144 };
    WIFI_DEVICE_CAPABILITIES dev;
    WIFI_PHY_CAPABILITIES phy;
    WIFI_BAND_CAPABILITIES band;
    WIFI_STATION_CAPABILITIES sta;
    NTSTATUS st;
    ULONG i;

    WIFI_DEVICE_CAPABILITIES_INIT(&dev);
    dev.HardwareRadioState = TRUE;
    dev.SoftwareRadioState = TRUE;
    RtlCopyMemory(dev.FirmwareVersion, "rpiwifi M5b skeleton", sizeof("rpiwifi M5b skeleton"));
    dev.NumRxStreams = 1;
    dev.NumTxStreams = 1;
    st = WifiDeviceSetDeviceCapabilities(Device, &dev);
    if (!NT_SUCCESS(st)) return st;

    FillRates(&g_PhyInfo[0], WDI_PHY_TYPE_HRDSSS, r11b, RTL_NUMBER_OF(r11b));
    FillRates(&g_PhyInfo[1], WDI_PHY_TYPE_ERP,    r11g, RTL_NUMBER_OF(r11g));
    FillRates(&g_PhyInfo[2], WDI_PHY_TYPE_OFDM,   r11g, RTL_NUMBER_OF(r11g));
    FillRates(&g_PhyInfo[3], WDI_PHY_TYPE_HT,     r11n, RTL_NUMBER_OF(r11n));
    RtlZeroMemory(&phy, sizeof(phy));                                 /* WiFiCx 1.0 headers have no *_INIT helper for PHY/band caps */
    phy.Size = sizeof(phy);
    phy.NumPhyTypes = RTL_NUMBER_OF(g_PhyInfo);
    phy.PhyInfoList = g_PhyInfo;
    st = WifiDeviceSetPhyCapabilities(Device, &phy);
    if (!NT_SUCCESS(st)) return st;

    for (i = 0; i < RTL_NUMBER_OF(g_Chan24); i++) { g_Chan24[i].ChannelNumber = i + 1; g_Chan24[i].ChannelCenterFrequency = 2412 + 5 * i; }
    for (i = 0; i < RTL_NUMBER_OF(g_Chan5); i++)  { g_Chan5[i].ChannelNumber = g_Chan5List[i]; g_Chan5[i].ChannelCenterFrequency = 5000 + 5 * g_Chan5List[i]; }
    RtlZeroMemory(g_BandInfo, sizeof(g_BandInfo));
    g_BandInfo[0].BandID = WDI_BAND_ID_2400; g_BandInfo[0].BandState = TRUE;
    g_BandInfo[0].NumValidPhyTypes = RTL_NUMBER_OF(g_PhyList24); g_BandInfo[0].ValidPhyTypeList = g_PhyList24;
    g_BandInfo[0].NumValidChannelTypes = RTL_NUMBER_OF(g_Chan24); g_BandInfo[0].ValidChannelTypes = g_Chan24;
    g_BandInfo[0].NumChannelWidths = 1; g_BandInfo[0].ChannelWidthList = g_Width20;
    g_BandInfo[1].BandID = WDI_BAND_ID_5000; g_BandInfo[1].BandState = TRUE;
    g_BandInfo[1].NumValidPhyTypes = RTL_NUMBER_OF(g_PhyList5); g_BandInfo[1].ValidPhyTypeList = g_PhyList5;
    g_BandInfo[1].NumValidChannelTypes = RTL_NUMBER_OF(g_Chan5); g_BandInfo[1].ValidChannelTypes = g_Chan5;
    g_BandInfo[1].NumChannelWidths = 1; g_BandInfo[1].ChannelWidthList = g_Width20;
    RtlZeroMemory(&band, sizeof(band));
    band.Size = sizeof(band);
    band.NumBands = RTL_NUMBER_OF(g_BandInfo);
    band.BandInfoList = g_BandInfo;
    st = WifiDeviceSetBandCapabilities(Device, &band);
    if (!NT_SUCCESS(st)) return st;

    g_AuthCipher[0].AuthAlgoId = DOT11_AUTH_ALGO_80211_OPEN; g_AuthCipher[0].CipherAlgoId = DOT11_CIPHER_ALGO_NONE;
    g_AuthCipher[1].AuthAlgoId = DOT11_AUTH_ALGO_RSNA_PSK;   g_AuthCipher[1].CipherAlgoId = DOT11_CIPHER_ALGO_CCMP;
    WIFI_STATION_CAPABILITIES_INIT(&sta);
    sta.ScanSSIDListSize = 4;
    sta.DesiredSSIDListSize = 1;
    sta.PrivacyExemptionListSize = 32;
    sta.KeyMappingTableSize = 32;
    sta.DefaultKeyTableSize = 4;
    sta.WEPKeyValueMaxLength = 0;
    sta.MaxNumPerSTA = 1;
    sta.NumSupportedUnicastAlgorithms = RTL_NUMBER_OF(g_AuthCipher);
    sta.UnicastAlgorithmsList = g_AuthCipher;
    sta.NumSupportedMulticastDataAlgorithms = RTL_NUMBER_OF(g_AuthCipher);
    sta.MulticastDataAlgorithmsList = g_AuthCipher;
    return WifiDeviceSetStationCapabilities(Device, &sta);
}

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
    UNREFERENCED_PARAMETER(Resources); UNREFERENCED_PARAMETER(ResourcesTranslated);
    return SetCapabilities(Device);                                   /* device / PHY / band / station capabilities (placeholders) */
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
    NET_ADAPTER_LINK_LAYER_CAPABILITIES llc;
    NET_ADAPTER_TX_CAPABILITIES txCap;
    NET_ADAPTER_RX_CAPABILITIES rxCap;
    NET_ADAPTER_LINK_LAYER_ADDRESS addr;
    NET_ADAPTER_LINK_STATE link;
    WDF_OBJECT_ATTRIBUTES attr;
    NETADAPTER adapter;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Device);

    if (WifiAdapterInitGetType(AdapterInit) != WIFI_ADAPTER_EXTENSIBLE_STATION) return STATUS_NOT_SUPPORTED;   /* station only for now */

    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dp, EvtAdapterCreateTxQueue, EvtAdapterCreateRxQueue);
    NetAdapterInitSetDatapathCallbacks(AdapterInit, &dp);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    st = NetAdapterCreate(AdapterInit, &attr, &adapter);
    if (!NT_SUCCESS(st)) return st;

    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&llc, 72000000ULL, 72000000ULL);
    NetAdapterSetLinkLayerCapabilities(adapter, &llc);
    NetAdapterSetLinkLayerMtuSize(adapter, 1500);
    NET_ADAPTER_TX_CAPABILITIES_INIT(&txCap, 1);
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rxCap, 1600, 1);
    NetAdapterSetDataPathCapabilities(adapter, &txCap, &rxCap);
    NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&addr, 6, g_Mac);
    NetAdapterSetPermanentLinkLayerAddress(adapter, &addr);
    NetAdapterSetCurrentLinkLayerAddress(adapter, &addr);
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&link);
    NetAdapterSetLinkState(adapter, &link);

    st = WifiAdapterInitialize(adapter);
    if (!NT_SUCCESS(st)) return st;
    return NetAdapterStart(adapter);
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
