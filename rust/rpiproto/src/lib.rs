//! CYW43455 protocol parsing/building for the kernel driver.
//! No allocation, no kernel calls, no indexing that can panic on device data.
//! Port of drivers/sdio-probe/sdioprobe.c.
#![cfg_attr(not(test), no_std)]

pub mod ffi;
pub mod nvram;
pub mod sdpcm;
pub mod event;
pub mod erom;

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    extern "system" {
        fn KeBugCheckEx(code: u32, a: usize, b: usize, c: usize, d: usize) -> !;
    }
    // Should be unreachable: all parsing uses checked access.
    unsafe { KeBugCheckEx(0xE000_0043, 0, 0, 0, 0) }
}

pub(crate) fn le16(b: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(at..at.checked_add(2)?)?.try_into().ok()?))
}
pub(crate) fn le32(b: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(at..at.checked_add(4)?)?.try_into().ok()?))
}
pub(crate) fn be32(b: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_be_bytes(b.get(at..at.checked_add(4)?)?.try_into().ok()?))
}
pub(crate) fn put(b: &mut [u8], at: usize, v: &[u8]) -> Option<()> {
    b.get_mut(at..at.checked_add(v.len())?)?.copy_from_slice(v);
    Some(())
}
