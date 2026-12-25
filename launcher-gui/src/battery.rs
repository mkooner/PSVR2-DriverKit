// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The Sense controllers' charge, read as our driver does for SteamVR: it's in the full input reports (pssense_protocol.h).
//! Every program that has the hidraw node open gets its own copy of each report, so this takes none from the driver.

#[cfg(windows)]
use std::fs::File;
#[cfg(unix)]
use std::fs::{self, File, OpenOptions};
#[cfg(unix)]
use std::io::Read;
#[cfg(unix)]
use std::os::fd::AsRawFd;
#[cfg(unix)]
use std::os::raw::{c_int, c_short, c_ulong};
#[cfg(unix)]
use std::os::unix::fs::OpenOptionsExt;
use std::path::PathBuf;
use std::time::{Duration, Instant};

#[cfg(unix)]
const O_NONBLOCK: c_int = 0o4000;
#[cfg(unix)]
const POLLIN: c_short = 1;
#[cfg(unix)]
/// HIDIOCGFEATURE(64) (linux/hidraw.h)
const GET_FEATURE_64: c_ulong = 0xC040_4807;
/// Reading it switches the controller to full reports (pssense_get_calibration_data).
const CALIBRATION_REPORT: u8 = 0x05;
const EVERY: Duration = Duration::from_secs(30);
/// Nothing known yet (just connected).
const RETRY: Duration = Duration::from_secs(5);
const LISTEN: Duration = Duration::from_millis(500);

#[cfg(unix)]
#[repr(C)]
struct PollFd {
    fd: c_int,
    events: c_short,
    revents: c_short,
}

#[cfg(unix)]
// From the C library every Rust program here is linked with.
unsafe extern "C" {
    fn poll(fds: *mut PollFd, n: c_ulong, timeout_ms: c_int) -> c_int;
    fn ioctl(fd: c_int, request: c_ulong, ...) -> c_int;
}

fn crc32(seed: u8, data: &[u8]) -> u32 {
    let mut crc = !0u32;
    for b in std::iter::once(&seed).chain(data) {
        crc ^= *b as u32;
        for _ in 0..8 {
            crc = (crc >> 1) ^ if crc & 1 != 0 { 0xEDB8_8320 } else { 0 };
        }
    }
    !crc
}

/// The charge in an input report, in percent; None: a short or damaged report, or the controller doesn't know.
fn charge(report: &[u8], bluetooth: bool) -> Option<u8> {
    let state = match (bluetooth, report.first()?, report.len()) {
        (true, 0x31, 78) => {
            let crc = u32::from_le_bytes(report[74..].try_into().ok()?);
            if crc != crc32(0xA1, &report[..74]) {
                return None;
            }
            report[43]
        }
        (false, 0x01, 64) => report[42],
        _ => return None,
    };
    match state >> 4 {
        0 | 1 => Some(((state & 0xF) * 10 + 5).min(100)),
        2 => Some(100), // full, charging
        _ => None,
    }
}

#[cfg(unix)]
/// Bluetooth's node rather than USB's (a controller on its charging cable can have both).
fn find(product: &str) -> Option<(PathBuf, bool)> {
    let mut usb = None;
    for e in fs::read_dir("/sys/class/hidraw").ok()?.flatten() {
        let uevent = fs::read_to_string(e.path().join("device/uevent")).unwrap_or_default().to_ascii_uppercase();
        let Some(id) = uevent.lines().find_map(|l| l.strip_prefix("HID_ID=")) else { continue };
        let node = PathBuf::from("/dev").join(e.file_name());
        if id == format!("0005:0000054C:0000{product}") {
            return Some((node, true));
        } else if id == format!("0003:0000054C:0000{product}") {
            usb = Some((node, false));
        }
    }
    usb
}

#[cfg(unix)]
fn listen(f: &mut File, bluetooth: bool) -> Option<u8> {
    let end = Instant::now() + LISTEN;
    loop {
        let left = end.checked_duration_since(Instant::now())?.as_millis() as c_int;
        let mut p = PollFd { fd: f.as_raw_fd(), events: POLLIN, revents: 0 };
        // SAFETY: one valid pollfd.
        if unsafe { poll(&mut p, 1, left) } <= 0 {
            return None;
        }
        let mut buf = [0u8; 256];
        let n = f.read(&mut buf).ok().filter(|n| *n > 0)?;
        if let Some(c) = charge(&buf[..n], bluetooth) {
            return Some(c);
        }
    }
}

