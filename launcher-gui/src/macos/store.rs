// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The settings the Mac's driver reads. They are kept in macos.conf, which macos/app/settings.sh and launch.sh read too, and
//! which can be changed in an editor; so that file counts, not the copy in settings.json.

use crate::{toggle, value, Config, Kind, Setting, Target};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::{env, fs, io};

/// What was typed into the Launcher tab, in settings.json.
#[derive(Clone, Default, PartialEq, Serialize, Deserialize, Debug)]
#[serde(default)]
pub struct Typed {
    pub app: String,
    /// Arguments of the apps that aren't in App Settings.
    pub args: BTreeMap<String, String>,
    /// The Windows program, and whether it draws with Vulkan (else DirectX).
    pub windows_app: String,
    pub vulkan: bool,
}

pub fn home() -> PathBuf {
    PathBuf::from(env::var_os("HOME").unwrap_or_default())
}

#[cfg(test)]
thread_local! {
    /// A test's own settings folder.
    pub static TEST_FOLDER: std::cell::RefCell<Option<PathBuf>> = const { std::cell::RefCell::new(None) };
}

/// settings.json, beside macos.conf: the folder that the scripts use (common.sh).
pub fn config_path() -> PathBuf {
    #[cfg(test)]
    if let Some(d) = TEST_FOLDER.with_borrow(|d| d.clone()) {
        return d.join("settings.json");
    }
    env::var_os("XDG_CONFIG_HOME").filter(|d| !d.is_empty()).map_or_else(|| home().join(".config"), PathBuf::from).join("PSVR2-DriverKit/settings.json")
}

pub fn conf_file() -> PathBuf {
    config_path().with_file_name("macos.conf")
}

pub fn log_dir() -> PathBuf {
    home().join("Library/Logs/PSVR2-DriverKit")
}

pub const LEVELS: &[(&str, &str)] = &[("info", "Normal"), ("error", "Errors only"), ("warn", "Warnings"), ("debug", "More"), ("trace", "Everything")];

/// The size of the picture for both eyes: the headset's own.
pub const PICTURE: &str = "4000x2040";

pub const FLAT: &str = "XRT_MACOS_FLAT";
pub const METAL_WAIT: &str = "XRT_MACOS_METAL_CPU_WAIT";
pub const METAL: &[(&str, &str)] = &[("1", "The app waits"), ("0", "The driver waits")];

const RENDER_SCALE: &str = "XRT_COMPOSITOR_SCALE_PERCENTAGE";

/// Each key with its normal value (the driver's own, but for the render size: a new user's on every system), as in macos/app/settings-list.sh (there is a test).
pub const NORMAL: [(&str, &str); 6] = [(RENDER_SCALE, "100"), ("PSVR2_REFRESH_HZ", "89.91"), (FLAT, "0"), (METAL_WAIT, "1"), ("XRT_LOG", "info"), ("PSVR2_LOG", "info")];

const RECALIBRATE: &str = "T_CONSTELLATION_HEAD_CALIB_RECALIBRATE";

/// WP-27: working settings that are not in macos.conf and so not in NORMAL. The sky is monado-service's: it reads these
/// from the environment the window's Start gives it, not from the file the launch scripts read (an app started in-process
/// has no sky). They are kept in settings.json like the rest. The stick calibration's six (2026-12-30) come the same
/// way: the pssense driver reads them from the service's environment.
pub const SERVICE_ONLY: &[&str] = &["PSVR2_PASSTHROUGH", "PSVR2_SKYBOX", "PSVR2_CONTROLLER_MODELS", "PSVR2_HAND_TRACKING", "PSVR2_HAND_RATE", "PSVR2_HAND_CAMERAS", RECALIBRATE, "PSSENSE_STICK_CALIBRATION", "PSSENSE_STICK_CENTER_LEFT_X", "PSSENSE_STICK_CENTER_LEFT_Y", "PSSENSE_STICK_CENTER_RIGHT_X", "PSSENSE_STICK_CENTER_RIGHT_Y", "PSSENSE_STICK_DEADZONE"];

