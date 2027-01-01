//! Firmware events and escan results.
use crate::{be32, le16, le32};

pub const E_LINK: u32 = 16;
pub const E_ESCAN_RESULT: u32 = 69;

#[derive(Debug, PartialEq, Eq)]
pub struct Event<'a> {
    pub kind: u32,
    pub status: u32,
    pub reason: u32,
    pub flags: u16,
    pub data: &'a [u8],
}

/// `eth` is the Ethernet frame carrying the Broadcom event.
pub fn parse_event(eth: &[u8]) -> Option<Event<'_>> {
    if eth.get(12..14)? != [0x88, 0x6C] {
        return None;
    }
    let dlen = be32(eth, 44)? as usize;
    Some(Event {
        kind: be32(eth, 28)?,
        status: be32(eth, 32)?,
        reason: be32(eth, 36)?,
        flags: u16::from_be_bytes(eth.get(26..28)?.try_into().ok()?),
        data: eth.get(72..72usize.checked_add(dlen)?)?,
    })
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Bss {
    pub bssid: [u8; 6],
    pub ssid_len: u8,
    pub ssid: [u8; 32],
    pub chanspec: u16,
    pub rssi: i16,
}

const BSS_MIN: usize = 82;

/// Returns the `index`-th BSS record of an escan result.
pub fn escan_bss(data: &[u8], index: usize) -> Option<Bss> {
    if index >= le16(data, 10)? as usize {
        return None;
    }
    let mut off = 12usize;
    let mut i = 0;
    loop {
        let len = le32(data, off.checked_add(4)?)? as usize;
        if len < BSS_MIN {
            return None;
        }
        let r = data.get(off..off.checked_add(len)?)?;
        if i == index {
            let n = (*r.get(18)?).min(32);
            let mut b = Bss {
                bssid: r.get(8..14)?.try_into().ok()?,
                ssid_len: n,
                ssid: [0; 32],
                chanspec: le16(r, 72)?,
                rssi: le16(r, 78)? as i16,
            };
            b.ssid.get_mut(..n as usize)?.copy_from_slice(r.get(19..19 + n as usize)?);
            return Some(b);
        }
        off += len;
        i += 1;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn escan_record() {
        let mut d = vec![0u8; 12 + 100];
        d[10] = 1;
        d[16] = 100;
        d[20..26].copy_from_slice(&[1, 2, 3, 4, 5, 6]);
        d[30] = 2;
        d[31..33].copy_from_slice(b"ab");
        d[90..92].copy_from_slice(&(-40i16).to_le_bytes());
        let b = escan_bss(&d, 0).unwrap();
        assert_eq!((b.bssid[5], &b.ssid[..2], b.rssi), (6, &b"ab"[..], -40));
        assert!(escan_bss(&d, 1).is_none());
        assert!(escan_bss(&d[..50], 0).is_none());
    }

    #[test]
    fn event_length_checked() {
        let mut e = vec![0u8; 80];
        e[12] = 0x88;
        e[13] = 0x6C;
        e[31] = 69;
        e[47] = 8;
        assert_eq!(parse_event(&e).unwrap().kind, E_ESCAN_RESULT);
        e[44] = 0xFF;
        assert!(parse_event(&e).is_none());
    }
}