#[cfg(unix)]
/// The calibration has two parts, each read gives the next one: always both, so the driver's reads start with the first.
fn ask_for_full_reports(f: &File) {
    for _ in 0..2 {
        let mut buf = [0u8; 64];
        buf[0] = CALIBRATION_REPORT;
        // SAFETY: the request's size is the buffer's.
        if unsafe { ioctl(f.as_raw_fd(), GET_FEATURE_64, buf.as_mut_ptr()) } < 0 {
            return;
        }
    }
}

#[cfg(windows)]
use crate::win::hid::{self, find};

#[cfg(windows)]
fn listen(f: &mut File, bluetooth: bool) -> Option<u8> {
    let end = Instant::now() + LISTEN;
    loop {
        // Room for the longest report the controller says it has.
        let mut buf = [0u8; 1024];
        let n = hid::read(f, &mut buf, end)?;
        if let Some(c) = charge(hid::whole(&buf[..n], bluetooth), bluetooth) {
            return Some(c);
        }
        end.checked_duration_since(Instant::now())?;
    }
}

/// Both parts of the calibration, as on Linux.
#[cfg(windows)]
fn ask_for_full_reports(f: &File) {
    let _ = hid::get_feature(f, CALIBRATION_REPORT) && hid::get_feature(f, CALIBRATION_REPORT);
}

struct Controller {
    product: &'static str,
    node: Option<PathBuf>,
    asked: bool,
    next: Option<Instant>,
    charge: Option<u8>,
}

impl Controller {
    fn new(product: &'static str) -> Self {
        Controller { product, node: None, asked: false, next: None, charge: None }
    }

    fn update(&mut self, driver_runs: &dyn Fn() -> bool) -> Option<u8> {
        let Some((node, bluetooth)) = find(self.product) else {
            *self = Controller::new(self.product);
            return None;
        };
        if self.node.as_ref() != Some(&node) {
            *self = Controller { node: Some(node.clone()), ..Controller::new(self.product) };
        }
        let now = Instant::now();
        if self.next.is_some_and(|t| now < t) {
            return self.charge;
        }
        #[cfg(windows)]
        let open = |write: bool| hid::open(&node, write);
        #[cfg(unix)]
        let open = |write: bool| OpenOptions::new().read(true).write(write).custom_flags(O_NONBLOCK).open(&node);
        self.charge = open(false).ok().and_then(|mut f| listen(&mut f, bluetooth));
        // Short reports only: ask once a connection, never while the driver could be reading the same parts.
        if self.charge.is_none() && bluetooth && !self.asked && !driver_runs() {
            if let Ok(mut f) = open(true) {
                self.asked = true;
                ask_for_full_reports(&f);
                self.charge = listen(&mut f, bluetooth);
            }
        }
        self.next = Some(Instant::now() + if self.charge.is_some() { EVERY } else { RETRY });
        self.charge
    }
}

/// Both controllers' charge, left first; every [`EVERY`] (a read can wait for a controller: use a thread of its own).
pub struct Batteries([Controller; 2]);

impl Batteries {
    pub fn new() -> Self {
        Batteries([Controller::new("0E45"), Controller::new("0E46")])
    }

    pub fn update(&mut self, driver_runs: &dyn Fn() -> bool) -> [Option<u8>; 2] {
        let [l, r] = &mut self.0;
        [l.update(driver_runs), r.update(driver_runs)]
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn report(state: u8) -> Vec<u8> {
        let mut r = vec![0u8; 78];
        r[0] = 0x31;
        r[43] = state;
        let crc = crc32(0xA1, &r[..74]);
        r[74..].copy_from_slice(&crc.to_le_bytes());
        r
    }

    #[test]
    fn charges() {
        assert_eq!(crc32(b'1', b"23456789"), 0xCBF4_3926);
        for (state, want) in [(0x00, Some(5)), (0x07, Some(75)), (0x0A, Some(100)), (0x13, Some(35)), (0x2A, Some(100)), (0xA5, None)] {
            assert_eq!(charge(&report(state), true), want, "{state:#x}");
        }
        let mut damaged = report(0x07);
        damaged[10] ^= 1;
        assert_eq!(charge(&damaged, true), None);
        // The short report: the same ID as USB's.
        assert_eq!(charge(&[0x01; 10], true), None);
        assert_eq!(charge(&[0x01; 64], true), None);
        assert_eq!(charge(&[], true), None);
        let mut usb = vec![0u8; 64];
        usb[0] = 0x01;
        usb[42] = 0x12;
        assert_eq!(charge(&usb, false), Some(25));
    }
}