/// The settings on a Mac: those that its driver reads, Linux's the service reads (SERVICE_ONLY), and Linux's which are
/// greyed out (grey.rs has each with its reason). The render size, the picture's size and the refresh rate are in
/// Headset Modes.
pub fn settings(linux: Vec<Setting>) -> Vec<Setting> {
    let mut all = vec![
        toggle(FLAT, "Flat screen", "Only with the real headset. Off (default): VR, in the size and at the rate of the Headset Modes. On: no VR, the headset as a flat screen in 1920 x 1080 at 60 Hz, for a Mac that can't send more.", false).monado(),
        value(METAL_WAIT, "Metal apps", "Only for apps that draw with Metal. The app waits (default): until its picture is ready; steady. The driver waits: faster for heavy apps, but the picture may skip the correction for head movement.", "1", true).monado(),
        value("XRT_LOG", "Driver's log", "How much the driver writes into the log.", "info", true).monado(),
        value("PSVR2_LOG", "Headset's log", "The same for the headset's part of the driver. Only with the real headset.", "info", true).monado(),
        // WP-27: the sky is monado-service's. These two are its settings: the window's Start passes them, and they
        // count from the service's next start. They are not in NORMAL: an app started in-process has no sky.
        toggle("PSVR2_PASSTHROUGH", "Camera passthrough", "On (the default): the service shows the sky while no app runs, and apps that ask for it see through the headset. The room needs the headset's cameras (a USB 3 port); a USB 2 port has none, and the sky stays. Off: none of it is made. Counts from the service's next start.", true).monado(),
        value("PSVR2_SKYBOX", "Passthrough sky", "The sky the service shows while no app runs. Counts from the service's next start.", "lake", true).monado(),
        // WP-29, as on Windows: over the sky, which is on here too.
        toggle("PSVR2_CONTROLLER_MODELS", "Controller Models", "On (the default): the service shows your controllers in 3D while no app runs. Needs Camera passthrough on, as they are shown in front of its sky. With Hand tracking on, your hands while a controller is off. Counts from the service's next start.", true).monado(),
    ];
    // The service's too: the cameras' need the headset's cameras, which only a USB 3 port has, and the stick
    // calibration's are read by the pssense driver from the service's environment. Target::Both counts as the
    // service's: a Mac has no SteamVR.
    all.extend(linux.iter().filter(|s| (s.target == Target::Monado || s.target == Target::Both) && SERVICE_ONLY[3..].contains(&s.key.as_str())).cloned().map(|mut s| {
        s.help = match s.key.as_str() {
            "PSVR2_HAND_TRACKING" => "Off by default. Use your bare hands in OpenXR apps while the controllers are off: point, pinch to click, make a fist to grab. Needs the headset's cameras (a USB 3 port). The first start of the service with this on downloads two small model files (11 MB). Works best in even light with a plain background. Counts from the service's next start.".into(),
            RECALIBRATE => "For better controller tracking. The driver measures the headset's cameras once by itself while you play and keeps the result. Turn this on only to measure again, for example after the headset was dropped: play about 10 minutes with the controllers in view, then turn it off. Needs the headset's cameras (a USB 3 port). Counts from the service's next start.".into(),
            // No SteamVR on a Mac: say what applies here.
            k if k.starts_with("PSSENSE_STICK_") => s.help.replace("SteamVR or the OpenXR service", "the OpenXR service"),
            _ => s.help,
        };
        s
    }));
    all.extend(linux.into_iter().filter(|s| super::grey::setting(s).is_some()).map(|mut s| {
        // Nothing is compiled in this app, so no text sends anyone there.
        s.help = s.help.split_inclusive(". ").filter(|t| !t.to_lowercase().contains("compile")).collect::<String>().trim().into();
        s
    }));
    all
}

/// Whether this is one of the settings that the Mac's driver reads.
pub fn works(key: &str) -> bool {
    NORMAL.iter().any(|n| n.0 == key)
}

/// Whether the driver takes this value. launch.sh leaves out what it doesn't.
fn allowed(key: &str, value: &str) -> bool {
    match key {
        RENDER_SCALE => value.parse().is_ok_and(|n: u32| crate::RENDER_SCALE.contains(&n) && n.to_string() == value),
        "PSVR2_REFRESH_HZ" => crate::REFRESH_RATES.iter().any(|r| r.0 == value),
        FLAT | METAL_WAIT => ["0", "1"].contains(&value),
        "XRT_LOG" | "PSVR2_LOG" => LEVELS.iter().any(|l| l.0 == value),
        _ => false,
    }
}

/// The settings in macos.conf that count: of a key its first line, as for launch.sh.
pub fn read_conf(file: &Path) -> BTreeMap<String, String> {
    let mut all = BTreeMap::new();
    // Bytes that aren't text can be in a line that doesn't count: launch.sh reads the others too.
    let text = fs::read(file).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
    for (key, value) in text.lines().filter_map(|l| l.trim_end_matches('\r').split_once('=')).filter(|(k, v)| allowed(k, v)) {
        all.entry(key.into()).or_insert_with(|| value.into());
    }
    all
}

