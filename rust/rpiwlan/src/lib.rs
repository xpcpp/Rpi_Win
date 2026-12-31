//! rpiwlan - KMDF function driver for the Raspberry Pi 4/400 CYW43455 SDIO function 1.
//!
//! The driver is deliberately dumb: it only exposes raw SD bus primitives (CMD52, CMD53, bus properties) through a
//! device interface. All WiFi logic (firmware boot, SDPCM/BCDC, scan, WPA2, data path) lives in user mode, so nothing
//! here can register a network adapter or block boot/shutdown, and a user-mode bug can never take the kernel down.
//!
//! Single device instance only (the Pi has exactly one WiFi chip), so state lives in one static.
#![no_std]

#[cfg(not(test))]
extern crate wdk_panic;

mod sd;

use core::ffi::c_void;
use core::ptr::{addr_of_mut, null_mut};

use wdk_alloc::WdkAllocator;
use wdk_sys::{
    call_unsafe_wdf_function_binding,
    ntddk::{ExAllocatePool2, ExFreePoolWithTag, IoAllocateMdl, IoFreeMdl, MmBuildMdlForNonPagedPool},
    DRIVER_OBJECT, GUID, MDL, NTSTATUS, PCUNICODE_STRING, PDRIVER_OBJECT, ULONG, WDFCMRESLIST, WDFDEVICE, WDFDEVICE_INIT, WDFDRIVER,
    WDFQUEUE, WDFREQUEST, WDF_DRIVER_CONFIG, WDF_IO_QUEUE_CONFIG, WDF_NO_HANDLE, WDF_NO_OBJECT_ATTRIBUTES, WDF_OBJECT_ATTRIBUTES,
    WDF_PNPPOWER_EVENT_CALLBACKS,
};

#[cfg(not(test))]
#[global_allocator]
static GLOBAL_ALLOCATOR: WdkAllocator = WdkAllocator;

const ST_SUCCESS: NTSTATUS = 0;
const ST_UNSUCCESSFUL: NTSTATUS = 0xC000_0001_u32 as i32;
const ST_INVALID_PARAMETER: NTSTATUS = 0xC000_000D_u32 as i32;
const ST_INVALID_DEVICE_REQUEST: NTSTATUS = 0xC000_0010_u32 as i32;
const ST_BUFFER_TOO_SMALL: NTSTATUS = 0xC000_0023_u32 as i32;
const ST_INSUFFICIENT_RESOURCES: NTSTATUS = 0xC000_009A_u32 as i32;

/// Device interface GUID user mode opens: {7d2b7f0a-3c4e-4f6a-9b11-5e0f7a2c8d34}
const RPIWLAN_INTERFACE_GUID: GUID = GUID {
    Data1: 0x7d2b_7f0a,
    Data2: 0x3c4e,
    Data3: 0x4f6a,
    Data4: [0x9b, 0x11, 0x5e, 0x0f, 0x7a, 0x2c, 0x8d, 0x34],
};

// CTL_CODE(FILE_DEVICE_UNKNOWN = 0x22, 0x800 + n, METHOD_BUFFERED, FILE_ANY_ACCESS)
const fn ioctl(n: u32) -> u32 {
    (0x22 << 16) | ((0x800 + n) << 2)
}
const IOCTL_INFO: u32 = ioctl(0);
const IOCTL_CMD52: u32 = ioctl(1);
const IOCTL_CMD53: u32 = ioctl(2);
const IOCTL_PROP: u32 = ioctl(3);

const DRIVER_VERSION: u32 = 0x0002_0000;
const BOUNCE_SIZE: usize = 4096;
const MAX_XFER: usize = 2048;
const POOL_FLAG_NON_PAGED: u64 = 0x40;
const POOL_TAG: u32 = u32::from_le_bytes(*b"RwlR");

struct State {
    bus: sd::SdbusInterfaceStandard,
    bus_open: bool,
    open_status: NTSTATUS,
    init_status: NTSTATUS,
    bounce: *mut u8,
    mdl: *mut MDL,
}

static mut STATE: State = State {
    bus: sd::SdbusInterfaceStandard::zeroed(),
    bus_open: false,
    open_status: ST_UNSUCCESSFUL,
    init_status: ST_UNSUCCESSFUL,
    bounce: null_mut(),
    mdl: null_mut(),
};

