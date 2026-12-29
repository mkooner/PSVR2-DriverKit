// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! What DriverKit does on macOS, where the rest of the app asks Linux (as src/win/ is for Windows). The scripts in macos/app/
//! and macos/service.sh do the work: the driver is loaded into the program that is launched, or monado-service keeps it
//! between apps, which connect to it from their own process.

pub mod checks;
pub mod day;
pub mod grey;
pub mod launcher;
pub mod scripts;
pub mod store;
pub mod tabs;
#[cfg(test)]
mod tests;

pub use store::config_path;

use crate::CheckResult;
use eframe::egui;
use std::ffi::{c_char, c_int, CStr, CString};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;
use std::{fs, process, thread};

const HELP: &str = "PSVR2-DriverKit for macOS

  PSVR2-DriverKit                              open the window
  PSVR2-DriverKit --status                     print what the window shows: the program, the driver, the headset
  PSVR2-DriverKit --screenshot FILE.png [TAB [WIDTHxHEIGHT]]
                                               open it, save a picture of it, close it
                                               TAB: launcher (normal), settings, day or driver";

/// In Headset Modes.
pub const MODES: &str = "From the next app you launch. The PS VR2 is sent its full picture, 4000 x 2040, at this refresh rate: its screen is set to that while the app runs. The render size is only how sharp apps draw, not the size that is sent.";

/// main's first step. Some: that was all, end with that code.
pub fn start(args: &[String]) -> Option<i32> {
    // The app's own MoltenVK, for the programs of the driver that are started from here (the eye calibration); Homebrew's in the project.
    if let Some(icd) = scripts::find_root().map(|r| scripts::service_build(&r).join("vulkan/MoltenVK_icd.json")).filter(|f| f.is_file()) {
        if std::env::var_os("VK_DRIVER_FILES").is_none() {
            std::env::set_var("VK_DRIVER_FILES", icd); // before any thread is started
        }
    }
    match args.iter().skip(1).map(String::as_str).collect::<Vec<_>>()[..] {
        [] => None,
        // Finder adds one of its own on some versions
        [a] if a.starts_with("-psn_") => None,
        ["--screenshot", file] | ["--screenshot", file, "launcher" | "settings" | "driver" | "day"] | ["--screenshot", file, "launcher" | "settings" | "driver" | "day", _] => {
            // A picture can't be made while the screen sleeps.
            let file = file.to_string();
            thread::spawn(move || {
                thread::sleep(Duration::from_secs(20));
                eprintln!("{file}: no picture after 20 seconds. Is the screen asleep?");
                process::exit(1);
            });
            None
        }
        ["--status"] => {
            let Some(root) = scripts::find_root() else {
                eprintln!("{}", launcher::NO_SCRIPTS);
                return Some(1);
            };
            let (code, text) = launcher::status_call(root, &crate::load_config()).run();
            println!("{text}");
            Some(code)
        }
        ["--check"] => {
            println!("{}", tabs::UPDATES);
            Some(1)
        }
        [checks::LOAD, library] => Some(load(library)),
        ["--help" | "-h"] => {
            println!("{HELP}");
            Some(0)
        }
        _ => {
            eprintln!("{HELP}");
            Some(64)
        }
    }
}

// From macOS's own C library.
unsafe extern "C" {
    fn dlopen(path: *const c_char, mode: c_int) -> *mut std::ffi::c_void;
    fn dlerror() -> *const c_char;
    fn _exit(code: c_int) -> !;
}

/// --screenshot with a size: the window's.
pub fn window_size(args: &[String]) -> Option<egui::Vec2> {
    let (w, h) = args.get(4).filter(|_| args[1] == "--screenshot")?.split_once('x')?;
    Some(egui::vec2(w.parse().ok()?, h.parse().ok()?))
}

/// checks.rs's helper: whether macOS can load this library, in a process of its own. Nothing in it is called.
fn load(library: &str) -> i32 {
    let Ok(path) = CString::new(library) else { return 1 };
    const RTLD_NOW: c_int = 2;
    // SAFETY: a valid text; dlerror's is copied at once. _exit, because the library's own clean-up isn't wanted.
    unsafe {
        if dlopen(path.as_ptr(), RTLD_NOW).is_null() {
            let why = dlerror();
            println!("{}", if why.is_null() { "no reason given".into() } else { CStr::from_ptr(why).to_string_lossy() });
            return 1;
        }
        _exit(0)
    }
}

