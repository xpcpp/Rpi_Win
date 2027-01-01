//! C ABI, see include/rpiproto.h. Every pointer is checked for null.
use crate::{event, nvram, sdpcm};
use core::slice;

unsafe fn input<'a>(p: *const u8, n: usize) -> Option<&'a [u8]> {
    (!p.is_null() && n <= isize::MAX as usize).then(|| slice::from_raw_parts(p, n))
}
unsafe fn output<'a>(p: *mut u8, n: usize) -> Option<&'a mut [u8]> {
    (!p.is_null() && n <= isize::MAX as usize).then(|| slice::from_raw_parts_mut(p, n))
}

#[no_mangle]
pub unsafe extern "C" fn rp_parse_header(p: *const u8, n: usize, out: *mut sdpcm::Frame) -> bool {
    match input(p, n).and_then(sdpcm::parse_header) {
        Some(f) if !out.is_null() => {
            out.write(f);
            true
        }
        _ => false,
    }
}

/// Returns the frame length, 0 on error. `out` and `payload` must not overlap.
#[no_mangle]
pub unsafe extern "C" fn rp_build_control(out: *mut u8, cap: usize, tx_seq: u8, req_id: u16,
        cmd: u32, set: bool, payload: *const u8, plen: usize, resp_len: usize) -> usize {
    let payload = if plen == 0 { Some(&[][..]) } else { input(payload, plen) };
    match (output(out, cap), payload) {
        (Some(o), Some(p)) => sdpcm::build_control(o, tx_seq, req_id, cmd, set, p, resp_len).unwrap_or(0),
        _ => 0,
    }
}

/// `data_off`/`data_len` describe the reply bytes inside `p`.
#[no_mangle]
pub unsafe extern "C" fn rp_parse_reply(p: *const u8, n: usize, req_id: *mut u16, status: *mut u32,
        data_off: *mut usize, data_len: *mut usize) -> bool {
    if req_id.is_null() || status.is_null() || data_off.is_null() || data_len.is_null() {
        return false;
    }
    let Some(r) = input(p, n).and_then(sdpcm::parse_reply) else { return false };
    req_id.write(r.req_id);
    status.write(r.status);
    data_off.write(r.data.as_ptr() as usize - p as usize);
    data_len.write(r.data.len());
    true
}

#[repr(C)]
pub struct RpEvent {
    pub kind: u32,
    pub status: u32,
    pub reason: u32,
    pub flags: u16,
    pub data_off: usize,
    pub data_len: usize,
}

/// `p` is a whole received event-channel frame.
#[no_mangle]
pub unsafe extern "C" fn rp_parse_event(p: *const u8, n: usize, out: *mut RpEvent) -> bool {
    let ev = input(p, n).and_then(sdpcm::bcdc_payload).and_then(event::parse_event);
    match ev {
        Some(e) if !out.is_null() => {
            out.write(RpEvent {
                kind: e.kind,
                status: e.status,
                reason: e.reason,
                flags: e.flags,
                data_off: e.data.as_ptr() as usize - p as usize,
                data_len: e.data.len(),
            });
            true
        }
        _ => false,
    }
}

#[no_mangle]
pub unsafe extern "C" fn rp_escan_bss(p: *const u8, n: usize, index: usize, out: *mut event::Bss) -> bool {
    match input(p, n).and_then(|d| event::escan_bss(d, index)) {
        Some(b) if !out.is_null() => {
            out.write(b);
            true
        }
        _ => false,
    }
}

/// Returns the image length, 0 on error.
#[no_mangle]
pub unsafe extern "C" fn rp_build_nvram(p: *const u8, n: usize, out: *mut u8, cap: usize) -> usize {
    match (input(p, n), output(out, cap)) {
        (Some(i), Some(o)) => nvram::build(i, o).unwrap_or(0),
        _ => 0,
    }
}

/// Parses `n` EROM words into at most `cap` cores, returns the count.
#[no_mangle]
pub unsafe extern "C" fn rp_erom_scan(words: *const u32, n: usize, out: *mut crate::erom::Core, cap: usize) -> usize {
    if words.is_null() || out.is_null() || n > 0x10000 || cap > 64 {
        return 0;
    }
    crate::erom::scan(slice::from_raw_parts(words, n), slice::from_raw_parts_mut(out, cap))
}