fn state() -> &'static mut State {
    // SAFETY: single device instance; PnP callbacks and the sequential default queue never run concurrently on this state.
    unsafe { &mut *addr_of_mut!(STATE) }
}

fn size_of_ulong<T>() -> ULONG {
    core::mem::size_of::<T>() as ULONG
}

#[export_name = "DriverEntry"]
pub unsafe extern "system" fn driver_entry(driver: &mut DRIVER_OBJECT, registry_path: PCUNICODE_STRING) -> NTSTATUS {
    let mut config: WDF_DRIVER_CONFIG = core::mem::zeroed();
    config.Size = size_of_ulong::<WDF_DRIVER_CONFIG>();
    config.EvtDriverDeviceAdd = Some(evt_driver_device_add);
    call_unsafe_wdf_function_binding!(
        WdfDriverCreate,
        driver as PDRIVER_OBJECT,
        registry_path,
        WDF_NO_OBJECT_ATTRIBUTES,
        &mut config,
        WDF_NO_HANDLE.cast::<WDFDRIVER>()
    )
}

unsafe extern "C" fn evt_driver_device_add(_driver: WDFDRIVER, mut device_init: *mut WDFDEVICE_INIT) -> NTSTATUS {
    // PnP / power callbacks
    let mut pnp: WDF_PNPPOWER_EVENT_CALLBACKS = core::mem::zeroed();
    pnp.Size = size_of_ulong::<WDF_PNPPOWER_EVENT_CALLBACKS>();
    pnp.EvtDevicePrepareHardware = Some(evt_prepare_hardware);
    pnp.EvtDeviceReleaseHardware = Some(evt_release_hardware);
    call_unsafe_wdf_function_binding!(WdfDeviceInitSetPnpPowerEventCallbacks, device_init, &mut pnp);

    // device attributes: run callbacks at PASSIVE_LEVEL (WdfExecutionLevelPassive = 2)
    let mut attrs: WDF_OBJECT_ATTRIBUTES = core::mem::zeroed();
    attrs.Size = size_of_ulong::<WDF_OBJECT_ATTRIBUTES>();
    attrs.ExecutionLevel = 2;
    attrs.SynchronizationScope = 1; // WdfSynchronizationScopeInheritFromParent

    let mut device: WDFDEVICE = WDF_NO_HANDLE.cast();
    let st = call_unsafe_wdf_function_binding!(WdfDeviceCreate, &mut device_init, &mut attrs, &mut device);
    if st < 0 {
        return st;
    }

    // sequential default queue => IOCTLs are serialized, no locking needed
    let mut qcfg: WDF_IO_QUEUE_CONFIG = core::mem::zeroed();
    qcfg.Size = size_of_ulong::<WDF_IO_QUEUE_CONFIG>();
    qcfg.PowerManaged = 2; // WdfUseDefault
    qcfg.AllowZeroLengthRequests = 1;
    qcfg.DefaultQueue = 1;
    qcfg.DispatchType = 1; // WdfIoQueueDispatchSequential
    qcfg.EvtIoDeviceControl = Some(evt_io_device_control);
    let mut queue: WDFQUEUE = WDF_NO_HANDLE.cast();
    let st = call_unsafe_wdf_function_binding!(WdfIoQueueCreate, device, &mut qcfg, WDF_NO_OBJECT_ATTRIBUTES, &mut queue);
    if st < 0 {
        return st;
    }

    call_unsafe_wdf_function_binding!(WdfDeviceCreateDeviceInterface, device, &RPIWLAN_INTERFACE_GUID, core::ptr::null())
}

