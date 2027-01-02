// K3: WiFiCx client on a ROOT device: device, station adapter, empty queues.
// Every WiFiCx command is still completed as not supported (K4 implements them).
// The chip is not touched here; rpisdio owns it.
#include <ntddk.h>
#include <ntstrsafe.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <wificx.h>

typedef struct _RPIWIFI_DEV {
    ULONG Reserved;
} RPIWIFI_DEV, *PRPIWIFI_DEV;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RPIWIFI_DEV, GetDevCtx)

/* Breadcrumbs: <service key>\Crumbs\<name> = status/value, so a failed start can be diagnosed without a kernel debugger
 * (the key is derived from the RegistryPath DriverEntry received, so several driver variants never mix their results). */
static WCHAR g_CrumbKey[300];
static USHORT g_CrumbKeyBytes;

static VOID CrumbInit(_In_ PUNICODE_STRING RegistryPath)
{
    static const WCHAR suffix[] = L"\\Crumbs";
    USHORT n = RegistryPath->Length / sizeof(WCHAR);
    if (n > 250) n = 250;
    RtlCopyMemory(g_CrumbKey, RegistryPath->Buffer, n * sizeof(WCHAR));
    RtlCopyMemory(&g_CrumbKey[n], suffix, sizeof(suffix));          /* includes the terminating NUL */
    g_CrumbKeyBytes = (USHORT)((n + (sizeof(suffix) / sizeof(WCHAR)) - 1) * sizeof(WCHAR));
}

static NTSTATUS OpenParams(_In_ PUNICODE_STRING RegistryPath, _In_ ACCESS_MASK Access, _In_ BOOLEAN Create, _Out_ PHANDLE Handle)
{
    static const WCHAR suffix[] = L"\\Parameters";
    WCHAR path[300];
    UNICODE_STRING key;
    OBJECT_ATTRIBUTES oa;
    ULONG disp;
    USHORT n = RegistryPath->Length / sizeof(WCHAR);
    if (n > 250) n = 250;
    RtlCopyMemory(path, RegistryPath->Buffer, n * sizeof(WCHAR));
    RtlCopyMemory(&path[n], suffix, sizeof(suffix));
    key.Buffer = path; key.Length = (USHORT)((n + (sizeof(suffix) / sizeof(WCHAR)) - 1) * sizeof(WCHAR)); key.MaximumLength = sizeof(path);
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    return Create ? ZwCreateKey(Handle, Access, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp) : ZwOpenKey(Handle, Access, &oa);
}

static ULONG ReadParamDword(_In_ PUNICODE_STRING RegistryPath, _In_ PCWSTR Name, _In_ ULONG Default)
{
    UNICODE_STRING vn;
    HANDLE h;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    ULONG got = 0, v = Default;
    if (NT_SUCCESS(OpenParams(RegistryPath, KEY_QUERY_VALUE, FALSE, &h))) {
        RtlInitUnicodeString(&vn, Name);
        if (NT_SUCCESS(ZwQueryValueKey(h, &vn, KeyValuePartialInformation, buf, sizeof(buf), &got))) {
            PKEY_VALUE_PARTIAL_INFORMATION pi = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
            if (pi->Type == REG_DWORD && pi->DataLength == sizeof(ULONG)) v = *(PULONG)pi->Data;
        }
        ZwClose(h);
    }
    return v;
}

static NTSTATUS WriteParamDword(_In_ PUNICODE_STRING RegistryPath, _In_ PCWSTR Name, _In_ ULONG Value)
{
    UNICODE_STRING vn;
    HANDLE h;
    NTSTATUS st = OpenParams(RegistryPath, KEY_SET_VALUE, TRUE, &h);
    if (!NT_SUCCESS(st)) return st;
    RtlInitUnicodeString(&vn, Name);
    st = ZwSetValueKey(h, &vn, 0, REG_DWORD, &Value, sizeof(Value));
    if (NT_SUCCESS(st)) st = ZwFlushKey(h);
    ZwClose(h);
    return st;
}

static VOID Crumb(_In_ PCWSTR Name, _In_ ULONG Value)
{
    UNICODE_STRING key, vn;
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    ULONG disp;
    if (g_CrumbKeyBytes == 0) return;
    key.Buffer = g_CrumbKey; key.Length = g_CrumbKeyBytes; key.MaximumLength = (USHORT)sizeof(g_CrumbKey);
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&h, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        RtlInitUnicodeString(&vn, Name);
        (VOID)ZwSetValueKey(h, &vn, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(h);
    }
}

typedef struct _RPIWIFI_ADAPTER { ULONG Reserved; } RPIWIFI_ADAPTER, *PRPIWIFI_ADAPTER;   /* adapter context type + cleanup callback, as in Microsoft's WiFiCx sample */
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RPIWIFI_ADAPTER, GetAdapterCtx)
static VOID EvtAdapterCleanup(_In_ WDFOBJECT Object) { UNREFERENCED_PARAMETER(Object); }

EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WDF_DEVICE_D0_ENTRY EvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT EvtD0Exit;
EVT_WIFI_DEVICE_SEND_COMMAND EvtWifiSendCommand;
EVT_WIFI_DEVICE_CREATE_ADAPTER EvtWifiCreateAdapter;
EVT_WIFI_DEVICE_CREATE_WIFIDIRECTDEVICE EvtWifiCreateWfdDevice;
EVT_NET_ADAPTER_CREATE_TXQUEUE EvtAdapterCreateTxQueue;
EVT_NET_ADAPTER_CREATE_RXQUEUE EvtAdapterCreateRxQueue;
EVT_PACKET_QUEUE_ADVANCE EvtQueueAdvance;
EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED EvtQueueSetNotificationEnabled;
EVT_PACKET_QUEUE_CANCEL EvtTxQueueCancel;
EVT_PACKET_QUEUE_CANCEL EvtRxQueueCancel;
EVT_PACKET_QUEUE_ADVANCE EvtTxQueueAdvance;
typedef struct _RPIWIFI_QUEUE { ULONG Reserved; } RPIWIFI_QUEUE, *PRPIWIFI_QUEUE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RPIWIFI_QUEUE, GetQueueCtx)
static VOID EvtQueueDestroy(_In_ WDFOBJECT Object) { UNREFERENCED_PARAMETER(Object); }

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
    RtlCopyMemory(dev.FirmwareVersion, "rpiwifi K3", sizeof("rpiwifi K3"));
    dev.NumRxStreams = 1;
    dev.NumTxStreams = 1;
    st = WifiDeviceSetDeviceCapabilities(Device, &dev);
    Crumb(L"C_Caps_Device", (ULONG)st);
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
    Crumb(L"C_Caps_Phy", (ULONG)st);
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
    Crumb(L"C_Caps_Band", (ULONG)st);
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
    st = WifiDeviceSetStationCapabilities(Device, &sta);
    Crumb(L"C_Caps_Station", (ULONG)st);
    return st;
}

static WCHAR g_RegPathBuf[260];
static UNICODE_STRING g_RegPath;

// One-shot gate: Armed=1 allows exactly one device start to use WiFiCx.
static BOOLEAN TakeArm()
{
    ULONG armed = ReadParamDword(&g_RegPath, L"Armed", 0);
    Crumb(L"A_Armed", armed);
    return armed == 1 && NT_SUCCESS(WriteParamDword(&g_RegPath, L"Armed", 0));
}

extern "C" NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath);
extern "C" NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    NTSTATUS st;
    CrumbInit(RegistryPath);
    // DriverEntry must not fail on purpose: failing it with class extensions bound
    // double-freed in WDF unbind (BugCheck 0x13A). The arm gate lives in EvtDeviceAdd.
    g_RegPath.Buffer = g_RegPathBuf;
    g_RegPath.MaximumLength = sizeof(g_RegPathBuf);
    RtlCopyUnicodeString(&g_RegPath, RegistryPath);
    Crumb(L"A_DriverEntry", 1);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    st = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    Crumb(L"A_WdfDriverCreate", (ULONG)st);
    return st;
}

NTSTATUS EvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS st;
    WDFDEVICE dev;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WIFI_DEVICE_CONFIG wcfg;
    UNREFERENCED_PARAMETER(Driver);

    Crumb(L"B_DeviceAdd", 1);
    if (!TakeArm()) {
        // Disarmed: a plain device with no NetAdapterCx/WiFiCx calls.
        st = WdfDeviceCreate(&DeviceInit, WDF_NO_OBJECT_ATTRIBUTES, &dev);
        Crumb(L"B_PlainDevice", (ULONG)st);
        return st;
    }
    st = NetDeviceInitConfig(DeviceInit);
    Crumb(L"B_NetDeviceInitConfig", (ULONG)st);
    if (!NT_SUCCESS(st)) return st;
    st = WifiDeviceInitConfig(DeviceInit);
    Crumb(L"B_WifiDeviceInitConfig", (ULONG)st);
    if (!NT_SUCCESS(st)) return st;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RPIWIFI_DEV);
    st = WdfDeviceCreate(&DeviceInit, &attr, &dev);
    Crumb(L"B_WdfDeviceCreate", (ULONG)st);
    if (!NT_SUCCESS(st)) return st;

    WIFI_DEVICE_CONFIG_INIT(&wcfg, WDI_VERSION_LATEST, EvtWifiSendCommand, EvtWifiCreateAdapter, EvtWifiCreateWfdDevice);
    st = WifiDeviceInitialize(dev, &wcfg);
    Crumb(L"B_WifiDeviceInitialize", (ULONG)st);
    return st;
}

