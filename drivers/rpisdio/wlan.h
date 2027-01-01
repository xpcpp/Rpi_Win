#pragma once
#include <ntddk.h>
#include <ntddsd.h>
#include "rpiproto.h"

struct Wlan {
    SDBUS_INTERFACE_STANDARD Bus;
    PUCHAR Bounce;          // 512 byte non-paged CMD53 buffer
    PMDL BounceMdl;
    PUCHAR Rx;              // one SDPCM frame
    ULONG Window;
    BOOLEAN WindowValid;
    rp_core Cores[16];
    size_t NCores;
    ULONG SdBase;
    UCHAR TxSeq;
    USHORT ReqId;
    BOOLEAN GotReply;
    ULONG ReplyStatus;
    ULONG ReplyLen;
    UCHAR Reply[512];
    BOOLEAN ScanDone;
    ULONG NAps;
    rp_bss Aps[24];
    volatile LONG Stop;
    PCWSTR Params;          // registry key for breadcrumbs
};

// Boots the firmware, loads the CLM and runs one scan. PASSIVE_LEVEL.
void WlanRun(Wlan *w);