unsafe extern "C" fn evt_prepare_hardware(device: WDFDEVICE, _resources: WDFCMRESLIST, _translated: WDFCMRESLIST) -> NTSTATUS {
    let s = state();
    if s.bounce.is_null() {
        let p = ExAllocatePool2(POOL_FLAG_NON_PAGED, BOUNCE_SIZE as u64, POOL_TAG).cast::<u8>();
        if p.is_null() {
            return ST_INSUFFICIENT_RESOURCES;
        }
        let mdl = IoAllocateMdl(p.cast(), BOUNCE_SIZE as ULONG, 0, 0, null_mut());
        if mdl.is_null() {
            ExFreePoolWithTag(p.cast(), POOL_TAG);
            return ST_INSUFFICIENT_RESOURCES;
        }
        MmBuildMdlForNonPagedPool(mdl);
        s.bounce = p;
        s.mdl = mdl;
    }

    if !s.bus_open {
        let pdo = call_unsafe_wdf_function_binding!(WdfDeviceWdmGetPhysicalDevice, device);
        let lower = call_unsafe_wdf_function_binding!(WdfDeviceWdmGetAttachedDevice, device);
        s.bus = sd::SdbusInterfaceStandard::zeroed();
        s.open_status = sd::SdBusOpenInterface(
            pdo,
            &mut s.bus,
            core::mem::size_of::<sd::SdbusInterfaceStandard>() as u16,
            sd::SDBUS_INTERFACE_VERSION,
        );
        if s.open_status >= 0 {
            s.bus_open = true;
            let mut ip = sd::SdbusInterfaceParameters {
                size: core::mem::size_of::<sd::SdbusInterfaceParameters>() as u16,
                sdio_flags: 0,
                target_object: lower,
                device_generates_interrupts: 0, // polling only
                callback_at_dpc_level: 0,
                callback_routine: null_mut(),
                callback_routine_context: null_mut(),
            };
            s.init_status = match s.bus.initialize_interface {
                Some(f) => f(s.bus.context, &mut ip),
                None => ST_UNSUCCESSFUL,
            };
            if s.init_status < 0 {
                close_bus(s);
            }
        }
    }
    ST_SUCCESS // start even if the bus is unusable: IOCTL_INFO reports why
}

fn close_bus(s: &mut State) {
    if s.bus_open {
        if let Some(f) = s.bus.interface_dereference {
            // SAFETY: the interface was opened by SdBusOpenInterface and not yet dereferenced.
            unsafe { f(s.bus.context) };
        }
        s.bus = sd::SdbusInterfaceStandard::zeroed();
        s.bus_open = false;
    }
}

unsafe extern "C" fn evt_release_hardware(_device: WDFDEVICE, _translated: WDFCMRESLIST) -> NTSTATUS {
    let s = state();
    close_bus(s);
    if !s.mdl.is_null() {
        IoFreeMdl(s.mdl);
        s.mdl = null_mut();
    }
    if !s.bounce.is_null() {
        ExFreePoolWithTag(s.bounce.cast(), POOL_TAG);
        s.bounce = null_mut();
    }
    ST_SUCCESS
}

/// Returns the (buffer, length) of the request's input / output buffer.
unsafe fn request_buffer(request: WDFREQUEST, input: bool, min: usize) -> Result<(*mut u8, usize), NTSTATUS> {
    let mut buf: *mut c_void = null_mut();
    let mut len: usize = 0;
    let st = if input {
        call_unsafe_wdf_function_binding!(WdfRequestRetrieveInputBuffer, request, min, &mut buf, &mut len)
    } else {
        call_unsafe_wdf_function_binding!(WdfRequestRetrieveOutputBuffer, request, min, &mut buf, &mut len)
    };
    if st < 0 {
        Err(st)
    } else {
        Ok((buf.cast(), len))
    }
}

unsafe extern "C" fn evt_io_device_control(_queue: WDFQUEUE, request: WDFREQUEST, _out_len: usize, _in_len: usize, code: ULONG) {
    let (status, info) = match handle(request, code) {
        Ok(info) => (ST_SUCCESS, info),
        Err(e) => (e, 0),
    };
    call_unsafe_wdf_function_binding!(WdfRequestCompleteWithInformation, request, status, info as u64);
}

fn rd32(p: *const u8, off: usize) -> u32 {
    // SAFETY: callers checked the buffer length.
    unsafe { core::ptr::read_unaligned(p.add(off).cast::<u32>()) }
}
fn wr32(p: *mut u8, off: usize, v: u32) {
    // SAFETY: callers checked the buffer length.
    unsafe { core::ptr::write_unaligned(p.add(off).cast::<u32>(), v) }
}