NTSTATUS EvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Resources, _In_ WDFCMRESLIST ResourcesTranslated)
{
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Resources); UNREFERENCED_PARAMETER(ResourcesTranslated);
    Crumb(L"C_PrepareHardware", 1);
    st = SetCapabilities(Device);                                     /* device / PHY / band / station capabilities (placeholders) */
    Crumb(L"C_SetCapabilities", (ULONG)st);
    return st;
}

NTSTATUS EvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(Device);
    Crumb(L"D_D0Entry", (ULONG)PreviousState);
    return STATUS_SUCCESS;
}

NTSTATUS EvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(Device);
    Crumb(L"D_D0Exit", (ULONG)TargetState);
    return STATUS_SUCCESS;
}

// Task commands need an M4 completion indication after the M3.
static bool IsTask(UINT16 id)
{
    switch (id) {
    case WDI_TASK_OPEN:
    case WDI_TASK_CLOSE:
    case WDI_TASK_SCAN:
    case WDI_TASK_P2P_DISCOVER:
    case WDI_TASK_CONNECT:
    case WDI_TASK_DOT11_RESET:
    case WDI_TASK_DISCONNECT:
    case WDI_TASK_P2P_SEND_REQUEST_ACTION_FRAME:
    case WDI_TASK_P2P_SEND_RESPONSE_ACTION_FRAME:
    case WDI_TASK_SET_RADIO_STATE:
    case WDI_TASK_CREATE_PORT:
    case WDI_TASK_DELETE_PORT:
    case WDI_TASK_START_AP:
    case WDI_TASK_STOP_AP:
    case WDI_TASK_SEND_AP_ASSOCIATION_RESPONSE:
    case WDI_TASK_SET_READY_TO_RECEIVE_INDICATIONS:
    case WDI_TASK_CHANGE_OPERATION_MODE:
    case WDI_TASK_DELETE_PEER_STATE:
    case WDI_TASK_ROAM:
    case WDI_TASK_SEND_REQUEST_ACTION_FRAME:
    case WDI_TASK_SEND_RESPONSE_ACTION_FRAME:
    case WDI_TASK_IHV:
    case WDI_TASK_REQUEST_FTM:
        return true;
    default:
        return false;
    }
}

VOID EvtWifiSendCommand(_In_ WDFDEVICE Device, _In_ WIFIREQUEST Request)
{
    // Trace the first 64 WDI commands: Cmd_NN = message id, Cmd_Count = total seen.
    static volatile LONG count;
    LONG n = InterlockedIncrement(&count);
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        WCHAR name[16];
        if (n <= 64 && NT_SUCCESS(RtlStringCchPrintfW(name, RTL_NUMBER_OF(name), L"Cmd_%02ld", n)))
            Crumb(name, WifiRequestGetMessageId(Request));
        Crumb(L"Cmd_Count", (ULONG)n);
    }
    // Every well-formed command is completed. A command failed with NOT_SUPPORTED left
    // its OID pending (seen for DOT11_RESET and LOCATION_PRIVACY) and deadlocked PnP.
    // Nothing is really executed yet: K4/K5 implement scan, connect and keys.
    UINT16 id = WifiRequestGetMessageId(Request);
    UINT inLen = 0, outLen = 0;
    auto hdr = static_cast<PWDI_MESSAGE_HEADER>(WifiRequestGetInOutBuffer(Request, &inLen, &outLen));
    if (!hdr || inLen < sizeof(WDI_MESSAGE_HEADER) || outLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_NOT_SUPPORTED, 0);
        return;
    }
    bool task = IsTask(id);
    WDI_MESSAGE_HEADER reply = *hdr;        // keeps PortId and TransactionId
    reply.Status = NDIS_STATUS_SUCCESS;
    hdr->Status = NDIS_STATUS_SUCCESS;
    WifiRequestComplete(Request, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));   // M3

    if (task) {                             // M4: task completion indication
        WDF_OBJECT_ATTRIBUTES a;
        WDF_OBJECT_ATTRIBUTES_INIT(&a);
        a.ParentObject = Device;
        WDFMEMORY mem;
        PVOID data;
        NTSTATUS st = WdfMemoryCreate(&a, NonPagedPoolNx, 'iWpR', sizeof(reply), &mem, &data);
        if (NT_SUCCESS(st)) {
            RtlCopyMemory(data, &reply, sizeof(reply));
            WifiDeviceReceiveIndication(Device, id, mem);
            WdfObjectDelete(mem);
        }
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) Crumb(L"M4_Status", (ULONG)st);
    }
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

    Crumb(L"E_CreateAdapter_Type", (ULONG)WifiAdapterInitGetType(AdapterInit));
    if (WifiAdapterInitGetType(AdapterInit) != WIFI_ADAPTER_EXTENSIBLE_STATION) return STATUS_NOT_SUPPORTED;   /* station only for now */

    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dp, EvtAdapterCreateTxQueue, EvtAdapterCreateRxQueue);
    NetAdapterInitSetDatapathCallbacks(AdapterInit, &dp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RPIWIFI_ADAPTER);
    attr.EvtCleanupCallback = EvtAdapterCleanup;
    st = NetAdapterCreate(AdapterInit, &attr, &adapter);
    Crumb(L"E_NetAdapterCreate", (ULONG)st);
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
    Crumb(L"E_WifiAdapterInitialize", (ULONG)st);
    if (!NT_SUCCESS(st)) return st;
    st = NetAdapterStart(adapter);
    Crumb(L"E_NetAdapterStart", (ULONG)st);
    return st;
}