/// Sets `key`, or takes it out if that is the driver's own value. Every other line stays as it is.
pub fn write_conf(file: &Path, key: &str, value: &str) -> io::Result<()> {
    let old = match fs::read_to_string(file) {
        Ok(t) => t,
        Err(e) if e.kind() == io::ErrorKind::NotFound => String::new(),
        Err(e) => return Err(e),
    };
    let ours = |line: &&str| line.split_once('=').is_some_and(|(k, _)| k == key);
    let mut new: String = old.lines().filter(|l| !ours(l)).map(|l| format!("{l}\n")).collect();
    if !NORMAL.contains(&(key, value)) {
        new += &format!("{key}={value}\n");
    }
    if new.is_empty() && old.is_empty() {
        return Ok(());
    }
    fs::create_dir_all(file.parent().unwrap_or(Path::new("/")))?;
    crate::replace_file(file, &new)
}

/// What the window shows, from macos.conf. The slider has steps of 5: a size between them is shown as the nearest one.
pub fn show(cfg: &mut Config, conf: &BTreeMap<String, String>) {
    let get = |key: &str| conf.get(key).map(String::as_str).or(NORMAL.iter().find(|n| n.0 == key).map(|n| n.1)).unwrap_or_default().to_string();
    cfg.refresh_hz = get("PSVR2_REFRESH_HZ");
    cfg.render_scale = get(RENDER_SCALE).parse::<u32>().map_or(crate::DEFAULT_RENDER_SCALE, |n| (n + 2) / 5 * 5);
    for s in cfg.settings.iter_mut().filter(|s| works(&s.key)) {
        let now = get(&s.key);
        match &mut s.kind {
            Kind::Toggle { on, .. } => s.enabled = now == *on,
            Kind::Value { value } => (s.enabled, *value) = (true, now),
        }
    }
}

/// The settings as the window shows them, as the driver reads them. What is greyed out isn't among them.
pub fn shown(cfg: &Config) -> Vec<(String, String)> {
    cfg.env(Target::Monado).into_iter().filter(|(k, _)| works(k)).collect()
}

/// "~/x" as typed, with the home folder in it.
pub fn path_of(text: &str) -> PathBuf {
    let text = text.trim();
    text.strip_prefix("~/").map_or_else(|| PathBuf::from(text), |rest| home().join(rest))
}

/// The same as text: an app has one name, however it was typed.
pub fn full(text: &str) -> String {
    path_of(text).display().to_string()
}

/// Text to show, with "~" for the home folder: its name is the user's.
pub fn short(text: &str) -> String {
    let home = home().display().to_string();
    if home.len() < 2 { text.into() } else { text.replace(&format!("{home}/"), "~/") }
}

/// `text` for a line that is pasted into a terminal.
pub fn quoted(text: &str) -> String {
    if !text.is_empty() && text.chars().all(|c| c.is_ascii_alphanumeric() || "/._-+=:,".contains(c)) {
        return text.into();
    }
    format!("'{}'", text.replace('\'', r"'\''"))
}

#[cfg(test)]
pub mod tests {
    use super::*;

    #[test]
    fn the_home_folder_isnt_shown() {
        let home = home().display().to_string();
        assert_eq!(full(" ~/a b "), format!("{home}/a b"));
        assert_eq!(short(&format!("Running: {home}/a b, log {home}/l")), "Running: ~/a b, log ~/l");
        assert_eq!(short("/opt/x"), "/opt/x");
    }

