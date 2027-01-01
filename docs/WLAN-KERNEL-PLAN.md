# WLAN: native kernel driver (WiFiCx, C++ + thoda Rust)

Faisla 2027-01-01. Yeh docs/WLAN-USERMODE-PLAN.md ki jagah leta hai.

## Design
- WiFiCx client (KMDF 1.33 + NetAdapterCx 2.3, WIFI_VERSION 1.0) C++ me. WPA2 4-way handshake Windows karta hai.
- Rust `rust/rpiproto` (no_std static lib): SDPCM/BCDC, events, escan, NVRAM; baad me EROM. Na allocation, na kernel calls.
- Target: ek `.sys`, SD\VID_02D0&PID_A9A6&FN_1 par. Bind na ho to bus driver alag.
- Reference: drivers/sdio-probe/sdioprobe.c (chip bring-up), commit d12df41 (WiFiCx skeleton).

## Phases
- K0: rpiproto + host tests + CI.
- K1: C++ driver skeleton, rpiproto link, SD bus open. Koi network object nahi.
- K2: firmware, NVRAM, CLM boot; ioctl aur scan (C probe jitna).
- K3: WiFiCx device + adapter + queues.
- K4: WDI commands: open/close, capabilities, scan.
- K5: connect, keys, data path.
- K6: power, recovery, performance.

## Safety
- Experimental driver `Armed` registry flag ke peeche (one-shot), registry breadcrumbs.
- Har WDF object (khaaskar Tx/Rx queue) ke attributes me context type.
- Unvalidated build auto-load nahi. Test bina restart; hang ho to analyze-dump workflow.
