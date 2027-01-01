// K2: CYW43455 boot + control channel + scan. Port of drivers/sdio-probe/sdioprobe.c;
// all parsing of device/file data is done by the Rust rpiproto library.
#include "wlan.h"
#include <ntstrsafe.h>

#define TAG 'dSpR'
#define FW_DIR L"\\??\\C:\\rpiwin\\fw\\brcmfmac43456-sdio"

constexpr ULONG F1_SBADDRLOW = 0x1000A, F1_CHIPCLKCSR = 0x1000E, F1_SDIOPULLUP = 0x1000F;
constexpr ULONG F1_WATERMARK = 0x10008, F1_SLEEPCSR = 0x1001F;
constexpr ULONG ENUM_BASE = 0x18000000, RAM_BASE = 0x198000, RAM_CHUNK = 64, RX_SIZE = 2048;
constexpr ULONG IOCTL_REG = 0x408, RESET_CTL = 0x800;
constexpr ULONG CORE_D11 = 0x812, CORE_CR4 = 0x83E, CORE_SDIO = 0x829;
constexpr ULONG INTSTATUS = 0x20, HOSTINTMASK = 0x24, TOSBMAILBOX = 0x40, TOSBMAILBOXDATA = 0x48, TOHOSTMAILBOXDATA = 0x4C;
constexpr ULONG INT_FRAME = 0x40, INT_HOST = 0x80, INT_XMTDATA = 0x00800000, INT_MASK = 0x200000F0;

#define CHECK(x) do { NTSTATUS s_ = (x); if (!NT_SUCCESS(s_)) return s_; } while (0)

static void Put(Wlan *w, PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, w->Params, name, REG_DWORD, &v, sizeof(v));
}

static void PutStr(Wlan *w, PCWSTR name, const UCHAR *s, ULONG len)
{
    WCHAR t[129];
    ULONG n = 0;
    for (; n < len && n < 128 && s[n]; n++) t[n] = (s[n] >= 32 && s[n] < 127) ? s[n] : L'.';
    t[n] = 0;
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, w->Params, name, REG_SZ, t, (n + 1) * sizeof(WCHAR));
}

static void SleepMs(ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * ms;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

// ---------- SD primitives ----------

static NTSTATUS Cmd52(Wlan *w, UCHAR fn, ULONG addr, bool write, UCHAR data, UCHAR *out)
{
    SDBUS_REQUEST_PACKET p;
    SD_RW_DIRECT_ARGUMENT a;
    RtlZeroMemory(&p, sizeof(p));
    a.u.AsULONG = 0;
    a.u.bits.Function = fn;
    a.u.bits.Address = addr;
    a.u.bits.WriteToDevice = write;
    a.u.bits.Data = write ? data : 0;
    SDCMD_DESCRIPTOR d = { SDCMD_IO_RW_DIRECT, SDCC_STANDARD, write ? SDTD_WRITE : SDTD_READ, SDTT_CMD_ONLY, SDRT_5 };
    p.RequestFunction = SDRF_DEVICE_COMMAND;
    p.Parameters.DeviceCommand.CmdDesc = d;
    p.Parameters.DeviceCommand.Argument = a.u.AsULONG;
    NTSTATUS st = SdBusSubmitRequest(w->Bus.Context, &p);
    if (out) *out = NT_SUCCESS(st) ? p.ResponseData.AsUCHAR[0] : 0;
    return st;
}

// Transfers w->Bounce (len <= 512, byte mode).
static NTSTATUS Cmd53(Wlan *w, UCHAR fn, ULONG addr, ULONG len, bool write, bool increment)
{
    SDBUS_REQUEST_PACKET p;
    SD_RW_EXTENDED_ARGUMENT a;
    if (len == 0 || len > 512) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&p, sizeof(p));
    a.u.AsULONG = 0;
    a.u.bits.Function = fn;
    a.u.bits.Address = addr;
    a.u.bits.OpCode = increment;
    a.u.bits.WriteToDevice = write;
    a.u.bits.Count = (len == 512) ? 0 : len;
    SDCMD_DESCRIPTOR d = { SDCMD_IO_RW_EXTENDED, SDCC_STANDARD, write ? SDTD_WRITE : SDTD_READ, SDTT_SINGLE_BLOCK, SDRT_5 };
    p.RequestFunction = SDRF_DEVICE_COMMAND;
    p.Parameters.DeviceCommand.CmdDesc = d;
    p.Parameters.DeviceCommand.Argument = a.u.AsULONG;
    p.Parameters.DeviceCommand.Mdl = w->BounceMdl;
    p.Parameters.DeviceCommand.Length = len;
    return SdBusSubmitRequest(w->Bus.Context, &p);
}

