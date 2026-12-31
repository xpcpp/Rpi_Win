//! wlanbridge - user-mode WiFi stack for the Pi 4/400 CYW43455 (talks to rpiwlan.sys).
//! Milestone U0: device access self-test.

mod bus;

use std::process::ExitCode;

fn parse(s: &str) -> Option<u32> {
    let s = s.trim();
    if let Some(h) = s.strip_prefix("0x") {
        u32::from_str_radix(h, 16).ok()
    } else {
        s.parse().ok()
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let cmd = args.first().map_or("selftest", String::as_str);
    let bus = match bus::Bus::open() {
        Ok(b) => b,
        Err(e) => {
            eprintln!("open failed: {e}");
            return ExitCode::from(2);
        }
    };
    match cmd {
        "selftest" => {
            match bus.info() {
                Ok(i) => println!("driver: version=0x{:08X} bus_open={} open_status=0x{:08X} init_status=0x{:08X}", i.version, i.bus_open, i.open_status as u32, i.init_status as u32),
                Err(e) => {
                    eprintln!("INFO failed: {e}");
                    return ExitCode::from(3);
                }
            }
            // CCCR: 0x00 revision, 0x02 IO enable, 0x03 IO ready, 0x08 card capability, 0x13 bus interface control
            for (name, addr) in [("CCCR/SDIO revision", 0x00u32), ("IO enable", 0x02), ("IO ready", 0x03), ("card capability", 0x08), ("bus interface ctl", 0x07)] {
                match bus.cmd52(0, addr, None) {
                    Ok(v) => println!("CMD52 fn0 0x{addr:02X} {name}: 0x{v:02X}"),
                    Err(e) => println!("CMD52 fn0 0x{addr:02X} {name}: ERROR {e}"),
                }
            }
            // properties: bus width (6, 1 byte), bus clock (7, 4 bytes), function block length (10, 2 bytes)
            for (name, p, l) in [("bus width", 6u32, 1u32), ("bus clock Hz", 7, 4), ("function block length", 10, 2)] {
                match bus.property(p, l, None) {
                    Ok(v) => println!("property {name}: {v}"),
                    Err(e) => println!("property {name}: ERROR {e}"),
                }
            }
            ExitCode::SUCCESS
        }
        "read52" => {
            let (Some(f), Some(a)) = (args.get(1).and_then(|s| parse(s)), args.get(2).and_then(|s| parse(s))) else {
                eprintln!("usage: wlanbridge read52 <fn> <addr>");
                return ExitCode::from(1);
            };
            match bus.cmd52(f as u8, a, None) {
                Ok(v) => {
                    println!("0x{v:02X}");
                    ExitCode::SUCCESS
                }
                Err(e) => {
                    eprintln!("{e}");
                    ExitCode::from(3)
                }
            }
        }
        other => {
            eprintln!("unknown command {other}; try: selftest | read52 <fn> <addr>");
            ExitCode::from(1)
        }
    }
}
