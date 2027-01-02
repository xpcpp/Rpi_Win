# WLAN: native kernel driver (WiFiCx, C++ + thoda Rust)

Faisla 2027-01-01. Yeh docs/WLAN-USERMODE-PLAN.md ki jagah leta hai.

## Design
- WiFiCx client (KMDF 1.33 + NetAdapterCx 2.3, WIFI_VERSION 1.0) C++ me. WPA2 4-way handshake Windows karta hai.
- Rust `rust/rpiproto` (no_std static lib): SDPCM/BCDC, events, escan, NVRAM; baad me EROM. Na allocation, na kernel calls.
- Do drivers: `rpisdio.sys` (C++ WDM) SD\VID_02D0&PID_A9A6&FN_1 par, aur WiFiCx client (KMDF) ROOT device par; dono ke beech kernel interface.
  Wajah: sdioprobe ke notes ke hisaab se sdbus PDO par KMDF FDO removal par BAD_POOL_CALLER crash deta hai. `rpiwlan` (KMDF) par yeh risk hai; use hataya jayega.
- Reference: drivers/sdio-probe/sdioprobe.c (chip bring-up), commit d12df41 (WiFiCx skeleton).

## Phases
- K0: rpiproto + host tests + CI.
- K1: `rpisdio` skeleton, rpiproto link, SD bus open, CCCR read. Koi network object nahi.
- K2: firmware, NVRAM, CLM boot; ioctl aur scan (C probe jitna).
- K3: WiFiCx device + adapter + queues.
- K4: WDI commands: open/close, capabilities, scan.
- K5: connect, keys, data path.
- K6: power, recovery, performance.

## Safety
- Experimental driver `Armed` registry flag ke peeche (one-shot), registry breadcrumbs.
- Har WDF object (khaaskar Tx/Rx queue) ke attributes me context type.
- Unvalidated build auto-load nahi. Test bina restart; hang ho to analyze-dump workflow.

## Status
- 2027-01-01: K1 Pi par verified (rpisdio FN_1 par, Open_St=0, CCCR=0x32, device restart bina crash). rpiwlan disabled. Agla: K2.
- 2027-01-01: K2 Pi par verified: Run_St=0, CLM 19/19, fw 7.45.96.252, MAC dc:a6:32:f3.., escan 6 AP, Windows restart ke bina. Agla: K3.

## Incident 2027-01-01: K3 install par BugCheck 0x13A
- rpiwifi install ke dauran kernel heap corruption. Minidump 010127-22375-01.dmp: stack par rpiwifi.sys, Wdf01000, WDFLDR (symbols ke bina, stack scan).
- Crumbs nahi bane: andaza hai ki crash load/class binding ke aas-paas hua, jahan Armed gate nahi bachata. Root cause unproven.
- Doosra suspect: usi boot me pehle chala rpisdio K2 run (pool corruption baad me pakdi gayi ho sakti hai).
- Jab tak dump analyze na ho, rpiwifi install mat karo. Device, package, service hata diye gaye.
- CDB analysis: 0x13A arg1=8 (double free). Stack: rpiwifi DriverEntry stub -> WdfVersionUnbind -> WDFLDR!DereferenceVersion -> FxFreeDriverGlobals. Status 0xC00000BB stack par: Armed gate ka DriverEntry se fail return hi trigger laga.
- Fix (code me, Pi par untested): DriverEntry kabhi fail na kare; disarmed ho to EvtDeviceAdd bina WiFiCx/NetAdapterCx calls ke plain device banaye.
- K3 step 1 (disarmed) Pi par pass: load, plain device, remove/unload, koi naya dump nahi. Step 2 (Armed=1, WiFiCx) pending.
- K3 step 2 (armed): WiFiCx init, adapter, Tx/Rx queues sab status 0; adapter 'Wi-Fi' Disconnected; BSOD nahi. Par pnputil /restart-device kernel me atak gaya (kill ke baad bhi). rpiwifi Start=4, restart ke baad cleanup. Agla: EvtWifiSendCommand me WDI command breadcrumbs, phir open/close/capabilities implement.
- 2027-01-02 CI (windows-11-arm, 26200): hang ke do root cause fix: (1) DOT11_RESET(7) fail karne se OID_DOT11_RESET_REQUEST pending; (2) khaali EvtQueueCancel se StopDatapath wait. v0.3.4.0: restart+remove bina hang. Baaki: command 34 NOT_SUPPORTED -> FAILED_POST_START. Pi par abhi test nahi.
- 2027-01-02 v0.3.6.0 CI PASS: status OK, 5x disable/enable/restart + remove, koi hang nahi. Saare WDI commands success (scan/connect abhi stub). Agla: Pi par test, phir K4 (asli scan).
