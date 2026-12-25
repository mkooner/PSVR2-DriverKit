// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! battery.rs's way to the Sense controllers on Windows. As with hidraw, every program that has one open gets its own copy
//! of each report, so this takes none from the driver.

use super::texts;
use std::fs::{File, OpenOptions};
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::AsRawHandle;
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use std::time::{Duration, Instant};
use windows_sys::Win32::Devices::DeviceAndDriverInstallation::*;
use windows_sys::Win32::Devices::HumanInterfaceDevice::*;
use windows_sys::Win32::Foundation::*;
use windows_sys::Win32::Storage::FileSystem::{ReadFile, FILE_FLAG_OVERLAPPED};
use windows_sys::Win32::System::Threading::{CreateEventW, WaitForSingleObject};
use windows_sys::Win32::System::IO::{CancelIoEx, GetOverlappedResult, OVERLAPPED};

/// The connected HID devices' paths. Opens none.
fn paths() -> Vec<String> {
    // SAFETY: the buffer has the length that is passed.
    unsafe {
        let mut guid = std::mem::zeroed();
        HidD_GetHidGuid(&mut guid);
        let mut len = 0;
        if CM_Get_Device_Interface_List_SizeW(&mut len, &guid, null(), CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || len == 0 {
            return vec![];
        }
        let mut buf = vec![0u16; len as usize];
        if CM_Get_Device_Interface_ListW(&guid, null(), buf.as_mut_ptr(), len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS {
            return vec![];
        }
        texts(&buf)
    }
}

/// Bluetooth's rather than USB's (a controller on its charging cable can have both).
fn pick(paths: &[String], product: &str) -> Option<(PathBuf, bool)> {
    let product = product.to_ascii_lowercase();
    let has = |id: &str| paths.iter().find(|p| p.to_ascii_lowercase().contains(id)).map(PathBuf::from);
    // Bluetooth has the kind of vendor number (0002: USB's) before it.
    let bluetooth = has(&format!("_vid&0002054c_pid&{product}")).map(|p| (p, true));
    bluetooth.or_else(|| has(&format!("#vid_054c&pid_{product}")).map(|p| (p, false)))
}

/// Tests find none: the app opens the ones it finds, and they're the user's.
pub fn find(product: &str) -> Option<(PathBuf, bool)> {
    if cfg!(test) { None } else { pick(&paths(), product) }
}

pub fn open(node: &Path, write: bool) -> std::io::Result<File> {
    OpenOptions::new().read(true).write(write).custom_flags(FILE_FLAG_OVERLAPPED).open(node)
}

/// A report as long as Linux gives it: Windows fills every report up to the longest one's length.
pub fn whole(report: &[u8], bluetooth: bool) -> &[u8] {
    match (bluetooth, report.first()) {
        (true, Some(0x31)) if report.len() > 78 => &report[..78],
        (false, Some(0x01)) if report.len() > 64 => &report[..64],
        _ => report,
    }
}

/// The next report, waiting until @p end.
pub fn read(f: &mut File, buf: &mut [u8], end: Instant) -> Option<usize> {
    let handle = f.as_raw_handle();
    // SAFETY: the buffer, the event and the OVERLAPPED stay until the read is over: GetOverlappedResult waits for it, also
    // after it was cancelled.
    unsafe {
        let event = CreateEventW(null(), 1, 0, null());
        if event.is_null() {
            return None;
        }
        let mut o: OVERLAPPED = std::mem::zeroed();
        o.hEvent = event;
        let mut n = 0;
        let started = ReadFile(handle, buf.as_mut_ptr(), buf.len() as u32, null_mut(), &mut o) != 0 || GetLastError() == ERROR_IO_PENDING;
        let mut ok = false;
        if started {
            let left = end.saturating_duration_since(Instant::now()).max(Duration::from_millis(1));
            if WaitForSingleObject(event, left.as_millis() as u32) != WAIT_OBJECT_0 {
                CancelIoEx(handle, &o);
            }
            ok = GetOverlappedResult(handle, &o, &mut n, 1) != 0 && n > 0;
        }
        CloseHandle(event);
        ok.then_some(n as usize)
    }
}

/// Feature report @p id, only for what asking for it does. False: refused.
pub fn get_feature(f: &File, id: u8) -> bool {
    let handle = f.as_raw_handle();
    // SAFETY: Windows gets a buffer of the length it says the device needs.
    unsafe {
        let mut data = 0;
        if !HidD_GetPreparsedData(handle, &mut data) {
            return false;
        }
        let mut caps: HIDP_CAPS = std::mem::zeroed();
        let known = HidP_GetCaps(data, &mut caps) == HIDP_STATUS_SUCCESS;
        HidD_FreePreparsedData(data);
        let mut buf = vec![0u8; if known { caps.FeatureReportByteLength as usize } else { 0 }.max(64)];
        buf[0] = id;
        HidD_GetFeature(handle, buf.as_mut_ptr().cast(), buf.len() as u32)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_right_controller() {
        let bt = r"\\?\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002054c_pid&0e46#a&299f1222&1a&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}".to_string();
        let usb = |p: &str| format!(r"\\?\hid#vid_054c&pid_{p}&mi_03#8&1&0&0000#{{4d1e55b2-f16f-11cf-88cb-001111000030}}");
        let all = [usb("0E46"), bt.clone(), usb("0CE6"), usb("0E45")];
        assert_eq!(pick(&all, "0E46"), Some((bt.into(), true)));
        assert_eq!(pick(&all, "0E45"), Some((usb("0E45").into(), false)));
        assert_eq!(pick(&all[2..3], "0E45"), None);
    }

    #[test]
    fn filled_up_reports() {
        let r = |id: u8, n: usize| { let mut r = vec![0u8; n]; r[0] = id; r };
        assert_eq!(whole(&r(0x31, 547), true).len(), 78);
        assert_eq!(whole(&r(0x31, 78), true).len(), 78);
        assert_eq!(whole(&r(0x01, 78), true).len(), 78); // the short one: battery.rs takes no charge from it
        assert_eq!(whole(&r(0x01, 100), false).len(), 64);
        assert!(whole(&[], true).is_empty());
    }

    /// Reading from a pipe opened the same way: a report, and none in time.
    #[test]
    fn reads_wait_only_so_long() {
        let name = format!(r"\\.\pipe\dk-hid-{}", std::process::id());
        let server = super::super::tray::Pipe::first(&name).unwrap();
        let mut f = open(Path::new(&name), false).unwrap();
        let mut buf = [0u8; 256];
        let t0 = Instant::now();
        assert_eq!(read(&mut f, &mut buf, t0 + Duration::from_millis(80)), None);
        assert!(t0.elapsed() < Duration::from_secs(5));
        server.write(b"\x31report");
        assert_eq!(read(&mut f, &mut buf, Instant::now() + Duration::from_secs(5)), Some(7));
        assert_eq!(&buf[..7], b"\x31report");
    }
}
