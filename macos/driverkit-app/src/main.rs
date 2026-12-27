// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! PSVR2-DriverKit's window on macOS. The scripts in macos/app/ do the work, as they do from a terminal: this starts them
//! and shows what they say. launcher-gui/ is the app for Linux and Windows; nothing of it changes for this one, which only
//! shares its look and pictures.

mod missing;
mod scripts;
mod store;
// The controllers' part of it isn't used; the numbers are as Linux and Windows compile them.
#[allow(dead_code, float_literal_f32_fallback)]
#[path = "../../../launcher-gui/src/theme.rs"]
mod theme;
mod window;

use eframe::egui;
use std::path::PathBuf;
use std::{env, fs, process};

const HELP: &str = "PSVR2-DriverKit for macOS

  PSVR2-DriverKit                              open the window
  PSVR2-DriverKit --status                     print what the window shows at its top
  PSVR2-DriverKit --screenshot FILE.png [TAB]  open it, save a picture of it, close it
                                               TAB: launcher (normal), settings or driver";

fn main() -> eframe::Result<()> {
    let args: Vec<String> = env::args().skip(1).collect();
    let mut shot = None;
    match args.iter().map(String::as_str).collect::<Vec<_>>()[..] {
        // Finder adds a -psn_... of its own on some versions
        [] => {}
        [a] if a.starts_with("-psn_") => {}
        ["--help" | "-h"] => {
            println!("{HELP}");
            return Ok(());
        }
        ["--status"] => {
            let (code, text) = window::status_call(&scripts::find_root().unwrap_or_default(), &store::read_typed(&store::typed_file())).run();
            println!("{text}");
            process::exit(code);
        }
        ["--screenshot", file] => shot = Some((PathBuf::from(file), window::Tab::Launcher)),
        ["--screenshot", file, tab] if window::Tab::named(tab).is_some() => shot = window::Tab::named(tab).map(|t| (PathBuf::from(file), t)),
        _ => {
            eprintln!("{HELP}");
            process::exit(64);
        }
    }

    // One window at a time: a second start brings the first one to the front.
    let dir = store::state_dir();
    let _ = fs::create_dir_all(&dir);
    let lock = fs::File::create(dir.join("window.lock"));
    if shot.is_none() && lock.as_ref().is_ok_and(|l| matches!(l.try_lock(), Err(fs::TryLockError::WouldBlock))) {
        let _ = fs::write(dir.join(window::SHOW), "");
        println!("DriverKit is running already: its window was asked to show");
        return Ok(());
    }

    // A picture can't be made while the screen sleeps.
    if let Some((file, _)) = shot.clone() {
        std::thread::spawn(move || {
            std::thread::sleep(std::time::Duration::from_secs(20));
            eprintln!("{}: no picture after 20 seconds. Is the screen asleep?", file.display());
            process::exit(1);
        });
    }

    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size([980.0, 760.0])
            .with_min_inner_size([720.0, 520.0])
            .with_title("PSVR2-DriverKit")
            .with_icon(eframe::icon_data::from_png_bytes(include_bytes!("../../../launcher-gui/assets/icon/256.png")).unwrap_or_default()),
        ..Default::default()
    };
    eframe::run_native("PSVR2-DriverKit", options, Box::new(move |cc| Ok(Box::new(window::Window::new(cc, shot)))))
}