    pub fn folder(name: &str) -> PathBuf {
        let d = env::temp_dir().join(format!("driverkit app test {name} {}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn the_scripts_have_the_same_settings() {
        let list = include_str!("../../../macos/app/settings-list.sh");
        let table = list.split("settings_list='").nth(1).unwrap().split("'\n").next().unwrap();
        let theirs: Vec<(&str, &str)> = table.lines().map(|l| l.split('|').collect::<Vec<_>>()).map(|l| (l[0], l[1].split(' ').next().unwrap())).collect();
        assert_eq!(theirs, NORMAL);
        // In the window: these and no others
        let mut cfg = Config::default();
        show(&mut cfg, &BTreeMap::new());
        let (mut a, mut b) = (shown(&cfg), NORMAL.map(|(k, v)| (k.to_string(), v.to_string())).to_vec());
        (a.sort(), b.sort());
        assert_eq!(a, b);
        // What the window offers, the scripts take
        let offered = LEVELS.iter().map(|l| ("XRT_LOG", l.0)).chain(LEVELS.iter().map(|l| ("PSVR2_LOG", l.0))).chain(crate::REFRESH_RATES.iter().map(|r| ("PSVR2_REFRESH_HZ", r.0)));
        let offered = offered.chain(METAL.iter().map(|m| (METAL_WAIT, m.0)));
        for (key, value) in offered.chain([("XRT_MACOS_FLAT", "0"), ("XRT_MACOS_FLAT", "1"), (RENDER_SCALE, "50"), (RENDER_SCALE, "200")]) {
            let check = format!(". '{}/../macos/app/settings-list.sh'; allowed {key} {value}", env!("CARGO_MANIFEST_DIR"));
            assert!(allowed(key, value) && std::process::Command::new("/bin/bash").args(["-c", &check]).status().unwrap().success(), "{key}={value}");
        }
    }

    /// Every setting of Linux's either works, is greyed out with a reason, or is one of the sky's two (WP-27: working, but
    /// the service's, not in macos.conf); none sends anyone to compile, and what was saved for one that is greyed out stays.
    #[test]
    fn the_settings_a_mac_has() {
        let mut cfg = Config::default();
        assert_eq!(cfg.settings.iter().filter(|s| works(&s.key)).map(|s| s.key.as_str()).collect::<Vec<_>>(), [FLAT, METAL_WAIT, "XRT_LOG", "PSVR2_LOG"]);
        assert!(cfg.settings.iter().all(|s| works(&s.key) != super::super::grey::setting(s).is_some() || SERVICE_ONLY.contains(&s.key.as_str())));
        // The sky's two are there, working and not greyed.
        for key in SERVICE_ONLY {
            assert!(cfg.settings.iter().any(|s| s.key == *key && super::super::grey::setting(s).is_none()) && !works(key), "{key}");
        }
        assert!(cfg.settings.iter().all(|s| !s.help.is_empty() && !s.help.to_lowercase().contains("compile")));
        cfg.settings.iter_mut().filter(|s| !works(&s.key)).for_each(|s| s.enabled = !s.enabled);
        let before = cfg.settings.clone();
        show(&mut cfg, &BTreeMap::from([("XRT_LOG".into(), "warn".into())]));
        assert!(cfg.settings.iter().zip(&before).filter(|(s, _)| !works(&s.key)).all(|(a, b)| a.enabled == b.enabled));
        assert!(shown(&cfg).iter().all(|(k, _)| works(k)));
    }

    #[test]
    fn conf_keeps_what_isnt_ours() {
        let d = folder("conf");
        let f = d.join("sub/macos.conf");
        assert!(read_conf(&f).is_empty());
        write_conf(&f, "XRT_LOG", "info").unwrap();
        assert!(!f.exists(), "nothing to say, no file");
        write_conf(&f, "XRT_LOG", "debug").unwrap();
        fs::write(&f, "# mine\nOTHER=1\nXRT_LOG=warn\nXRT_LOG=trace\nPSVR2_REFRESH_HZ=60").unwrap();
        assert_eq!(read_conf(&f), BTreeMap::from([("XRT_LOG".into(), "warn".into())]));
        write_conf(&f, "XRT_LOG", "info").unwrap();
        write_conf(&f, RENDER_SCALE, "70").unwrap();
        assert_eq!(fs::read_to_string(&f).unwrap(), "# mine\nOTHER=1\nPSVR2_REFRESH_HZ=60\nXRT_COMPOSITOR_SCALE_PERCENTAGE=70\n");
        // A link to a file somewhere else stays a link
        let link = d.join("link.conf");
        std::os::unix::fs::symlink(&f, &link).unwrap();
        write_conf(&link, "XRT_LOG", "error").unwrap();
        assert!(fs::symlink_metadata(&link).unwrap().is_symlink());
        assert_eq!(read_conf(&f)["XRT_LOG"], "error");
        // One that can't be read isn't overwritten
        fs::write(&f, [0xff, 0xfe]).unwrap();
        assert!(write_conf(&f, "XRT_LOG", "warn").is_err());
        assert_eq!(fs::read(&f).unwrap(), [0xff, 0xfe]);
        // but the lines that count are shown, as launch.sh uses them
        fs::write(&f, b"# caf\xe9\nXRT_LOG=warn\n").unwrap();
        assert_eq!(read_conf(&f)["XRT_LOG"], "warn");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn values_that_count() {
        for (v, ok) in [("50", true), ("200", true), ("49", false), ("201", false), ("070", false), ("+70", false), ("", false), ("7x", false)] {
            assert_eq!(allowed(RENDER_SCALE, v), ok, "{v}");
        }
    }

    #[test]
    fn lines_to_paste() {
        assert_eq!(quoted("/a/b-1.json"), "/a/b-1.json");
        for text in ["a b", "it's", "$(x)", "", "é"] {
            let out = std::process::Command::new("/bin/sh").args(["-c", &format!("printf %s {}", quoted(text))]).output().unwrap();
            assert_eq!(String::from_utf8_lossy(&out.stdout), text);
        }
    }
}