/// Can it be an app: a program, a script or an .app?
pub fn check_app(p: &Path) -> Result<(), String> {
    let name = p.file_name().unwrap_or_default().to_string_lossy().to_string();
    let Ok(m) = fs::metadata(p) else {
        return Err(format!("{} isn't there.", p.display()));
    };
    let ext = p.extension().unwrap_or_default().to_string_lossy().to_lowercase();
    if m.is_dir() {
        return if ext == "app" { Ok(()) } else { Err(format!("{name} is a folder. Add the app's program in it.")) };
    }
    if ext == "exe" {
        return Err(format!("{name} is a Windows program. This can't start it."));
    }
    if m.permissions().mode() & 0o111 == 0 {
        return Err(format!("{name} isn't a program."));
    }
    Ok(())
}

/// macOS's own fonts.
pub fn fonts(f: &mut egui::FontDefinitions) {
    let mut add = |name: &str, file: &str, index: u32, family: egui::FontFamily| {
        if let Ok(bytes) = fs::read(file) {
            let mut data = egui::FontData::from_owned(bytes);
            data.index = index;
            f.font_data.insert(name.into(), Arc::new(data));
            f.families.entry(family).or_default().insert(0, name.into());
        }
    };
    add("ui", "/System/Library/Fonts/HelveticaNeue.ttc", 0, egui::FontFamily::Proportional);
    add("mono", "/System/Library/Fonts/Menlo.ttc", 0, egui::FontFamily::Monospace);
    add("ui-bold", "/System/Library/Fonts/HelveticaNeue.ttc", 1, egui::FontFamily::Name("bold".into()));
}

/// Quit in the menu (Cmd+Q) closes the window, which keeps what was typed. By itself it ends the program at once.
pub fn quit_closes_the_window() {
    let Some(main) = objc2::MainThreadMarker::new() else { return };
    let Some(menu) = objc2_app_kit::NSApplication::sharedApplication(main).mainMenu() else { return };
    for top in menu.itemArray().iter() {
        for item in top.submenu().iter().flat_map(|m| m.itemArray().to_vec()) {
            if item.action() == Some(objc2::sel!(terminate:)) {
                // SAFETY: a method that every window has, with the one argument that menu items send.
                unsafe { item.setAction(Some(objc2::sel!(performClose:))) };
            }
        }
    }
}

/*
 * What the shared code asks for and a Mac doesn't have. launcher.rs asks status.sh for the headset.
 */

/// Empty: the driver this app came with, or a developer's build.
pub fn default_install_dir() -> String {
    String::new()
}

pub fn usb_present(_vendor: &str, _product: &str) -> bool {
    false
}

pub fn process_running(_name: &str) -> bool {
    false
}

/// Left, right: connected, only paired, or None. As macOS lists its Bluetooth devices.
pub fn bt_controllers() -> (Option<bool>, Option<bool>) {
    let out = process::Command::new("/usr/sbin/system_profiler").args(["SPBluetoothDataType", "-json"]).output();
    out.map_or((None, None), |o| sense_controllers(&String::from_utf8_lossy(&o.stdout)))
}

pub fn sense_controllers(list: &str) -> (Option<bool>, Option<bool>) {
    let (mut found, mut on) = ((None, None), false);
    for line in list.lines().map(str::trim) {
        match line.split('"').nth(1) {
            Some("device_connected") => on = true,
            Some("device_not_connected") => on = false,
            Some(name) if name.contains("Sense Controller (L)") => found.0 = Some(found.0 == Some(true) || on),
            Some(name) if name.contains("Sense Controller (R)") => found.1 = Some(found.1 == Some(true) || on),
            _ => {}
        }
    }
    found
}

pub fn detect_steam() -> (Option<PathBuf>, Option<PathBuf>, String) {
    (None, None, String::new())
}

pub fn check_build(_folder: &Path) -> CheckResult {
    CheckResult::Failed(tabs::UPDATES.into())
}

/// macOS doesn't list the controllers' charge.
pub mod battery {
    pub struct Batteries;

    impl Batteries {
        pub fn new() -> Self {
            Batteries
        }

        pub fn update(&mut self, _driver_runs: &dyn Fn() -> bool) -> [Option<u8>; 2] {
            [None, None]
        }
    }
}
