// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The app's own pictures as Windows' icons: the same drawings as on Linux (assets/icon), put together by
//! windows/make-icons.py: the simple one up to 32 pixels, the detailed one above.

use super::text;
use std::cell::RefCell;
use std::ptr::null_mut;
use windows_sys::Win32::Foundation::{HWND, LPARAM};
use windows_sys::Win32::System::Threading::GetCurrentThreadId;
use windows_sys::Win32::UI::HiDpi::{GetDpiForWindow, GetSystemMetricsForDpi};
use windows_sys::Win32::UI::WindowsAndMessaging::*;

/// Window, taskbar, Alt+Tab; the program file has the same one (windows/package.ps1).
pub const APP: &[u8] = include_bytes!("../../../windows/psvr2-driverkit.ico");
/// The notification area: the simple drawing at every size.
pub const TRAY: &[u8] = include_bytes!("../../../windows/psvr2-driverkit-tray.ico");

/// The pictures in an .ico: width, and its data (a PNG, or a bitmap).
fn pictures(ico: &[u8]) -> Vec<(i32, &[u8])> {
    let number = |at: usize, n: usize| ico[at..at + n].iter().rev().fold(0usize, |v, b| v << 8 | *b as usize);
    let one = |e: usize| (if ico[e] == 0 { 256 } else { ico[e] as i32 }, &ico[number(e + 12, 4)..][..number(e + 8, 4)]);
    (0..number(4, 2)).map(|i| one(6 + 16 * i)).collect()
}

/// An icon of @p size: the picture of exactly that size, else the next larger one, made smaller. Null: Windows can't.
pub fn load(ico: &[u8], size: i32) -> HICON {
    let mut all = pictures(ico);
    all.sort_by_key(|(w, _)| *w);
    let Some((_, data)) = all.iter().find(|(w, _)| *w >= size).or(all.last()) else { return null_mut() };
    // SAFETY: the data with its length.
    unsafe { CreateIconFromResourceEx(data.as_ptr(), data.len() as u32, 1, 0x0003_0000, size, size, 0) }
}

thread_local! {
    /// Made once for each size, and kept: a window doesn't own its icon.
    static MADE: RefCell<Vec<(i32, HICON)>> = const { RefCell::new(vec![]) };
}

fn made(size: i32) -> HICON {
    MADE.with_borrow_mut(|m| match m.iter().find(|(s, _)| *s == size) {
        Some((_, i)) => *i,
        None => {
            let i = load(APP, size);
            m.push((size, i));
            i
        }
    })
}

/// DriverKit's window, of the thread that asks.
fn window() -> Option<HWND> {
    unsafe extern "system" fn each(w: HWND, found: LPARAM) -> i32 {
        let mut title = [0u16; 64];
        // SAFETY: a buffer of its length; @p found is the variable below.
        unsafe {
            GetWindowTextW(w, title.as_mut_ptr(), title.len() as i32);
            if IsWindowVisible(w) != 0 && text(&title) == "PSVR2-DriverKit" {
                *(found as *mut HWND) = w;
                return 0;
            }
        }
        1
    }
    let mut found: HWND = null_mut();
    // SAFETY: @p found outlives the call.
    unsafe { EnumThreadWindows(GetCurrentThreadId(), Some(each), &mut found as *mut HWND as LPARAM) };
    (!found.is_null()).then_some(found)
}

/// Gives the window the pictures for its screen: small in its title bar, large in the taskbar and Alt+Tab. The window library
/// makes both from the largest one. With every frame: the window can be a new one, or on another screen.
pub fn keep_on_window() {
    let Some(w) = window() else { return };
    // SAFETY: our own window, on its thread; the icons stay.
    unsafe {
        let dpi = GetDpiForWindow(w);
        for (kind, metric) in [(ICON_SMALL, SM_CXSMICON), (ICON_BIG, SM_CXICON)] {
            let icon = made(GetSystemMetricsForDpi(metric, dpi));
            if !icon.is_null() && SendMessageW(w, WM_GETICON, kind as usize, 0) != icon as isize {
                SendMessageW(w, WM_SETICON, kind as usize, icon as isize);
            }
        }
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use windows_sys::Win32::Graphics::Gdi::*;

    /// An icon's pixels as red, green, blue, alpha; one that shows nothing is all 0.
    pub fn pixels(icon: HICON, size: i32) -> Vec<[u8; 4]> {
        // SAFETY: structures with their sizes, a buffer as large as the picture; everything is freed.
        unsafe {
            let mut i: ICONINFO = std::mem::zeroed();
            assert!(GetIconInfo(icon, &mut i) != 0);
            let mut b: BITMAPINFO = std::mem::zeroed();
            b.bmiHeader = BITMAPINFOHEADER { biSize: size_of::<BITMAPINFOHEADER>() as u32, biWidth: size, biHeight: -size, biPlanes: 1, biBitCount: 32, ..std::mem::zeroed() };
            let mut data = vec![[0u8; 4]; (size * size) as usize];
            let dc = GetDC(null_mut());
            assert_eq!(GetDIBits(dc, i.hbmColor, 0, size as u32, data.as_mut_ptr() as *mut _, &mut b, DIB_RGB_COLORS), size);
            ReleaseDC(null_mut(), dc);
            DeleteObject(i.hbmColor);
            DeleteObject(i.hbmMask);
            data.iter().map(|p| if p[3] == 0 { [0; 4] } else { [p[2], p[1], p[0], p[3]] }).collect()
        }
    }

    fn png(name: &str) -> (i32, Vec<[u8; 4]>) {
        let file = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("assets/icon").join(name);
        let mut r = png::Decoder::new(std::io::BufReader::new(std::fs::File::open(file).unwrap())).read_info().unwrap();
        let mut buf = vec![0; r.output_buffer_size().unwrap()];
        let f = r.next_frame(&mut buf).unwrap();
        assert_eq!((f.color_type, f.bit_depth), (png::ColorType::Rgba, png::BitDepth::Eight));
        (f.width as i32, buf.chunks_exact(4).map(|p| if p[3] == 0 { [0; 4] } else { [p[0], p[1], p[2], p[3]] }).collect())
    }

    /// What Windows makes of them is Linux's picture, pixel for pixel.
    #[test]
    fn the_same_pictures_as_on_linux() {
        let same = |ico: &[u8], name: &str| {
            let (size, want) = png(name);
            let icon = load(ico, size);
            assert!(!icon.is_null() && pixels(icon, size) == want, "{name}");
            // SAFETY: just made.
            unsafe { DestroyIcon(icon) };
        };
        ["16.png", "24.png", "32.png", "48.png", "64.png", "128.png", "256.png"].iter().for_each(|n| same(APP, n));
        ["16.png", "24.png", "32.png", "tray-48.png", "tray-64.png"].iter().for_each(|n| same(TRAY, n));
        for (ico, size) in [(APP, 18), (APP, 20), (APP, 40), (APP, 60), (APP, 300), (TRAY, 20), (TRAY, 28), (TRAY, 36), (TRAY, 80)] {
            let icon = load(ico, size);
            assert!(!icon.is_null() && pixels(icon, size).iter().any(|p| p[3] > 250), "{size}");
        }
    }
}
