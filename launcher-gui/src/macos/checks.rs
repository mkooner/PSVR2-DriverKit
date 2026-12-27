// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! What a driver needs of this Mac, looked at without opening the headset.

use super::scripts::{Status, MANIFEST};
use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

/// This program's own option for loading().
pub const LOAD: &str = "--load-driver";

#[derive(Clone, Debug, PartialEq)]
pub struct Check {
    pub name: &'static str,
    pub ok: bool,
    pub says: String,
}

/// The driver's library, named in its runtime file: by a full path, or from the file's folder.
fn library(driver: &Path) -> Option<PathBuf> {
    let v: serde_json::Value = serde_json::from_slice(&std::fs::read(driver.join(MANIFEST)).ok()?).ok()?;
    Some(driver.join(v["runtime"]["library_path"].as_str()?))
}

/// Whether macOS loads the driver: it is for this processor and this macOS, and the libraries it needs are there. `helper` is
/// this program, which does it in a process of its own.
pub fn loading(helper: &Path, driver: &Path) -> Check {
    let result = |ok, says: String| Check { name: "Driver on this Mac", ok, says };
    let Some(library) = library(driver) else { return result(false, "The driver's runtime file can't be read.".into()) };
    match Command::new(helper).arg(LOAD).arg(&library).output() {
        Ok(o) if o.status.success() => result(true, "macOS can load the driver, and the libraries it needs are there.".into()),
        Ok(o) => result(false, format!("macOS can't load the driver: {}", String::from_utf8_lossy(&o.stdout).lines().next().unwrap_or("it ended without a reason."))),
        Err(e) => result(false, format!("This couldn't be checked: {e}")),
    }
}

pub fn driver(status: &Status) -> Check {
    if !status.built {
        return Check { name: "Driver on this Mac", ok: false, says: "Choose a complete driver first.".into() };
    }
    match env::current_exe() {
        Ok(me) => loading(&me, Path::new(&status.build)),
        Err(e) => Check { name: "Driver on this Mac", ok: false, says: e.to_string() },
    }
}

pub fn headset(status: &Status) -> Check {
    Check { name: "Headset", ok: status.connected, says: status.headset.clone() }
}

/// `known`: whether the tool that lists the screens could be asked.
pub fn screens(known: bool, count: usize) -> Check {
    let says = match (known, count) {
        (false, _) => "This copy of DriverKit lacks the tool that lists the screens, so the PS VR2's can't be chosen.".into(),
        (_, 0) => "macOS shows no screen besides its main one. The headset's picture needs one.".into(),
        (_, 1) => "macOS shows 1 screen besides its main one.".into(),
        (_, n) => format!("macOS shows {n} screens besides its main one."),
    };
    Check { name: "Screen for the headset", ok: known && count > 0, says }
}
