//! SDPCM framing and BCDC/CDC control messages.
use crate::{le16, le32, put};

pub const SDPCM_HDR: usize = 12;
pub const CDC_HDR: usize = 16;
pub const CHAN_CONTROL: u8 = 0;
pub const CHAN_EVENT: u8 = 1;
pub const CHAN_DATA: u8 = 2;

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Frame {
    pub len: u16,
    pub seq: u8,
    pub channel: u8,
    pub data_offset: u8,
    /// highest tx sequence the chip will accept (flow control)
    pub credit: u8,
}

/// Parses the 12 byte header; `b` may hold only the first chunk of the frame.
pub fn parse_header(b: &[u8]) -> Option<Frame> {
    let len = le16(b, 0)?;
    if len ^ le16(b, 2)? != 0xFFFF || (len as usize) < SDPCM_HDR {
        return None;
    }
    let f = Frame {
        len,
        seq: *b.get(4)?,
        channel: *b.get(5)? & 0x0F,
        data_offset: *b.get(7)?,
        credit: *b.get(9)?,
    };
    let off = f.data_offset as usize;
    // len == 12 is a credit-only frame
    (off >= SDPCM_HDR && off <= len as usize).then_some(f)
}

/// Builds a control request into `out`; returns the 8-byte padded frame length.
/// `resp_len` is the room wanted for a GET reply.
pub fn build_control(out: &mut [u8], tx_seq: u8, req_id: u16, cmd: u32, set: bool,
                     payload: &[u8], resp_len: usize) -> Option<usize> {
    let dlen = if set { payload.len() } else { payload.len().max(resp_len) };
    let total = (SDPCM_HDR + CDC_HDR).checked_add(dlen)?;
    let padded = total.checked_add(7)? & !7;
    if padded > u16::MAX as usize {
        return None;
    }
    let f = out.get_mut(..padded)?;
    f.fill(0);
    let n = padded as u16;
    put(f, 0, &n.to_le_bytes())?;
    put(f, 2, &(!n).to_le_bytes())?;
    put(f, 4, &(tx_seq as u32 | (SDPCM_HDR as u32) << 24).to_le_bytes())?;
    put(f, 12, &cmd.to_le_bytes())?;
    put(f, 16, &(dlen as u32).to_le_bytes())?;
    let flags = (req_id as u32) << 16 | if set { 2 } else { 0 };
    put(f, 20, &flags.to_le_bytes())?;
    put(f, 28, payload)?;
    Some(padded)
}

#[derive(Debug, PartialEq, Eq)]
pub struct Reply<'a> {
    pub req_id: u16,
    pub status: u32,
    pub data: &'a [u8],
}

/// `frame` is a whole received control-channel frame.
pub fn parse_reply(frame: &[u8]) -> Option<Reply<'_>> {
    let h = parse_header(frame)?;
    if h.channel != CHAN_CONTROL {
        return None;
    }
    let f = frame.get(..h.len as usize)?;
    let off = h.data_offset as usize;
    Some(Reply {
        req_id: (le32(f, off + 8)? >> 16) as u16,
        status: le32(f, off + 12)?,
        data: f.get(off + CDC_HDR..)?,
    })
}

/// Event/data channel: strips the 4 byte BCDC header, returns the Ethernet frame.
pub fn bcdc_payload(frame: &[u8]) -> Option<&[u8]> {
    let h = parse_header(frame)?;
    if h.channel != CHAN_EVENT && h.channel != CHAN_DATA {
        return None;
    }
    let f = frame.get(..h.len as usize)?;
    let off = h.data_offset as usize;
    let words = *f.get(off + 3)? as usize;
    f.get(off + 4 + words * 4..).filter(|p| !p.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn control_roundtrip() {
        let mut b = [0xAAu8; 64];
        let n = build_control(&mut b, 5, 7, 262, false, b"ver\0", 16).unwrap();
        assert_eq!(n, 48);
        let h = parse_header(&b[..n]).unwrap();
        assert_eq!((h.len, h.seq, h.channel, h.data_offset), (48, 5, 0, 12));
        let r = parse_reply(&b[..n]).unwrap();
        assert_eq!((r.req_id, r.status), (7, 0));
        assert_eq!(&r.data[..4], b"ver\0");
    }

    #[test]
    fn bad_input_is_rejected() {
        let mut b = [0u8; 64];
        assert!(parse_header(&b).is_none());
        assert!(build_control(&mut b, 0, 1, 1, true, &[0; 64], 0).is_none());
        build_control(&mut b, 0, 1, 1, true, &[], 0).unwrap();
        b[7] = 200; // data offset past the frame
        assert!(parse_header(&b).is_none());
    }
}
