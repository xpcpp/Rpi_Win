# M5 - real Windows WiFi adapter (WiFiCx) for the Pi 4/400 CYW43455 (SDIO F1)

Status: planned. M4c (probe v15) proved the SDIO transport: firmware boot, CLM load, MAC, UP, escan (6 APs, ~15 ms/ioctl).

## Key transport findings (must carry into the real driver)
- F2 replies are signalled by INTSTATUS bit 23 (I_XMTDATA_AVAIL), not always by I_HMB_FRAME_IND: poll/read F2 on either.
- Never resend a control request (duplicates). One request in flight, real-time deadline (4 s), reply matched by CDC id.
- Keep KSO + HT_AVAIL_REQ set around F2 traffic until real power management is added.
- Firmware console shows "AXI slave error; APB Bridge 0" at end of boot (errlog lo 0x18000190); harmless so far, investigate if instability appears.

## Phases
- M4d (probe): join a WPA2-PSK network with the probe (set_wsec, sup_wpa, set_wpa_auth, wsec_pmk, SET_SSID), log join events + link up. Needs SSID/password from the owner.
- M5a: split sdioprobe.c into a library (bus access, firmware load, ioctl/iovar layer, event parser) with no registry logging dependency.
- M5b: KMDF driver skeleton with WiFiCx (WDK 26100 headers, WIFI_DEVICE / WIFI_ADAPTER). Device appears as a WiFi adapter, reports MAC + capabilities; no data path yet.
- M5c: scan -> WIFI_WDI scan results to the OS (Windows WLAN UI lists the networks).
- M5d: connect/disconnect (WPA2-PSK), link state, roaming off.
- M5e: data path (BCDC data channel 2, TX/RX queues via NetAdapterCx), credits/flow control.
- M5f: power management (sleep/KSO properly), reset/recovery, unload/reload.
- Then: GPU (VC4/V3D) track.