static NTSTATUS SetWindow(Wlan *w, ULONG addr)
{
    ULONG bar = addr & 0xFFFF8000;
    if (w->WindowValid && w->Window == bar) return STATUS_SUCCESS;
    w->WindowValid = FALSE;
    CHECK(Cmd52(w, 1, F1_SBADDRLOW, true, (UCHAR)((bar >> 8) & 0x80), NULL));
    CHECK(Cmd52(w, 1, F1_SBADDRLOW + 1, true, (UCHAR)(bar >> 16), NULL));
    CHECK(Cmd52(w, 1, F1_SBADDRLOW + 2, true, (UCHAR)(bar >> 24), NULL));
    w->Window = bar;
    w->WindowValid = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS Read32(Wlan *w, ULONG addr, ULONG *v)
{
    *v = 0;
    CHECK(SetWindow(w, addr));
    CHECK(Cmd53(w, 1, (addr & 0x7FFF) | 0x8000, 4, false, true));
    *v = *reinterpret_cast<ULONG *>(w->Bounce);
    return STATUS_SUCCESS;
}

static NTSTATUS Write32(Wlan *w, ULONG addr, ULONG v)
{
    CHECK(SetWindow(w, addr));
    *reinterpret_cast<ULONG *>(w->Bounce) = v;
    return Cmd53(w, 1, (addr & 0x7FFF) | 0x8000, 4, true, true);
}

static ULONG Reg(Wlan *w, ULONG addr) { ULONG v; (void)Read32(w, addr, &v); return v; }

// Write, or compare when verify is set.
static NTSTATUS Ram(Wlan *w, ULONG addr, const UCHAR *data, ULONG len, bool verify)
{
    while (len) {
        if (w->Stop) return STATUS_CANCELLED;
        ULONG off = addr & 0x7FFF, n = min(min(len, RAM_CHUNK), 0x8000 - off);
        CHECK(SetWindow(w, addr));
        if (!verify) RtlCopyMemory(w->Bounce, data, n);
        CHECK(Cmd53(w, 1, off, n, !verify, true));
        if (verify && RtlCompareMemory(w->Bounce, data, n) != n) return STATUS_DATA_ERROR;
        addr += n; data += n; len -= n;
    }
    return STATUS_SUCCESS;
}

// ---------- chip ----------

static NTSTATUS SetBlockLength(Wlan *w)
{
    // Without this sdbus divides by zero on the first CMD53.
    USHORT want = 64;
    SDBUS_REQUEST_PACKET p;
    RtlZeroMemory(&p, sizeof(p));
    p.RequestFunction = SDRF_SET_PROPERTY;
    p.Parameters.GetSetProperty.Property = SDP_FUNCTION_BLOCK_LENGTH;
    p.Parameters.GetSetProperty.Buffer = &want;
    p.Parameters.GetSetProperty.Length = sizeof(want);
    return SdBusSubmitRequest(w->Bus.Context, &p);
}

static NTSTATUS EnableFunction(Wlan *w, UCHAR bit, bool on)
{
    UCHAR v = 0;
    CHECK(Cmd52(w, 0, 0x02, false, 0, &v));
    CHECK(Cmd52(w, 0, 0x02, true, (UCHAR)(on ? (v | bit) : (v & ~bit)), NULL));
    if (!on) return STATUS_SUCCESS;
    for (ULONG i = 0; i < 1000 && !w->Stop; i++) {
        CHECK(Cmd52(w, 0, 0x03, false, 0, &v));
        if (v & bit) return STATUS_SUCCESS;
        SleepMs(10);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS WaitClock(Wlan *w, UCHAR mask, ULONG ms)
{
    UCHAR clk = 0;
    for (ULONG i = 0; i < ms && !w->Stop; i++) {
        CHECK(Cmd52(w, 1, F1_CHIPCLKCSR, false, 0, &clk));
        if (clk & mask) return STATUS_SUCCESS;
        SleepMs(1);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS ClockInit(Wlan *w)
{
    UCHAR clk = 0;
    CHECK(Cmd52(w, 1, F1_CHIPCLKCSR, false, 0, &clk));
    if (clk & 0x80) return STATUS_SUCCESS;                         // firmware already running
    CHECK(Cmd52(w, 1, F1_CHIPCLKCSR, true, 0x28, NULL));           // ALP request
    CHECK(WaitClock(w, 0xC0, 1000));
    CHECK(Cmd52(w, 1, F1_CHIPCLKCSR, true, 0x21, NULL));           // force ALP
    SleepMs(1);
    return Cmd52(w, 1, F1_SDIOPULLUP, true, 0, NULL);
}

static NTSTATUS ScanCores(Wlan *w)
{
    constexpr ULONG MAX = 512;
    auto words = static_cast<uint32_t *>(ExAllocatePool2(POOL_FLAG_NON_PAGED, MAX * 4, TAG));
    if (!words) return STATUS_INSUFFICIENT_RESOURCES;
    ULONG ea = 0, n = 0, v = 0;
    NTSTATUS st = Read32(w, ENUM_BASE + 0xFC, &ea);
    while (NT_SUCCESS(st) && n < MAX && !w->Stop) {
        st = Read32(w, ea + n * 4, &v);
        words[n++] = v;
        if ((v & 0xF) == 0xF) break;
    }
    if (NT_SUCCESS(st)) w->NCores = rp_erom_scan(words, n, w->Cores, RTL_NUMBER_OF(w->Cores));
    ExFreePoolWithTag(words, TAG);
    return st;
}

static const rp_core *FindCore(Wlan *w, ULONG id)
{
    for (size_t i = 0; i < w->NCores; i++)
        if (w->Cores[i].id == id) return &w->Cores[i];
    return NULL;
}

static void CoreDisable(Wlan *w, ULONG wrap, ULONG pre, ULONG reset)
{
    if (!(Reg(w, wrap + RESET_CTL) & 1)) {
        (void)Write32(w, wrap + IOCTL_REG, pre | 3);               // FGC | CLK
        (void)Reg(w, wrap + IOCTL_REG);
        (void)Write32(w, wrap + RESET_CTL, 1);
        KeStallExecutionProcessor(15);
        for (int i = 0; i < 30 && Reg(w, wrap + RESET_CTL) != 1; i++) KeStallExecutionProcessor(10);
    }
    (void)Write32(w, wrap + IOCTL_REG, reset | 3);
    (void)Reg(w, wrap + IOCTL_REG);
}

static void CoreReset(Wlan *w, ULONG wrap, ULONG pre, ULONG reset, ULONG post)
{
    CoreDisable(w, wrap, pre, reset);
    for (int i = 0; i < 50 && (Reg(w, wrap + RESET_CTL) & 1); i++) {
        (void)Write32(w, wrap + RESET_CTL, 0);
        KeStallExecutionProcessor(50);
    }
    (void)Write32(w, wrap + IOCTL_REG, post | 1);
    (void)Reg(w, wrap + IOCTL_REG);
}

// ---------- files ----------

static NTSTATUS ReadFile(PCWSTR path, PUCHAR *out, ULONG *len)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h;
    *out = NULL; *len = 0;
    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    CHECK(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                       FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0));
    NTSTATUS st = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(st) && (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > 0x200000)) st = STATUS_FILE_INVALID;
    if (NT_SUCCESS(st)) {
        ULONG size = info.EndOfFile.LowPart;
        auto buf = static_cast<PUCHAR>(ExAllocatePool2(POOL_FLAG_NON_PAGED, size, TAG));
        if (!buf) st = STATUS_INSUFFICIENT_RESOURCES;
        else {
            st = ZwReadFile(h, NULL, NULL, NULL, &io, buf, size, NULL, NULL);
            if (NT_SUCCESS(st) && io.Information == size) { *out = buf; *len = size; }
            else { ExFreePoolWithTag(buf, TAG); st = STATUS_FILE_INVALID; }
        }
    }
    ZwClose(h);
    return st;
}

// ---------- firmware ----------

static NTSTATUS Download(Wlan *w, const UCHAR *fw, ULONG fwLen, const UCHAR *nv, ULONG nvLen)
{
    const rp_core *cr4 = FindCore(w, CORE_CR4), *sd = FindCore(w, CORE_SDIO), *d11 = FindCore(w, CORE_D11);
    if (!cr4 || !sd || fwLen < 4) return STATUS_NOT_FOUND;
    w->SdBase = sd->base;

    ULONG cap = Reg(w, cr4->base + 0x04), ram = 0;
    for (ULONG i = 0; i < (cap & 0xF) + ((cap >> 4) & 0xF); i++) {
        CHECK(Write32(w, cr4->base + 0x40, i));
        ULONG bank = Reg(w, cr4->base + 0x44);
        ram += ((bank & 0x7F) + 1) * ((bank & 0x200) ? 1024 : 8192);
    }
    Put(w, L"Ram_Size", ram);
    if (ram < 0x10000 || ram > 0x400000 || fwLen > ram || nvLen > ram - fwLen) return STATUS_BUFFER_TOO_SMALL;

    CoreReset(w, cr4->wrap, Reg(w, cr4->wrap + IOCTL_REG) & 0x20, 0x20, 0x20);   // halt ARM
    if (d11) CoreDisable(w, d11->wrap, 0x0C, 0x04);

    Put(w, L"Stage", 12);
    CHECK(Ram(w, RAM_BASE, fw, fwLen, false));
    CHECK(Ram(w, RAM_BASE, fw, fwLen, true));
    CHECK(Ram(w, RAM_BASE + ram - nvLen, nv, nvLen, false));
    CHECK(Ram(w, RAM_BASE + ram - nvLen, nv, nvLen, true));

    CHECK(Write32(w, w->SdBase + INTSTATUS, 0xFFFFFFFF));
    ULONG vector = *reinterpret_cast<const ULONG *>(fw);
    if (vector) CHECK(Ram(w, 0, reinterpret_cast<const UCHAR *>(&vector), 4, false));
    CoreReset(w, cr4->wrap, 0x20, 0, 0);                                          // run

    CHECK(Cmd52(w, 1, F1_CHIPCLKCSR, true, 0x10, NULL));                          // HT request
    return WaitClock(w, 0x80, 2000);
}

static NTSTATUS Boot(Wlan *w)
{
    PUCHAR fw = NULL, text = NULL, nv = NULL;
    ULONG fwLen = 0, textLen = 0;
    NTSTATUS st = ReadFile(FW_DIR L".bin", &fw, &fwLen);
    if (NT_SUCCESS(st)) st = ReadFile(FW_DIR L".txt", &text, &textLen);
    if (NT_SUCCESS(st)) {
        nv = static_cast<PUCHAR>(ExAllocatePool2(POOL_FLAG_NON_PAGED, textLen + 64, TAG));
        size_t nvLen = nv ? rp_build_nvram(text, textLen, nv, textLen + 64) : 0;
        st = nvLen ? Download(w, fw, fwLen, nv, (ULONG)nvLen) : STATUS_FILE_INVALID;
    }
    if (nv) ExFreePoolWithTag(nv, TAG);
    if (text) ExFreePoolWithTag(text, TAG);
    if (fw) ExFreePoolWithTag(fw, TAG);
    return st;
}

// ---------- SDPCM control channel (polled) ----------

static NTSTATUS F2(Wlan *w, ULONG len, bool write)
{
    return Cmd53(w, 2, (ENUM_BASE & 0x7FFF) | 0x8000, len, write, write);   // reads use a fixed-address FIFO
}

static void OnEvent(Wlan *w, const UCHAR *frame, size_t len)
{
    rp_event ev;
    if (!rp_parse_event(frame, len, &ev) || ev.kind != 69) return;
    if (ev.status == 0) { w->ScanDone = TRUE; return; }
    rp_bss b;
    for (size_t i = 0; i < 16 && rp_escan_bss(frame + ev.data_off, ev.data_len, i, &b); i++) {
        ULONG k = 0;
        while (k < w->NAps && RtlCompareMemory(w->Aps[k].bssid, b.bssid, 6) != 6) k++;
        if (k == RTL_NUMBER_OF(w->Aps)) continue;
        w->Aps[k] = b;
        if (k == w->NAps) w->NAps++;
    }
}

static void Service(Wlan *w)
{
    ULONG v = 0;
    if (!NT_SUCCESS(Read32(w, w->SdBase + INTSTATUS, &v))) return;
    if (v & INT_MASK) (void)Write32(w, w->SdBase + INTSTATUS, v & INT_MASK);
    if (v & INT_HOST) {
        (void)Reg(w, w->SdBase + TOHOSTMAILBOXDATA);
        (void)Write32(w, w->SdBase + TOSBMAILBOX, 2);
    }
    // Replies may be flagged only by XMTDATA_AVAIL.
    if (!(v & (INT_FRAME | INT_XMTDATA))) return;

    if (!NT_SUCCESS(SetWindow(w, ENUM_BASE)) || !NT_SUCCESS(F2(w, 64, false))) return;
    RtlCopyMemory(w->Rx, w->Bounce, 64);
    rp_frame f;
    if (!rp_parse_header(w->Rx, 64, &f) || f.len > RX_SIZE) return;
    for (ULONG done = 64; done < f.len;) {
        ULONG n = (min((ULONG)f.len - done, 512UL) + 3) & ~3UL;
        if (done + n > RX_SIZE || !NT_SUCCESS(F2(w, n, false))) return;
        RtlCopyMemory(w->Rx + done, w->Bounce, n);
        done += n;
    }
    if (f.channel == 1) { OnEvent(w, w->Rx, f.len); return; }

    uint16_t id; uint32_t status; size_t off, len;
    if (f.channel == 0 && rp_parse_reply(w->Rx, f.len, &id, &status, &off, &len) && id == w->ReqId) {
        w->ReplyLen = (ULONG)min(len, sizeof(w->Reply));
        RtlCopyMemory(w->Reply, w->Rx + off, w->ReplyLen);
        w->ReplyStatus = status;
        w->GotReply = TRUE;
    }
}

// One request, one reply; never resent.
static NTSTATUS Control(Wlan *w, ULONG cmd, bool set, const void *payload, size_t plen, size_t respLen)
{
    (void)Cmd52(w, 1, F1_SLEEPCSR, true, 0x01, NULL);
    (void)Cmd52(w, 1, F1_CHIPCLKCSR, true, 0x10, NULL);
    CHECK(SetWindow(w, ENUM_BASE));
    size_t n = rp_build_control(w->Bounce, 512, w->TxSeq, ++w->ReqId, cmd, set,
                                static_cast<const uint8_t *>(payload), plen, respLen);
    if (!n) return STATUS_BUFFER_TOO_SMALL;
    w->GotReply = FALSE;
    w->ReplyLen = 0;
    CHECK(F2(w, (ULONG)n, true));
    w->TxSeq++;
    ULONGLONG end = KeQueryInterruptTime() + 4 * 10000000ULL;
    while (!w->GotReply && !w->Stop && KeQueryInterruptTime() < end) {
        Service(w);
        if (!w->GotReply) SleepMs(1);
    }
    if (!w->GotReply) return STATUS_IO_TIMEOUT;
    return w->ReplyStatus ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

static NTSTATUS GetVar(Wlan *w, const char *name, size_t respLen)
{
    return Control(w, 262, false, name, strlen(name) + 1, respLen);
}

static NTSTATUS SetVar(Wlan *w, const char *name, const void *data, size_t len)
{
    UCHAR buf[460];
    size_t n = strlen(name) + 1;
    if (n + len > sizeof(buf)) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(buf, name, n);
    RtlCopyMemory(buf + n, data, len);
    return Control(w, 263, true, buf, n + len, 0);
}

static NTSTATUS StartF2(Wlan *w)
{
    CHECK(Cmd52(w, 1, F1_SLEEPCSR, true, 0x01, NULL));
    CHECK(Write32(w, w->SdBase + TOSBMAILBOXDATA, 4UL << 16));      // protocol version
    CHECK(EnableFunction(w, 0x04, true));
    CHECK(Cmd52(w, 0, 0x210, true, 0x00, NULL));                    // F2 block size 512
    CHECK(Cmd52(w, 0, 0x211, true, 0x02, NULL));
    CHECK(Cmd52(w, 0, 0x04, true, 0x07, NULL));
    CHECK(Write32(w, w->SdBase + HOSTINTMASK, INT_MASK));
    CHECK(Cmd52(w, 1, F1_WATERMARK, true, 0x08, NULL));
    for (int i = 0; i < 300 && !w->Stop; i++) { Service(w); SleepMs(1); }
    return STATUS_SUCCESS;
}

static NTSTATUS LoadClm(Wlan *w)
{
    PUCHAR clm;
    ULONG len, chunks = 0;
    CHECK(ReadFile(FW_DIR L".clm_blob", &clm, &len));
    NTSTATUS st = STATUS_SUCCESS;
    for (ULONG pos = 0; NT_SUCCESS(st) && pos < len && !w->Stop;) {
        UCHAR b[12 + 384] = {};
        ULONG n = min(len - pos, 384UL);
        USHORT flag = 0x1000 | (pos == 0 ? 2 : 0) | (pos + n >= len ? 4 : 0), type = 2;
        RtlCopyMemory(b, &flag, 2);
        RtlCopyMemory(b + 2, &type, 2);
        RtlCopyMemory(b + 4, &n, 4);
        RtlCopyMemory(b + 12, clm + pos, n);
        st = SetVar(w, "clmload", b, 12 + n);
        if (NT_SUCCESS(st)) { pos += n; chunks++; }
    }
    ExFreePoolWithTag(clm, TAG);
    Put(w, L"Clm_Chunks", chunks);
    return st;
}

static NTSTATUS Scan(Wlan *w)
{
    UCHAR mask[18] = {};
    static const UCHAR events[] = { 0, 1, 3, 5, 6, 7, 11, 12, 16, 46, 69 };
    for (UCHAR e : events) mask[e / 8] |= 1 << (e % 8);
    CHECK(SetVar(w, "event_msgs", mask, sizeof(mask)));
    CHECK(Control(w, 2, true, NULL, 0, 0));                         // BRCMF_C_UP

    UCHAR p[74] = {};
    p[0] = 1;                       // version
    p[4] = 1;                       // action: start
    p[6] = 0x34; p[7] = 0x12;       // sync id
    RtlFillMemory(p + 44, 6, 0xFF); // broadcast bssid
    p[50] = 2;                      // any bss type, active scan
    RtlFillMemory(p + 52, 16, 0xFF);// nprobes/dwell times: defaults
    w->ScanDone = FALSE;
    w->NAps = 0;
    CHECK(SetVar(w, "escan", p, sizeof(p)));
    ULONGLONG end = KeQueryInterruptTime() + 12 * 10000000ULL;
    while (!w->ScanDone && !w->Stop && KeQueryInterruptTime() < end) { Service(w); SleepMs(1); }
    return w->ScanDone ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static NTSTATUS Step(Wlan *w, ULONG stage, PCWSTR name, NTSTATUS st)
{
    Put(w, name, (ULONG)st);
    if (NT_SUCCESS(st)) Put(w, L"Stage", stage);
    return st;
}

static NTSTATUS Run(Wlan *w)
{
    CHECK(Step(w, 3, L"Blk_St", SetBlockLength(w)));
    CHECK(Step(w, 4, L"F1_St", EnableFunction(w, 0x02, true)));
    CHECK(Step(w, 5, L"F2Off_St", EnableFunction(w, 0x04, false)));   // a previous firmware may be running
    CHECK(Step(w, 10, L"Clk_St", ClockInit(w)));
    CHECK(Step(w, 11, L"Erom_St", ScanCores(w)));
    Put(w, L"Cores_N", (ULONG)w->NCores);
    CHECK(Step(w, 20, L"Boot_St", Boot(w)));
    CHECK(Step(w, 30, L"F2_St", StartF2(w)));
    CHECK(Step(w, 31, L"Ver_St", GetVar(w, "ver", 128)));
    PutStr(w, L"Fw_Ver", w->Reply, w->ReplyLen);
    CHECK(Step(w, 40, L"Clm_St", LoadClm(w)));
    CHECK(Step(w, 41, L"Mac_St", GetVar(w, "cur_etheraddr", 6)));
    if (w->ReplyLen >= 6)
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, w->Params, L"Mac", REG_BINARY, w->Reply, 6);
    CHECK(Step(w, 50, L"Scan_St", Scan(w)));
    return STATUS_SUCCESS;
}

void WlanRun(Wlan *w)
{
    w->Bounce = static_cast<PUCHAR>(ExAllocatePool2(POOL_FLAG_NON_PAGED, 512, TAG));
    w->Rx = static_cast<PUCHAR>(ExAllocatePool2(POOL_FLAG_NON_PAGED, RX_SIZE, TAG));
    if (w->Bounce) w->BounceMdl = IoAllocateMdl(w->Bounce, 512, FALSE, FALSE, NULL);
    if (w->Rx && w->BounceMdl) {
        MmBuildMdlForNonPagedPool(w->BounceMdl);
        Put(w, L"Run_St", (ULONG)Run(w));
        Put(w, L"Ap_N", w->NAps);
        for (ULONG i = 0; i < w->NAps && i < 8; i++) {
            WCHAR name[16];
            if (!NT_SUCCESS(RtlStringCchPrintfW(name, 16, L"Ap%u_Ssid", i))) continue;
            PutStr(w, name, w->Aps[i].ssid, w->Aps[i].ssid_len);
        }
    }
    Put(w, L"Done", 1);
    if (w->BounceMdl) IoFreeMdl(w->BounceMdl);
    if (w->Bounce) ExFreePoolWithTag(w->Bounce, TAG);
    if (w->Rx) ExFreePoolWithTag(w->Rx, TAG);
}
