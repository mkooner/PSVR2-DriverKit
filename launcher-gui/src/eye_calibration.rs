// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The optional eye tracking calibration (bottom of the Settings tab): runs psvr2-eye-calibration, which shows dots in
//! the headset, on whichever of SteamVR and monado-service runs, and shows what it says. Eye tracking works without it.

use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;

#[derive(Default, Clone)]
pub struct State {
    pub running: bool,
    /// The last thing it said.
    pub line: String,
    pid: Option<u32>,
}

pub type Shared = Arc<Mutex<State>>;

/// The program, in the installed driver or a build of it.
#[cfg(windows)]
pub fn program(build: &str) -> PathBuf {
    crate::win::first_file(Path::new(build), &[r"bin\psvr2-eye-calibration.exe", r"src\xrt\targets\steamvr_hand_view\psvr2-eye-calibration.exe"])
}

#[cfg(unix)]
/// The program, next to the driver's build.
pub fn program(build: &str) -> PathBuf {
    Path::new(build).join("src/xrt/targets/steamvr_hand_view/psvr2-eye-calibration")
}

/// The driver's calibration file (psvr2_eye_calib.h).
#[cfg(windows)]
pub fn file() -> PathBuf {
    crate::win::local_app_data().join("monado").join("psvr2-eye-calibration.txt")
}

#[cfg(unix)]
/// The driver's calibration file (psvr2_eye_calib.h).
pub fn file() -> PathBuf {
    let base = std::env::var("XDG_CONFIG_HOME")
        .ok()
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".config"));
    base.join("monado").join("psvr2-eye-calibration.txt")
}

/// The OpenXR runtime of what runs, or why it can't be done now.
pub fn runtime(steamvr: bool, service: bool, steamxr: &Path, monado: &Path) -> Result<PathBuf, &'static str> {
    if service {
        Ok(monado.to_path_buf())
    } else if steamvr {
        Ok(steamxr.to_path_buf())
    } else {
        Err("Start SteamVR or monado-service first (Launcher tab), without a game.")
    }
}

pub fn start(state: &Shared, program: &Path, runtime: &Path) {
    let mut s = state.lock().unwrap();
    if s.running {
        return;
    }
    *s = State { running: true, line: "Put the headset on.".into(), pid: None };
    #[cfg(windows)]
    let child = crate::win::quiet(Command::new(program).arg("--runtime").arg(runtime)).stdin(Stdio::null()).stdout(Stdio::piped()).spawn();
    #[cfg(unix)]
    let child = Command::new(program).arg("--runtime").arg(runtime).stdin(Stdio::null()).stdout(Stdio::piped()).spawn();
    let mut child = match child {
        Ok(c) => c,
        Err(e) => {
            *s = State { running: false, line: format!("Couldn't start the calibration: {e}"), pid: None };
            return;
        }
    };
    s.pid = Some(child.id());
    drop(s);
    let state = state.clone();
    thread::spawn(move || {
        if let Some(out) = child.stdout.take() {
            for line in BufReader::new(out).lines().map_while(Result::ok).filter(|l| !l.trim().is_empty()) {
                state.lock().unwrap().line = line;
            }
        }
        let end = child.wait();
        let mut s = state.lock().unwrap();
        s.running = false;
        s.pid = None;
        // As below; Windows has a code for a crash too, one of its own, below 0.
        #[cfg(windows)]
        if !end.is_ok_and(|e| e.code().is_some_and(|c| c >= 0)) {
            s.line = "The calibration ended unexpectedly. Nothing was changed.".into();
        }
        // Its own last line says how it went, unless it crashed.
        #[cfg(unix)]
        if !end.is_ok_and(|e| e.code().is_some()) {
            s.line = "The calibration ended unexpectedly. Nothing was changed.".into();
        }
    });
}

/// Ends it; it then puts back what there was.
pub fn stop(state: &Shared) {
    #[cfg(windows)]
    if let Some(pid) = state.lock().unwrap().pid {
        thread::spawn(move || crate::win::ask_to_end(pid));
    }
    #[cfg(unix)]
    if let Some(pid) = state.lock().unwrap().pid {
        let _ = Command::new("kill").arg("-TERM").arg(pid.to_string()).status();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{Duration, Instant};

    #[test]
    fn needs_a_runtime() {
        let (s, m) = (Path::new("/s"), Path::new("/m"));
        assert!(runtime(false, false, s, m).is_err());
        assert_eq!(runtime(true, false, s, m).unwrap(), s);
        assert_eq!(runtime(false, true, s, m).unwrap(), m);
    }

    #[cfg(unix)]
    fn run(script: &str) -> State {
        use std::os::unix::fs::PermissionsExt;
        let p = std::env::temp_dir().join(format!("dk-eye-{}-{}", std::process::id(), script.len()));
        std::fs::write(&p, format!("#!/bin/sh\n{script}\n")).unwrap();
        std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755)).unwrap();
        let state = Shared::default();
        start(&state, &p, Path::new("/runtime.json"));
        let t0 = Instant::now();
        while state.lock().unwrap().running && t0.elapsed() < Duration::from_secs(5) {
            thread::sleep(Duration::from_millis(20));
        }
        let _ = std::fs::remove_file(&p);
        let s = state.lock().unwrap().clone();
        s
    }

    #[cfg(windows)]
    fn run(script: &str) -> State {
        let p = std::env::temp_dir().join(format!("dk-eye-{}-{}.cmd", std::process::id(), script.len()));
        std::fs::write(&p, format!("@echo off\r\n{script}\r\n")).unwrap();
        let state = Shared::default();
        start(&state, &p, Path::new("/runtime.json"));
        let t0 = Instant::now();
        while state.lock().unwrap().running && t0.elapsed() < Duration::from_secs(5) {
            thread::sleep(Duration::from_millis(20));
        }
        let _ = std::fs::remove_file(&p);
        let s = state.lock().unwrap().clone();
        s
    }

    #[cfg(windows)]
    #[test]
    fn says_what_the_program_says() {
        let s = run("echo one\r\necho %1 %2");
        assert!(!s.running);
        assert_eq!(s.line, "--runtime /runtime.json");
        assert!(run("echo Dot 3 of 13\r\nexit -1073741819").line.contains("unexpectedly")); // an access violation
    }

    #[cfg(unix)]
    #[test]
    fn says_what_the_program_says() {
        let s = run("echo one; echo \"$1 $2\"");
        assert!(!s.running);
        assert_eq!(s.line, "--runtime /runtime.json");
        assert!(run("echo Dot 3 of 13; kill -9 $$").line.contains("unexpectedly"));
    }

    #[test]
    fn a_missing_program() {
        let state = Shared::default();
        start(&state, Path::new("/nowhere/psvr2-eye-calibration"), Path::new("/r"));
        let s = state.lock().unwrap().clone();
        assert!(!s.running && s.line.contains("Couldn't start"));
    }
}
