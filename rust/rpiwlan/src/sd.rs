//! Minimal FFI for the Windows SD bus driver interface (ntddsd.h / sddef.h) and the three primitives we need.
//! Layouts were checked against the WDK 10.0.26100 headers (see docs/WLAN-USERMODE-PLAN.md).

use core::ffi::c_void;
use wdk_sys::{DEVICE_OBJECT, GUID, MDL, NTSTATUS};

pub const SDBUS_INTERFACE_VERSION: u16 = 0x101;

/// sdbus.lib references this symbol; the driver has to provide it.
#[no_mangle]
pub static GUID_SDBUS_INTERFACE_STANDARD: GUID = GUID {
    Data1: 0x6bb2_4d81,
    Data2: 0xe924,
    Data3: 0x4825,
    Data4: [0xaf, 0x49, 0x3a, 0xcd, 0x33, 0xc1, 0xd8, 0x20],
};

#[repr(C)]
pub struct SdbusInterfaceParameters {
    pub size: u16,
    pub sdio_flags: u16,
    pub target_object: *mut DEVICE_OBJECT,
    pub device_generates_interrupts: u8,
    pub callback_at_dpc_level: u8,
    pub callback_routine: *mut c_void,
    pub callback_routine_context: *mut c_void,
}

#[repr(C)]
pub struct SdbusInterfaceStandard {
    pub size: u16,
    pub version: u16,
    pub context: *mut c_void,
    pub interface_reference: Option<unsafe extern "system" fn(*mut c_void)>,
    pub interface_dereference: Option<unsafe extern "system" fn(*mut c_void)>,
    pub initialize_interface: Option<unsafe extern "system" fn(*mut c_void, *mut SdbusInterfaceParameters) -> NTSTATUS>,
    pub acknowledge_interrupt: Option<unsafe extern "system" fn(*mut c_void) -> NTSTATUS>,
}

impl SdbusInterfaceStandard {
    pub const fn zeroed() -> Self {
        Self {
            size: 0,
            version: 0,
            context: core::ptr::null_mut(),
            interface_reference: None,
            interface_dereference: None,
            initialize_interface: None,
            acknowledge_interrupt: None,
        }
    }
}

// SD_REQUEST_FUNCTION
const SDRF_GET_PROPERTY: u32 = 0;
const SDRF_SET_PROPERTY: u32 = 1;
const SDRF_DEVICE_COMMAND: u32 = 2;

// SD_COMMAND_CLASS / SD_TRANSFER_DIRECTION / SD_TRANSFER_TYPE / SD_RESPONSE_TYPE (sddef.h)
const SDCC_STANDARD: u32 = 0;
const SDTD_READ: u32 = 1;
const SDTD_WRITE: u32 = 2;
const SDTT_CMD_ONLY: u32 = 1;
const SDTT_SINGLE_BLOCK: u32 = 2;
const SDRT_5: u32 = 7;
const SDCMD_IO_RW_DIRECT: u8 = 52;
const SDCMD_IO_RW_EXTENDED: u8 = 53;

#[repr(C)]
#[derive(Clone, Copy)]
struct SdCmdDescriptor {
    cmd: u8,
    cmd_class: u32,
    transfer_direction: u32,
    transfer_type: u32,
    response_type: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct GetSetProperty {
    property: u32,
    buffer: *mut c_void,
    length: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct DeviceCommand {
    cmd_desc: SdCmdDescriptor,
    argument: u32,
    mdl: *mut MDL,
    length: u32,
}

#[repr(C)]
union Parameters {
    get_set: GetSetProperty,
    command: DeviceCommand,
}

#[repr(C)]
pub struct SdbusRequestPacket {
    request_function: u32,
    user_context: [*mut c_void; 3],
    information: usize,
    response_data: [u8; 16],
    response_length: u8,
    reserved: u8,
    flags: u16,
    parameters: Parameters,
}

#[link(name = "sdbus", kind = "static")]
extern "system" {
    pub fn SdBusOpenInterface(pdo: *mut DEVICE_OBJECT, iface: *mut SdbusInterfaceStandard, size: u16, version: u16) -> NTSTATUS;
    fn SdBusSubmitRequest(context: *mut c_void, packet: *mut SdbusRequestPacket) -> NTSTATUS;
}

fn new_packet(function: u32) -> SdbusRequestPacket {
    // SAFETY: all-zero is a valid bit pattern for every field of the packet.
    let mut p: SdbusRequestPacket = unsafe { core::mem::zeroed() };
    p.request_function = function;
    p
}

/// SDIO CMD52 (IO_RW_DIRECT). Returns (status, read-back byte).
///
/// # Safety
/// `ctx` must be the `Context` of an opened and initialized bus interface.
pub unsafe fn cmd52(ctx: *mut c_void, func: u8, addr: u32, write: bool, data: u8) -> (NTSTATUS, u8) {
    let mut p = new_packet(SDRF_DEVICE_COMMAND);
    let arg = (u32::from(write) << 31) | (u32::from(func & 7) << 28) | ((addr & 0x1_FFFF) << 9) | if write { u32::from(data) } else { 0 };
    p.parameters.command = DeviceCommand {
        cmd_desc: SdCmdDescriptor {
            cmd: SDCMD_IO_RW_DIRECT,
            cmd_class: SDCC_STANDARD,
            transfer_direction: if write { SDTD_WRITE } else { SDTD_READ },
            transfer_type: SDTT_CMD_ONLY,
            response_type: SDRT_5,
        },
        argument: arg,
        mdl: core::ptr::null_mut(),
        length: 0,
    };
    let st = SdBusSubmitRequest(ctx, &mut p);
    (st, p.response_data[0])
}

/// SDIO CMD53 (IO_RW_EXTENDED), byte mode, 1..=512 bytes, data in the non-paged buffer described by `mdl`.
///
/// # Safety
/// `ctx` must be a valid initialized bus context and `mdl` must describe at least `len` bytes of non-paged memory.
pub unsafe fn cmd53(ctx: *mut c_void, func: u8, addr: u32, write: bool, incr: bool, len: u32, mdl: *mut MDL) -> NTSTATUS {
    let mut p = new_packet(SDRF_DEVICE_COMMAND);
    let count = if len >= 512 { 0 } else { len };
    let arg = (u32::from(write) << 31) | (u32::from(func & 7) << 28) | (u32::from(incr) << 26) | ((addr & 0x1_FFFF) << 9) | (count & 0x1FF);
    p.parameters.command = DeviceCommand {
        cmd_desc: SdCmdDescriptor {
            cmd: SDCMD_IO_RW_EXTENDED,
            cmd_class: SDCC_STANDARD,
            transfer_direction: if write { SDTD_WRITE } else { SDTD_READ },
            transfer_type: SDTT_SINGLE_BLOCK,
            response_type: SDRT_5,
        },
        argument: arg,
        mdl,
        length: len,
    };
    SdBusSubmitRequest(ctx, &mut p)
}

/// Get or set an SDBUS_PROPERTY (bus width, clock, block lengths, ...). `buf`/`len` must match the property size.
///
/// # Safety
/// `ctx` must be a valid initialized bus context; `buf` must be valid for `len` bytes.
pub unsafe fn property(ctx: *mut c_void, prop: u32, set: bool, buf: *mut c_void, len: u32) -> NTSTATUS {
    let mut p = new_packet(if set { SDRF_SET_PROPERTY } else { SDRF_GET_PROPERTY });
    p.parameters.get_set = GetSetProperty { property: prop, buffer: buf, length: len };
    SdBusSubmitRequest(ctx, &mut p)
}