NTSTATUS EvtAdapterCreateTxQueue(_In_ NETADAPTER Adapter, _Inout_ NETTXQUEUE_INIT *TxQueueInit)
{
    static LONG calls;
    Crumb(L"F_TxQueueCalls", (ULONG)InterlockedIncrement(&calls));
    NET_PACKET_QUEUE_CONFIG qcfg;
    WDF_OBJECT_ATTRIBUTES attr;
    NETPACKETQUEUE q;
    UNREFERENCED_PARAMETER(Adapter);
    NET_PACKET_QUEUE_CONFIG_INIT(&qcfg, EvtTxQueueAdvance, EvtQueueSetNotificationEnabled, EvtTxQueueCancel);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    // A context type is mandatory here, otherwise queue creation fails and PnP/shutdown hang.
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RPIWIFI_QUEUE);
    attr.EvtDestroyCallback = EvtQueueDestroy;
    { NTSTATUS qs = NetTxQueueCreate(TxQueueInit, &attr, &qcfg, &q); Crumb(L"F_TxQueueCreate", (ULONG)qs); return qs; }
}

NTSTATUS EvtAdapterCreateRxQueue(_In_ NETADAPTER Adapter, _Inout_ NETRXQUEUE_INIT *RxQueueInit)
{
    NET_PACKET_QUEUE_CONFIG qcfg;
    WDF_OBJECT_ATTRIBUTES attr;
    NETPACKETQUEUE q;
    UNREFERENCED_PARAMETER(Adapter);
    NET_PACKET_QUEUE_CONFIG_INIT(&qcfg, EvtQueueAdvance, EvtQueueSetNotificationEnabled, EvtRxQueueCancel);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    // A context type is mandatory here, otherwise queue creation fails and PnP/shutdown hang.
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RPIWIFI_QUEUE);
    attr.EvtDestroyCallback = EvtQueueDestroy;
    { NTSTATUS qs = NetRxQueueCreate(RxQueueInit, &attr, &qcfg, &q); Crumb(L"F_RxQueueCreate", (ULONG)qs); return qs; }
}

VOID EvtQueueAdvance(_In_ NETPACKETQUEUE Queue) { UNREFERENCED_PARAMETER(Queue); }
VOID EvtQueueSetNotificationEnabled(_In_ NETPACKETQUEUE Queue, _In_ BOOLEAN NotificationEnabled) { UNREFERENCED_PARAMETER(Queue); UNREFERENCED_PARAMETER(NotificationEnabled); }
// No link yet: hand every posted packet straight back.
static VOID ReturnTx(const NET_RING_COLLECTION *rings)
{
    NET_RING *packets = NetRingCollectionGetPacketRing(rings);
    NET_RING *fragments = NetRingCollectionGetFragmentRing(rings);
    packets->BeginIndex = packets->EndIndex;
    fragments->BeginIndex = fragments->EndIndex;
}
VOID EvtTxQueueAdvance(_In_ NETPACKETQUEUE Queue) { ReturnTx(NetTxQueueGetRingCollection(Queue)); }
// NetAdapterCx waits in StopDatapath until cancel has emptied the rings.
VOID EvtTxQueueCancel(_In_ NETPACKETQUEUE Queue) { ReturnTx(NetTxQueueGetRingCollection(Queue)); }
VOID EvtRxQueueCancel(_In_ NETPACKETQUEUE Queue)
{
    const NET_RING_COLLECTION *rings = NetRxQueueGetRingCollection(Queue);
    NET_RING *packets = NetRingCollectionGetPacketRing(rings);
    NET_RING *fragments = NetRingCollectionGetFragmentRing(rings);
    for (UINT32 i = packets->BeginIndex; i != packets->EndIndex; i = NetRingIncrementIndex(packets, i))
        NetRingGetPacketAtIndex(packets, i)->Ignore = 1;
    packets->BeginIndex = packets->EndIndex;
    fragments->BeginIndex = fragments->EndIndex;
}