/// Output layouts (little endian, all start with an NTSTATUS so SD errors travel in-band):
///  INFO : status, version, bus_open, open_status, init_status                          (20 bytes)
///  CMD52: in  func u8, write u8, data u8, pad u8, addr u32                              (8)   out status i32, data u32 (8)
///  CMD53: in  func u8, write u8, incr u8, pad u8, addr u32, len u32 [+ data if write]   (12)  out status i32, len u32 [+ data if read]
///  PROP : in  prop u32, set u32, len u32 (1,2,4), value u32                              (16)  out status i32, value u32 (8)
unsafe fn handle(request: WDFREQUEST, code: ULONG) -> Result<usize, NTSTATUS> {
    let s = state();
    match code {
        IOCTL_INFO => {
            let (out, olen) = request_buffer(request, false, 20)?;
            let _ = olen;
            wr32(out, 0, ST_SUCCESS as u32);
            wr32(out, 4, DRIVER_VERSION);
            wr32(out, 8, u32::from(s.bus_open));
            wr32(out, 12, s.open_status as u32);
            wr32(out, 16, s.init_status as u32);
            Ok(20)
        }
        IOCTL_CMD52 => {
            let (inp, _) = request_buffer(request, true, 8)?;
            let func = *inp;
            let write = *inp.add(1) != 0;
            let data = *inp.add(2);
            let addr = rd32(inp, 4);
            let (out, _) = request_buffer(request, false, 8)?;
            let (st, val) = if s.bus_open { sd::cmd52(s.bus.context, func, addr, write, data) } else { (ST_INVALID_DEVICE_REQUEST, 0) };
            wr32(out, 0, st as u32);
            wr32(out, 4, u32::from(val));
            Ok(8)
        }
        IOCTL_CMD53 => {
            let (inp, ilen) = request_buffer(request, true, 12)?;
            let func = *inp;
            let write = *inp.add(1) != 0;
            let incr = *inp.add(2) != 0;
            let addr = rd32(inp, 4);
            let len = rd32(inp, 8) as usize;
            if len == 0 || len > MAX_XFER {
                return Err(ST_INVALID_PARAMETER);
            }
            if write && ilen < 12 + len {
                return Err(ST_BUFFER_TOO_SMALL);
            }
            let (out, olen) = request_buffer(request, false, if write { 8 } else { 8 + len })?;
            if !write && olen < 8 + len {
                return Err(ST_BUFFER_TOO_SMALL);
            }
            if !s.bus_open || s.bounce.is_null() {
                wr32(out, 0, ST_INVALID_DEVICE_REQUEST as u32);
                wr32(out, 4, 0);
                return Ok(8);
            }
            // buffered I/O shares one system buffer for in and out: take the write payload out first
            let mut done = 0usize;
            let mut st = ST_SUCCESS;
            while done < len {
                let chunk = core::cmp::min(512, len - done);
                if write {
                    core::ptr::copy_nonoverlapping(inp.add(12 + done), s.bounce, chunk);
                }
                let a = if incr { addr + done as u32 } else { addr };
                st = sd::cmd53(s.bus.context, func, a, write, incr, chunk as u32, s.mdl);
                if st < 0 {
                    break;
                }
                if !write {
                    core::ptr::copy_nonoverlapping(s.bounce, out.add(8 + done), chunk);
                }
                done += chunk;
            }
            wr32(out, 0, st as u32);
            wr32(out, 4, done as u32);
            Ok(if write { 8 } else { 8 + done })
        }
        IOCTL_PROP => {
            let (inp, _) = request_buffer(request, true, 16)?;
            let prop = rd32(inp, 0);
            let set = rd32(inp, 4) != 0;
            let plen = rd32(inp, 8);
            let mut value = rd32(inp, 12);
            if !(plen == 1 || plen == 2 || plen == 4) {
                return Err(ST_INVALID_PARAMETER);
            }
            let (out, _) = request_buffer(request, false, 8)?;
            let st = if s.bus_open {
                // properties are little endian scalars of 1, 2 or 4 bytes: pass a pointer to the low bytes
                sd::property(s.bus.context, prop, set, addr_of_mut!(value).cast(), plen)
            } else {
                ST_INVALID_DEVICE_REQUEST
            };
            wr32(out, 0, st as u32);
            wr32(out, 4, value);
            Ok(8)
        }
        _ => Err(ST_INVALID_DEVICE_REQUEST),
    }
}
