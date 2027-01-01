> SUPERSEDED: dekho docs/WLAN-KERNEL-PLAN.md (2027-01-01).

# Pi 4/400 onboard WiFi on Windows 11 ARM64 - user-mode design (replaces the WiFiCx/NetAdapterCx attempt)

## Why the WiFiCx attempt was dropped
The kernel NDIS/NetAdapterCx/WiFiCx stack hung shutdown/boot whenever the adapter ended up half started
(NDIS watchdog bucket LKD_0x15E_MINI_StuckOID, see dump analysis in the repo history). Even after fixing the
root cause (queue attributes without a context type) the OS-facing network class installer still blocked for minutes.
Anything in the kernel that registers a network adapter can hang the machine, so it is out.

## Design
```
 Windows apps -> Wintun adapter (signed, L3, already on the box via Tailscale) -> wlanbridge.exe (user mode)
                                                              |  NAT + ARP + DHCP client + WPA2-PSK supplicant
                                                              v
                                       rpiwlan.sys  (small SDIO function driver: raw primitives, no NDIS)
                                                              v
                                              CYW43455 firmware over SDIO F2 (BCDC/SDPCM)
```
* `rpiwlan.sys` = evolution of `sdioprobe.sys` (already boots the firmware, loads CLM, scans). It only exposes IOCTLs on
  a device interface: boot, ioctl/iovar passthrough, event wait, frame tx, frame rx. It never registers a network adapter,
  and it does nothing at boot unless user mode asks (same as the probe today) => cannot block boot/shutdown.
* `wlanbridge.exe` (Rust, built in CI for aarch64-pc-windows-msvc) does everything with state: scan, join, WPA2 4-way
  handshake (the firmware has no internal supplicant: no `sup_wpa` iovar), key install (`wsec_key`), authorize, DHCP, ARP, NAT.
  A crash here is just a dead process.

## Safety rules (learned the hard way)
1. No kernel code that creates NDIS/NetAdapter objects.
2. Experimental kernel builds must be disarmed by default (registry gate) and must disarm themselves on load.
3. Test without rebooting: install, exercise via IOCTL, remove; keep every script out of the Pi afterwards (scripts live in
   the repo and are fetched/run from a temp dir that is deleted again).

## Phases
- K1: rpiwlan.sys IOCTL interface (boot/ctl/event/tx/rx), bus lock + continuous RX poll thread.
- U1: wlanbridge scan (parity with the probe: 6 APs).
- U2: open join, then WPA2-PSK join (EAPOL over the data channel, wsec_key, SCB authorize).
- U3: Wintun + DHCP + ARP + NAT: ping, DNS, HTTPS through WiFi.
- U4: service wrapper (auto start, reconnect), then power/idle polling tuning.
