//! Raw SD bus access through the rpiwlan.sys device interface.

use std::ffi::c_void;
use std::io;
use std::ptr::{null, null_mut};

use windows_sys::core::GUID;
use windows_sys::Win32::Devices::DeviceAndDriverInstallation::{
    CM_Get_Device_Interface_ListW, CM_Get_Device_Interface_List_SizeW, CM_GET_DEVICE_INTERFACE_LIST_PRESENT, CR_SUCCESS,
};
use windows_sys::Win32::Foundation::{CloseHandle, GENERIC_READ, GENERIC_WRITE, HANDLE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Storage::FileSystem::{CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING};
use windows_sys::Win32::System::IO::DeviceIoControl;

/// {7d2b7f0a-3c4e-4f6a-9b11-5e0f7a2c8d34}
const INTERFACE_GUID: GUID = GUID { data1: 0x7d2b_7f0a, data2: 0x3c4e, data3: 0x4f6a, data4: [0x9b, 0x11, 0x5e, 0x0f, 0x7a, 0x2c, 0x8d, 0x34] };

const fn ioctl(n: u32) -> u32 {
    (0x22 << 16) | ((0x800 + n) << 2)
}
const IOCTL_INFO: u32 = ioctl(0);
const IOCTL_CMD52: u32 = ioctl(1);
const IOCTL_CMD53: u32 = ioctl(2);
const IOCTL_PROP: u32 = ioctl(3);

pub const MAX_XFER: usize = 2048;

#[derive(Debug)]
pub struct DriverInfo {
    pub version: u32,
    pub bus_open: bool,
    pub open_status: i32,
    pub init_status: i32,
}

pub struct Bus {
    handle: HANDLE,
}

impl Drop for Bus {
    fn drop(&mut self) {
        // SAFETY: the handle was returned by CreateFileW and is closed exactly once.
        unsafe { CloseHandle(self.handle) };
    }
}

fn nt_err(status: i32) -> io::Error {
    io::Error::new(io::ErrorKind::Other, format!("SD bus status 0x{:08X}", status as u32))
}

impl Bus {
    /// Opens the first present rpiwlan device interface.
    pub fn open() -> io::Result<Bus> {
        let mut len = 0u32;
        // SAFETY: valid GUID pointer and out parameter.
        let cr = unsafe { CM_Get_Device_Interface_List_SizeW(&mut len, &INTERFACE_GUID, null(), CM_GET_DEVICE_INTERFACE_LIST_PRESENT) };
        if cr != CR_SUCCESS || len <= 1 {
            return Err(io::Error::new(io::ErrorKind::NotFound, "rpiwlan device interface not found (driver not installed/started?)"));
        }
        let mut buf = vec![0u16; len as usize];
        // SAFETY: `buf` has `len` UTF-16 units as required.
        let cr = unsafe { CM_Get_Device_Interface_ListW(&INTERFACE_GUID, null(), buf.as_mut_ptr(), len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) };
        if cr != CR_SUCCESS {
            return Err(io::Error::new(io::ErrorKind::Other, format!("CM_Get_Device_Interface_List failed: {cr}")));
        }
        // SAFETY: the list is a NUL-terminated wide string (first entry).
        let h = unsafe {
            CreateFileW(buf.as_ptr(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, null(), OPEN_EXISTING, 0, null_mut())
        };
        if h == INVALID_HANDLE_VALUE {
            return Err(io::Error::last_os_error());
        }
        Ok(Bus { handle: h })
    }

    fn call(&self, code: u32, input: &[u8], output: &mut [u8]) -> io::Result<usize> {
        let mut returned = 0u32;
        // SAFETY: buffers are valid for the given lengths for the duration of the synchronous call.
        let ok = unsafe {
            DeviceIoControl(
                self.handle,
                code,
                if input.is_empty() { null() } else { input.as_ptr().cast::<c_void>() },
                input.len() as u32,
                if output.is_empty() { null_mut() } else { output.as_mut_ptr().cast::<c_void>() },
                output.len() as u32,
                &mut returned,
                null_mut(),
            )
        };
        if ok == 0 {
            Err(io::Error::last_os_error())
        } else {
            Ok(returned as usize)
        }
    }

    pub fn info(&self) -> io::Result<DriverInfo> {
        let mut out = [0u8; 20];
        let n = self.call(IOCTL_INFO, &[], &mut out)?;
        if n < 20 {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "short INFO reply"));
        }
        let u = |o: usize| u32::from_le_bytes(out[o..o + 4].try_into().unwrap());
        Ok(DriverInfo { version: u(4), bus_open: u(8) != 0, open_status: u(12) as i32, init_status: u(16) as i32 })
    }

    pub fn cmd52(&self, func: u8, addr: u32, write: Option<u8>) -> io::Result<u8> {
        let mut inp = [0u8; 8];
        inp[0] = func;
        inp[1] = u8::from(write.is_some());
        inp[2] = write.unwrap_or(0);
        inp[4..8].copy_from_slice(&addr.to_le_bytes());
        let mut out = [0u8; 8];
        self.call(IOCTL_CMD52, &inp, &mut out)?;
        let st = i32::from_le_bytes(out[0..4].try_into().unwrap());
        if st < 0 {
            return Err(nt_err(st));
        }
        Ok(out[4])
    }

    /// CMD53 read of `len` bytes (<= MAX_XFER).
    pub fn cmd53_read(&self, func: u8, addr: u32, incr: bool, len: usize) -> io::Result<Vec<u8>> {
        let mut inp = [0u8; 12];
        inp[0] = func;
        inp[2] = u8::from(incr);
        inp[4..8].copy_from_slice(&addr.to_le_bytes());
        inp[8..12].copy_from_slice(&(len as u32).to_le_bytes());
        let mut out = vec![0u8; 8 + len];
        self.call(IOCTL_CMD53, &inp, &mut out)?;
        let st = i32::from_le_bytes(out[0..4].try_into().unwrap());
        if st < 0 {
            return Err(nt_err(st));
        }
        out.drain(..8);
        Ok(out)
    }

    pub fn cmd53_write(&self, func: u8, addr: u32, incr: bool, data: &[u8]) -> io::Result<()> {
        let mut inp = Vec::with_capacity(12 + data.len());
        inp.extend_from_slice(&[func, 1, u8::from(incr), 0]);
        inp.extend_from_slice(&addr.to_le_bytes());
        inp.extend_from_slice(&(data.len() as u32).to_le_bytes());
        inp.extend_from_slice(data);
        let mut out = [0u8; 8];
        self.call(IOCTL_CMD53, &inp, &mut out)?;
        let st = i32::from_le_bytes(out[0..4].try_into().unwrap());
        if st < 0 {
            return Err(nt_err(st));
        }
        Ok(())
    }

    /// Get (value None) or set an SDBUS_PROPERTY of `len` (1, 2 or 4) bytes.
    pub fn property(&self, prop: u32, len: u32, set: Option<u32>) -> io::Result<u32> {
        let mut inp = [0u8; 16];
        inp[0..4].copy_from_slice(&prop.to_le_bytes());
        inp[4..8].copy_from_slice(&u32::from(set.is_some()).to_le_bytes());
        inp[8..12].copy_from_slice(&len.to_le_bytes());
        inp[12..16].copy_from_slice(&set.unwrap_or(0).to_le_bytes());
        let mut out = [0u8; 8];
        self.call(IOCTL_PROP, &inp, &mut out)?;
        let st = i32::from_le_bytes(out[0..4].try_into().unwrap());
        if st < 0 {
            return Err(nt_err(st));
        }
        Ok(u32::from_le_bytes(out[4..8].try_into().unwrap()))
    }
}
