// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! PSVR2-DriverKit: shows whether the headset and the Sense controllers are connected, starts and stops
//! SteamVR with our Monado plugin, monado-service, and any OpenXR app on monado-service, shows the environment an app
//! needs to use Monado, and keeps the driver settings we use (with their defaults) switchable.

// Windows: no console window beside the app's; and what's Linux's isn't used there.
#![cfg_attr(all(windows, not(test)), windows_subsystem = "windows")]
#![cfg_attr(windows, allow(dead_code))]
#![cfg_attr(target_os = "macos", allow(dead_code, float_literal_f32_fallback))]

mod app_settings;
mod background;
#[cfg(not(target_os = "macos"))]
mod battery;
mod eye_calibration;
#[cfg(target_os = "macos")]
mod macos;
mod stick_calibration;
mod theme;
#[cfg(target_os = "linux")]
mod wayland_drop;
#[cfg(target_os = "macos")]
#[path = "win/drops.rs"]
mod wayland_drop;
#[cfg(windows)]
mod win;
mod window;
#[cfg(target_os = "linux")]
mod wayvr_bindings;
#[cfg(target_os = "linux")]
mod wayvr_watch;

/// Windows' own, where the ones beside it here are for Linux.
#[cfg(windows)]
use win::{bt_controllers, compositor_launcher, container_problems, detect_steam, drops as wayland_drop, high_priority_state, package::check_build, process_running, replace_file, signal, stamp, steamvr_settings_file, usb_present};
#[cfg(target_os = "macos")]
use macos::{battery, bt_controllers, check_build, config_path, default_install_dir, detect_steam, process_running, usb_present};

use eframe::egui;
#[cfg(not(feature = "old-egui"))]
use eframe::egui::Panel;
#[cfg(feature = "old-egui")]
use eframe::egui::TopBottomPanel as Panel;
use serde::{Deserialize, Serialize};
use std::fs;
#[cfg(target_os = "linux")]
use std::io::Write;
use std::path::{Path, PathBuf};
use std::cell::RefCell;
#[cfg(windows)]
use std::process::{Child, Command, Stdio};
#[cfg(unix)]
use std::process::{Child, ChildStdin, Command, Stdio};
use std::rc::Rc;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

/*
 * Settings.
 */

#[derive(Clone, Serialize, Deserialize, PartialEq)]
enum Kind {
    /// Environment variable set to `on` when enabled and to `off` (or left unset if empty) when disabled.
    Toggle { on: String, off: String },
    /// Environment variable set to an editable value when enabled, unset when disabled.
    Value { value: String },
}

/// Which launches a setting goes to: some only mean something to one runtime.
#[derive(Clone, Copy, Serialize, Deserialize, PartialEq, Default)]
enum Target {
    #[default]
    Both,
    SteamVR,
    Monado,
}

impl Target {
    fn label(self) -> &'static str {
        match self {
            Target::Both => "SteamVR + Monado",
            Target::SteamVR => "SteamVR",
            Target::Monado => "Monado",
        }
    }
}

#[derive(Clone, Serialize, Deserialize)]
struct Setting {
    key: String,
    label: String,
    help: String,
    kind: Kind,
    enabled: bool,
    /// Always taken from this version's defaults (not the saved file).
    #[serde(default)]
    target: Target,
}

impl Setting {
    fn steamvr(mut self) -> Self {
        self.target = Target::SteamVR;
        self
    }
    fn monado(mut self) -> Self {
        self.target = Target::Monado;
        self
    }
}

fn toggle(key: &str, label: &str, help: &str, enabled: bool) -> Setting {
    Setting {
        key: key.into(),
        label: label.into(),
        help: help.into(),
        kind: Kind::Toggle { on: "1".into(), off: "0".into() },
        enabled,
        target: Target::Both,
    }
}

fn value(key: &str, label: &str, help: &str, v: &str, enabled: bool) -> Setting {
    Setting {
        key: key.into(),
        label: label.into(),
        help: help.into(),
        kind: Kind::Value { value: v.into() },
        enabled,
        target: Target::Both,
    }
}

/// The headset driver's settings (Monado's psvr2 driver), one copy per runtime so each can differ. Its tuning options
/// (head position filter, LED detector, Basalt referee) aren't user settings: the drivers' defaults apply.
fn headset_settings(target: Target) -> Vec<Setting> {
    let t = |s: Setting| Setting { target, ..s };
    vec![
        t(toggle("PSVR2_HAND_TRACKING", "Hand tracking",
                 "Off by default. Tracks your bare hands with the headset's cameras while a Sense controller is off. Known limitations: background clutter and noise make tracking less reliable (shelves, cables, plants, busy patterns, people or things moving behind your hands, a dim room's grainy camera picture). Use a clear area with a plain background for the best results.", false)),
        t(value("PSVR2_HAND_RATE", "Hand tracking rate",
                "60 fps (the default) keeps up best with fast hands. 30 fps uses less of the processor; hands that move fast are followed less exactly. Applies the next time SteamVR or the OpenXR service starts.", "60", true)),
        t(value("PSVR2_HAND_CAMERAS", "Hand tracking cameras",
                "4 cameras (the default) see your hands in the largest area. 2 cameras: only the headset's bottom pair, as while passthrough is on; raised hands are lost sooner. Applies the next time SteamVR or the OpenXR service starts.", "4", true)),
        t(toggle("RECOLOR_CAMERA", "Recolor camera (experimental)",
                 "Experimental, off by default. Colours the headset's black-and-white camera picture with an AI model running on your GPU (any GPU with a Vulkan driver), for Mixed Reality games: games that show your room behind or around them. It isn't used for the default passthrough (SteamVR's Room View, the room behind WayVR). Needs a driver compiled with Compile Camera Recolor (Compile Driver tab).", false)),
        t(toggle("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE", "Recalibrate cameras",
                 "For better controller tracking. Each headset's cameras sit slightly differently, so the driver measures yours once by itself, during your first session (needs about 10 minutes of gameplay with the controllers in view), saves it and uses it from then on. Turn this on only to measure again (for example after the headset was dropped): play about 10 minutes, then turn it off again. It only needs to run once.", false)),
    ]
}

/// Settings without a row of their own: dropdowns in the "Hand tracking" row, in this order.
const HAND_MODES: [&str; 2] = ["PSVR2_HAND_RATE", "PSVR2_HAND_CAMERAS"];

/// What a setting can be, where that's a short list (shown as a dropdown): its value and its name.
fn choices(key: &str) -> Option<&'static [(&'static str, &'static str)]> {
    match key {
        "PSVR2_SKYBOX" => Some(&[
            ("lake", "Still lake"),
            ("ridgeline", "Ridgeline"),
            ("clouds", "Above the weather"),
            ("giant", "Ringed giant"),
            ("none", "None"),
        ]),
        "PSVR2_HAND_RATE" => Some(&[("60", "60 fps tracking"), ("30", "30 fps tracking")]),
        "PSVR2_HAND_CAMERAS" => Some(&[("4", "4 cameras"), ("2", "2 cameras")]),
        "PSSENSE_STICK_CALIBRATION" => Some(&[("auto", "Auto — learned from rest"), ("manual", "Manual — fixed centres"), ("off", "Off — as the controller sends it")]),
        #[cfg(target_os = "macos")]
        "XRT_LOG" | "PSVR2_LOG" => Some(macos::store::LEVELS),
        #[cfg(target_os = "macos")]
        macos::store::METAL_WAIT => Some(macos::store::METAL),
        _ => None,
    }
}

/// One of the list, picked from a dropdown; the first for anything that isn't in it.
fn dropdown(ui: &mut egui::Ui, key: &str, value: &mut String, list: &[(&str, &str)]) {
    if !list.iter().any(|(v, _)| v == value) {
        *value = list.first().map_or(String::new(), |(v, _)| v.to_string());
    }
    let name = list.iter().find(|(v, _)| v == value).map_or("", |(_, n)| *n);
    egui::ComboBox::from_id_salt(key).selected_text(name).width(220.0).show_ui(ui, |ui| {
        for (v, n) in list {
            ui.selectable_value(value, v.to_string(), *n);
        }
    });
}

#[cfg(unix)]
/// One runtime's settings, a row each. `rules`: whether the gamepad's system rules are there, and whether they're old ones.
fn settings_rows(ui: &mut egui::Ui, title: &str, settings: &mut [Setting], target: Target, (rules, rules_old): (bool, bool)) {
    egui::Grid::new(title).num_columns(3).striped(true).spacing([14.0, 6.0]).show(ui, |ui| {
        let passthrough = settings.iter().any(|s| s.key == "PSVR2_PASSTHROUGH" && s.enabled);
        let (mut modes, rows): (Vec<_>, Vec<_>) =
            settings.iter_mut().filter(|s| s.target == target).partition(|s| HAND_MODES.contains(&s.key.as_str()));
        for s in rows {
            #[cfg(target_os = "macos")]
            if let Some(why) = macos::grey::setting(s) {
                macos::grey::row(ui, s, &modes, why);
                continue;
            }
            let list = choices(&s.key);
            let hint = format!("{}\n\n{}", s.help, s.key);
            if list.is_some() {
                // A dropdown: always one of the list, nothing to switch off.
                s.enabled = true;
                ui.label(&s.label).on_hover_text(hint);
            } else {
                ui.checkbox(&mut s.enabled, &s.label).on_hover_text(hint);
            }
            match &mut s.kind {
                Kind::Value { value } if list.is_some() => {
                    let list = list.unwrap_or(&[]);
                    ui.add_enabled_ui(passthrough, |ui| dropdown(ui, &s.key, value, list));
                }
                Kind::Value { value } => {
                    ui.add_enabled(s.enabled, egui::TextEdit::singleline(value).desired_width(220.0));
                }
                Kind::Toggle { .. } if s.key == "PSVR2_HAND_TRACKING" => {
                    ui.vertical(|ui| {
                        for m in &mut modes {
                            let hint = format!("{}\n\n{}", m.help, m.key);
                            let (key, list) = (m.key.clone(), choices(&m.key).unwrap_or(&[]));
                            m.enabled = true;
                            if let Kind::Value { value } = &mut m.kind {
                                ui.add_enabled_ui(s.enabled, |ui| dropdown(ui, &key, value, list)).response.on_hover_text(hint);
                            }
                        }
                    });
                }
                Kind::Toggle { on, off } => {
                    let v = if s.enabled { on.as_str() } else { off.as_str() };
                    ui.label(egui::RichText::new(if v.is_empty() { format!("{} unset", s.key) } else { format!("{}={}", s.key, v) }).monospace().size(12.0).color(theme::SLATE));
                }
            }
            ui.vertical(|ui| {
                if s.key == "OVRN_THEATER_GAMEPAD" && !rules && (s.enabled || rules_old) {
                    ui.add(egui::Label::new(egui::RichText::new("One-time setup: press Set XR Hardware Rules (Compile Driver tab).").strong().size(12.0)).wrap());
                }
                ui.add(egui::Label::new(egui::RichText::new(&s.help).color(theme::SLATE).size(12.0)).wrap());
            });
            ui.end_row();
        }
    });
}

/// The options we use, with their defaults (as in the drivers and the launch scripts), in two sections: the SteamVR
/// plugin (driver_monado_psvr2, launched through launch-steamvr.sh) and OpenXR (monado-service and its apps).
fn default_settings() -> Vec<Setting> {
    let mut v = vec![
        // SteamVR plugin (driver_monado_psvr2)
        toggle("ASYNC", "SteamVR async reprojection",
               "Off (default): SteamVR's own setting is left as it is. On: the plugin asks SteamVR for it for the session; late frames are moved to the new head pose instead of shown again.", false).steamvr(),
        toggle("LINUX_FIXES", "SteamVRLinuxFixes layer",
               "Off (default): the plugin switches the layer off for SteamVR's compositor (on SteamVR 2.19.3 it patches the compositor with offsets from an older build: more judder). On: keep it.", false).steamvr(),
        value("PLAY_AREA", "Default play area (m)",
              "Side of the square play area SteamVR gets until you draw your own room (Launcher tab: Set Custom Play Area opens Room Setup; Set Default Play Area goes back to this size).", "2", true).steamvr(),
        value("OVRN_LEGACY_CONTROLLER", "Legacy games' controllers",
              "What games without SteamVR Input (legacy games such as Skyrim VR) are shown: touch (the default, Oculus Touch, as Sony's driver), vive (Vive controllers), knuckles (Index controllers) or native (the PS VR2 Sense as it is). The headset always stays the PS VR2. A game's own binding in SteamVR's controller settings still wins.", "touch", true).steamvr(),
        toggle("OVRN_THEATER_GAMEPAD", "Sense controllers as a gamepad for flat games",
               "On: play flat games on the theater screen with the Sense controllers as a gamepad. Options is the menu button. D-pad: hold both grips and move the right stick.", false).steamvr(),
        toggle("OVRN_CAMERA_HALF", "Lighter camera picture (slower PCs)",
               "Off (default): the see-through and Room View picture at the cameras' full size (2032x1016). On: half size (1016x508), a quarter of the data SteamVR copies to the graphics card 60 times a second; the same views, less sharp. For PCs where the see-through view stutters.", false).steamvr(),
        value("OVRN_CAMERA_MODE", "Headset cameras in SteamVR",
              "on (default): see-through on the headset button and SteamVR's Room View. noimages: SteamVR's camera set up, but no picture sent. off: no camera for SteamVR at all (your SteamVR camera settings left alone). For Intel Arc GPUs, where SteamVR's compositor crashes (-203) about 2 s after start: one start with each value shows which part triggers it.", "on", true).steamvr(),
        toggle("WAYVR", "Start WayVR with SteamVR (desktop in VR)",
               "Off (default). On: Start SteamVR also starts WayVR (a separate desktop overlay program you install yourself). Close SteamVR's dashboard (PS button) to use it. Sense controllers: press Options (right controller) to show or hide it.", false).steamvr(),
        toggle("OVRN_DIRECT_MODE", "Direct mode",
               "Off (default): SteamVR's compositor drives the headset's display. On: SteamVR hands its finished frames to the driver and Monado's compositor shows them on the headset, the way the OpenXR (monado-service) path does.", false).steamvr(),
        toggle("RECORD_DATASET", "Record controller dataset", "Records the lights the cameras see and the controllers' motion sensors, no pictures (about 12 MB a minute, logs/). For finding out why tracking was lost.", false).steamvr(),
        toggle("RECORD_SLAM", "Record headset SLAM", "Record the headset's raw SLAM stream (logs/).", false).steamvr(),
        toggle("RECORD_CAMERA", "Record camera images", "Record camera transfers (~2 GB/min, logs/).", false).steamvr(),
        #[cfg(windows)]
        toggle("RECORD_HANDS", "Record hands", "For finding out why hand tracking lost a hand: every camera picture for up to 2.5 minutes from when the headset is on (about 4 GB a minute, needs 20 GB free, logs folder). The pictures show your room; they stay on this PC. Turn it off afterwards.", false).steamvr(),
    ];
    // SteamVR's hand tracking is on for a new user (OpenXR's isn't): what's tracked while a controller is off.
    v.extend(headset_settings(Target::SteamVR).into_iter().map(|mut s| {
        if s.key == "PSVR2_HAND_TRACKING" {
            s.enabled = true;
            s.help = "On by default (in a driver compiled with hand tracking). Tracks your bare hands with the headset's cameras while a Sense controller is off, and shows them as 3D hands in SteamVR's dashboard. Known limitations: background clutter and noise make tracking less reliable (shelves, cables, plants, busy patterns, people or things moving behind your hands, a dim room's grainy camera picture). Use a clear area with a plain background for the best results.".into();
        }
        if s.key == "RECOLOR_CAMERA" {
            s.help = "Experimental, off by default. Colours the headset's black-and-white camera picture with an AI model running on your GPU (any GPU with a Vulkan driver), for Mixed Reality games: games that show your room behind or around them. It isn't used for the default passthrough (SteamVR's Room View). In SteamVR it needs Direct mode on (Monado's compositor draws the picture then). Needs a driver compiled with Compile Camera Recolor (Compile Driver tab).".into();
        }
        s
    }));
    // OpenXR (monado-service)
    v.push(toggle("WAYVR", "Start WayVR with monado-service (desktop in VR)",
                  "Off (default). On: Start Monado OpenXR also starts WayVR (a separate desktop overlay program you install yourself). Sense controllers: press Options (right) or Create (left) to show or hide it.", false).monado());
    v.push(toggle("PSVR2_PASSTHROUGH", "Camera passthrough",
                  "Shows your room through the headset's cameras behind WayVR and over games.", false).monado());
    v.push(value("PSVR2_SKYBOX", "Passthrough sky",
                 "The sky shown until you switch passthrough on with the headset's button.", "lake", true).monado());
    v.push(toggle("PSVR2_CONTROLLER_MODELS", "Controller Models",
                  "Shows your controllers, or your hands while a controller is off, in WayVR.", false).monado());
    // The same switch as SteamVR's, but what it does there differs: its own description.
    v.extend(headset_settings(Target::Monado).into_iter().map(|mut s| {
        if s.key == "PSVR2_HAND_TRACKING" {
            s.help = "Off by default. Use your bare hands in OpenXR apps: point, pinch to click, make a fist to grab (a held fist can let go by itself). Works in apps that support hands or the simple or generic controller. Known limitations: background clutter and noise make tracking less reliable (shelves, cables, plants, busy patterns, people or things moving behind your hands, a dim room's grainy camera picture). Use a clear area with a plain background for the best results.".into();
        }
        s
    }));
    // The controllers' joysticks (the pssense driver, both runtimes): the centre calibration and the deadzone.
    // Target::Both — one value both runtimes read. They render in no settings section on purpose (the rows match a
    // setting's own target); the Calibration Joystick pop-up — the section at this tab's top — is their only editor.
    v.push(value("PSSENSE_STICK_CALIBRATION", "Stick centre calibration",
                 "Fixes the joystick's rest point: every stick rests a little off zero (measured: up to about 0.05), and in some games that reads as drift. auto (the default): the driver learns each stick's rest while it isn't touched and reads 0 from there. manual: each stick's own fixed centre is used (the Calibration Joystick pop-up can copy the learned one there). off: the stick is read as the controller sends it. Applies the next time SteamVR or the OpenXR service starts.", "auto", true));
    // Each stick its own, as each rests elsewhere. Empty: that stick has none and learns, in manual mode too.
    for (key, label) in [
        ("PSSENSE_STICK_CENTER_LEFT_X", "Left stick centre X (manual)"),
        ("PSSENSE_STICK_CENTER_LEFT_Y", "Left stick centre Y (manual)"),
        ("PSSENSE_STICK_CENTER_RIGHT_X", "Right stick centre X (manual)"),
        ("PSSENSE_STICK_CENTER_RIGHT_Y", "Right stick centre Y (manual)"),
    ] {
        v.push(value(key, label,
                     "This stick's manual centre, in decoded units (rest offsets are within about ±0.05). Used only when Stick centre calibration is manual; empty: the stick learns its centre. The Calibration Joystick pop-up can copy the learned centre here. Applies the next time SteamVR or the OpenXR service starts.", "", true));
    }
    v.push(value("PSSENSE_STICK_DEADZONE", "Stick deadzone",
                 "Optional, 0 (the default) is off: how far around the centre the stick is ignored, so a resting stick reads exactly 0. Larger values make small, careful movements harder; the driver allows up to 0.5. The Calibration Joystick pop-up shows it on the sticks' pads. Applies the next time SteamVR or the OpenXR service starts.", "0", true));
    #[cfg(windows)]
    let v = win::texts::settings(v);
    #[cfg(target_os = "macos")]
    let v = macos::store::settings(v);
    v
}

/*
 * Headset modes (Launcher tab): one refresh rate and one render size for both runtimes.
 */

/// The refresh rates the PS VR2 panel has (PSVR2_REFRESH_HZ values) and their labels.
const REFRESH_RATES: [(&str, &str); 2] = [("89.91", "90 Hz"), ("119.88", "120 Hz")];
/// The panel's size per eye: 100% on the render size slider.
const EYE_SIZE: (u32, u32) = (2000, 2040);
const RENDER_SCALE: std::ops::RangeInclusive<u32> = 50..=200;
/// The panel's own size, for a new user.
const DEFAULT_RENDER_SCALE: u32 = 100;
/// What both drivers render at by themselves, and the default before version 10 (2800x2856 per eye).
const OLD_RENDER_SCALE: u32 = 140;

/// The render size per eye at this percentage (as the drivers work it out).
fn render_size(percent: u32) -> (u32, u32) {
    (EYE_SIZE.0 * percent / 100, EYE_SIZE.1 * percent / 100)
}

/// One of the panel's refresh rates: the given one, or the nearer for anything else.
fn panel_refresh(hz: &str) -> String {
    let near_120 = hz.trim().parse::<f32>().is_ok_and(|v| v > 105.0);
    REFRESH_RATES[usize::from(near_120)].0.to_string()
}

/// The modes of a configuration from before version 10, which had them twice in its settings list, for SteamVR and for
/// Monado. The Launcher tab's refresh rate only changed SteamVR's, and Monado's render size reached no game started
/// from Steam: SteamVR's are the ones in use. Monado's refresh rate counts where only that one was changed.
fn old_headset_modes(version: u32, saved: &[Setting]) -> (String, u32) {
    let get = |key: &str, target: Target| {
        saved.iter().find(|s| s.key == key && (s.target == target || s.target == Target::Both)).filter(|s| s.enabled).and_then(|s| match &s.kind {
            Kind::Value { value } => Some(value.trim().to_string()),
            _ => None,
        })
    };
    let hz = |t| panel_refresh(&get("PSVR2_REFRESH_HZ", t).unwrap_or_default());
    let refresh = if hz(Target::SteamVR) == REFRESH_RATES[0].0 { hz(Target::Monado) } else { hz(Target::SteamVR) };
    let mut scale = get("XRT_COMPOSITOR_SCALE_PERCENTAGE", Target::SteamVR).and_then(|v| v.parse::<u32>().ok()).unwrap_or(OLD_RENDER_SCALE);
    // The defaults of those versions (170 in version 3, 100 in 5 to 7), unless something else was picked.
    if (version < 5 && scale == 170) || (version < 8 && scale == 100) {
        scale = OLD_RENDER_SCALE;
    }
    (refresh, scale.clamp(*RENDER_SCALE.start(), *RENDER_SCALE.end()))
}

/// `text` (KEY=VALUE lines) with these keys set: in their place, or added at the end. The other lines stay.
fn with_values(text: &str, values: &[(String, String)]) -> String {
    let mut lines: Vec<String> =
        text.lines().filter(|l| !values.iter().any(|(k, _)| l.split_once('=').is_some_and(|(have, _)| have == k))).map(String::from).collect();
    lines.extend(values.iter().map(|(k, v)| format!("{k}={v}")));
    lines.join("\n") + "\n"
}

/// SteamVR's own settings, so it uses the headset modes as they are: it picks the panel's mode from its own refresh rate
/// (if that differs from the driver's, frames are paced for the wrong rate), and renders at the driver's size times its
/// own resolution, which by default it picks by the graphics card's speed: 100%, set by hand. What was set for single
/// games stays. DriverKit's SteamVR start does the same (launch-steamvr.sh); this is for starts from Steam. SteamVR has
/// to be closed: it writes the file when it ends.
fn set_steamvr_modes(file: &Path, hz: &str) -> Result<(), String> {
    let hz: f64 = hz.parse().map_err(|_| format!("{hz}: not a refresh rate"))?;
    let text = fs::read_to_string(file).map_err(|e| format!("{}: {e}", file.display()))?;
    let mut v: serde_json::Value = serde_json::from_str(&text).map_err(|e| format!("{}: {e}", file.display()))?;
    if !v.is_object() {
        return Err(format!("{}: not SteamVR's settings", file.display()));
    }
    if !v["steamvr"].is_object() {
        v["steamvr"] = serde_json::json!({});
    }
    let sv = &mut v["steamvr"];
    let near = |have: &serde_json::Value, want: f64| have.as_f64().is_some_and(|h| (h - want).abs() < 0.001);
    // SteamVR leaves out what is at its default (a scale of 1).
    if near(&sv["preferredRefreshRate"], hz) && sv["supersampleManualOverride"] == true && (sv["supersampleScale"].is_null() || near(&sv["supersampleScale"], 1.0)) {
        return Ok(());
    }
    sv["preferredRefreshRate"] = hz.into();
    sv["supersampleManualOverride"] = true.into();
    sv["supersampleScale"] = 1.0.into();
    replace_file(file, &serde_json::to_string_pretty(&v).map_err(|e| e.to_string())?).map_err(|e| e.to_string())
}

#[derive(Clone, Serialize, Deserialize)]
struct Config {
    test_kit: String,
    monado_build: String,
    /// Launcher tab, Headset Modes: the panel's refresh rate (Hz) and the size games render per eye (percent of the
    /// panel's), for SteamVR and monado-service alike.
    #[serde(default = "default_refresh")]
    refresh_hz: String,
    #[serde(default = "default_render_scale")]
    render_scale: u32,
    /// Launcher tab, App Settings: apps with a render size and arguments of their own.
    #[serde(default)]
    apps: Vec<app_settings::AppSettings>,
    settings: Vec<Setting>,
    /// Steam's install folder and SteamVR's (found with "Detect Steam"); empty: the launch script's defaults.
    #[serde(default)]
    steam_root: String,
    #[serde(default)]
    steamvr_dir: String,
    /// Compile Driver tab: where the driver is compiled and installed to (the source is always our GitHub repository).
    #[serde(default = "default_install_dir")]
    install_dir: String,
    /// Compile Driver tab: build with Monado's Mercury hand tracking (OpenCV and onnxruntime), and install its packages
    /// with Install dependencies. On for a new user; a saved config without it is from before there was any.
    #[serde(default)]
    compile_hand_tracking: bool,
    /// Compile Driver tab: build recolor in (experimental: colour for the camera picture in mixed reality games), and
    /// install its packages with Install dependencies (install-deps.sh --recolor, then install-recolor.sh as you).
    /// Off by default.
    #[serde(default)]
    compile_recolor: bool,
    /// Compile Driver tab: which version Compile Driver builds: empty for nightly (the latest on the main branch,
    /// the default), or a release tag such as v0.2 (build-driver.sh --ref).
    #[serde(default)]
    compile_ref: String,
    /// Closing the window leaves DriverKit running (tray icon, or start it again to get the window back).
    #[serde(default = "default_true")]
    keep_running: bool,
    /// The user was told how to get the window back where there is no tray.
    #[serde(default)]
    told_background: bool,
    /// Launcher tab: where Detect Xrizer found Xrizer (an OpenVR runtime folder, bin/linux64/vrclient.so in it); empty:
    /// not found.
    #[serde(default)]
    xrizer_path: String,
    /// Launcher tab: Start Monado OpenXR makes Xrizer the OpenVR runtime while it runs, so OpenVR (SteamVR) games reach
    /// Monado through it. Off by default; only with Xrizer found.
    #[serde(default)]
    use_xrizer: bool,
    /// The PS VR2 drivers an older DriverKit's Register took off SteamVR's list (their folders), for Uninstall (win/before.rs).
    #[cfg(windows)]
    #[serde(default)]
    replaced_drivers: Vec<String>,
    #[cfg(target_os = "macos")]
    #[serde(default)]
    mac: macos::store::Typed,
    /// Settings format: 2 = async reprojection off by default (SteamVR's own choice); 3 = SteamVR render scale 170;
/// 4 = smooth SLAM corrections on.
    #[serde(default)]
    version: u32,
}

fn default_true() -> bool {
    true
}

fn default_refresh() -> String {
    REFRESH_RATES[0].0.into()
}

fn default_render_scale() -> u32 {
    DEFAULT_RENDER_SCALE
}

/// 10 = refresh rate and render size once for both runtimes (Headset Modes), out of the settings list.
const CONFIG_VERSION: u32 = 10;

impl Default for Config {
    fn default() -> Self {
        // A fresh install: everything in the Compile Driver tab's default folder (the commands and launches stay empty
        // until a compile puts a build there; driver.env then names the real folders, see load_config).
        #[cfg(target_os = "linux")]
        let install = default_install_dir();
        let settings = default_settings();
        Config {
            #[cfg(windows)]
            test_kit: win::package::own_folder("kit"),
            #[cfg(windows)]
            monado_build: win::package::own_folder(""),
            #[cfg(target_os = "macos")]
            test_kit: String::new(),
            #[cfg(target_os = "macos")]
            monado_build: String::new(),
            #[cfg(target_os = "linux")]
            test_kit: format!("{install}/kit"),
            #[cfg(target_os = "linux")]
            monado_build: format!("{install}/build"),
            refresh_hz: default_refresh(),
            render_scale: DEFAULT_RENDER_SCALE,
            apps: Vec::new(),
            settings,
            steam_root: String::new(),
            steamvr_dir: String::new(),
            install_dir: default_install_dir(),
            compile_hand_tracking: true,
            compile_recolor: false,
            compile_ref: String::new(),
            keep_running: true,
            told_background: false,
            xrizer_path: String::new(),
            use_xrizer: false,
            #[cfg(windows)]
            replaced_drivers: Vec::new(),
            #[cfg(target_os = "macos")]
            mac: Default::default(),
            version: CONFIG_VERSION,
        }
    }
}

/// Where Windows has a user's own programs.
#[cfg(windows)]
fn default_install_dir() -> String {
    win::local_app_data().join("Programs").join("PSVR2-DriverKit").display().to_string()
}

#[cfg(target_os = "linux")]
fn default_install_dir() -> String {
    format!("{}/.local/share/PSVR2-DriverKit", std::env::var("HOME").unwrap_or_default())
}

fn config_dir() -> PathBuf {
    config_path().parent().map(Path::to_path_buf).unwrap_or_else(|| PathBuf::from("."))
}

/// What build-driver.sh recorded about the last compile (~/.config/PSVR2-DriverKit/driver.env): KEY="value" lines.
fn driver_env() -> Vec<(String, String)> {
    fs::read_to_string(config_dir().join("driver.env"))
        .unwrap_or_default()
        .lines()
        .filter(|l| !l.trim_start().starts_with('#'))
        .filter_map(|l| l.split_once('='))
        .map(|(k, v)| (k.trim().to_string(), v.trim().trim_matches('"').to_string()))
        .collect()
}

/// The ready-made Linux download is in use, not a compiled driver (portable/start.sh writes that): its version and folder.
#[cfg(target_os = "linux")]
fn ready_made() -> Option<(String, String)> {
    let env = driver_env();
    let get = |k: &str| env.iter().find(|(key, _)| key == k).map(|(_, v)| v.clone()).unwrap_or_default();
    (get("READY_MADE") == "1").then(|| (get("DRIVERKIT_VERSION"), get("PSVR2_DRIVERKIT_HOME")))
}

/// %LOCALAPPDATA%\PSVR2-DriverKit: what is in ~/.config on Linux is there on Windows, where our drivers look too.
#[cfg(windows)]
fn config_path() -> PathBuf {
    win::local_app_data().join("PSVR2-DriverKit").join("settings.json")
}

#[cfg(target_os = "linux")]
fn config_path() -> PathBuf {
    let base = std::env::var("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .unwrap_or_else(|_| PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".config"));
    base.join("PSVR2-DriverKit").join("settings.json")
}

/// Where the settings were kept before the app was renamed to PSVR2-DriverKit (read once if the new file is missing).
fn old_config_path() -> PathBuf {
    config_path().parent().and_then(|p| p.parent()).unwrap_or(Path::new(".")).join("psvr2-monado-launcher").join("settings.json")
}

fn load_config() -> Config {
    #[cfg(windows)]
    if let Some(said) = win::package::keep_damaged(&config_path()) {
        *win::package::DAMAGED.lock().unwrap() = Some(said);
    }
    let mut cfg: Config = fs::read_to_string(config_path())
        .or_else(|_| fs::read_to_string(old_config_path()))
        .ok()
        .and_then(|s| serde_json::from_str(&s).ok())
        .unwrap_or_default();
    let defaults = Config::default().settings;
    // The list, names, help and kinds always come from this version; saved choices (on/off, values) are kept. A setting
    // is its key and its runtime; files before version 7 had one entry per key for both runtimes: their choice goes to
    // both copies (except accelerometer fusion, which was never meant for OpenXR mode).
    let saved = std::mem::take(&mut cfg.settings);
    if cfg.version < 10 {
        (cfg.refresh_hz, cfg.render_scale) = old_headset_modes(cfg.version, &saved);
    }
    cfg.refresh_hz = panel_refresh(&cfg.refresh_hz);
    cfg.render_scale = cfg.render_scale.clamp(*RENDER_SCALE.start(), *RENDER_SCALE.end());
    for d in &defaults {
        let found = saved.iter().find(|s| s.key == d.key && s.target == d.target).or_else(|| {
            if cfg.version >= 7 || (d.target == Target::Monado && d.key == "PSVR2_ACCEL_FUSION") {
                None
            } else {
                saved.iter().find(|s| s.key == d.key && (s.target == Target::Both || s.target == d.target))
            }
        });
        let mut n = d.clone();
        if let Some(s) = found {
            n.enabled = s.enabled;
            if let (Kind::Value { value: nv }, Kind::Value { value: sv }) = (&mut n.kind, &s.kind) {
                *nv = sv.clone();
            }
        }
        cfg.settings.push(n);
    }
    if cfg.version < 2 {
        // Version 1 forced async reprojection on by default; SteamVR's own default (off on NVIDIA/Linux) now.
        for s in cfg.settings.iter_mut().filter(|s| s.key == "ASYNC") {
            s.enabled = false;
        }
    }
    if cfg.version < 4 {
        for s in cfg.settings.iter_mut().filter(|s| s.key == "PSVR2_SMOOTH_CORRECTION_MS") {
            s.enabled = true;
        }
    }
    if cfg.version < 5 {
        // 2026-11-18, the best run: async reprojection on, SteamVRLinuxFixes off.
        for s in cfg.settings.iter_mut().filter(|s| s.key == "ASYNC") {
            s.enabled = true;
        }
        for s in cfg.settings.iter_mut().filter(|s| s.key == "LINUX_FIXES") {
            s.enabled = false;
        }
    }
    if cfg.version < 6 {
        // The gyro bias correction was on (5 s) by default, which no tested launch used: off unless it was changed.
        for s in cfg.settings.iter_mut().filter(|s| s.key == "PSVR2_GYRO_BIAS_TAU") {
            if let Kind::Value { value } = &s.kind {
                if s.enabled && value.trim() == "5" {
                    s.enabled = false;
                }
            }
        }
    }
    if cfg.version < 9 {
        // 2026-11-21: async reprojection off by default (SteamVR's own setting is left as it is).
        for s in cfg.settings.iter_mut().filter(|s| s.key == "ASYNC") {
            s.enabled = false;
        }
    }
    cfg.version = CONFIG_VERSION;
    #[cfg(windows)]
    win::package::use_own_folder(&mut cfg);
    // The Compile Driver tab's build, if there is one: every launch from here uses it.
    #[cfg(target_os = "linux")]
    if let Some((_, b)) = driver_env().into_iter().find(|(k, _)| k == "MONADO_BUILD") {
        if Path::new(&b).join("steamvr-monado-psvr2").exists() {
            cfg.monado_build = b;
            // The ready-made download (portable/start.sh) has its scripts beside it; Compile Driver saves its own.
            if let Some((_, home)) = ready_made() {
                cfg.test_kit = format!("{home}/kit");
            }
        }
    }
    cfg
}

fn save_config(cfg: &Config) -> Result<(), String> {
    let p = config_path();
    if let Some(dir) = p.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    #[cfg(any(windows, target_os = "macos"))]
    replace_file(&p, &serde_json::to_string_pretty(cfg).map_err(|e| e.to_string())?).map_err(|e| e.to_string())?;
    #[cfg(target_os = "linux")]
    fs::write(&p, serde_json::to_string_pretty(cfg).map_err(|e| e.to_string())?).map_err(|e| e.to_string())?;
    #[cfg(not(target_os = "macos"))]
    write_driver_settings(cfg)?;
    #[cfg(any(windows, target_os = "macos"))]
    return Ok(());
    #[cfg(target_os = "linux")]
    if cfg!(test) { Ok(()) } else { set_gamepad_flag(Path::new(GAMEPAD_FLAG), wants_gamepad(cfg)).map_err(|e| format!("{GAMEPAD_FLAG}: {e}")) }
}

fn wants_gamepad(cfg: &Config) -> bool {
    cfg.settings.iter().any(|s| s.key == "OVRN_THEATER_GAMEPAD" && s.enabled)
}

/// The settings the SteamVR driver reads itself at start (<config>/PSVR2-DriverKit/settings.conf, KEY=VALUE), so they
/// apply however SteamVR is started, from Steam too: the launch environment only reaches a DriverKit-started SteamVR.
fn write_driver_settings(cfg: &Config) -> Result<(), String> {
    let on = |key: &str| {
        cfg.settings.iter().any(|s| s.key == key && s.enabled && (s.target == Target::SteamVR || s.target == Target::Both))
    };
    // A value setting's text while it's on (empty when off: the driver's default).
    let value_of = |key: &str| -> String {
        cfg.settings
            .iter()
            .find(|s| s.key == key && s.enabled && (s.target == Target::SteamVR || s.target == Target::Both))
            .and_then(|s| match &s.kind {
                Kind::Value { value } => Some(value.trim().to_string()),
                _ => None,
            })
            .unwrap_or_default()
    };
    let text = format!(
        "# Written by PSVR2-DriverKit (Settings tab); the SteamVR driver reads it when SteamVR starts.\nHAND_TRACKING={}\nLEGACY_CONTROLLER={}\nCAMERA_HALF={}\nCAMERA={}\nDIRECT_MODE={}\nCAMERA_RECALIBRATE={}\nRECOLOR={}\nTHEATER_GAMEPAD={}\nPSVR2_HAND_RATE={}\nPSVR2_HAND_CAMERAS={}\nPSSENSE_STICK_CALIBRATION={}\nPSSENSE_STICK_CENTER_LEFT_X={}\nPSSENSE_STICK_CENTER_LEFT_Y={}\nPSSENSE_STICK_CENTER_RIGHT_X={}\nPSSENSE_STICK_CENTER_RIGHT_Y={}\nPSSENSE_STICK_DEADZONE={}\n",
        if on("PSVR2_HAND_TRACKING") { 1 } else { 0 },
        value_of("OVRN_LEGACY_CONTROLLER"),
        if on("OVRN_CAMERA_HALF") { 1 } else { 0 },
        value_of("OVRN_CAMERA_MODE"),
        if on("OVRN_DIRECT_MODE") { 1 } else { 0 },
        if on("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE") { 1 } else { 0 },
        if on("RECOLOR_CAMERA") { 1 } else { 0 },
        if on("OVRN_THEATER_GAMEPAD") { 1 } else { 0 },
        value_of("PSVR2_HAND_RATE"),
        value_of("PSVR2_HAND_CAMERAS"),
        // The stick calibration, under the names ovrn_settings.hpp's apply_stick_calibration reads (the driver's env
        // names): a start from Steam alone then has what the pop-up set.
        value_of("PSSENSE_STICK_CALIBRATION"),
        value_of("PSSENSE_STICK_CENTER_LEFT_X"),
        value_of("PSSENSE_STICK_CENTER_LEFT_Y"),
        value_of("PSSENSE_STICK_CENTER_RIGHT_X"),
        value_of("PSSENSE_STICK_CENTER_RIGHT_Y"),
        value_of("PSSENSE_STICK_DEADZONE")
    );
    let path = config_dir().join("settings.conf");
    #[cfg(windows)]
    let text = win::steamvr::keep_by_hand(text, &path);
    if fs::read_to_string(&path).ok().as_deref() == Some(text.as_str()) {
        return Ok(());
    }
    fs::create_dir_all(config_dir()).map_err(|e| e.to_string())?;
    #[cfg(windows)]
    return replace_file(&path, &text).map_err(|e| e.to_string());
    #[cfg(unix)]
    fs::write(&path, text).map_err(|e| e.to_string())
}

/*
 * The active OpenXR runtime while DriverKit's monado-service runs.
 */

#[cfg(target_os = "linux")]
/// The system's active OpenXR runtime for this user ($XDG_CONFIG_HOME/openxr/1/active_runtime.json).
fn openxr_active_file() -> PathBuf {
    let base = std::env::var("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .unwrap_or_else(|_| PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".config"));
    base.join("openxr/1/active_runtime.json")
}

#[cfg(target_os = "linux")]
/// What the active runtime was before monado-service took it: "link <target>", "file" (its contents follow on the next
/// lines) or "none".
fn openxr_saved_file() -> PathBuf {
    config_dir().join("active_runtime.before-monado")
}

#[cfg(target_os = "linux")]
/// Makes @p manifest the active OpenXR runtime, keeping what was there to put back (openxr_give_back): OpenXR games then
/// find monado-service without XR_RUNTIME_JSON, from Steam too. Kept once: a second start doesn't overwrite it.
fn openxr_take(active: &Path, saved: &Path, manifest: &Path) -> Result<(), String> {
    if fs::read_link(active).ok().as_deref() == Some(manifest) {
        return Ok(());
    }
    if !saved.exists() {
        let what = match fs::read_link(active) {
            Ok(t) => format!("link {}\n", t.display()),
            Err(_) => match fs::read_to_string(active) {
                Ok(text) => format!("file\n{text}"),
                Err(_) => "none\n".to_string(),
            },
        };
        if let Some(dir) = saved.parent() {
            fs::create_dir_all(dir).map_err(|e| e.to_string())?;
        }
        fs::write(saved, what).map_err(|e| format!("{}: {e}", saved.display()))?;
    }
    if let Some(dir) = active.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    let tmp = active.with_extension("json.driverkit");
    let _ = fs::remove_file(&tmp);
    std::os::unix::fs::symlink(manifest, &tmp).map_err(|e| format!("{}: {e}", tmp.display()))?;
    fs::rename(&tmp, active).map_err(|e| format!("{}: {e}", active.display()))
}

#[cfg(target_os = "linux")]
/// Puts back the active OpenXR runtime openxr_take kept, if it is still ours (@p manifest): changed since (SteamVR's
/// own "set as OpenXR runtime"), it is left as it is. True if something was put back.
fn openxr_give_back(active: &Path, saved: &Path, manifest: &Path) -> Result<bool, String> {
    let Ok(what) = fs::read_to_string(saved) else {
        return Ok(false);
    };
    let ours = fs::read_link(active).ok().as_deref() == Some(manifest);
    let mut restored = false;
    if ours {
        let (head, rest) = what.split_once('\n').unwrap_or((what.as_str(), ""));
        let tmp = active.with_extension("json.driverkit");
        let _ = fs::remove_file(&tmp);
        if let Some(target) = head.strip_prefix("link ") {
            std::os::unix::fs::symlink(target, &tmp).map_err(|e| e.to_string())?;
            fs::rename(&tmp, active).map_err(|e| e.to_string())?;
        } else if head == "file" {
            fs::write(&tmp, rest).map_err(|e| e.to_string())?;
            fs::rename(&tmp, active).map_err(|e| e.to_string())?;
        } else {
            fs::remove_file(active).map_err(|e| e.to_string())?;
        }
        restored = true;
    }
    fs::remove_file(saved).map_err(|e| e.to_string())?;
    Ok(restored)
}

/*
 * Xrizer (an OpenVR runtime on OpenXR) as the OpenVR runtime while DriverKit's Monado runs.
 */

/// An Xrizer install: an OpenVR runtime folder with Xrizer's library in it.
fn is_xrizer(dir: &Path) -> bool {
    dir.join("bin/linux64/vrclient.so").is_file()
}

/// The same file as openvrpaths_file on Windows.
#[cfg(windows)]
fn openvr_paths_file() -> PathBuf {
    openvrpaths_file()
}

#[cfg(unix)]
/// OpenVR's runtime list for this user ($XDG_CONFIG_HOME/openvr/openvrpaths.vrpath).
fn openvr_paths_file() -> PathBuf {
    let base = std::env::var("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .unwrap_or_else(|_| PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".config"));
    base.join("openvr/openvrpaths.vrpath")
}

/// The runtime list as it was before Monado put Xrizer first: its contents, or "none" (there was no file).
fn openvr_saved_file() -> PathBuf {
    config_dir().join("openvrpaths.before-monado")
}

/// An Xrizer install in @p dir or a build of it under it (cargo's target/release or target/debug, a package's
/// lib/xrizer).
fn xrizer_in(dir: &Path) -> Option<PathBuf> {
    [dir.to_path_buf(), dir.join("target/release"), dir.join("target/debug"), dir.join("lib/xrizer"), dir.join("share/xrizer")]
        .into_iter()
        .find(|d| is_xrizer(d))
}

/// Folders a search for Xrizer doesn't go into: big, and never where it is (game libraries, caches, Wine prefixes).
const XRIZER_SKIP: [&str; 14] = [
    "steamapps", "compatdata", "shadercache", ".cache", ".git", "node_modules", "pfx", "proc", "sys", ".wine",
    "Trash", ".npm", ".cargo", ".rustup",
];

/// A search under @p root, @p depth folders deep, for a folder named like Xrizer with an install in it (xrizer_in).
/// At most @p budget folders are looked at.
fn search_xrizer(root: &Path, depth: usize, budget: &mut usize) -> Option<PathBuf> {
    let mut level = vec![root.to_path_buf()];
    for _ in 0..depth {
        let mut next = Vec::new();
        for dir in level {
            let Ok(entries) = fs::read_dir(&dir) else { continue };
            for e in entries.flatten() {
                if *budget == 0 {
                    return None;
                }
                *budget -= 1;
                let path = e.path();
                if !path.is_dir() {
                    continue;
                }
                let name = e.file_name().to_string_lossy().to_lowercase();
                if name.contains("xrizer") {
                    if let Some(found) = xrizer_in(&path) {
                        return Some(found);
                    }
                }
                if !XRIZER_SKIP.iter().any(|s| name == s.to_lowercase()) {
                    next.push(path);
                }
            }
        }
        level = next;
    }
    None
}

/// Where Xrizer is, wherever it was put (its README: a cargo build's target/release or target/debug, or the release zip
/// unpacked anywhere): first where it's said to be (OpenVR's runtime list, VR_OVERRIDE) and the usual
/// places (packages in /opt, /usr/lib, /usr/local, /usr/share; ~/.local; Envision's builds; a Nix profile; a cargo build
/// in the home folder), then a search of those folders and the home folder a few levels deep for any folder named like
/// it, and the Nix store's. A folder counts only with Xrizer's library in it (bin/linux64/vrclient.so) and a name like
/// Xrizer's: SteamVR and OpenComposite have the same library there.
fn detect_xrizer(home: &Path, vrpath: &Path) -> Option<PathBuf> {
    detect_xrizer_from(home, vrpath, Path::new("/"))
}

/// detect_xrizer with the system's folders under @p sys (the root, "/", but for tests).
fn detect_xrizer_from(home: &Path, vrpath: &Path, sys: &Path) -> Option<PathBuf> {
    let at = |p: &str| sys.join(p.trim_start_matches('/'));
    let mut candidates: Vec<PathBuf> = Vec::new();
    if let Ok(text) = fs::read_to_string(vrpath) {
        if let Ok(v) = serde_json::from_str::<serde_json::Value>(&text) {
            for r in v["runtime"].as_array().into_iter().flatten().filter_map(|r| r.as_str()) {
                if r.to_lowercase().contains("xrizer") {
                    candidates.push(PathBuf::from(r));
                }
            }
        }
    }
    if let Ok(o) = std::env::var("VR_OVERRIDE") {
        if o.to_lowercase().contains("xrizer") {
            candidates.push(PathBuf::from(o));
        }
    }
    let local = [
        home.join(".local/share"),
        home.join(".local/lib"),
        home.join(".local"),
        home.to_path_buf(),
        home.join("src"),
        home.join("git"),
        home.join("Downloads"),
        home.join("Applications"),
        home.join(".nix-profile/lib"),
        home.join(".nix-profile/share"),
    ];
    let system = ["/opt", "/usr/lib", "/usr/lib64", "/usr/local/lib", "/usr/local/share", "/usr/local", "/usr/share",
        "/run/current-system/sw/lib", "/nix/var/nix/profiles/default/lib"];
    for base in local.iter().cloned().chain(system.iter().map(|p| at(p))) {
        candidates.push(base.join("xrizer"));
    }
    if let Some(found) = candidates.iter().find_map(|c| xrizer_in(c).filter(|f| f.to_string_lossy().to_lowercase().contains("xrizer"))) {
        return Some(found);
    }
    // Anywhere else: folders named like it (Envision's per-profile builds, a renamed checkout, a package's own folder).
    let mut budget = 200_000;
    let searches: Vec<(PathBuf, usize)> = vec![
        (home.join(".local/share/envision"), 4),
        (home.join(".local/share"), 3),
        (home.join(".local"), 3),
        (home.to_path_buf(), 4),
        (at("/opt"), 3),
        (at("/usr/lib"), 2),
        (at("/usr/lib64"), 2),
        (at("/usr/local"), 3),
        (at("/usr/share"), 2),
    ];
    for (root, depth) in searches {
        if let Some(found) = search_xrizer(&root, depth, &mut budget) {
            return Some(found);
        }
    }
    // Nix: /nix/store/<hash>-xrizer-<version>/lib/xrizer
    if let Ok(entries) = fs::read_dir(at("/nix/store")) {
        for e in entries.flatten() {
            if e.file_name().to_string_lossy().to_lowercase().contains("xrizer") {
                if let Some(found) = xrizer_in(&e.path()) {
                    return Some(found);
                }
            }
        }
    }
    None
}

/// Puts @p runtime first in OpenVR's runtime list (the rest kept after it), keeping the list as it was to put back
/// (openvr_give_back): Xrizer (OpenVR games then run on it, handed to the active OpenXR runtime, Monado) or DriverKit's
/// Proton VR setup (Proton's VR setup then answered, so Windows OpenXR games in any Proton reach Monado). Kept once: a
/// second start, or a switch from one to the other, doesn't overwrite it.
fn openvr_take(vrpath: &Path, saved: &Path, runtime: &Path) -> Result<(), String> {
    let old = fs::read_to_string(vrpath).ok();
    let mut v: serde_json::Value = match &old {
        Some(text) => serde_json::from_str(text).map_err(|e| format!("{}: {e}", vrpath.display()))?,
        None => serde_json::json!({ "jsonid": "vrpathreg", "version": 1 }),
    };
    let x = runtime.to_string_lossy().to_string();
    let mut list: Vec<String> =
        v["runtime"].as_array().into_iter().flatten().filter_map(|r| r.as_str().map(String::from)).collect();
    if list.first() == Some(&x) {
        return Ok(());
    }
    if !saved.exists() {
        if let Some(dir) = saved.parent() {
            fs::create_dir_all(dir).map_err(|e| e.to_string())?;
        }
        let what = match &old {
            Some(text) => format!("file\n{text}"),
            None => "none\n".to_string(),
        };
        fs::write(saved, what).map_err(|e| format!("{}: {e}", saved.display()))?;
    }
    list.retain(|r| r != &x);
    list.insert(0, x);
    v["runtime"] = serde_json::json!(list);
    if let Some(dir) = vrpath.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    let text = serde_json::to_string_pretty(&v).map_err(|e| e.to_string())? + "\n";
    replace_file(vrpath, &text).map_err(|e| format!("{}: {e}", vrpath.display()))
}

/// Puts back OpenVR's runtime list openvr_take kept, if one of @p ours (Xrizer, the Proton VR setup) is still first:
/// changed since (SteamVR registered itself again), it is left as it is. True if something was put back.
fn openvr_give_back(vrpath: &Path, saved: &Path, ours: &[&Path]) -> Result<bool, String> {
    let Ok(what) = fs::read_to_string(saved) else {
        return Ok(false);
    };
    let first = fs::read_to_string(vrpath)
        .ok()
        .and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok())
        .and_then(|v| v["runtime"].as_array().and_then(|a| a.first()).and_then(|r| r.as_str()).map(String::from));
    let mut restored = false;
    if first.as_deref().is_some_and(|f| ours.iter().any(|o| !o.as_os_str().is_empty() && f == o.to_string_lossy())) {
        let (head, rest) = what.split_once('\n').unwrap_or((what.as_str(), ""));
        if head == "file" {
            replace_file(vrpath, rest).map_err(|e| e.to_string())?;
        } else {
            fs::remove_file(vrpath).map_err(|e| e.to_string())?;
        }
        restored = true;
    }
    fs::remove_file(saved).map_err(|e| e.to_string())?;
    Ok(restored)
}

/// The headset modes into the settings the SteamVR driver is started with (driver-settings.env, kept from DriverKit's
/// last SteamVR start, see launch-steamvr.sh): a start from Steam alone then has what was picked since.
fn write_kept_modes(file: &Path, cfg: &Config) -> Result<(), String> {
    let old = fs::read_to_string(file).unwrap_or_default();
    let new = with_values(&old, &cfg.headset_modes());
    if new == old {
        return Ok(());
    }
    if let Some(dir) = file.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    replace_file(file, &new).map_err(|e| e.to_string())
}

impl Config {
    /// The headset modes as the drivers read them. The render size is read by the SteamVR driver and by monado-service,
    /// which hands it to every OpenXR app (OXR_VIEWPORT_SCALE_PERCENTAGE is read in the app itself, so it never reached
    /// the games Steam starts).
    fn headset_modes(&self) -> Vec<(String, String)> {
        vec![
            ("PSVR2_REFRESH_HZ".into(), self.refresh_hz.clone()),
            ("XRT_COMPOSITOR_SCALE_PERCENTAGE".into(), self.render_scale.to_string()),
        ]
    }

    /// Environment for a launch (SteamVR or Monado): the headset modes and the settings meant for it.
    fn env(&self, launch: Target) -> Vec<(String, String)> {
        let mut out = self.headset_modes();
        for s in self.settings.iter().filter(|s| s.target == Target::Both || s.target == launch) {
            match (&s.kind, s.enabled) {
                (Kind::Toggle { on, .. }, true) => out.push((s.key.clone(), on.clone())),
                (Kind::Toggle { off, .. }, false) if !off.is_empty() => out.push((s.key.clone(), off.clone())),
                (Kind::Value { value }, true) if !value.trim().is_empty() => {
                    out.push((s.key.clone(), value.trim().to_string()))
                }
                _ => {}
            }
        }
        out
    }

    #[cfg(unix)]
    fn manifest(&self) -> PathBuf {
        Path::new(&self.monado_build).join("openxr_monado-dev.json")
    }

    /// DriverKit's Proton VR setup in this build: an OpenVR runtime folder (bin/linux64/vrclient.so) that answers only
    /// Proton's VR setup, from monado/src/xrt/targets/proton_vr_setup.
    fn proton_vr_setup(&self) -> PathBuf {
        Path::new(&self.monado_build).join("proton-vr-setup")
    }

    /// The OpenVR runtime while DriverKit's Monado runs: Xrizer with Use Xrizer, else the Proton VR setup if this
    /// build has it (a build from before 2026-12-20 doesn't: the list is then left alone, as before).
    fn openvr_for_monado(&self) -> Option<PathBuf> {
        let x = PathBuf::from(&self.xrizer_path);
        if self.use_xrizer && is_xrizer(&x) {
            return Some(x);
        }
        let setup = self.proton_vr_setup();
        setup.join("bin/linux64/vrclient.so").is_file().then_some(setup)
    }

    /// What DriverKit may have put first in OpenVR's runtime list (to know it's still ours when putting it back).
    fn openvr_ours(&self) -> [PathBuf; 2] {
        [PathBuf::from(&self.xrizer_path), self.proton_vr_setup()]
    }
}

/*
 * Steam detection.
 */

/// Library folders listed in Steam's steamapps/libraryfolders.vdf ("path" entries), plus the install itself.
fn steam_libraries(root: &Path) -> Vec<PathBuf> {
    let mut libs = vec![root.to_path_buf()];
    let vdf = fs::read_to_string(root.join("steamapps/libraryfolders.vdf")).unwrap_or_default();
    for line in vdf.lines() {
        let t = line.trim();
        if let Some(rest) = t.strip_prefix("\"path\"") {
            let p = rest.trim().trim_matches('"').replace("\\\\", "\\");
            let p = PathBuf::from(p);
            if !libs.contains(&p) {
                libs.push(p);
            }
        }
    }
    libs
}

#[cfg(target_os = "linux")]
/// Find Steam's install folder (native, ~/.steam link, Flatpak) and the SteamVR install in any of its libraries.
fn detect_steam() -> (Option<PathBuf>, Option<PathBuf>, String) {
    let home = PathBuf::from(std::env::var("HOME").unwrap_or_default());
    let candidates = [
        home.join(".local/share/Steam"),
        home.join(".steam/steam"),
        home.join(".steam/root"),
        home.join(".steam/debian-installation"),
        home.join(".var/app/com.valvesoftware.Steam/.local/share/Steam"),
        home.join(".var/app/com.valvesoftware.Steam/data/Steam"),
        home.join("snap/steam/common/.local/share/Steam"),
        PathBuf::from("/usr/share/steam"),
    ];
    let mut tried = Vec::new();
    for c in candidates.iter() {
        let real = fs::canonicalize(c).unwrap_or_else(|_| c.clone());
        tried.push(c.display().to_string());
        if !real.join("steamapps").is_dir() {
            continue;
        }
        for lib in steam_libraries(&real) {
            let vr = lib.join("steamapps/common/SteamVR");
            if vr.join("bin/vrstartup.sh").exists() {
                let note = format!("Steam at {}, SteamVR in library {}", real.display(), lib.display());
                return (Some(real), Some(vr), note);
            }
        }
        let note = format!("Steam at {}, but SteamVR isn't installed in any of its libraries", real.display());
        return (Some(real), None, note);
    }
    (None, None, format!("Steam not found (looked in {})", tried.join(", ")))
}

/*
 * Status (polled in a background thread).
 */

#[derive(Default, Clone)]
struct Status {
    headset: bool,
    left: Option<bool>,  // None: not paired
    right: Option<bool>,
    steamvr: bool,
    service: bool,
    /// The controllers' charge in percent, left and right (battery.rs).
    battery: [Option<u8>; 2],
}

#[cfg(target_os = "linux")]
fn usb_present(vid: &str, pid: &str) -> bool {
    let Ok(dir) = fs::read_dir("/sys/bus/usb/devices") else { return false };
    dir.flatten().any(|e| {
        let p = e.path();
        let v = fs::read_to_string(p.join("idVendor")).unwrap_or_default();
        let d = fs::read_to_string(p.join("idProduct")).unwrap_or_default();
        v.trim().eq_ignore_ascii_case(vid) && d.trim().eq_ignore_ascii_case(pid)
    })
}

/// What to say when monado-service starts without both Sense controllers connected (a user's 2026-11-28 run had
/// neither, and WayVR then has no input); None when both are, or when Bluetooth's state isn't known.
fn controllers_warning(left: Option<bool>, right: Option<bool>) -> Option<String> {
    let which = match (left, right) {
        (Some(false), Some(false)) => "The Sense controllers aren't",
        (Some(false), _) => "The left Sense controller isn't",
        (_, Some(false)) => "The right Sense controller isn't",
        _ => return None,
    };
    Some(format!("{which} connected: press the PS button."))
}

/// What bluetoothctl says, or None when it doesn't answer within 3 s: without a Bluetooth service it waits forever
/// (GitHub issue 6).
fn bluetoothctl(args: &[&str]) -> Option<String> {
    let out = Command::new("timeout").args(["-k", "1", "3", "bluetoothctl"]).args(args).stdin(Stdio::null()).output().ok()?;
    match out.status.code() {
        Some(c) if c < 124 => Some(String::from_utf8_lossy(&out.stdout).into_owned()),
        _ => None,
    }
}

/// Whether the PC has a Bluetooth adapter (@dir: /sys/class/bluetooth).
fn bt_adapter(dir: &Path) -> bool {
    std::fs::read_dir(dir).is_ok_and(|d| d.flatten().any(|e| e.file_name().to_string_lossy().starts_with("hci")))
}

/// The paired Sense controllers: address, name, and whether they're connected. None if @p ctl (bluetoothctl) doesn't answer.
fn sense_controllers(ctl: &dyn Fn(&[&str]) -> Option<String>) -> Option<Vec<(String, String, bool)>> {
    let mut found = vec![];
    for line in ctl(&["devices"])?.lines() {
        // "Device AA:BB:CC:DD:EE:FF PlayStation VR2 Sense Controller (L)"
        let mut parts = line.splitn(3, ' ');
        let (Some(_), Some(mac), Some(name)) = (parts.next(), parts.next(), parts.next()) else { continue };
        if !name.contains("Sense Controller") {
            continue;
        }
        found.push((mac.to_string(), name.to_string(), ctl(&["info", mac])?.contains("Connected: yes")));
    }
    Some(found)
}

#[cfg(target_os = "linux")]
fn bt_controllers() -> (Option<bool>, Option<bool>) {
    if !bt_adapter(Path::new("/sys/class/bluetooth")) {
        return (None, None);
    }
    let found = sense_controllers(&bluetoothctl).unwrap_or_default();
    let of = |side: &str| found.iter().filter(|(_, name, _)| name.contains(side)).map(|(.., on)| *on).next_back();
    (of("(L)"), of("(R)"))
}

/// Disconnects the Sense controllers that are on, which turns them off: new udev rules only count from when a controller
/// connects, and it has no off switch (GitHub issue 11). Nothing else on Bluetooth is touched. Says what's left to do.
fn turn_controllers_off(ctl: &dyn Fn(&[&str]) -> Option<String>, patience: Duration) -> &'static str {
    const BY_HAND: &str = "If the controllers are on, turn Bluetooth off and on, then press PS on each.";
    let Some(found) = sense_controllers(ctl) else { return BY_HAND };
    let on: Vec<_> = found.iter().filter(|(.., on)| *on).collect();
    for (mac, ..) in &on {
        ctl(&["disconnect", mac]);
    }
    let end = Instant::now() + patience;
    for (mac, ..) in &on {
        while !ctl(&["info", mac]).is_some_and(|i| i.contains("Connected: no")) {
            if Instant::now() >= end {
                return BY_HAND;
            }
            thread::sleep(Duration::from_millis(200));
        }
    }
    if on.is_empty() {
        "Press PS on each controller to turn it on."
    } else {
        "The controllers were turned off, so the rules count for them: press PS on each to turn it on again."
    }
}

/// SteamVR's chaperone file without a room drawn in Room Setup in the saved-room universe (5022): Some(new text),
/// or None if there is none (the driver's default square, marked monado_rectangle, and other universes are kept).
fn without_drawn_room(text: &str) -> Result<Option<String>, String> {
    let mut doc: serde_json::Value = serde_json::from_str(text).map_err(|e| e.to_string())?;
    let universes = doc.get_mut("universes").and_then(|u| u.as_array_mut()).ok_or("no universes")?;
    let before = universes.len();
    universes.retain(|u| {
        let id = match &u["universeID"] {
            serde_json::Value::String(s) => s.clone(),
            other => other.to_string(),
        };
        !(id == "5022" && u.get("monado_rectangle").is_none() && has_drawn_room(u))
    });
    if universes.len() == before {
        return Ok(None);
    }
    serde_json::to_string_pretty(&doc).map(Some).map_err(|e| e.to_string())
}

/// As the driver's has_drawn_room (ovrn_room.cpp): walls, or a play area with a size.
fn has_drawn_room(u: &serde_json::Value) -> bool {
    if u["collision_bounds"].as_array().is_some_and(|b| !b.is_empty()) {
        return true;
    }
    match u["play_area"].as_array() {
        Some(a) if a.len() == 2 => a.iter().all(|x| x.as_f64().is_some_and(|v| v > 0.0)),
        _ => false,
    }
}

#[cfg(test)]
mod compile_tests {
    use super::*;

    /// Tests that read or change HOME take turns.
    static HOME_LOCK: Mutex<()> = Mutex::new(());

    #[cfg(target_os = "linux")]
    /// The full development build links GStreamer and others Steam's runtime lacks; the container build bundles what
    /// it needs (only where both builds exist, i.e. on the development machine).
    #[test]
    fn container_check_on_real_builds() {
        let _turn = HOME_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let home = std::env::var("HOME").unwrap_or_default();
        let full = Path::new(&home).join("Documents/Claude/Monado/trial/build/steamvr-monado-psvr2");
        let slim = Path::new(&home).join("Documents/Claude/Monado/trial/build-steamvr/steamvr-monado-psvr2");
        if !full.exists() || !slim.exists() || sniper_libs().is_empty() {
            return;
        }
        let m = container_problems(&full).unwrap();
        assert!(m.iter().any(|n| n.starts_with("libgstapp")), "full build: {m:?}");
        assert_eq!(container_problems(&slim).unwrap(), Vec::<String>::new());
        // The same build through a path with ".." in it.
        let via_kit = Path::new(&home).join("Documents/Claude/Monado/psvr2-test/../trial/build-steamvr/steamvr-monado-psvr2");
        assert_eq!(container_problems(&via_kit).unwrap(), Vec::<String>::new());
    }

    #[cfg(target_os = "linux")]
    /// The runtime in a second library, in a folder with a space; the newest version wins over the first library's.
    #[test]
    fn sniper_in_another_library() {
        let t = std::env::temp_dir().join(format!("driverkit-sniper-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&t);
        let (a, b) = (t.join("Steam"), t.join("My Games/Lib"));
        fs::create_dir_all(a.join("steamapps")).unwrap();
        let platform = |l: &Path, v: &str| l.join("steamapps/common/SteamLinuxRuntime_sniper").join(format!("sniper_platform_{v}"));
        fs::create_dir_all(platform(&b, "3.0.20261110.9").join("files")).unwrap();
        fs::write(a.join("steamapps/libraryfolders.vdf"), format!("\"path\"\t\t\"{}\"\n", b.display())).unwrap();
        let libs = steam_libraries(&a);
        assert_eq!(sniper_platforms(&libs), vec![platform(&b, "3.0.20261110.9")]);
        fs::create_dir_all(platform(&a, "3.0.20261110.10").join("files")).unwrap();
        assert_eq!(sniper_platforms(&libs).last(), Some(&platform(&a, "3.0.20261110.10")));
        assert!(sniper_platforms(&[]).is_empty());
        let _ = fs::remove_dir_all(&t);
    }

    /// Monado's hand tracking switch must not show SteamVR's description.
    #[test]
    fn hand_tracking_descriptions_differ() {
        let all = default_settings();
        let help = |t: Target| all.iter().find(|s| s.key == "PSVR2_HAND_TRACKING" && s.target == t).map(|s| s.help.clone()).unwrap();
        assert!(help(Target::SteamVR).contains("while a Sense controller is off"));
        let m = help(Target::Monado);
        assert!(!m.contains("SteamVR") && m.contains("pinch to click") && m.contains("fist to grab"));
        // A new user gets hand tracking in SteamVR, compiled in and on; OpenXR's stays off.
        let on = |t: Target| all.iter().find(|s| s.key == "PSVR2_HAND_TRACKING" && s.target == t).unwrap().enabled;
        assert!(on(Target::SteamVR) && !on(Target::Monado));
        assert!(Config::default().compile_hand_tracking);
    }

    #[cfg(target_os = "linux")]
    /// Xrizer wherever it was put (a package, Envision's build, a cargo build, Nix, the runtime list), never SteamVR's or
    /// OpenComposite's library of the same name; Steam libraries aren't searched.
    #[test]
    fn xrizer_found_where_users_put_it() {
        let dir = std::env::temp_dir().join(format!("dk-xrizer-{}", std::process::id()));
        let lib = |p: &Path| {
            fs::create_dir_all(p.join("bin/linux64")).unwrap();
            fs::write(p.join("bin/linux64/vrclient.so"), "").unwrap();
        };
        let case = |name: &str| {
            let root = dir.join(name);
            let _ = fs::remove_dir_all(&root);
            let (home, sys) = (root.join("home"), root.join("sys"));
            fs::create_dir_all(&home).unwrap();
            fs::create_dir_all(&sys).unwrap();
            (home.clone(), sys.clone(), home.join(".config/openvr/openvrpaths.vrpath"))
        };
        // SteamVR and OpenComposite only: none.
        let (home, sys, vrpath) = case("none");
        lib(&home.join(".local/share/Steam/steamapps/common/SteamVR"));
        lib(&home.join(".local/share/OpenComposite"));
        assert_eq!(detect_xrizer_from(&home, &vrpath, &sys), None);
        // Each place on its own.
        for (name, at_home, path) in [
            ("opt", false, "opt/xrizer"),
            ("usrlib", false, "usr/lib/xrizer"),
            ("local", true, ".local/share/xrizer"),
            ("cargo", true, "code/xrizer/target/release"),
            ("cargo-debug", true, "xrizer/target/debug"),
            ("release-zip", true, "Downloads/xrizer-release"),
            ("games", true, "Games/VR/xrizer"),
            ("envision", true, ".local/share/envision/3b1f-profile/xrizer"),
            ("renamed", true, "vr/xrizer-0.3"),
            ("nix", false, "nix/store/abc123-xrizer-0.3/lib/xrizer"),
        ] {
            let (home, sys, vrpath) = case(name);
            let p = if at_home { home.join(path) } else { sys.join(path) };
            lib(&p);
            assert_eq!(detect_xrizer_from(&home, &vrpath, &sys), Some(p), "{name}");
        }
        // Named in OpenVR's runtime list, outside every usual place.
        let (home, sys, vrpath) = case("listed");
        let p = dir.join("listed/elsewhere/xrizer-build");
        lib(&p);
        fs::create_dir_all(vrpath.parent().unwrap()).unwrap();
        fs::write(&vrpath, format!("{{\"runtime\":[\"{}\"],\"version\":1}}", p.display())).unwrap();
        assert_eq!(detect_xrizer_from(&home, &vrpath, &sys), Some(p));
        let _ = fs::remove_dir_all(&dir);
    }

    /// Use Xrizer: Xrizer first in OpenVR's runtime list while Monado runs, SteamVR kept after it; the list put back as
    /// it was (or no list, if there was none); left alone if SteamVR registered itself again meanwhile.
    #[test]
    fn xrizer_runtime_while_monado_runs() {
        let dir = std::env::temp_dir().join(format!("dk-openvr-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let (vrpath, saved) = (dir.join("openvr/openvrpaths.vrpath"), dir.join("dk/openvrpaths.before-monado"));
        let xrizer = dir.join("opt/xrizer");
        fs::create_dir_all(vrpath.parent().unwrap()).unwrap();
        let steam = "{\n\t\"config\": [\"/home/u/.local/share/Steam/config\"],\n\t\"external_drivers\": [\"/k/build/steamvr-monado-psvr2\"],\n\t\"jsonid\": \"vrpathreg\",\n\t\"runtime\": [\"/home/u/.local/share/Steam/steamapps/common/SteamVR\"],\n\t\"version\": 1\n}\n";
        fs::write(&vrpath, steam).unwrap();
        let read = || serde_json::from_str::<serde_json::Value>(&fs::read_to_string(&vrpath).unwrap()).unwrap();
        openvr_take(&vrpath, &saved, &xrizer).unwrap();
        let v = read();
        assert_eq!(v["runtime"][0], xrizer.to_string_lossy().to_string());
        assert_eq!(v["runtime"][1], "/home/u/.local/share/Steam/steamapps/common/SteamVR");
        assert_eq!(v["external_drivers"][0], "/k/build/steamvr-monado-psvr2");
        openvr_take(&vrpath, &saved, &xrizer).unwrap(); // started again: Xrizer once, the first list kept
        assert_eq!(read()["runtime"].as_array().unwrap().len(), 2);
        assert_eq!(openvr_give_back(&vrpath, &saved, &[&xrizer]), Ok(true));
        assert_eq!(fs::read_to_string(&vrpath).unwrap(), steam);
        assert!(!saved.exists());
        assert_eq!(openvr_give_back(&vrpath, &saved, &[&xrizer]), Ok(false));
        // SteamVR registered itself again meanwhile: left as it is.
        openvr_take(&vrpath, &saved, &xrizer).unwrap();
        fs::write(&vrpath, steam).unwrap();
        assert_eq!(openvr_give_back(&vrpath, &saved, &[&xrizer]), Ok(false));
        assert_eq!(fs::read_to_string(&vrpath).unwrap(), steam);
        // No list at all before: none after.
        fs::remove_file(&vrpath).unwrap();
        openvr_take(&vrpath, &saved, &xrizer).unwrap();
        assert_eq!(read()["runtime"][0], xrizer.to_string_lossy().to_string());
        assert_eq!(openvr_give_back(&vrpath, &saved, &[&xrizer]), Ok(true));
        assert!(!vrpath.exists());
        let _ = fs::remove_dir_all(&dir);
    }

    /// Use Xrizer off: the Proton VR setup first in OpenVR's runtime list while Monado runs (if the build has it), Xrizer
    /// with Use Xrizer; a switch between them while Monado runs keeps the list from before Monado, put back by either.
    #[test]
    fn proton_vr_setup_runtime_while_monado_runs() {
        let dir = std::env::temp_dir().join(format!("dk-proton-vr-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let (vrpath, saved) = (dir.join("openvr/openvrpaths.vrpath"), dir.join("dk/openvrpaths.before-monado"));
        let lib = |d: &Path| {
            fs::create_dir_all(d.join("bin/linux64")).unwrap();
            fs::write(d.join("bin/linux64/vrclient.so"), b"").unwrap();
        };
        let mut cfg = Config { monado_build: dir.join("build").to_string_lossy().into(), ..Default::default() };
        let setup = cfg.proton_vr_setup();
        assert_eq!(setup, dir.join("build/proton-vr-setup"));
        // A build from before the Proton VR setup: nothing, the list is left alone.
        assert_eq!(cfg.openvr_for_monado(), None);
        lib(&setup);
        assert_eq!(cfg.openvr_for_monado(), Some(setup.clone()));
        // Use Xrizer wins, but only with Xrizer there.
        let xrizer = dir.join("opt/xrizer");
        cfg.xrizer_path = xrizer.to_string_lossy().into();
        cfg.use_xrizer = true;
        assert_eq!(cfg.openvr_for_monado(), Some(setup.clone()));
        lib(&xrizer);
        assert_eq!(cfg.openvr_for_monado(), Some(xrizer.clone()));
        cfg.use_xrizer = false;
        assert_eq!(cfg.openvr_for_monado(), Some(setup.clone()));

        fs::create_dir_all(vrpath.parent().unwrap()).unwrap();
        let steam = "{\n\t\"jsonid\": \"vrpathreg\",\n\t\"runtime\": [\"/home/u/.local/share/Steam/steamapps/common/SteamVR\"],\n\t\"version\": 1\n}\n";
        fs::write(&vrpath, steam).unwrap();
        let ours = cfg.openvr_ours();
        let ours = [ours[0].as_path(), ours[1].as_path()];
        let first = || {
            serde_json::from_str::<serde_json::Value>(&fs::read_to_string(&vrpath).unwrap()).unwrap()["runtime"][0]
                .as_str()
                .unwrap()
                .to_string()
        };
        openvr_take(&vrpath, &saved, &setup).unwrap();
        assert_eq!(first(), setup.to_string_lossy());
        assert_eq!(openvr_give_back(&vrpath, &saved, &ours), Ok(true));
        assert_eq!(fs::read_to_string(&vrpath).unwrap(), steam);
        // Use Xrizer checked while Monado runs (give back, take Xrizer) and unchecked again: SteamVR's list at the end.
        openvr_take(&vrpath, &saved, &setup).unwrap();
        assert_eq!(openvr_give_back(&vrpath, &saved, &ours), Ok(true));
        openvr_take(&vrpath, &saved, &xrizer).unwrap();
        assert_eq!(first(), xrizer.to_string_lossy());
        assert_eq!(openvr_give_back(&vrpath, &saved, &ours), Ok(true));
        openvr_take(&vrpath, &saved, &setup).unwrap();
        assert_eq!(openvr_give_back(&vrpath, &saved, &ours), Ok(true));
        assert_eq!(fs::read_to_string(&vrpath).unwrap(), steam);
        // Taken twice without giving back (a second start): the list from before Monado is still what comes back.
        openvr_take(&vrpath, &saved, &setup).unwrap();
        openvr_take(&vrpath, &saved, &xrizer).unwrap();
        assert_eq!(openvr_give_back(&vrpath, &saved, &ours), Ok(true));
        assert_eq!(fs::read_to_string(&vrpath).unwrap(), steam);
        // An empty Xrizer path never counts as ours.
        openvr_take(&vrpath, &saved, &setup).unwrap();
        fs::write(&vrpath, "{\"runtime\":[\"\"],\"version\":1}\n").unwrap();
        assert_eq!(openvr_give_back(&vrpath, &saved, &[Path::new(""), Path::new("/nowhere")]), Ok(false));
        let _ = fs::remove_dir_all(&dir);
    }

    #[cfg(target_os = "linux")]
    /// monado-service's turn as the active OpenXR runtime: SteamVR's link, a file, or none before; put back unless
    /// changed meanwhile; a second start keeps the first state.
    #[test]
    fn openxr_runtime_while_monado_runs() {
        let dir = std::env::temp_dir().join(format!("dk-openxr-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let (active, saved) = (dir.join("openxr/1/active_runtime.json"), dir.join("dk/active_runtime.before-monado"));
        let (monado, steamvr) = (dir.join("build/openxr_monado-dev.json"), dir.join("SteamVR/steamxr_linux64.json"));
        fs::create_dir_all(active.parent().unwrap()).unwrap();
        let link = |p: &Path| fs::read_link(p).ok();
        // SteamVR's link, as SteamVR sets it.
        std::os::unix::fs::symlink(&steamvr, &active).unwrap();
        openxr_take(&active, &saved, &monado).unwrap();
        assert_eq!(link(&active), Some(monado.clone()));
        openxr_take(&active, &saved, &monado).unwrap(); // started again: keeps what was there first
        assert_eq!(openxr_give_back(&active, &saved, &monado), Ok(true));
        assert_eq!(link(&active), Some(steamvr.clone()));
        assert!(!saved.exists());
        assert_eq!(openxr_give_back(&active, &saved, &monado), Ok(false)); // nothing kept: nothing done
        // A plain file.
        fs::remove_file(&active).unwrap();
        fs::write(&active, "{\"runtime\":{}}\n").unwrap();
        openxr_take(&active, &saved, &monado).unwrap();
        assert_eq!(openxr_give_back(&active, &saved, &monado), Ok(true));
        assert_eq!((link(&active), fs::read_to_string(&active).unwrap()), (None, "{\"runtime\":{}}\n".to_string()));
        // None at all.
        fs::remove_file(&active).unwrap();
        openxr_take(&active, &saved, &monado).unwrap();
        assert_eq!(openxr_give_back(&active, &saved, &monado), Ok(true));
        assert!(fs::symlink_metadata(&active).is_err());
        // Changed meanwhile (SteamVR set itself again): left as it is.
        std::os::unix::fs::symlink(&steamvr, &active).unwrap();
        openxr_take(&active, &saved, &monado).unwrap();
        fs::remove_file(&active).unwrap();
        std::os::unix::fs::symlink(dir.join("other.json"), &active).unwrap();
        assert_eq!(openxr_give_back(&active, &saved, &monado), Ok(false));
        assert_eq!(link(&active), Some(dir.join("other.json")));
        assert!(!saved.exists());
        let _ = fs::remove_dir_all(&dir);
    }

    /// The controller tracking switches are for testing, not in the settings: nothing is sent, the drivers' defaults
    /// (all on) apply, and DriverKit's settings file for the SteamVR driver doesn't hold them either.
    #[test]
    fn controller_switches_are_not_user_settings() {
        const KEYS: [&str; 6] = [
            "T_CONSTELLATION_JOINT",
            "T_CONSTELLATION_FOUR_LIGHT_RELOCK",
            "T_CONSTELLATION_FIT_BY_ANGLE",
            "T_CONSTELLATION_FAR_FEW_LIGHT",
            "T_LED_SYNC_STAY_LIT",
            "PSSENSE_HIDDEN_HAND",
        ];
        let c = Config::default();
        assert!(!default_settings().iter().any(|s| KEYS.contains(&s.key.as_str())));
        assert!(!c.settings.iter().any(|s| s.label.starts_with("Controller:")));
        for target in [Target::SteamVR, Target::Monado] {
            assert!(!c.env(target).iter().any(|(k, _)| KEYS.contains(&k.as_str())));
        }
    }

    /// The tuning options (head position filter, LED detector, Basalt, SteamVR plugin internals) aren't user settings:
    /// nothing is sent, so the drivers' defaults apply (the same as DriverKit's were).
    #[test]
    fn tuning_options_are_not_user_settings() {
        const KEYS: [&str; 13] = [
            "PSVR2_ACCEL_FUSION",
            "PSVR2_SMOOTH_CORRECTION_MS",
            "PSVR2_POSE_BLEND_MS",
            "PSVR2_GRAVITY_PAUSE_DEG",
            "PSVR2_GYRO_BIAS_TAU",
            "PSVR2_SLAM_CARRY",
            "PSVR2_SONY_LD_CONFIG",
            "PSVR2_BASALT",
            "VIT_SYSTEM_LIBRARY_PATH",
            "BASALT",
            "OVRN_DISTORTION_MESH_RES",
            "OVRN_POSE_MODEL",
            "OVRN_SONY_PROPS",
        ];
        let c = Config::default();
        assert!(!default_settings().iter().any(|s| KEYS.contains(&s.key.as_str())));
        for target in [Target::SteamVR, Target::Monado] {
            assert!(!c.env(target).iter().any(|(k, _)| KEYS.contains(&k.as_str())));
        }
    }

    /// One refresh rate and one render size, the same for SteamVR and Monado, and not in the settings list any more.
    #[test]
    fn headset_modes_go_to_both_runtimes() {
        let mut c = Config::default();
        let get = |c: &Config, t, key: &str| {
            let all: Vec<_> = c.env(t).into_iter().filter(|(k, _)| k == key).map(|(_, v)| v).collect();
            assert_eq!(all.len(), 1, "{key} once");
            all[0].clone()
        };
        for (hz, scale) in [("89.91", 140), ("119.88", 100), ("119.88", 50), ("89.91", 200)] {
            (c.refresh_hz, c.render_scale) = (hz.into(), scale);
            for t in [Target::SteamVR, Target::Monado] {
                assert_eq!(get(&c, t, "PSVR2_REFRESH_HZ"), hz);
                assert_eq!(get(&c, t, "XRT_COMPOSITOR_SCALE_PERCENTAGE"), scale.to_string());
            }
        }
        assert!(!default_settings().iter().any(|s| ["PSVR2_REFRESH_HZ", "XRT_COMPOSITOR_SCALE_PERCENTAGE", "OXR_VIEWPORT_SCALE_PERCENTAGE"].contains(&s.key.as_str())));
        assert_eq!((Config::default().refresh_hz.as_str(), Config::default().render_scale), ("89.91", 100));
        assert_eq!((render_size(100), render_size(140), render_size(50), render_size(200)), ((2000, 2040), (2800, 2856), (1000, 1020), (4000, 4080)));
    }

    #[cfg(target_os = "linux")]
    /// A new render size for the running monado-service: the option monado-ctl gets, and what's said when the driver is
    /// older than it, the service refuses, or isn't reached (asked again while it starts).
    #[test]
    fn render_size_to_the_running_monado() {
        use std::os::unix::fs::PermissionsExt;
        let dir = std::env::temp_dir().join(format!("dk-scale-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let ctl = |name: &str, body: &str| {
            let p = dir.join(name);
            fs::write(&p, format!("#!/bin/sh\n{body}\n")).unwrap();
            fs::set_permissions(&p, fs::Permissions::from_mode(0o755)).unwrap();
            p
        };
        let got = dir.join("got");
        let ok = ctl("ok", &format!("echo \"$@\" > '{}'", got.display()));
        assert_eq!(send_render_scale(&ok, 70, 1), Ok(()));
        assert_eq!(fs::read_to_string(&got).unwrap().trim(), "--render-scale 70");
        let old = send_render_scale(&ctl("old", "echo 'Option `\\x0 unknown.' >&2; exit 1"), 70, 3).unwrap_err();
        assert!(old.contains("Restart Monado") && old.contains("compile the driver again"), "{old}");
        let refused = send_render_scale(&ctl("refused", "echo 'Failed to set the render scale (-29).' >&2; exit 1"), 70, 3).unwrap_err();
        assert_eq!(refused, "Restart Monado to use the new render size.");
        // Not reached at first (it is starting), then it is.
        let n = dir.join("n");
        let late = ctl("late", &format!("echo x >> '{0}'; [ $(wc -l < '{0}') -ge 3 ] || exit 255", n.display()));
        assert_eq!(send_render_scale(&late, 70, 5), Ok(()));
        assert_eq!(fs::read_to_string(&n).unwrap().lines().count(), 3);
        assert!(send_render_scale(&ctl("never", "exit 255"), 70, 2).is_err());
        assert!(send_render_scale(&dir.join("missing"), 70, 2).unwrap_err().contains("monado-ctl"));
        let _ = fs::remove_dir_all(&dir);
    }

    /// The controls themselves, with a mouse: opening the list and picking a rate, dragging the slider end to end.
    #[test]
    fn mode_controls_with_a_mouse() {
        let ctx = egui::Context::default();
        theme::install(&ctx);
        let (mut hz, mut scale) = ("89.91".to_string(), 100u32);
        let mut t = 0.0;
        let mut frame = |events: Vec<egui::Event>, hz: &mut String, scale: &mut u32| {
            t += 0.1;
            let input = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, egui::vec2(1200.0, 800.0))),
                time: Some(t),
                events,
                ..Default::default()
            };
            let mut out = None;
            let _ = theme::run_ui(&ctx, input, |ui| out = Some(mode_controls(ui, hz, scale)));
            out.unwrap()
        };
        let button = |pos, pressed| egui::Event::PointerButton { pos, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() };
        for _ in 0..3 {
            assert!(!frame(vec![], &mut hz, &mut scale).picked, "nothing done, nothing to save");
        }
        // Click the list open, then the second rate under it.
        let list = frame(vec![], &mut hz, &mut scale).refresh;
        let mut click = |pos: egui::Pos2, hz: &mut String, scale: &mut u32| {
            let mut picked = frame(vec![egui::Event::PointerMoved(pos)], hz, scale).picked;
            picked |= frame(vec![button(pos, true)], hz, scale).picked;
            picked |= frame(vec![button(pos, false)], hz, scale).picked;
            for _ in 0..3 {
                picked |= frame(vec![], hz, scale).picked;
            }
            picked
        };
        assert!(!click(list.center(), &mut hz, &mut scale));
        let mut y = list.bottom() + 4.0;
        while hz == "89.91" && y < list.bottom() + 120.0 {
            if !click(egui::pos2(list.left() + 20.0, y), &mut hz, &mut scale) {
                click(list.center(), &mut hz, &mut scale); // it closed: open it again
            }
            y += 8.0;
        }
        assert_eq!((hz.as_str(), scale), ("119.88", 100));
        // Drag the slider to its right end, then past its left end: saved once each, when let go.
        let bar = frame(vec![], &mut hz, &mut scale).size;
        let at = |x: f32| egui::pos2(x, bar.center().y);
        for (to, want) in [(bar.left() + 320.0, 200), (bar.left() - 200.0, 50)] {
            let from = if want == 200 { bar.left() + 110.0 } else { bar.left() + 312.0 };
            let mut saves = 0;
            for e in [egui::Event::PointerMoved(at(from)), button(at(from), true)] {
                saves += u32::from(frame(vec![e], &mut hz, &mut scale).picked);
            }
            for i in 1..=10 {
                saves += u32::from(frame(vec![egui::Event::PointerMoved(at(from + (to - from) * i as f32 / 10.0))], &mut hz, &mut scale).picked);
                assert!(scale % 5 == 0 && RENDER_SCALE.contains(&scale), "{scale}");
            }
            assert_eq!(saves, 0, "not while dragging");
            saves += u32::from(frame(vec![button(at(to), false)], &mut hz, &mut scale).picked);
            saves += u32::from(frame(vec![], &mut hz, &mut scale).picked);
            assert_eq!((scale, saves), (want, 1));
        }
        assert_eq!(hz, "119.88");
    }

    /// The modes of a configuration saved before they were one: what SteamVR used goes on.
    #[test]
    fn old_modes_are_kept() {
        let old = |sv_hz: &str, mo_hz: &str, scale: &str| {
            vec![
                value("PSVR2_REFRESH_HZ", "", "", sv_hz, true).steamvr(),
                value("PSVR2_REFRESH_HZ", "", "", mo_hz, true).monado(),
                value("XRT_COMPOSITOR_SCALE_PERCENTAGE", "", "", scale, true).steamvr(),
                value("OXR_VIEWPORT_SCALE_PERCENTAGE", "", "", "100", true).monado(),
            ]
        };
        assert_eq!(old_headset_modes(9, &old("89.91", "89.91", "100")), ("89.91".into(), 100)); // picked: kept
        assert_eq!(old_headset_modes(9, &old("119.88", "89.91", "140")), ("119.88".into(), 140));
        assert_eq!(old_headset_modes(9, &old("89.91", "119.88", "170")), ("119.88".into(), 170));
        assert_eq!(old_headset_modes(9, &old("90", "x", "900")), ("89.91".into(), 200));
        assert_eq!(old_headset_modes(9, &old("", "", "")), ("89.91".into(), 140));
        assert_eq!(old_headset_modes(7, &old("89.91", "89.91", "100")).1, 140); // that version's default
        assert_eq!(old_headset_modes(4, &old("89.91", "89.91", "170")).1, 140);
        assert_eq!(old_headset_modes(9, &[]), ("89.91".into(), 140));
        let mut off = old("119.88", "89.91", "100");
        off.iter_mut().for_each(|s| s.enabled = false); // off was the driver's default
        assert_eq!(old_headset_modes(9, &off), ("89.91".into(), 140));
    }

    /// For a SteamVR started from Steam: the driver's kept settings and SteamVR's own refresh rate, nothing else touched.
    #[test]
    fn modes_for_a_start_from_steam() {
        let dir = std::env::temp_dir().join(format!("dk-modes-{}", std::process::id()));
        let (kept, vr) = (dir.join("new/driver-settings.env"), dir.join("steamvr.vrsettings"));
        fs::create_dir_all(&dir).unwrap();
        let mut c = Config { refresh_hz: "119.88".into(), render_scale: 100, ..Config::default() };
        write_kept_modes(&kept, &c).unwrap(); // none yet
        assert_eq!(fs::read_to_string(&kept).unwrap(), "PSVR2_REFRESH_HZ=119.88\nXRT_COMPOSITOR_SCALE_PERCENTAGE=100\n");
        fs::write(&kept, "# a comment, PSVR2_REFRESH_HZ=1\nPSVR2_LOG=info\nPSVR2_REFRESH_HZ=89.91\nXRT_COMPOSITOR_SCALE_PERCENTAGE=140\nXRT_LOG=info\n").unwrap();
        c.render_scale = 75;
        write_kept_modes(&kept, &c).unwrap();
        assert_eq!(
            fs::read_to_string(&kept).unwrap(),
            "# a comment, PSVR2_REFRESH_HZ=1\nPSVR2_LOG=info\nXRT_LOG=info\nPSVR2_REFRESH_HZ=119.88\nXRT_COMPOSITOR_SCALE_PERCENTAGE=75\n"
        );
        let game = r#""steam.app.1":{"resolutionScale":72}"#;
        for before in ["{}".to_string(), r#"{"supersampleScale":1.04,"supersampleManualOverride":true,"preferredRefreshRate":89.91,"x":1}"#.into()] {
            fs::write(&vr, format!(r#"{{"camera":{{"roomViewStyle":2}},{game},"steamvr":{before}}}"#)).unwrap();
            set_steamvr_modes(&vr, "119.88").unwrap();
            let v: serde_json::Value = serde_json::from_str(&fs::read_to_string(&vr).unwrap()).unwrap();
            let sv = &v["steamvr"];
            assert_eq!((&sv["preferredRefreshRate"], &sv["supersampleManualOverride"], &sv["supersampleScale"]), (&119.88.into(), &true.into(), &1.0.into()));
            assert_eq!((&v["steam.app.1"]["resolutionScale"], &v["camera"]["roomViewStyle"]), (&72.into(), &2.into()));
        }
        // As it should be already: the file isn't touched.
        let right = r#"{"steamvr":{"preferredRefreshRate":89.91000366210938,"supersampleManualOverride":true}}"#;
        fs::write(&vr, right).unwrap();
        set_steamvr_modes(&vr, "89.91").unwrap();
        assert_eq!(fs::read_to_string(&vr).unwrap(), right);
        fs::write(&vr, "not json").unwrap();
        assert!(set_steamvr_modes(&vr, "89.91").is_err());
        assert_eq!(fs::read_to_string(&vr).unwrap(), "not json");
        let _ = fs::remove_dir_all(&dir);
    }

    /// Monado's camera passthrough is a switch of its own, off until turned on (on Windows on until turned off), and not
    /// SteamVR's.
    #[test]
    fn passthrough_is_behind_a_toggle() {
        let all = default_settings();
        let found: Vec<_> = all.iter().filter(|s| s.key == "PSVR2_PASSTHROUGH").collect();
        assert_eq!(found.len(), 1);
        assert!(found[0].target == Target::Monado && found[0].enabled == cfg!(any(windows, target_os = "macos")));
        let mut c = Config { settings: all.clone(), ..Config::default() };
        let env = |c: &Config, t| c.env(t).into_iter().find(|(k, _)| k == "PSVR2_PASSTHROUGH").map(|(_, v)| v);
        for s in c.settings.iter_mut().filter(|s| s.key == "PSVR2_PASSTHROUGH") {
            s.enabled = false;
        }
        // Said, not left out: monado-service on Windows has it on by itself.
        assert_eq!(env(&c, Target::Monado).as_deref(), Some("0"));
        for s in c.settings.iter_mut().filter(|s| s.key == "PSVR2_PASSTHROUGH") {
            s.enabled = true;
        }
        assert_eq!(env(&c, Target::Monado).as_deref(), Some("1"));
        assert_eq!(env(&c, Target::SteamVR), None);
    }

    /// The sky is a dropdown right after the passthrough switch: the lake by default, every choice one the driver has.
    #[test]
    fn sky_choices() {
        let all = default_settings();
        let at = |k: &str| all.iter().position(|s| s.key == k).unwrap();
        assert_eq!(at("PSVR2_SKYBOX"), at("PSVR2_PASSTHROUGH") + 1);
        let names: Vec<_> = choices("PSVR2_SKYBOX").unwrap().iter().map(|(v, _)| *v).collect();
        assert_eq!(names, ["lake", "ridgeline", "clouds", "giant", "none"]);
        assert!(choices("PSVR2_PASSTHROUGH").is_none());
        let c = Config { settings: all.clone(), ..Config::default() };
        let get = |t| c.env(t).into_iter().find(|(k, _)| k == "PSVR2_SKYBOX").map(|(_, v)| v);
        assert_eq!(get(Target::Monado).as_deref(), Some("lake"));
        assert_eq!(get(Target::SteamVR), None);
    }

    /// The hand tracking rate and cameras: 60 fps and 4 cameras by default, each runtime with its own.
    #[test]
    fn hand_mode_choices() {
        let names = |k| choices(k).unwrap().iter().map(|(v, _)| *v).collect::<Vec<_>>();
        assert_eq!(names("PSVR2_HAND_RATE"), ["60", "30"]);
        assert_eq!(names("PSVR2_HAND_CAMERAS"), ["4", "2"]);
        for (key, first, other) in [("PSVR2_HAND_RATE", "60", "30"), ("PSVR2_HAND_CAMERAS", "4", "2")] {
            for (t, not_t) in [(Target::SteamVR, Target::Monado), (Target::Monado, Target::SteamVR)] {
                let mut c = Config::default();
                let get = |c: &Config, t| c.env(t).into_iter().find(|(k, _)| k == key).map(|(_, v)| v);
                assert_eq!(get(&c, t).as_deref(), Some(first));
                c.settings.iter_mut().find(|s| s.key == key && s.target == t).unwrap().kind = Kind::Value { value: other.into() };
                assert_eq!(get(&c, t).as_deref(), Some(other));
                assert_eq!(get(&c, not_t).as_deref(), Some(first));
            }
        }
    }

    #[cfg(target_os = "linux")]
    /// The settings page's hand tracking row, as it's drawn and clicked: its two dropdowns in place of the switch's text, one
    /// runtime's picks saved for that one alone, and a file from before them opens with 60 fps and 4 cameras.
    #[test]
    fn hand_modes_picked_on_the_page() {
        let _turn = HOME_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let old = std::env::var("XDG_CONFIG_HOME").ok();
        let dir = std::env::temp_dir().join(format!("dk-hands-{}", std::process::id()));
        std::env::set_var("XDG_CONFIG_HOME", &dir);
        let mut before = Config::default();
        before.settings.retain(|s| !HAND_MODES.contains(&s.key.as_str()));
        save_config(&before).unwrap();

        for target in [Target::SteamVR, Target::Monado] {
            let mut cfg = load_config();
            let ctx = egui::Context::default();
            // One picture of the page: every text on it and where that is.
            let draw = |cfg: &mut Config, events: Vec<egui::Event>| {
                let input = egui::RawInput {
                    screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, egui::vec2(1200.0, 4000.0))),
                    events,
                    ..Default::default()
                };
                #[allow(deprecated)]
                let out = ctx.run(input, |ctx| {
                    egui::CentralPanel::default().show(ctx, |ui| settings_rows(ui, "page", &mut cfg.settings, target, (true, false)));
                });
                fn texts(s: &egui::Shape, out: &mut Vec<(String, egui::Pos2)>) {
                    match s {
                        egui::Shape::Text(t) => out.push((t.galley.text().to_string(), t.pos + t.galley.size() / 2.0)),
                        egui::Shape::Vec(v) => v.iter().for_each(|s| texts(s, out)),
                        _ => {}
                    }
                }
                let mut all = Vec::new();
                out.shapes.iter().for_each(|s| texts(&s.shape, &mut all));
                all
            };
            let click = |cfg: &mut Config, text: &str| {
                draw(cfg, vec![]);
                let at = draw(cfg, vec![]).iter().rev().find(|(t, _)| t == text).unwrap_or_else(|| panic!("no {text} on the page")).1;
                let button = |pressed| egui::Event::PointerButton { pos: at, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() };
                draw(cfg, vec![egui::Event::PointerMoved(at)]);
                draw(cfg, vec![button(true)]);
                draw(cfg, vec![button(false)]);
                draw(cfg, vec![])
            };
            // Off: the dropdowns are there and can't be opened.
            let hands = |cfg: &mut Config, on| cfg.settings.iter_mut().filter(|s| s.key == "PSVR2_HAND_TRACKING").for_each(|s| s.enabled = on);
            hands(&mut cfg, false);
            assert!(!click(&mut cfg, "60 fps tracking").iter().any(|(t, _)| t == "30 fps tracking"));
            hands(&mut cfg, true);
            let page = click(&mut cfg, "60 fps tracking");
            assert!(!page.iter().any(|(t, _)| t.contains("PSVR2_HAND_") || t == "Hand tracking rate" || t == "Hand tracking cameras"));
            let row = |t: &str| page.iter().find(|(x, _)| x == t).unwrap().1;
            assert!((row("Hand tracking").y - row("4 cameras").y).abs() < 60.0, "in the hand tracking row");
            click(&mut cfg, "30 fps tracking");
            click(&mut cfg, "4 cameras");
            let page = click(&mut cfg, "2 cameras");
            assert!(page.iter().any(|(t, _)| t == "30 fps tracking") && page.iter().any(|(t, _)| t == "2 cameras"));

            save_config(&cfg).unwrap();
            let again = load_config();
            for t in [Target::SteamVR, Target::Monado] {
                let env = again.env(t);
                let picked = t == target || target == Target::Monado; // SteamVR's were saved in the round before
                let is = |k: &str, v: &str| env.iter().any(|(key, value)| key == k && value == v);
                assert!(is("PSVR2_HAND_RATE", if picked { "30" } else { "60" }) && is("PSVR2_HAND_CAMERAS", if picked { "2" } else { "4" }));
            }
            // What SteamVR's driver reads, started from here or from Steam.
            let file = fs::read_to_string(config_dir().join("settings.conf")).unwrap();
            assert!(file.lines().any(|l| l == "PSVR2_HAND_RATE=30") && file.lines().any(|l| l == "PSVR2_HAND_CAMERAS=2"));
        }
        let _ = fs::remove_dir_all(&dir);
        match old {
            Some(v) => std::env::set_var("XDG_CONFIG_HOME", v),
            None => std::env::remove_var("XDG_CONFIG_HOME"),
        }
    }

    #[cfg(target_os = "linux")]
    /// Only a compile that worked and left a DriverKit asks to reload, and only once.
    #[test]
    fn reload_after_a_compile() {
        let t = std::env::temp_dir().join(format!("driverkit-reload-{}", std::process::id()));
        fs::create_dir_all(t.join("kit")).unwrap();
        let dest = t.display().to_string();
        assert_eq!(reload_target(&None, &[]), None);
        assert_eq!(reload_target(&Some(Err("no".into())), &[]), None);
        assert_eq!(reload_target(&Some(Ok(dest.clone())), &[]), None); // no DriverKit there
        let app = t.join("kit").join("PSVR2-DriverKit");
        fs::write(&app, "").unwrap();
        assert_eq!(reload_target(&Some(Ok(dest.clone())), &[]), Some(app));
        // The one there is from before: nothing to start again.
        let lines = ["DONE kit: /k", "WARNING: the DriverKit app wasn't updated: Rust 1.75 is too old, it needs 1.85 or newer"].map(String::from);
        assert_eq!(app_not_updated(&lines).as_deref(), Some("Rust 1.75 is too old, it needs 1.85 or newer"));
        assert_eq!(reload_target(&Some(Ok(dest)), &lines), None);
        assert!(!BuildState::default().reload_asked); // a new compile asks again
        let e = replace_with(&t.join("not there"));
        assert_eq!(e.kind(), std::io::ErrorKind::NotFound); // and it goes on
        let _ = fs::remove_dir_all(&t);
    }

    #[cfg(target_os = "linux")]
    /// Reloading: another program in this one's place (same process), run in a copy of this test.
    #[test]
    fn reload_replaces_the_process() {
        if let Ok(new) = std::env::var("DRIVERKIT_TEST_RELOAD") {
            let e = replace_with(Path::new(&new));
            panic!("still here: {e}");
        }
        let t = std::env::temp_dir().join(format!("driverkit-replace-{}", std::process::id()));
        fs::write(&t, "#!/bin/sh\necho new $$ $#\n").unwrap();
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(&t, fs::Permissions::from_mode(0o755)).unwrap();
        let child = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "compile_tests::reload_replaces_the_process", "--nocapture"])
            .env("DRIVERKIT_TEST_RELOAD", &t)
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let pid = child.id();
        let out = child.wait_with_output().unwrap();
        let text = String::from_utf8_lossy(&out.stdout).to_string();
        assert!(out.status.success() && text.contains(&format!("new {pid} 0")), "{text}");
        let _ = fs::remove_file(&t);
    }

    #[test]
    fn ninja_progress_lines() {
        assert_eq!(ninja_progress("[12/345] Building CXX object foo.o"), Some((12, 345)));
        assert_eq!(ninja_progress("STEP 2/4 compile"), None);
        assert_eq!(ninja_progress("[x/y] nope"), None);
        let mut b = BuildState { step: 3, done: 50, total: 100, ..Default::default() };
        assert!((b.fraction() - 0.48).abs() < 1e-3);
        b.result = Some(Ok("/x".into()));
        assert_eq!(b.fraction(), 1.0);
    }

    #[cfg(target_os = "linux")]
    /// Turn on writes the four camera settings (booleans as booleans) and keeps the rest; Undo restores the file.
    #[test]
    fn psvr2_settings_apply_and_undo() {
        let _turn = HOME_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let real_home = std::env::var("HOME").unwrap_or_default();
        let home = std::env::temp_dir().join(format!("dk-settings-{}", std::process::id()));
        fs::create_dir_all(&home).unwrap();
        std::env::set_var("HOME", &home);
        std::env::remove_var("XDG_CONFIG_HOME");
        let file = home.join("steamvr.vrsettings");
        let start = r#"{"camera":{"enableCamera":false,"roomViewStyle":2},"steamvr":{"supersampleScale":1.4}}"#;
        fs::write(&file, start).unwrap();
        apply_psvr2_settings(&file).unwrap();
        let v: serde_json::Value = serde_json::from_str(&fs::read_to_string(&file).unwrap()).unwrap();
        assert_eq!(psvr2_settings_on(&v), 4);
        assert_eq!(v["camera"]["enableCamera"], serde_json::Value::Bool(true));
        assert_eq!(v["camera"]["roomViewStyle"], 4);
        assert_eq!(v["steamvr"]["supersampleScale"], 1.4, "other settings are kept");
        undo_psvr2_settings(&file).unwrap();
        assert_eq!(fs::read_to_string(&file).unwrap(), start);
        let _ = fs::remove_dir_all(&home);
        std::env::set_var("HOME", real_home);
    }

    #[cfg(target_os = "linux")]
    /// SteamVR's compositor launcher wherever Steam is, without a folder in Settings; a folder that's gone isn't used.
    #[test]
    fn compositor_launcher_found_wherever_steam_is() {
        let _turn = HOME_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let keys = ["HOME", "XDG_CONFIG_HOME", "VR_PATHREG_OVERRIDE", "STEAM_ROOT"];
        let saved: Vec<_> = keys.iter().map(|k| (*k, std::env::var(k).ok())).collect();
        keys[1..].iter().for_each(|k| std::env::remove_var(k));
        let dir = std::env::temp_dir().join(format!("dk-comp-{}", std::process::id()));
        let put = |vr: PathBuf| {
            let l = vr.join("bin/linux64/vrcompositor-launcher");
            fs::create_dir_all(l.parent().unwrap()).unwrap();
            fs::write(&l, "").unwrap();
            fs::canonicalize(l).unwrap()
        };
        for (i, steam) in [
            ".local/share/Steam",
            ".steam/debian-installation", // Debian, Ubuntu, Linux Mint
            ".var/app/com.valvesoftware.Steam/.local/share/Steam",
            "snap/steam/common/.local/share/Steam",
        ]
        .iter()
        .enumerate()
        {
            let home = dir.join(format!("h{i}"));
            std::env::set_var("HOME", &home);
            assert_eq!(compositor_launcher("", ""), None);
            let l = put(home.join(steam).join("steamapps/common/SteamVR"));
            assert_eq!(compositor_launcher("", ""), Some(l.clone()), "{steam}");
            assert_eq!(compositor_launcher("", "/gone/SteamVR"), Some(l), "{steam}");
        }
        // In a library on another drive, then where SteamVR says it is, then in the folder from Settings.
        let home = dir.join("drive");
        std::env::set_var("HOME", &home);
        let apps = home.join(".steam/debian-installation/steamapps");
        fs::create_dir_all(&apps).unwrap();
        fs::write(apps.join("libraryfolders.vdf"), format!("\t\t\"path\"\t\t\"{}\"\n", dir.join("games").display())).unwrap();
        let on_drive = put(dir.join("games/steamapps/common/SteamVR"));
        assert_eq!(compositor_launcher("", ""), Some(on_drive));
        let told = put(dir.join("told/SteamVR"));
        fs::create_dir_all(home.join(".config/openvr")).unwrap();
        fs::write(home.join(".config/openvr/openvrpaths.vrpath"), serde_json::json!({"runtime": [dir.join("told/SteamVR")]}).to_string()).unwrap();
        assert_eq!(compositor_launcher("", ""), Some(told));
        let set = put(dir.join("set/SteamVR"));
        assert_eq!(compositor_launcher("", &dir.join("set/SteamVR").display().to_string()), Some(set.clone()));
        // Without the capability it's the regular priority; why, when that isn't known.
        assert!(high_priority_state(None).unwrap_err().starts_with("SteamVR not found"));
        assert_ne!(high_priority_state(Some(&set)), Ok(true));
        for (k, v) in saved {
            match v {
                Some(v) => std::env::set_var(k, v),
                None => std::env::remove_var(k),
            }
        }
        let _ = fs::remove_dir_all(&dir);
    }

    /// After new udev rules only the Sense controllers that are on are disconnected; by hand when that doesn't work.
    #[test]
    fn controllers_turned_off_for_new_rules() {
        use std::cell::RefCell;
        let run = |on: &[&str], works: bool| {
            let on = RefCell::new(on.iter().map(|m| m.to_string()).collect::<Vec<_>>());
            let asked = RefCell::new(vec![]);
            let left = turn_controllers_off(
                &|a: &[&str]| {
                    Some(match a {
                        ["devices"] => "Device AA:01 PlayStation VR2 Sense Controller (L)\nDevice AA:02 PlayStation VR2 Sense Controller (R)\nDevice AA:03 My Headphones\n".into(),
                        ["info", m] => format!("Device {m}\n\tConnected: {}\n", if on.borrow().iter().any(|o| o == m) { "yes" } else { "no" }),
                        ["disconnect", m] => {
                            asked.borrow_mut().push(m.to_string());
                            if works {
                                on.borrow_mut().retain(|o| o != m);
                            }
                            String::new()
                        }
                        other => panic!("{other:?}"),
                    })
                },
                Duration::ZERO,
            );
            (asked.into_inner(), left)
        };
        let (asked, left) = run(&["AA:01", "AA:02", "AA:03"], true);
        assert_eq!(asked, ["AA:01", "AA:02"], "not the headphones");
        assert!(left.starts_with("The controllers were turned off"));
        assert_eq!(run(&["AA:02", "AA:03"], true).0, ["AA:02"]);
        let (asked, left) = run(&["AA:03"], true);
        assert!(asked.is_empty() && left.starts_with("Press PS"));
        assert!(run(&["AA:01"], false).1.contains("turn Bluetooth off and on"));
        assert!(turn_controllers_off(&|_| None, Duration::ZERO).contains("turn Bluetooth off and on"));
    }

    #[cfg(target_os = "linux")]
    /// Register replaces Sony's PS VR2 driver with ours and keeps the others; Unregister removes only ours. Run in a
    /// The registration file is found where SteamVR looks for it, replaced in one step and through a symlink, and a
    /// runtime that isn't SteamVR is said.
    #[test]
    fn registration_file() {
        let _turn = HOME_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let saved: Vec<(&str, Option<String>)> =
            ["HOME", "XDG_CONFIG_HOME", "VR_PATHREG_OVERRIDE"].iter().map(|k| (*k, std::env::var(k).ok())).collect();
        let home = std::env::temp_dir().join(format!("dk-reg-{}", std::process::id()));
        let (xdg, dots) = (home.join("xdg"), home.join("dotfiles"));
        let (steamvr, other) = (home.join("lib/SteamVR"), home.join("other-runtime"));
        for d in [&xdg.join("openvr"), &dots, &steamvr.join("bin"), &other] {
            fs::create_dir_all(d).unwrap();
        }
        fs::write(steamvr.join("bin/vrstartup.sh"), "").unwrap();
        std::env::set_var("HOME", &home);
        std::env::remove_var("XDG_CONFIG_HOME");
        std::env::remove_var("VR_PATHREG_OVERRIDE");
        assert_eq!(openvrpaths_file(), home.join(".config/openvr/openvrpaths.vrpath"));
        std::env::set_var("XDG_CONFIG_HOME", &xdg);
        assert_eq!(openvrpaths_file(), xdg.join("openvr/openvrpaths.vrpath"));
        std::env::set_var("VR_PATHREG_OVERRIDE", dots.join("v"));
        assert_eq!(openvrpaths_file(), dots.join("v"));
        std::env::remove_var("VR_PATHREG_OVERRIDE");

        let start = serde_json::json!({"external_drivers": [], "runtime": [steamvr.display().to_string()], "config": ["/c"]});
        fs::write(dots.join("v"), start.to_string()).unwrap();
        std::os::unix::fs::symlink(dots.join("v"), openvrpaths_file()).unwrap();
        let plugin = home.join("build/steamvr-monado-psvr2");
        fs::create_dir_all(&plugin).unwrap();
        fs::write(plugin.join("driver.vrdrivermanifest"), "{}").unwrap();
        let said = register_driver(&plugin).unwrap();
        assert!(!said.contains("Games"), "{said}");
        assert!(fs::symlink_metadata(openvrpaths_file()).unwrap().file_type().is_symlink());
        let (v, list) = external_drivers().unwrap();
        assert_eq!(list, vec![plugin.display().to_string()]);
        assert_eq!(v["config"][0], "/c");
        assert_eq!(fs::read_dir(&dots).unwrap().count(), 1, "no temporary file is left");

        for (runtime, word) in [(other.display().to_string(), "instead of SteamVR"), ("/gone/SteamVR".into(), "gone"), (String::new(), "No OpenVR runtime")] {
            let problem = runtime_problem(&serde_json::json!({"runtime": [runtime]})).unwrap();
            assert!(problem.contains(word), "{problem}");
        }
        assert!(runtime_problem(&serde_json::json!({})).is_some());
        fs::write(dots.join("v"), "{\"external_drivers\": [").unwrap();
        assert!(register_driver(&plugin).is_err(), "a broken file is reported, not replaced");
        assert_eq!(fs::read_to_string(dots.join("v")).unwrap(), "{\"external_drivers\": [");

        let _ = fs::remove_dir_all(&home);
        for (k, v) in saved {
            match v {
                Some(v) => std::env::set_var(k, v),
                None => std::env::remove_var(k),
            }
        }
    }

    #[cfg(target_os = "linux")]
    /// temporary HOME so the real SteamVR config isn't touched.
    #[test]
    fn register_and_unregister() {
        let _turn = HOME_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let real_home = std::env::var("HOME").unwrap_or_default();
        let home = std::env::temp_dir().join(format!("dk-test-{}", std::process::id()));
        let sony = home.join("Steam/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In");
        let other = home.join("other_driver");
        let plugin = home.join("install/build/steamvr-monado-psvr2");
        for d in [&sony, &other, &plugin] {
            fs::create_dir_all(d).unwrap();
        }
        fs::write(plugin.join("driver.vrdrivermanifest"), "{}").unwrap();
        fs::create_dir_all(home.join(".config/openvr")).unwrap();
        let start = serde_json::json!({"config": ["/c"], "external_drivers": [sony.display().to_string(), other.display().to_string()], "runtime": ["/r"], "version": 1});
        fs::write(home.join(".config/openvr/openvrpaths.vrpath"), start.to_string()).unwrap();
        std::env::set_var("HOME", &home);
        std::env::remove_var("XDG_CONFIG_HOME");

        register_driver(&plugin).unwrap();
        let (v, list) = external_drivers().unwrap();
        assert_eq!(list, vec![other.display().to_string(), plugin.display().to_string()]);
        assert_eq!(v["runtime"][0], "/r", "the rest of the file is kept");

        unregister_driver().unwrap();
        let (_, list) = external_drivers().unwrap();
        assert_eq!(list, vec![other.display().to_string()], "Unregister removes only our driver");
        let _ = fs::remove_dir_all(&home);
        std::env::set_var("HOME", real_home);
    }
}

#[cfg(test)]
mod tests {
    use super::without_drawn_room;

    #[test]
    fn the_gamepad_needs_its_rule_once_and_then_only_a_file() {
        use super::*;
        let dir = std::env::temp_dir().join(format!("driverkit-pad-rule-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let (rules, flag) = (dir.join("70-xrhardware.rules"), dir.join("flag"));
        assert!(!gamepad_rules_installed(&dir));
        fs::write(&rules, UDEV_RULES.replace(GAMEPAD_FLAG, "/x")).unwrap(); // an older version's
        assert!(!gamepad_rules_installed(&dir) && gamepad_rules_old(&dir));
        fs::write(&rules, UDEV_RULES).unwrap();
        assert!(gamepad_rules_installed(&dir) && !gamepad_rules_old(&dir));
        fs::write(dir.join("71-psvr2-sense-gamepad.rules"), "").unwrap();
        assert!(gamepad_rules_old(&dir));
        for on in [true, true, false, false, true] {
            set_gamepad_flag(&flag, on).unwrap();
            assert_eq!(flag.exists(), on);
        }
        fs::remove_dir_all(&dir).unwrap();
    }

    #[cfg(target_os = "linux")]
    /// Saving a setting and compiling must never ask for a password (user, 2026-12-21).
    #[test]
    fn saving_and_compiling_never_run_anything_as_root() {
        let script = include_str!("../../build-driver.sh");
        for l in script.lines().map(str::trim) {
            // (It may tell what to install: APP_HOW is only printed.)
            assert!(l.starts_with('#') || l.starts_with("APP_HOW=") || !(l.contains("sudo ") || l.contains("pkexec")), "{l}");
        }
        let src = include_str!("main.rs");
        for (from, to) in [("theme::primary(\"Save settings\")", "ui.button(\"Restore defaults\")"), ("fn start_compile(", "\n    }\n")] {
            let at = src.rfind(from).unwrap();
            let end = at + src[at..].find(to).unwrap();
            for word in ["run_as_root", "pkexec", "start_set_udev_rules", "start_install_deps"] {
                assert!(!src[at..end].contains(word), "{word} in {from}");
            }
        }
    }

    #[test]
    fn the_gamepad_is_off_unless_chosen() {
        use super::*;
        assert!(default_settings().iter().any(|s| s.key == "OVRN_THEATER_GAMEPAD" && !s.enabled));
    }

    #[test]
    fn removes_a_drawn_room_only() {
        let t = r#"{"jsonid":"chaperone_info","version":5,"universes":[
            {"universeID":"5022","collision_bounds":[[[0,0,0]]],"play_area":[3,2]},
            {"universeID":"5023","monado_rectangle":true,"play_area":[2,2]},
            {"universeID":"9999","play_area":[1,1]}]}"#;
        let out = without_drawn_room(t).unwrap().expect("a drawn room is taken out");
        let v: serde_json::Value = serde_json::from_str(&out).unwrap();
        let ids: Vec<&str> = v["universes"].as_array().unwrap().iter().map(|u| u["universeID"].as_str().unwrap()).collect();
        assert_eq!(ids, vec!["5023", "9999"]);
        assert_eq!(v["jsonid"], "chaperone_info");
    }

    #[test]
    fn keeps_the_default_square() {
        let t = r#"{"jsonid":"chaperone_info","version":5,"universes":[
            {"universeID":"5022","monado_rectangle":true,"play_area":[2,2]},
            {"universeID":"5023","monado_rectangle":true,"play_area":[2,2]}]}"#;
        assert_eq!(without_drawn_room(t).unwrap(), None);
    }

    #[test]
    fn numeric_ids_and_bad_files() {
        // An undrawn, seeded entry (no walls, no play area) isn't a drawn room.
        let seeded = r#"{"universes":[{"universeID":"5022","seated":{},"standing":{},"time":"x"}]}"#;
        assert_eq!(without_drawn_room(seeded).unwrap(), None);
        let t = r#"{"universes":[{"universeID":5022,"play_area":[3,3]}]}"#;
        assert!(without_drawn_room(t).unwrap().is_some());
        assert!(without_drawn_room("not json").is_err());
        assert!(without_drawn_room(r#"{"x":1}"#).is_err());
    }

    #[test]
    fn a_bluetooth_adapter() {
        let d = std::env::temp_dir().join(format!("psvr2-dk-bt-{}", std::process::id()));
        assert!(!super::bt_adapter(&d)); // no Bluetooth in the kernel at all
        std::fs::create_dir_all(&d).unwrap();
        assert!(!super::bt_adapter(&d)); // Bluetooth, but no adapter
        std::fs::create_dir(d.join("hci0")).unwrap();
        assert!(super::bt_adapter(&d));
        std::fs::remove_dir(d.join("hci0")).unwrap();
        std::fs::remove_dir(&d).unwrap();
    }
}

#[cfg(target_os = "linux")]
fn process_running(name: &str) -> bool {
    Command::new("pgrep").args(["-x", name]).output().map(|o| o.status.success()).unwrap_or(false)
}

/// Everything but the controllers: they are asked of Bluetooth, which may take its time or not answer.
fn poll_status() -> Status {
    Status {
        headset: usb_present("054c", "0cde"),
        left: None,
        right: None,
        steamvr: process_running("vrserver"),
        service: process_running("monado-service"),
        battery: [None, None], // Launcher::new's battery thread
    }
}

/*
 * The app.
 */

#[derive(PartialEq, Clone, Copy)]
enum Tab {
    Launcher,
    Settings,
    Compile,
}

struct Launcher {
    cfg: Config,
    tab: Tab,
    status: Arc<Mutex<Status>>,
    steamvr: Option<Child>,
    #[cfg(windows)]
    service: Option<(Child, win::launcher::Lifeline)>,
    #[cfg(unix)]
    service: Option<(Child, ChildStdin)>,
    app: Option<Child>,
    /// WayVR started with monado-service (Settings: Start WayVR with monado-service); set once the service is up.
    wayvr: Arc<Mutex<Option<Child>>>,
    app_path: String,
    app_args: String,
    /// The app whose arguments were last put in @ref app_args from its App Settings.
    args_of: String,
    /// The App Settings pop-up, while it's open.
    app_settings: Option<app_settings::Dialog>,
    /// The Calibration Joystick pop-up (Settings tab), while it's open.
    stick_calibration: Option<stick_calibration::Dialog>,
    /// Files dropped on the window, and whether some are being dragged over it (Window): for App Settings while it's open, else
    /// for the App field.
    dropped: Vec<PathBuf>,
    drag_over: bool,
    message: String,
    /// Set Custom Play Area: the "put on your headset" prompt, while shown.
    headset_prompt: bool,
    saved_at: Option<Instant>,
    build: Arc<Mutex<BuildState>>,
    /// The Compile tab's Check: is the installed build the latest on GitHub?
    check: Arc<Mutex<CheckState>>,
    /// The Compile tab's Install dependencies (install-deps.sh through pkexec).
    deps: Arc<Mutex<DepsState>>,
    /// The installed rules know the gamepad setting's file (gamepad_rules_installed), looked at once a second on the Settings tab.
    gamepad_rules: bool,
    /// A rule of 2026-12-20/21 is installed that hides them whatever the setting is (gamepad_rules_old).
    gamepad_rules_old: bool,
    gamepad_rules_at: Option<Instant>,
    /// The gamepad setting as last saved.
    gamepad_saved: bool,
    /// The Compile tab's Version list: the releases on GitHub.
    releases: Arc<Mutex<ReleasesState>>,
    /// A file/folder dialog open on its own thread (rfd's dialogs wait until they close; on the UI thread the window
    /// stopped answering and GNOME offered to force-quit DriverKit). Its result, picked up by apply_picked.
    picker: Arc<Mutex<PickerState>>,
    /// SteamVR's compositor launcher and its high-priority GPU queue state, checked at most every 5 s.
    compositor: Option<(Instant, Option<PathBuf>, Result<bool, &'static str>)>,
    /// Headset modes picked since SteamVR's own settings were last written.
    modes_to_steamvr: bool,
    /// A render size picked while Monado runs, still to be sent to it (render_scale_to_monado).
    scale_to_monado: bool,
    /// The render size last saved: only a new one is sent.
    saved_scale: u32,
    /// Sending it, on its own thread, and how it went.
    live_scale: Arc<Mutex<LiveScale>>,
    /// --screenshot <file.png> [launcher|settings|compile]: render one tab, save it, quit (for checking the design).
    screenshot: Option<(PathBuf, Instant, bool)>,
    /// The device pictures (assets/): headset, left and right Sense controller.
    pictures: [Option<egui::TextureHandle>; 3],
    /// The optional eye tracking calibration (Settings tab, at the bottom).
    eyes: eye_calibration::Shared,
    /// The question shown when the window is closed and there is no tray.
    close_prompt: bool,
    /// DriverKit ends with the window.
    quit: bool,
    /// A compile just finished: the DriverKit it made, asked about (reload_prompt).
    reload_ask: Option<PathBuf>,
    /// Answered yes: started in this one's place once the window has closed.
    reload: Option<PathBuf>,
    /// registrable_plugin's last answer and when (ldd isn't run on every redraw).
    reg_cache: Option<(Instant, Option<PathBuf>)>,
    #[cfg(windows)]
    win: win::launcher::State,
    #[cfg(target_os = "macos")]
    mac: macos::launcher::State,
}

#[cfg(unix)]
fn stamp() -> String {
    Command::new("date")
        .arg("+%Y%m%d-%H%M%S")
        .output()
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .unwrap_or_else(|_| "now".into())
}

#[cfg(unix)]
fn signal(child: &Child, sig: &str) {
    let _ = Command::new("kill").args([sig, &child.id().to_string()]).status();
}

#[cfg(target_os = "linux")]
/// The user's WayVR (as launch-steamvr.sh finds it): `wayvr` on PATH, else a WayVR AppImage in ~/Applications,
/// ~/AppImages or ~/.local/bin.
fn find_wayvr() -> Option<PathBuf> {
    if let Ok(o) = Command::new("sh").args(["-c", "command -v wayvr"]).output() {
        let p = String::from_utf8_lossy(&o.stdout).trim().to_string();
        if o.status.success() && !p.is_empty() {
            return Some(PathBuf::from(p));
        }
    }
    let home = std::env::var("HOME").ok()?;
    for dir in ["Applications", "AppImages", ".local/bin"] {
        if let Ok(rd) = fs::read_dir(Path::new(&home).join(dir)) {
            for e in rd.flatten() {
                let name = e.file_name().to_string_lossy().to_lowercase();
                if name.starts_with("wayvr") && name.ends_with(".appimage") {
                    return Some(e.path());
                }
            }
        }
    }
    None
}

#[cfg(target_os = "linux")]
/// WayVR's PS VR2 bindings for monado-service (wayvr_bindings): show/hide on the right Options button, every other
/// action as before. Returns the log lines and whether the file changed.
fn wayvr_psvr2_bindings(bin: &Path) -> (Vec<String>, bool) {
    let mut notes = vec![format!("[WayVR] Detected WayVR installation: {}", bin.display())];
    let Some(dir) = wayvr_bindings::config_dir() else {
        notes.push("[WayVR] No config folder (no HOME / XDG_CONFIG_HOME): bindings left as they are.".into());
        return (notes, false);
    };
    notes.push(format!(
        "[WayVR] PS VR2 Sense profile {}: show/hide on Options (/user/hand/right/input/options_mndx/click) or Create (/user/hand/left/input/share_mndx/click), one press",
        wayvr_bindings::PROFILE
    ));
    match wayvr_bindings::apply(&dir) {
        wayvr_bindings::Outcome::Written { created, backup } => {
            if let Some(b) = backup {
                notes.push(format!("[WayVR] Original saved as {}", b.display()));
            }
            notes.push(format!(
                "[WayVR] {} {}/openxr_actions.json5; configuration validation successful",
                if created { "Created" } else { "Updated" },
                dir.display()
            ));
            notes.push("[WayVR] Dashboard toggle mapped to the PS VR2 Options and Create buttons.".into());
            (notes, true)
        }
        wayvr_bindings::Outcome::Unchanged => {
            notes.push("[WayVR] Dashboard toggle already on the PS VR2 Options and Create buttons; nothing changed.".into());
            (notes, false)
        }
        wayvr_bindings::Outcome::LeftAlone(why) => {
            notes.push(format!("[WayVR] Bindings left as they are: {why}"));
            (notes, false)
        }
    }
}

#[cfg(target_os = "linux")]
/// Whether a WayVR already runs (its own single-instance pid file, $XDG_RUNTIME_DIR/wayvr.pid).
fn wayvr_running() -> bool {
    let runtime = std::env::var("XDG_RUNTIME_DIR").unwrap_or_else(|_| "/tmp".into());
    fs::read_to_string(Path::new(&runtime).join("wayvr.pid"))
        .ok()
        .and_then(|s| s.trim().parse::<u32>().ok())
        .is_some_and(|pid| Path::new(&format!("/proc/{pid}")).exists())
}

#[cfg(target_os = "linux")]
/// WayVR's wrist display clear of the controller models (`down`), or back in WayVR's own place. Not while WayVR runs.
fn place_wayvr_watch(down: bool) {
    if wayvr_running() {
        return;
    }
    let Some(dir) = wayvr_bindings::config_dir() else { return };
    match wayvr_watch::apply(&dir, down) {
        Ok(true) if down => eprintln!("[WayVR] Wrist display moved down the forearm (Controller Models)."),
        Ok(true) => eprintln!("[WayVR] Wrist display back in its own place."),
        Ok(false) => {}
        Err(e) => eprintln!("[WayVR] Wrist display left as it is: {e}"),
    }
}

impl Launcher {
    fn new(wake: background::Wake) -> Self {
        let status = Arc::new(Mutex::new(Status::default()));
        let s2 = status.clone();
        thread::spawn(move || loop {
            let mut st = poll_status();
            let mut shown = s2.lock().unwrap();
            st.battery = shown.battery;
            (st.left, st.right) = (shown.left, shown.right);
            *shown = st;
            drop(shown);
            wake.wake();
            thread::sleep(Duration::from_secs(1));
        });
        let s4 = status.clone();
        thread::spawn(move || loop {
            let (left, right) = bt_controllers();
            let mut shown = s4.lock().unwrap();
            (shown.left, shown.right) = (left, right);
            drop(shown);
            thread::sleep(Duration::from_secs(1));
        });
        let s3 = status.clone();
        thread::spawn(move || {
            let mut batteries = battery::Batteries::new();
            let driver_runs = || process_running("vrserver") || process_running("monado-service");
            loop {
                let charge = batteries.update(&driver_runs);
                s3.lock().unwrap().battery = charge;
                thread::sleep(Duration::from_secs(1));
            }
        });
        let mut cfg = load_config();
        // DriverKit ended (or crashed) with its monado-service the active OpenXR runtime (and Xrizer or the Proton VR
        // setup the OpenVR one): put them back.
        if !process_running("monado-service") {
            #[cfg(target_os = "linux")]
            let _ = openxr_give_back(&openxr_active_file(), &openxr_saved_file(), &cfg.manifest());
            #[cfg(target_os = "linux")]
            let ours = cfg.openvr_ours();
            #[cfg(target_os = "linux")]
            let _ = openvr_give_back(&openvr_paths_file(), &openvr_saved_file(), &[&ours[0], &ours[1]]);
        }
        // Xrizer found before but gone since (uninstalled, moved): Detect Xrizer again.
        if !cfg.xrizer_path.is_empty() && !is_xrizer(Path::new(&cfg.xrizer_path)) {
            cfg.xrizer_path.clear();
            cfg.use_xrizer = false;
        }
        // Gone with the last shutdown: back before a controller connects.
        let gamepad_saved = wants_gamepad(&cfg);
        #[cfg(target_os = "linux")]
        let _ = set_gamepad_flag(Path::new(GAMEPAD_FLAG), gamepad_saved);
        Launcher {
            cfg,
            tab: Tab::Launcher,
            status,
            steamvr: None,
            service: None,
            app: None,
            wayvr: Arc::new(Mutex::new(None)),
            app_path: String::new(),
            app_args: String::new(),
            args_of: String::new(),
            app_settings: None,
            stick_calibration: None,
            dropped: Vec::new(),
            drag_over: false,
            // From portable/start.sh: why the ready-made driver isn't used.
            message: std::env::var("PSVR2_DRIVERKIT_SAYS").unwrap_or_default(),
            headset_prompt: false,
            saved_at: None,
            build: Arc::new(Mutex::new(BuildState::default())),
            check: Arc::new(Mutex::new(CheckState::default())),
            deps: Arc::new(Mutex::new(DepsState::default())),
            gamepad_rules: false,
            gamepad_rules_old: false,
            gamepad_rules_at: None,
            gamepad_saved,
            releases: Arc::new(Mutex::new(ReleasesState::default())),
            picker: Arc::new(Mutex::new(PickerState::default())),
            compositor: None,
            modes_to_steamvr: false,
            scale_to_monado: false,
            saved_scale: 0,
            live_scale: Arc::default(),
            screenshot: None,
            reg_cache: None,
            pictures: [None, None, None],
            eyes: eye_calibration::Shared::default(),
            close_prompt: false,
            quit: false,
            reload_ask: None,
            reload: None,
            #[cfg(windows)]
            win: Default::default(),
            #[cfg(target_os = "macos")]
            mac: Default::default(),
        }
    }

    /// A new window (the first, or again after it was closed): the theme and the pictures are its own.
    fn attach(&mut self, cc: &eframe::CreationContext<'_>) {
        theme::install(&cc.egui_ctx);
        #[cfg(target_os = "macos")]
        self.watch(&cc.egui_ctx);
        self.close_prompt = false;
        self.pictures = [
            theme::texture(&cc.egui_ctx, "headset", include_bytes!("../assets/headset.png")),
            theme::texture(&cc.egui_ctx, "controller_left", include_bytes!("../assets/controller_left.png")),
            theme::texture(&cc.egui_ctx, "controller_right", include_bytes!("../assets/controller_right.png")),
        ];
    }

    #[cfg(target_os = "linux")]
    /// The tray's line: what is running.
    fn tray_text(&self) -> &'static str {
        let st = self.status.lock().unwrap();
        background::summary(st.steamvr, st.service, self.build.lock().unwrap().running)
    }

    #[cfg(not(target_os = "macos"))]
    /// The window was asked to close: whether it may (and whether DriverKit ends with it: quit).
    fn closing(&mut self, tray_shown: bool) -> bool {
        match background::on_close(self.cfg.keep_running, tray_shown, self.cfg.told_background) {
            background::OnClose::Quit => {
                self.quit = true;
                true
            }
            background::OnClose::Background => true,
            background::OnClose::Ask => {
                self.close_prompt = true;
                false
            }
        }
    }

    fn close_prompt(&mut self, ctx: &egui::Context) {
        if !self.close_prompt {
            return;
        }
        egui::Window::new("Keep DriverKit running?")
            .collapsible(false)
            .resizable(false)
            .anchor(egui::Align2::CENTER_CENTER, egui::vec2(0.0, 0.0))
            .show(ctx, |ui| {
                #[cfg(windows)]
                ui.label("The taskbar shows no icon for DriverKit now, so it would run without a window.");
                #[cfg(target_os = "linux")]
                ui.label("Your desktop shows no tray icons, so DriverKit would run without a window.");
                ui.label("To get the window back, start DriverKit again.");
                ui.add_space(4.0);
                #[cfg(target_os = "linux")]
                ui.label(egui::RichText::new("On GNOME, the AppIndicator extension adds a tray. This isn't asked again; see Settings.").color(theme::SLATE).size(12.0));
                ui.add_space(10.0);
                ui.horizontal(|ui| {
                    if ui.add(theme::primary("Keep running")).clicked() {
                        self.cfg.told_background = true;
                        let _ = save_config(&self.cfg);
                        self.close_prompt = false;
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                    if ui.button("Quit").clicked() {
                        self.quit = true;
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                    if ui.button("Cancel").clicked() {
                        self.close_prompt = false;
                    }
                });
            });
    }

    /// A finished compile's DriverKit, once per compile.
    fn look_for_reload(&mut self) {
        let mut b = self.build.lock().unwrap();
        if !b.running && b.result.is_some() && !b.reload_asked {
            b.reload_asked = true;
            self.reload_ask = reload_target(&b.result, &b.lines);
        }
    }

    fn reload_prompt(&mut self, ctx: &egui::Context) {
        self.look_for_reload();
        let Some(new) = self.reload_ask.clone() else {
            return;
        };
        let st = self.status.lock().unwrap().clone();
        // What was started from here ends with this DriverKit.
        let busy = if st.steamvr || self.steamvr.is_some() {
            Some("SteamVR")
        } else if st.service || self.service.is_some() {
            Some("monado-service")
        } else {
            None
        };
        egui::Window::new("Reload DriverKit?")
            .collapsible(false)
            .resizable(false)
            .anchor(egui::Align2::CENTER_CENTER, egui::vec2(0.0, 0.0))
            .show(ctx, |ui| {
                #[cfg(windows)]
                ui.label("The new version is installed.");
                #[cfg(target_os = "linux")]
                ui.label("The compile is done.");
                ui.label("Reload to use the new version now?");
                if let Some(what) = busy {
                    ui.add_space(4.0);
                    ui.label(egui::RichText::new(format!("{what} is running: stop it first.")).color(theme::SLATE).size(12.0));
                }
                ui.add_space(10.0);
                ui.horizontal(|ui| {
                    if ui.add_enabled(busy.is_none(), theme::primary("Yes")).clicked() {
                        let _ = save_config(&self.cfg);
                        self.reload_ask = None;
                        self.reload = Some(new.clone());
                        self.quit = true;
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                    if ui.button("No").clicked() {
                        self.reload_ask = None;
                        self.message = "The new DriverKit opens the next time you start it.".into();
                    }
                });
            });
    }

    fn logs_dir(&self) -> PathBuf {
        let d = Path::new(&self.cfg.test_kit).join("logs");
        let _ = fs::create_dir_all(&d);
        d
    }

    fn start_steamvr(&mut self) {
        self.start_steamvr_with(&[]);
    }

    #[cfg(target_os = "linux")]
    fn start_steamvr_with(&mut self, extra_env: &[(&str, &str)]) {
        let status = self.status.lock().unwrap().clone();
        if status.service {
            self.message = "Stop Monado OpenXR first: it holds the headset.".into();
            return;
        }
        // OpenVR's runtime list SteamVR's again, if a Monado that ended without DriverKit seeing it left ours first.
        self.give_back_openvr();
        // SteamVR has no controller models of ours.
        place_wayvr_watch(false);
        let script = Path::new(&self.cfg.test_kit).join("launch-steamvr.sh");
        let log = self.logs_dir().join(format!("launcher-steamvr-{}.log", stamp()));
        let Ok(f) = fs::File::create(&log) else {
            self.message = format!("Can't write {}", log.display());
            return;
        };
        let f2 = f.try_clone().ok();
        let mut cmd = Command::new("bash");
        cmd.arg(&script).envs(self.cfg.env(Target::SteamVR)).stdin(Stdio::null()).stdout(f);
        // The driver this app uses (the Compile Driver tab's build, or the Monado build in Settings).
        cmd.env("MONADO_BUILD", &self.cfg.monado_build);
        cmd.envs(extra_env.iter().map(|(k, v)| (k.to_string(), v.to_string())));
        if !self.cfg.steam_root.is_empty() {
            cmd.env("STEAM_ROOT", &self.cfg.steam_root);
        }
        if !self.cfg.steamvr_dir.is_empty() {
            cmd.env("STEAMVR_DIR", &self.cfg.steamvr_dir);
        }
        if let Some(f2) = f2 {
            cmd.stderr(f2);
        }
        match cmd.spawn() {
            Ok(c) => {
                self.steamvr = Some(c);
                self.message = format!("SteamVR starting (log {})", log.display());
            }
            Err(e) => self.message = format!("Couldn't start {}: {e}", script.display()),
        }
    }

    /// SteamVR's compositor launcher, and whether it may use the high-priority GPU queue.
    fn compositor(&mut self) -> (Option<PathBuf>, Result<bool, &'static str>) {
        if self.compositor.as_ref().is_none_or(|(t, ..)| t.elapsed() > Duration::from_secs(5)) {
            let launcher = compositor_launcher(&self.cfg.steam_root, &self.cfg.steamvr_dir);
            let state = high_priority_state(launcher.as_deref());
            self.compositor = Some((Instant::now(), launcher, state));
        }
        self.compositor.as_ref().map(|(_, l, s)| (l.clone(), *s)).unwrap()
    }

    /// SteamVR's chaperone file (<SteamVR config>/chaperone_info.vrchap), where the driver keeps its rooms (universes
    /// 5022 and 5023) since 2026-11-19: SteamVR couldn't save into the driver's own file (monado_psvr2/...), which the
    /// driver moves over once. SteamVR's config folder from ~/.config/openvr/openvrpaths.vrpath as the driver finds it.
    fn chaperone_file(&self) -> PathBuf {
        #[cfg(unix)]
        let home = std::env::var("HOME").unwrap_or_default();
        let vrpath = openvrpaths_file();
        let from_vrpath = fs::read_to_string(&vrpath)
            .ok()
            .and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok())
            .and_then(|v| v["config"].get(0).and_then(|c| c.as_str()).map(PathBuf::from));
        #[cfg(windows)]
        let config = from_vrpath.unwrap_or_else(|| win::steam_folder(&self.cfg.steam_root).join("config"));
        #[cfg(unix)]
        let config = from_vrpath.unwrap_or_else(|| {
            let root = if self.cfg.steam_root.is_empty() {
                Path::new(&home).join(".local/share/Steam")
            } else {
                PathBuf::from(&self.cfg.steam_root)
            };
            root.join("config")
        });
        config.join("chaperone_info.vrchap")
    }

    /// Set Default Play Area: take a room drawn in Room Setup out of the driver's saved-room universe (5022,
    /// kRoomUniverse in ovrn_backend_monado.cpp), so the next start gives SteamVR the default square from the Settings
    /// tab again (the driver writes it into an undrawn room). The file is backed up into logs/ first; the floor anchor
    /// (~/.config/monado/ovrd_room.json) is kept. Only while SteamVR is closed: it owns the file while running.
    fn set_default_play_area(&mut self) {
        let size = self
            .cfg
            .settings
            .iter()
            .find(|s| s.key == "PLAY_AREA")
            .and_then(|s| match &s.kind {
                Kind::Value { value } if s.enabled => Some(value.trim().to_string()),
                _ => None,
            })
            .unwrap_or_else(|| "2".into());
        let path = self.chaperone_file();
        let Ok(text) = fs::read_to_string(&path) else {
            self.message = format!("No room drawn yet: SteamVR gets the default {size} m play area ({} not there).", path.display());
            return;
        };
        let new_text = match without_drawn_room(&text) {
            Err(e) => {
                self.message = format!("Can't read {}: {e}", path.display());
                return;
            }
            Ok(None) => {
                self.message = format!("Already the default play area ({size} m): no room drawn in Room Setup.");
                return;
            }
            Ok(Some(t)) => t,
        };
        let backup = self.logs_dir().join(format!("chaperone-before-default-{}.vrchap", stamp()));
        if fs::write(&backup, &text).is_err() {
            self.message = format!("Can't back up {} (nothing changed)", path.display());
            return;
        }
        match replace_file(&path, &new_text) {
            Ok(()) => {
                self.message = format!(
                    "Default play area set: the next SteamVR start uses the {size} m square from Settings (your drawn room is backed up in {}).",
                    backup.display()
                )
            }
            Err(_) => self.message = format!("Couldn't write {}", path.display()),
        }
    }

    /// Set Custom Play Area: SteamVR's in-headset Room Setup (as on Steam Frame: floor, then trace the play area).
    /// Only SteamVR's dashboard can start it (vrcmd --resetroomsetup only reset and recommitted the room, 2026-11-19
    /// 22:05), so the player gets the steps to open it there; SteamVR is started first if it isn't running.
    fn set_custom_play_area(&mut self, steamvr_running: bool) {
        self.headset_prompt = true;
        if !steamvr_running {
            self.start_steamvr_with(&[]);
            if self.steamvr.is_some() {
                self.message = "SteamVR starting; then open Room Setup in the headset (steps on screen).".into();
            }
        } else {
            self.message = "Open Room Setup in the headset (steps on screen).".into();
        }
    }

    #[cfg(target_os = "linux")]
    /// Set Custom Play Area (legacy): SteamVR's desktop Room Setup tool. SteamVR running: asked to open it
    /// (tools/vrlaunch, a background client); not running: started with Room Setup opening (ROOM_SETUP=1).
    fn set_custom_play_area_legacy(&mut self, steamvr_running: bool) {
        if !steamvr_running {
            self.start_steamvr_with(&[("ROOM_SETUP", "1")]);
            if self.steamvr.is_some() {
                self.message = "SteamVR starting; Room Setup opens once it is up.".into();
            }
            return;
        }
        let tool = Path::new(&self.cfg.test_kit).join("tools/vrlaunch");
        if !tool.exists() {
            self.message = format!("{} isn't built (see its Build: line); open Room Setup from SteamVR", tool.display());
            return;
        }
        match Command::new(&tool).arg("openvr.tool.steamvr_room_setup").stdin(Stdio::null()).spawn() {
            Ok(_) => self.message = "Opening Room Setup in SteamVR...".into(),
            Err(e) => self.message = format!("Couldn't run {}: {e}", tool.display()),
        }
    }

    #[cfg(target_os = "linux")]
    fn stop_steamvr(&mut self) {
        if let Some(c) = &self.steamvr {
            // The script traps Ctrl+C: stops SteamVR, restores the OpenVR config, keeps the logs.
            signal(c, "-INT");
        } else {
            // Not started by us: the same steps, in their own time.
            let tool = Path::new(&self.cfg.test_kit).join("tools/stop-steamvr.sh");
            thread::spawn(move || {
                if !tool.exists() || Command::new("bash").arg(&tool).stdin(Stdio::null()).status().is_err() {
                    let _ = Command::new("pkill").args(["-INT", "-x", "vrmonitor"]).status();
                }
            });
        }
        self.message = "Stopping SteamVR...".into();
    }

    #[cfg(target_os = "linux")]
    fn start_service(&mut self) -> bool {
        let status = self.status.lock().unwrap().clone();
        if status.steamvr {
            self.message = "Stop SteamVR first: it holds the headset.".into();
            return false;
        }
        if self.service.is_some() || status.service {
            return true;
        }
        let bin = Path::new(&self.cfg.monado_build).join("src/xrt/targets/service/monado-service");
        let log = self.logs_dir().join(format!("monado-{}.log", stamp()));
        let Ok(f) = fs::File::create(&log) else {
            self.message = format!("Can't write {}", log.display());
            return false;
        };
        let runtime = std::env::var("XDG_RUNTIME_DIR").unwrap_or_else(|_| "/tmp".into());
        let _ = fs::remove_file(Path::new(&runtime).join("monado_comp_ipc")); // a stale socket blocks a new service
        let f2 = f.try_clone().ok();
        let mut cmd = Command::new(&bin);
        // The headset's and the tracker's info lines, as in SteamVR's log (off by default when started this way): each
        // controller loss with what the cameras saw, how much of the time each controller was tracked, the eye
        // calibration in use. A setting of the same name still wins.
        cmd.envs(["XRT_LOG", "PSVR2_LOG", "CONSTELLATION_TRACKER_LOG"].map(|k| (k, "info")));
        cmd.envs(self.cfg.env(Target::Monado)).stdin(Stdio::piped()).stdout(f);
        if let Some(f2) = f2 {
            cmd.stderr(f2);
        }
        match cmd.spawn() {
            Ok(mut c) => {
                // monado-service quits when its stdin closes: keep it open for as long as it runs.
                let stdin = c.stdin.take().expect("piped stdin");
                self.service = Some((c, stdin));
                // OpenXR games find it without XR_RUNTIME_JSON while it runs (put back when it ends).
                if let Err(e) = openxr_take(&openxr_active_file(), &openxr_saved_file(), &self.cfg.manifest()) {
                    eprintln!("can't make monado-service the active OpenXR runtime: {e}");
                }
                self.take_openvr();
                self.message = format!("monado-service starting (log {})", log.display());
                // Before WayVR starts, whoever starts it.
                let models = self.cfg.settings.iter().any(|s| s.key == "PSVR2_CONTROLLER_MODELS" && s.target == Target::Monado && s.enabled);
                place_wayvr_watch(models);
                self.start_wayvr_with_service();
                // With hand tracking, the controllers being off is what makes the hands work.
                let hands = self.cfg.settings.iter().any(|s| s.key == "PSVR2_HAND_TRACKING" && s.target == Target::Monado && s.enabled);
                if let Some(w) = controllers_warning(status.left, status.right).filter(|_| !hands) {
                    self.message = format!("{w} {}", self.message);
                }
                true
            }
            Err(e) => {
                self.message = format!("Couldn't start {}: {e}", bin.display());
                false
            }
        }
    }

    #[cfg(target_os = "linux")]
    /// Settings → Start WayVR with monado-service: once the service's socket is up (up to 20 s, on a thread), WayVR in
    /// OpenXR mode with XR_RUNTIME_JSON pointing at this build's runtime, as the user, outside any Steam runtime;
    /// DriverKit's own AppImage variables taken out (WayVR reads APPIMAGE as its own path). Its output goes to
    /// logs/wayvr-monado-<time>.log. Left alone if a WayVR already runs.
    fn start_wayvr_with_service(&mut self) {
        let on = self.cfg.settings.iter().any(|s| s.key == "WAYVR" && s.target == Target::Monado && s.enabled);
        if !on || self.wayvr.lock().unwrap().is_some() {
            return;
        }
        let Some(bin) = find_wayvr() else {
            self.message = "Start WayVR with monado-service is on, but WayVR isn't installed (Arch: AUR package wayvr; others: its AppImage in ~/Applications).".into();
            return;
        };
        // WayVR's PS VR2 bindings (show/hide on Options), before WayVR starts and reads them.
        let (notes, changed) = wayvr_psvr2_bindings(&bin);
        for n in &notes {
            eprintln!("{n}");
        }
        if wayvr_running() {
            self.message = if changed {
                "WayVR already runs: restart it so Options / Create show and hide it (its bindings were just updated).".into()
            } else {
                "WayVR already runs; left alone.".into()
            };
            return;
        }
        let log = self.logs_dir().join(format!("wayvr-monado-{}.log", stamp()));
        let manifest = self.cfg.manifest();
        let slot = self.wayvr.clone();
        let shown = log.display().to_string();
        thread::spawn(move || {
            let runtime = std::env::var("XDG_RUNTIME_DIR").unwrap_or_else(|_| "/tmp".into());
            let sock = Path::new(&runtime).join("monado_comp_ipc");
            let t0 = Instant::now();
            while !sock.exists() && t0.elapsed() < Duration::from_secs(20) {
                thread::sleep(Duration::from_millis(200));
            }
            if !sock.exists() {
                return;
            }
            let Ok(mut out) = fs::File::create(&log) else { return };
            for n in &notes {
                let _ = writeln!(out, "{n}");
            }
            let err = out.try_clone().ok();
            let mut cmd = Command::new(&bin);
            cmd.args(["--openxr", "--log-to"]).arg(&log).env("XR_RUNTIME_JSON", &manifest);
            for v in ["APPIMAGE", "APPDIR", "ARGV0", "OWD", "PSVR2_DRIVERKIT_FROM_APPIMAGE", "PSVR2_DRIVERKIT_SAYS"] {
                cmd.env_remove(v);
            }
            cmd.stdin(Stdio::null()).stdout(out);
            if let Some(e) = err {
                cmd.stderr(e);
            }
            if let Ok(c) = cmd.spawn() {
                *slot.lock().unwrap() = Some(c);
            }
        });
        self.message = format!("monado-service starting; WayVR follows once it's up (log {shown})");
    }

    fn stop_wayvr(&mut self) {
        if let Some(mut c) = self.wayvr.lock().unwrap().take() {
            signal(&c, "-TERM");
            thread::spawn(move || {
                for _ in 0..50 {
                    if let Ok(Some(_)) = c.try_wait() {
                        return;
                    }
                    thread::sleep(Duration::from_millis(100));
                }
                let _ = c.kill();
                let _ = c.wait();
            });
        }
    }

    #[cfg(target_os = "linux")]
    fn stop_service(&mut self) {
        self.stop_wayvr();
        self.give_back_openxr();
        if let Some((c, mut stdin)) = self.service.take() {
            let _ = stdin.write_all(b"\n"); // the service's own "press enter to quit"
            drop(stdin);
            signal(&c, "-INT");
            let mut c = c;
            thread::spawn(move || {
                // It turns the controllers off at the end: 2 s normally, up to 8 s.
                for _ in 0..120 {
                    if let Ok(Some(_)) = c.try_wait() {
                        return;
                    }
                    thread::sleep(Duration::from_millis(100));
                }
                let _ = c.kill();
                let _ = c.wait();
            });
        } else {
            let _ = Command::new("pkill").args(["-INT", "-x", "monado-service"]).status();
        }
        self.message = "Stopping monado-service...".into();
    }

    #[cfg(target_os = "linux")]
    fn launch_app(&mut self) {
        let path = self.app_path.trim().to_string();
        if path.is_empty() || !Path::new(&path).exists() {
            self.message = "Pick an app first.".into();
            return;
        }
        if path.to_lowercase().ends_with(".exe") {
            self.message = "Windows apps need Proton: run them from Steam with SteamVR (or with the variables below).".into();
            return;
        }
        if !self.start_service() {
            return;
        }
        // Wait for the service's socket (up to 20 s), off the UI thread.
        let runtime = std::env::var("XDG_RUNTIME_DIR").unwrap_or_else(|_| "/tmp".into());
        let sock = Path::new(&runtime).join("monado_comp_ipc");
        let t0 = Instant::now();
        while !sock.exists() && t0.elapsed() < Duration::from_secs(20) {
            thread::sleep(Duration::from_millis(200));
        }
        if !sock.exists() {
            self.message = "monado-service didn't come up within 20 s (see its log).".into();
            return;
        }
        let args = app_settings::split_args(&self.app_args);
        let dir = Path::new(&path).parent().map(Path::to_path_buf).unwrap_or_else(|| PathBuf::from("."));
        match Command::new(&path).args(&args).current_dir(dir).env("XR_RUNTIME_JSON", self.cfg.manifest()).spawn() {
            Ok(c) => {
                self.app = Some(c);
                self.message = format!("Running {path}");
            }
            Err(e) => self.message = format!("Couldn't start {path}: {e}"),
        }
    }

    fn stop_app(&mut self) {
        if let Some(c) = &self.app {
            signal(c, "-TERM");
        }
        self.message = "Stopping the app...".into();
    }

    /// The active OpenXR runtime back as it was before monado-service (openxr_take), and the OpenVR one (Xrizer).
    fn give_back_openxr(&mut self) {
        #[cfg(target_os = "linux")]
        if let Err(e) = openxr_give_back(&openxr_active_file(), &openxr_saved_file(), &self.cfg.manifest()) {
            eprintln!("can't put the active OpenXR runtime back: {e}");
        }
        self.give_back_openvr();
    }

    /// While Monado runs, first in OpenVR's runtime list (openvr_take): Xrizer with Use Xrizer, else the Proton VR setup.
    fn take_openvr(&mut self) {
        if let Some(runtime) = self.cfg.openvr_for_monado() {
            if let Err(e) = openvr_take(&openvr_paths_file(), &openvr_saved_file(), &runtime) {
                self.message = format!("Couldn't make {} the OpenVR runtime: {e}", runtime.display());
            }
        }
    }

    /// OpenVR's runtime list back as it was before Monado put Xrizer or the Proton VR setup first (openvr_take).
    fn give_back_openvr(&mut self) {
        let ours = self.cfg.openvr_ours();
        if let Err(e) = openvr_give_back(&openvr_paths_file(), &openvr_saved_file(), &[&ours[0], &ours[1]]) {
            eprintln!("can't put OpenVR's runtime list back: {e}");
        }
    }

    /// Detect Xrizer: where it is, kept in the config; Use Xrizer can be checked once it's found.
    fn detect_xrizer(&mut self) {
        let home = PathBuf::from(std::env::var("HOME").unwrap_or_default());
        match detect_xrizer(&home, &openvr_paths_file()) {
            Some(p) => {
                self.cfg.xrizer_path = p.to_string_lossy().into();
                self.message = format!("Xrizer found: {}", p.display());
            }
            None => {
                self.cfg.xrizer_path.clear();
                self.cfg.use_xrizer = false;
                self.message = "Xrizer not found (looked for bin/linux64/vrclient.so in /opt/xrizer, ~/.local/share/xrizer, ~/xrizer, its build folder target/release and OpenVR's runtime list).".into();
            }
        }
        let _ = save_config(&self.cfg);
    }

    fn reap(&mut self) {
        #[cfg(any(windows, target_os = "macos"))]
        self.look_after();
        if let Some(c) = &mut self.steamvr {
            if let Ok(Some(_)) = c.try_wait() {
                self.steamvr = None;
            }
        }
        if let Some((c, _)) = &mut self.service {
            if let Ok(Some(_)) = c.try_wait() {
                self.service = None;
                self.give_back_openxr();
            }
        }
        if let Some(c) = &mut self.app {
            if let Ok(Some(_)) = c.try_wait() {
                self.app = None;
            }
        }
    }
}

/*
 * Compile Driver tab: build-driver.sh, registration with SteamVR, package lists.
 */

/// A running or finished compile (build-driver.sh's output, read on a thread).
/// A running or finished Install dependencies (install-deps.sh's output, read on a thread).
#[derive(Default)]
struct DepsState {
    running: bool,
    /// What's running, shown beside the spinner ("Installing dependencies...").
    busy: String,
    lines: Vec<String>,
    /// After new udev rules: what's left to do with the controllers.
    controllers: Option<&'static str>,
    /// Ok(what was done) or Err(why)
    result: Option<Result<String, String>>,
}

/// What Check found (see check_build).
#[derive(Default)]
struct CheckState {
    running: bool,
    result: Option<CheckResult>,
}

#[derive(Clone)]
enum CheckResult {
    NotInstalled(String),
    UpToDate(String),
    NewBuild(String),
    Failed(String),
}

/// The build installed in @p dest: (commit, commit date) as build-driver.sh recorded it, or the source folder's commit
/// for installs made before it recorded one. None: nothing installed there.
fn installed_build(dest: &Path) -> Option<(String, String)> {
    if !dest.join("build/steamvr-monado-psvr2/driver.vrdrivermanifest").exists() {
        return None;
    }
    let env = driver_env();
    let get = |k: &str| env.iter().find(|(key, _)| key == k).map(|(_, v)| v.clone());
    let same = get("PSVR2_DRIVERKIT_HOME").map(|h| Path::new(&h).canonicalize().ok() == dest.canonicalize().ok()).unwrap_or(false);
    if same {
        if let Some(c) = get("SOURCE_COMMIT").filter(|c| !c.is_empty()) {
            return Some((c, get("SOURCE_DATE").unwrap_or_default()));
        }
    }
    let git = |args: &[&str]| {
        Command::new("git").arg("-C").arg(dest.join("source")).args(args).output().ok().filter(|o| o.status.success()).map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
    };
    let c = git(&["rev-parse", "HEAD"])?;
    Some((c, git(&["log", "-1", "--format=%cI"]).unwrap_or_default()))
}

/// The latest commit on GitHub's main branch: (commit, date, first line of its message). Asks the GitHub CLI when it's
/// signed in (the repository is private), else git with your own credentials, never prompting.
fn latest_on_github() -> Result<(String, String, String), String> {
    let gh = Command::new("gh")
        .args(["api", &format!("repos/{}/commits/main", REPO_WEB.trim_start_matches("github.com/")), "--jq", ".sha, .commit.committer.date, (.commit.message | split(\"\\n\") | .[0])"])
        .stdin(Stdio::null())
        .output();
    if let Ok(o) = &gh {
        if o.status.success() {
            let t = String::from_utf8_lossy(&o.stdout);
            let mut l = t.lines();
            if let (Some(c), Some(d)) = (l.next(), l.next()) {
                return Ok((c.trim().to_string(), d.trim().to_string(), l.next().unwrap_or("").trim().to_string()));
            }
        }
    }
    let o = Command::new("git")
        .args(["ls-remote", &format!("https://{REPO_WEB}.git"), "refs/heads/main"])
        .env("GIT_TERMINAL_PROMPT", "0")
        .stdin(Stdio::null())
        .output()
        .map_err(|e| format!("couldn't run git: {e}"))?;
    let t = String::from_utf8_lossy(&o.stdout);
    match t.split_whitespace().next() {
        Some(c) if o.status.success() && c.len() >= 7 => Ok((c.to_string(), String::new(), String::new())),
        _ => Err("couldn't reach GitHub: sign in first (gh auth login) or check your connection".into()),
    }
}

#[cfg(target_os = "linux")]
/// "2026-11-19 14:32" in local time from an ISO date (GitHub's are UTC, git's carry their offset).
fn short_date(iso: &str) -> String {
    if iso.is_empty() {
        return String::new();
    }
    Command::new("date")
        .args(["-d", iso, "+%Y-%m-%d %H:%M"])
        .output()
        .ok()
        .filter(|o| o.status.success())
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .unwrap_or_else(|| iso.to_string())
}

/// The Compile tab's Version list (list_releases, on a thread when the tab is first shown or on Refresh).
/// What a dialog picks: the OpenXR app to launch, one for App Settings, or the install folder.
#[derive(Clone, Copy, PartialEq)]
enum PickFor {
    App,
    AppSettings,
    #[cfg(windows)]
    Package,
    InstallDir,
}

#[derive(Default)]
struct PickerState {
    open: bool,
    picked: Option<(PickFor, PathBuf)>,
}

#[derive(Default)]
struct ReleasesState {
    running: bool,
    fetched: bool,
    /// Release tags, newest first.
    tags: Vec<String>,
    error: Option<String>,
}

/// The release tags on GitHub (v0.1, v0.2, ...), newest first: git ls-remote, no login or API limit needed.
fn list_releases() -> Result<Vec<String>, String> {
    let o = Command::new("git")
        .args(["ls-remote", "--tags", "--refs", &format!("https://{REPO_WEB}.git"), "refs/tags/v*"])
        .env("GIT_TERMINAL_PROMPT", "0")
        .stdin(Stdio::null())
        .output()
        .map_err(|e| format!("couldn't run git: {e}"))?;
    if !o.status.success() {
        return Err("couldn't reach GitHub for the release list".into());
    }
    let mut tags: Vec<String> = String::from_utf8_lossy(&o.stdout)
        .lines()
        .filter_map(|l| l.split_whitespace().nth(1)?.strip_prefix("refs/tags/").map(str::to_string))
        .filter(|t| t.starts_with('v'))
        .collect();
    tags.sort_by(|a, b| version_key(b).cmp(&version_key(a)));
    Ok(tags)
}

/// v0.2 -> [0, 2], v1.0-rc1 -> [1, 0, 1]: the numbers in a tag, for sorting and comparing releases.
fn version_key(tag: &str) -> Vec<u64> {
    tag.split(|c: char| !c.is_ascii_digit()).filter(|p| !p.is_empty()).filter_map(|p| p.parse().ok()).collect()
}

/// Whether a version can be compiled with hand tracking: nightly and releases from v0.2 on (v0.1 had none).
fn ref_has_hand_tracking(r: &str) -> bool {
    r.is_empty() || version_key(r) >= vec![0, 2]
}

/// Whether a release has DriverKit's recolor (WebGPU, install-recolor.sh): nightly and v0.4 on.
fn ref_has_recolor(r: &str) -> bool {
    r.is_empty() || version_key(r) >= vec![0, 4]
}

#[cfg(target_os = "linux")]
fn check_build(dest: &Path) -> CheckResult {
    // A release built on purpose (Version list): say so instead of offering nightly as an update.
    let env = driver_env();
    if let Some((version, home)) = ready_made() {
        let has = env.iter().find(|(k, _)| k == "SOURCE_COMMIT").map(|(_, v)| v.clone()).unwrap_or_default();
        return match latest_on_github() {
            Ok((c, _, _)) if c == has => CheckResult::UpToDate(format!("Up to date: the ready-made driver {version} in {home} is the latest on GitHub.")),
            Ok((c, d, _)) => CheckResult::NewBuild(format!(
                "The ready-made driver {version} in {home} is in use. GitHub has {} ({}): Compile Driver builds that one for this PC.", &c[..7.min(c.len())], short_date(&d))),
            Err(e) => CheckResult::Failed(e),
        };
    }
    let built_ref = env.iter().find(|(k, _)| k == "SOURCE_REF").map(|(_, v)| v.clone()).unwrap_or_default();
    if built_ref.starts_with('v') {
        if let Some((ic, id)) = installed_build(dest) {
            return CheckResult::UpToDate(format!(
                "Release {built_ref} installed (build {}, {}). For the latest, choose Nightly and press Compile Driver.",
                &ic[..7.min(ic.len())], short_date(&id)));
        }
    }
    let installed = installed_build(dest);
    let latest = latest_on_github();
    match (installed, latest) {
        (None, Ok((c, d, m))) => CheckResult::NotInstalled(format!(
            "Not installed in {}. Latest on GitHub: {} ({}){}. Press Compile Driver to install it.",
            dest.display(), &c[..7.min(c.len())], short_date(&d), if m.is_empty() { String::new() } else { format!(", \"{m}\"") })),
        (None, Err(e)) => CheckResult::NotInstalled(format!("Not installed in {}. ({e})", dest.display())),
        (Some(_), Err(e)) => CheckResult::Failed(e),
        (Some((ic, id)), Ok((c, d, m))) => {
            if ic == c {
                CheckResult::UpToDate(format!("Up to date: build {} ({}) is the latest on GitHub.", &ic[..7.min(ic.len())], short_date(&id)))
            } else {
                CheckResult::NewBuild(format!(
                    "New build available: installed {} ({}), GitHub has {} ({}){}. Press Compile Driver to update.",
                    &ic[..7.min(ic.len())], short_date(&id), &c[..7.min(c.len())], short_date(&d),
                    if m.is_empty() { String::new() } else { format!(", \"{m}\"") }))
            }
        }
    }
}

#[derive(Default)]
struct BuildState {
    running: bool,
    /// build-driver.sh's "STEP n/4"
    step: u32,
    /// ninja's [done/total]
    done: u32,
    total: u32,
    lines: Vec<String>,
    /// Ok(install folder) or Err(why)
    result: Option<Result<String, String>>,
    /// Whether to reload was asked (or there's nothing to reload).
    reload_asked: bool,
}

/// Why a compile that worked left the DriverKit app as it was (build-driver.sh's last line: Rust too old, for one).
fn app_not_updated(lines: &[String]) -> Option<String> {
    lines.iter().rev().find_map(|l| l.strip_prefix("WARNING: the DriverKit app wasn't updated: ")).map(str::to_string)
}

/// The Driver tab asks by itself (win/driver_tab.rs).
#[cfg(windows)]
fn reload_target(_: &Option<Result<String, String>>, _: &[String]) -> Option<PathBuf> {
    None
}

#[cfg(unix)]
/// The DriverKit a compile that worked has put in its kit.
fn reload_target(result: &Option<Result<String, String>>, lines: &[String]) -> Option<PathBuf> {
    if app_not_updated(lines).is_some() {
        return None;
    }
    let dest = result.as_ref()?.as_ref().ok()?;
    let app = Path::new(dest).join("kit").join("PSVR2-DriverKit");
    app.is_file().then_some(app)
}

#[cfg(unix)]
/// Starts `app` in this process's place; returns only if that failed.
fn replace_with(app: &Path) -> std::io::Error {
    use std::os::unix::process::CommandExt;
    Command::new(app).exec()
}

impl BuildState {
    /// 0..1 over the four steps, the compile step by ninja's count.
    fn fraction(&self) -> f32 {
        let within = if self.step == 3 && self.total > 0 { self.done as f32 / self.total as f32 } else { 0.0 };
        if self.result.as_ref().is_some_and(|r| r.is_ok()) {
            return 1.0;
        }
        // download, configure, DriverKit and record are short next to the compile, which gets most of the bar
        match self.step {
            0 => 0.0,
            1 => 0.03,
            2 => 0.06,
            3 => 0.08 + 0.80 * within,
            4 => 0.92,
            _ => 0.98,
        }
    }
}

/// "[123/456] ..." -> (123, 456)
fn ninja_progress(line: &str) -> Option<(u32, u32)> {
    let rest = line.strip_prefix('[')?;
    let (nums, _) = rest.split_once(']')?;
    let (a, b) = nums.split_once('/')?;
    Some((a.trim().parse().ok()?, b.trim().parse().ok()?))
}

/// SteamVR's registration file, where SteamVR and Proton look for it (as the launcher's tools/openvr_paths.py).
fn openvrpaths_file() -> PathBuf {
    let set = |k: &str| std::env::var(k).ok().filter(|v| !v.is_empty()).map(PathBuf::from);
    if let Some(file) = set("VR_PATHREG_OVERRIDE") {
        return file;
    }
    #[cfg(windows)]
    let config = win::local_app_data();
    #[cfg(unix)]
    let config = set("XDG_CONFIG_HOME").unwrap_or_else(|| PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".config"));
    config.join("openvr/openvrpaths.vrpath")
}

#[cfg(unix)]
/// Replaces a file in one step: a reader (SteamVR, a Proton game starting) never sees half of it, and neither does anyone
/// after a crash in between. A symlink stays one, the mode is kept.
fn replace_file(path: &Path, text: &str) -> std::io::Result<()> {
    let real = fs::canonicalize(path).unwrap_or_else(|_| path.to_path_buf());
    let tmp = real.with_file_name(format!(".psvr2-{}-{}", std::process::id(), real.file_name().unwrap_or_default().to_string_lossy()));
    let done = fs::write(&tmp, text)
        .and_then(|_| match fs::metadata(&real) {
            Ok(m) => fs::set_permissions(&tmp, m.permissions()),
            Err(_) => Ok(()),
        })
        .and_then(|_| fs::File::open(&tmp)?.sync_all())
        .and_then(|_| fs::rename(&tmp, &real));
    if done.is_err() {
        let _ = fs::remove_file(&tmp);
    }
    done
}

/// Why OpenVR games wouldn't reach SteamVR: they (and Proton) take the first runtime in the registration file. None: they do.
fn runtime_problem(v: &serde_json::Value) -> Option<String> {
    let first = v["runtime"].get(0).and_then(|r| r.as_str()).unwrap_or("");
    if first.is_empty() {
        return Some("No OpenVR runtime is set in SteamVR's registration file: start SteamVR once from Steam.".into());
    }
    #[cfg(windows)]
    if Path::new(first).join(win::VR_STARTUP).is_file() {
        return None;
    }
    #[cfg(unix)]
    if Path::new(first).join("bin/vrstartup.sh").is_file() {
        return None;
    }
    Some(if Path::new(first).is_dir() {
        format!("Games use {first} instead of SteamVR (the first OpenVR runtime in {}).", openvrpaths_file().display())
    } else {
        format!("Games look for SteamVR in {first}, which is gone: start SteamVR once from Steam.")
    })
}

/// SteamVR's external drivers (openvrpaths.vrpath "external_drivers").
fn external_drivers() -> Result<(serde_json::Value, Vec<String>), String> {
    let text = fs::read_to_string(openvrpaths_file()).map_err(|e| format!("{}: {e}", openvrpaths_file().display()))?;
    let v: serde_json::Value = serde_json::from_str(&text).map_err(|e| e.to_string())?;
    let list = v["external_drivers"]
        .as_array()
        .map(|a| a.iter().filter_map(|x| x.as_str().map(str::to_string)).collect())
        .unwrap_or_default();
    Ok((v, list))
}

fn write_external_drivers(mut v: serde_json::Value, list: &[String]) -> Result<(), String> {
    v["external_drivers"] = serde_json::Value::from(list.to_vec());
    let text = serde_json::to_string_pretty(&v).map_err(|e| e.to_string())?;
    let file = openvrpaths_file();
    replace_file(&file, &text).map_err(|e| format!("{}: {e}", file.display()))
}

#[cfg(target_os = "linux")]
/// Sony's PS VR2 plugin, or another copy of ours: two PS VR2 headset drivers can't both be registered.
fn is_psvr2_driver(path: &str) -> bool {
    path.contains("PlayStation VR2 App") || path.ends_with("steamvr-monado-psvr2") || path.ends_with("steamvr-monado-psvr2/")
}

/// Libraries Steam's runtime container never takes from a driver's folder: the C runtime and the host's graphics and
/// system libraries, which pressure-vessel brings in itself (bundle_libs.py's NEVER list).
// The same as bundle_libs.py's NEVER list (the plugin's build): what always comes from the system.
const HOST_LIBS: [&str; 24] = [
    "linux-vdso.so", "ld-linux", "libc.so", "libm.so", "libmvec.so", "libdl.so", "libpthread.so", "librt.so",
    "libresolv.so", "libutil.so", "libstdc++.so", "libgcc_s.so", "libvulkan.so", "libGL", "libEGL.so", "libGLX",
    "libGLdispatch.so", "libOpenGL.so", "libdrm.so", "libgbm.so", "libnvidia", "libudev.so", "libsystemd.so",
    "libdbus-1.so",
];

/// Every Steam library: each install found (native, Debian, Flatpak, Snap) and the folders it lists. As bundle_libs.py.
fn all_steam_libraries() -> Vec<PathBuf> {
    let home = PathBuf::from(std::env::var("HOME").unwrap_or_default());
    let mut roots: Vec<PathBuf> = std::env::var("STEAM_ROOT").ok().filter(|r| !r.is_empty()).map(PathBuf::from).into_iter().collect();
    for r in [
        ".local/share/Steam",
        ".steam/steam",
        ".steam/root",
        ".steam/debian-installation",
        ".var/app/com.valvesoftware.Steam/.local/share/Steam",
        ".var/app/com.valvesoftware.Steam/data/Steam",
        "snap/steam/common/.local/share/Steam",
    ] {
        roots.push(home.join(r));
    }
    let mut libs = vec![];
    for root in roots.iter().filter(|r| r.is_dir()) {
        for lib in steam_libraries(root) {
            if let Ok(real) = fs::canonicalize(&lib) {
                if !libs.contains(&real) {
                    libs.push(real);
                }
            }
        }
    }
    libs
}

/// The sniper platforms in these libraries (else the ones the Steam client unpacked), oldest version first.
fn sniper_platforms(libs: &[PathBuf]) -> Vec<PathBuf> {
    let list = |d: &Path, prefix: &str| -> Vec<PathBuf> {
        fs::read_dir(d)
            .map(|d| d.filter_map(|e| e.ok().map(|e| e.path())).filter(|p| p.file_name().is_some_and(|n| n.to_string_lossy().starts_with(prefix))).collect())
            .unwrap_or_default()
    };
    for (sub, runtime) in [("steamapps/common", "SteamLinuxRuntime_sniper"), ("ubuntu12_64", "steam-runtime-sniper")] {
        let mut found: Vec<PathBuf> = libs
            .iter()
            .flat_map(|l| list(&l.join(sub), runtime))
            .flat_map(|r| list(&r, "sniper_platform_"))
            .filter(|p| p.join("files").is_dir())
            .collect();
        found.sort_by_key(|p| {
            let name = p.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
            name.split(|c: char| !c.is_ascii_digit()).filter_map(|n| n.parse::<u64>().ok()).collect::<Vec<_>>()
        });
        if !found.is_empty() {
            return found;
        }
    }
    vec![]
}

/// Library names Steam's sniper runtime provides (its files/lib/x86_64-linux-gnu), from the newest sniper platform.
fn sniper_libs() -> std::collections::HashSet<String> {
    let platforms = sniper_platforms(&all_steam_libraries());
    let mut names = std::collections::HashSet::new();
    if let Some(p) = platforms.last() {
        if let Ok(d) = fs::read_dir(p.join("files/lib/x86_64-linux-gnu")) {
            names.extend(d.filter_map(|e| e.ok().map(|e| e.file_name().to_string_lossy().to_string())));
        }
        // The runtime keeps its files by content hash; usr-mtree.txt.gz is its index ("./lib/x86_64-linux-gnu/<name>").
        if let Ok(out) = Command::new("zcat").arg(p.join("usr-mtree.txt.gz")).output() {
            for line in String::from_utf8_lossy(&out.stdout).lines() {
                let path = line.split(' ').next().unwrap_or("");
                if path.contains("/x86_64-linux-gnu/") && path.contains(".so") {
                    if let Some(n) = path.rsplit('/').next() {
                        names.insert(n.to_string());
                    }
                }
            }
        }
    }
    names
}

#[cfg(target_os = "linux")]
/// Why SteamVR started by Steam (inside its runtime container) couldn't load this driver: the libraries it needs that
/// are neither next to it, nor in Steam's runtime, nor ones the container takes from the host. Empty: it can.
fn container_problems(plugin: &Path) -> Result<Vec<String>, String> {
    let so = plugin.join("bin/linux64/driver_monado_psvr2.so");
    if !so.exists() {
        return Err(format!("no driver at {}", so.display()));
    }
    let out = Command::new("ldd").arg(&so).output().map_err(|e| format!("ldd: {e}"))?;
    let runtime = sniper_libs();
    if runtime.is_empty() {
        return Err("Steam's runtime (Steam Linux Runtime 3.0, sniper) wasn't found in any Steam library: install it in Steam (Library, Tools)".into());
    }
    // ldd prints resolved paths: compare with the resolved folder (a path given as kit/../trial/... wouldn't match).
    let folder = so.parent().and_then(|f| f.canonicalize().ok()).unwrap_or_default();
    let mut missing = vec![];
    for line in String::from_utf8_lossy(&out.stdout).lines() {
        let parts: Vec<&str> = line.split_whitespace().collect();
        let (name, path) = match parts.as_slice() {
            [n, "=>", p, ..] => (*n, *p),
            _ => continue,
        };
        // Bundled next to the plugin: found there inside the runtime, even when ldd on this system resolves the
        // system's copy first (a bundled library's own RPATH can point at /usr/lib; e.g. libtiff, libpulsecommon).
        let bundled = folder.join(name).exists();
        if HOST_LIBS.iter().any(|h| name.starts_with(h)) || runtime.contains(name) || bundled || Path::new(path).starts_with(&folder) {
            continue;
        }
        missing.push(name.to_string());
    }
    Ok(missing)
}

#[cfg(target_os = "linux")]
/// Registered: our plugin in SteamVR's driver list (Steam starts SteamVR with it, as with Sony's). The PS VR2
/// entries it takes out (two drivers can't both run the headset) are named in the message, not saved.
fn register_driver(plugin: &Path) -> Result<String, String> {
    if !plugin.join("driver.vrdrivermanifest").exists() {
        return Err(format!("no plugin at {} (compile first)", plugin.display()));
    }
    let (v, list) = external_drivers()?;
    let runtime = runtime_problem(&v);
    let ours = plugin.display().to_string();
    let replaced: Vec<String> = list.iter().filter(|p| is_psvr2_driver(p) && **p != ours).cloned().collect();
    let mut new: Vec<String> = list.into_iter().filter(|p| !is_psvr2_driver(p)).collect();
    new.push(ours.clone());
    write_external_drivers(v, &new)?;
    let said = if replaced.is_empty() {
        format!("Registered {ours} with SteamVR.")
    } else {
        format!("Registered {ours} with SteamVR; taken off SteamVR's list: {} (two PS VR2 drivers can't both run the headset).", replaced.join(", "))
    };
    Ok(match runtime {
        Some(problem) => format!("{said} {problem}"),
        None => said,
    })
}

#[cfg(target_os = "linux")]
/// Unregister: our plugin out of SteamVR's list, the PS VR2 driver it replaced (Sony's) back.
fn unregister_driver() -> Result<String, String> {
    let (v, list) = external_drivers()?;
    let new: Vec<String> = list.into_iter().filter(|p| !p.trim_end_matches('/').ends_with("steamvr-monado-psvr2")).collect();
    write_external_drivers(v, &new)?;
    Ok("Our driver unregistered from SteamVR (the other drivers on the list are left as they are).".to_string())
}


/// The SteamVR settings DriverKit turns on for the PS VR2 (section, key, value): the camera on, Room View available
/// as the full camera picture, and the camera shown near the play-area walls.
const PSVR2_STEAMVR_SETTINGS: [(&str, &str, i64); 4] = [
    ("camera", "enableCamera", 1),
    ("camera", "roomView", 1),
    ("camera", "roomViewStyle", 4),
    ("camera", "enableCameraForCollisionBounds", 1),
];

/// enableCamera and enableCameraForCollisionBounds are booleans in SteamVR's settings; the others numbers.
fn setting_value(key: &str, v: i64) -> serde_json::Value {
    if key.starts_with("enable") {
        serde_json::Value::from(v != 0)
    } else {
        serde_json::Value::from(v)
    }
}

#[cfg(unix)]
/// SteamVR's vrcompositor-launcher: in the SteamVR folder from Settings, else where SteamVR says it is (openvrpaths.vrpath),
/// else in any Steam library, as openvr_paths.py's find-steamvr. Steam isn't in ~/.local/share/Steam everywhere: on Debian,
/// Ubuntu and Linux Mint its package installs to ~/.steam/debian-installation.
fn compositor_launcher(steam_root: &str, steamvr_dir: &str) -> Option<PathBuf> {
    let (root, dir) = (steam_root.trim(), steamvr_dir.trim());
    let mut dirs = vec![];
    if !dir.is_empty() {
        dirs.push(PathBuf::from(dir));
    }
    let libs = if root.is_empty() {
        let told = fs::read_to_string(openvrpaths_file()).ok().and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok());
        dirs.extend(told.iter().filter_map(|v| v["runtime"].as_array()).flatten().filter_map(|r| r.as_str()).map(PathBuf::from));
        vec![]
    } else {
        steam_libraries(Path::new(root))
    };
    dirs.extend(libs.into_iter().chain(all_steam_libraries()).map(|l| l.join("steamapps/common/SteamVR")));
    dirs.into_iter().map(|d| d.join("bin/linux64/vrcompositor-launcher")).find(|l| l.is_file())
}

#[cfg(unix)]
/// Whether SteamVR's compositor launcher has CAP_SYS_NICE (getcap), or why that isn't known.
fn high_priority_state(launcher: Option<&Path>) -> Result<bool, &'static str> {
    let launcher = launcher.ok_or("SteamVR not found: install it in Steam, or set its folder in Settings")?;
    // Debian keeps getcap in /usr/sbin, which isn't in a user's PATH there.
    let out = ["getcap", "/usr/sbin/getcap", "/sbin/getcap"].iter().find_map(|g| Command::new(g).arg(launcher).output().ok());
    let out = out.ok_or("getcap isn't installed: press Install dependencies")?;
    Ok(String::from_utf8_lossy(&out.stdout).to_lowercase().contains("cap_sys_nice"))
}

#[cfg(unix)]
/// SteamVR's settings file (<SteamVR config>/steamvr.vrsettings, the config folder from openvrpaths.vrpath).
fn steamvr_settings_file(steam_root: &str) -> PathBuf {
    let home = std::env::var("HOME").unwrap_or_default();
    let from_vrpath = fs::read_to_string(openvrpaths_file())
        .ok()
        .and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok())
        .and_then(|v| v["config"].get(0).and_then(|c| c.as_str()).map(PathBuf::from));
    from_vrpath
        .unwrap_or_else(|| {
            if steam_root.is_empty() {
                Path::new(&home).join(".local/share/Steam/config")
            } else {
                Path::new(steam_root).join("config")
            }
        })
        .join("steamvr.vrsettings")
}

/// How many of the PS VR2 settings are already on in this settings JSON.
fn psvr2_settings_on(v: &serde_json::Value) -> usize {
    PSVR2_STEAMVR_SETTINGS.iter().filter(|(sec, key, val)| v[*sec][*key] == setting_value(key, *val)).count()
}

/// Turn the PS VR2 settings on in SteamVR's settings (SteamVR closed). The file is backed up first, once, into
/// ~/.config/PSVR2-DriverKit/steamvr.vrsettings.before-psvr2 (kept for Undo; a later run keeps the first backup).
fn apply_psvr2_settings(file: &Path) -> Result<String, String> {
    let text = fs::read_to_string(file).map_err(|e| format!("{}: {e}", file.display()))?;
    let mut v: serde_json::Value = serde_json::from_str(&text).map_err(|e| format!("{}: {e}", file.display()))?;
    let backup = config_dir().join("steamvr.vrsettings.before-psvr2");
    if !backup.exists() {
        let _ = fs::create_dir_all(config_dir());
        fs::write(&backup, &text).map_err(|e| format!("backup {}: {e}", backup.display()))?;
    }
    for (sec, key, val) in PSVR2_STEAMVR_SETTINGS {
        if !v[sec].is_object() {
            v[sec] = serde_json::json!({});
        }
        v[sec][key] = setting_value(key, val);
    }
    replace_file(file, &serde_json::to_string_pretty(&v).map_err(|e| e.to_string())?).map_err(|e| e.to_string())?;
    Ok(format!("SteamVR's camera and Room View are on for the PS VR2 (backup: {}).", backup.display()))
}

/// Undo: SteamVR's settings file back from DriverKit's backup (SteamVR closed).
fn undo_psvr2_settings(file: &Path) -> Result<String, String> {
    let backup = config_dir().join("steamvr.vrsettings.before-psvr2");
    let text = fs::read_to_string(&backup).map_err(|_| "no backup to restore (the features were never turned on from here)".to_string())?;
    replace_file(file, &text).map_err(|e| e.to_string())?;
    let _ = fs::remove_file(&backup);
    Ok("SteamVR's settings are back as they were before Turn on PS VR2 features.".to_string())
}

#[cfg(target_os = "linux")]
/// The packages build-driver.sh needs (compilers, CMake/Ninja, the Monado build's libraries, Rust for DriverKit).
const PACKAGES: [(&str, &str); 3] = [
    ("Arch / CachyOS / Manjaro",
     "sudo pacman -S --needed base-devel git cmake ninja python pkgconf eigen vulkan-headers vulkan-icd-loader glslang shaderc libusb systemd-libs libjpeg-turbo ceres-solver suitesparse google-glog gflags jsoncpp libx11 libxcb libxrandr wayland wayland-protocols libdrm zlib patchelf libcap rust"),
    ("Debian / Ubuntu",
     "sudo apt install build-essential git cmake ninja-build python3 pkg-config libeigen3-dev libvulkan-dev glslang-tools glslc libusb-1.0-0-dev libudev-dev libjpeg-dev libceres-dev libsuitesparse-dev libgoogle-glog-dev libgflags-dev libjsoncpp-dev libx11-dev libx11-xcb-dev libxcb-randr0-dev libxcb-dri3-dev libxcb-damage0-dev libxrandr-dev libwayland-dev wayland-protocols libdrm-dev zlib1g-dev patchelf libcap2-bin cargo"),
    ("Fedora",
     "sudo dnf install gcc-c++ git cmake ninja-build python3 pkgconf-pkg-config eigen3-devel vulkan-loader-devel vulkan-headers glslang glslc libusb1-devel systemd-devel libjpeg-turbo-devel ceres-solver-devel suitesparse-devel glog-devel gflags-devel jsoncpp-devel libX11-devel libxcb-devel libXrandr-devel wayland-devel wayland-protocols-devel libdrm-devel zlib-devel patchelf libcap cargo openblas-openmp"),
];

/// A command or environment line to paste into a terminal, with its Copy button.
/// This user's runtime folder: XDG_RUNTIME_DIR, else /run/user/<their user id> (from /proc/self/status).
fn runtime_dir() -> String {
    if let Ok(d) = std::env::var("XDG_RUNTIME_DIR") {
        if !d.is_empty() {
            return d;
        }
    }
    let uid = fs::read_to_string("/proc/self/status")
        .ok()
        .and_then(|t| t.lines().find(|l| l.starts_with("Uid:")).and_then(|l| l.split_whitespace().nth(1).map(String::from)))
        .unwrap_or_else(|| "0".into());
    format!("/run/user/{uid}")
}

/// A command with a Copy button; an empty command shows a blank row (nothing compiled yet).
fn copy_row(ui: &mut egui::Ui, text: &str) {
    egui::Frame::new()
        .fill(theme::FIELD)
        .corner_radius(egui::CornerRadius::same(8))
        .inner_margin(egui::Margin::symmetric(10, 6))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!text.is_empty(), egui::Button::new("Copy"))
                    .on_hover_text("Copy to the clipboard")
                    .on_disabled_hover_text(
                        #[cfg(target_os = "linux")]
                        "Compile the driver first (Compile Driver tab): the command appears once it's built.",
                        #[cfg(any(windows, target_os = "macos"))]
                        "Install the driver first (Driver tab): the command appears once it's there.",
                    )
                    .clicked()
                {
                    ui.ctx().copy_text(text.to_string());
                }
                ui.add(egui::Label::new(egui::RichText::new(text).monospace().color(theme::GRAPHITE)).wrap());
            });
        });
}

/// One window of the app. The app itself outlives it.
struct Window {
    app: Rc<RefCell<Launcher>>,
    back: Rc<RefCell<background::Background>>,
    /// Files dropped on it on Wayland, and text to paste; whether listening for them was tried.
    link: Rc<RefCell<window::Link>>,
    drops_asked: bool,
}

/// Not needed: the window library hears of them.
#[cfg(any(windows, target_os = "macos"))]
fn wayland_drops(_: &eframe::Frame, _: &egui::Context) -> Option<wayland_drop::Drops> {
    None
}

#[cfg(target_os = "linux")]
/// Listening for dropped files on the window's Wayland connection; None on X11.
fn wayland_drops(frame: &eframe::Frame, ctx: &egui::Context) -> Option<wayland_drop::Drops> {
    use raw_window_handle::{HasDisplayHandle, RawDisplayHandle};
    let ctx = ctx.clone();
    match frame.display_handle().ok()?.as_raw() {
        // SAFETY: the window's display, and Window drops what listens on it before the window goes (on_exit).
        RawDisplayHandle::Wayland(h) => unsafe { wayland_drop::Drops::new(h.display.as_ptr(), move || ctx.request_repaint()) },
        _ => None,
    }
}

impl eframe::App for Window {
    fn on_exit(&mut self) {
        self.link.borrow_mut().drops = None; // before its window
    }

    fn raw_input_hook(&mut self, _: &egui::Context, input: &mut egui::RawInput) {
        input.events.extend(self.link.borrow_mut().pasted.drain(..).filter(|t| !t.is_empty()).map(egui::Event::Paste));
    }

    #[cfg(not(feature = "old-egui"))]
    fn ui(&mut self, ui: &mut egui::Ui, frame: &mut eframe::Frame) {
        self.draw(ui, frame);
    }

    #[cfg(feature = "old-egui")]
    fn update(&mut self, ctx: &egui::Context, frame: &mut eframe::Frame) {
        egui::CentralPanel::default().frame(egui::Frame::NONE).show(ctx, |ui| self.draw(ui, frame));
    }
}

impl Window {
    fn draw(&mut self, ui: &mut egui::Ui, frame: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        let mut app = self.app.borrow_mut();
        {
            let mut back = self.back.borrow_mut();
            while let Ok(m) = back.rx.try_recv() {
                match m {
                    background::Msg::Show => {
                        ctx.send_viewport_cmd(egui::ViewportCommand::Minimized(false));
                        ctx.send_viewport_cmd(egui::ViewportCommand::Focus);
                        ctx.send_viewport_cmd(egui::ViewportCommand::RequestUserAttention(egui::UserAttentionType::Informational));
                    }
                    background::Msg::Quit => {
                        app.quit = true;
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                }
            }
            #[cfg(windows)]
            if app.close_waits(&ctx) {
                return;
            }
            let text = app.tray_text();
            back.set_text(text);
            // The screenshot mode ends with its window.
            if ctx.input(|i| i.viewport().close_requested()) {
                if !app.quit && app.screenshot.is_none() && !app.closing(back.tray_shown()) {
                    ctx.send_viewport_cmd(egui::ViewportCommand::CancelClose);
                } else {
                    self.link.borrow_mut().closed = true;
                }
            }
        }
        // Dropped files, for App Settings or the App field: from the window library on X11, from us on Wayland.
        let (mut files, mut over) = ctx.input(|i| (i.raw.dropped_files.iter().filter_map(|f| f.path.clone()).collect::<Vec<_>>(), !i.raw.hovered_files.is_empty()));
        if !self.drops_asked {
            self.drops_asked = true;
            self.link.borrow_mut().drops = wayland_drops(frame, &ctx);
        }
        let wanted = app.app_settings.is_some() || app.tab == Tab::Launcher;
        if let Some(d) = &mut self.link.borrow_mut().drops {
            let (f, o) = d.poll(wanted, ctx.input(|i| i.focused));
            files.extend(f);
            over |= o;
        }
        if wanted {
            app.dropped.extend(files);
        }
        app.drag_over = over && wanted;
        app.draw(ui);
        app.app_settings_ui(&ctx);
        app.stick_calibration_ui(&ctx);
        app.close_prompt(&ctx);
        app.reload_prompt(&ctx);
        #[cfg(target_os = "macos")]
        app.real_prompt(&ctx);
    }
}

impl Launcher {
    fn draw(&mut self, ui: &mut egui::Ui) {
        self.reap();
        self.take_screenshot(ui.ctx());
        theme::paint_background(ui);
        let st = self.status.lock().unwrap().clone();
        if self.headset_prompt {
            let mut open = true;
            egui::Window::new("Put on your headset")
                .collapsible(false)
                .resizable(false)
                .anchor(egui::Align2::CENTER_CENTER, egui::vec2(0.0, 0.0))
                .show(ui.ctx(), |ui| {
                    ui.label(egui::RichText::new("Open Room Setup in the headset").font(theme::bold(16.0)).color(theme::GRAPHITE));
                    ui.add_space(6.0);
                    for step in [
                        "1. Put on your headset and pick up both controllers.",
                        "2. Press the PS button to open the SteamVR dashboard.",
                        "3. Select the Playspace button, right of the ☰ menu at the bottom.",
                        "4. Choose Playspace Setup, then follow the steps: set the floor, then trace the edge of your play area.",
                    ] {
                        ui.label(step);
                    }
                    ui.add_space(4.0);
                    ui.label(egui::RichText::new("Only the floor height? Choose Adjust Floor Height in step 4 instead.").color(theme::SLATE).size(12.0));
                    ui.add_space(10.0);
                    ui.label(egui::RichText::new("Keep the room for next time: anchor it").font(theme::bold(14.0)).color(theme::GRAPHITE));
                    ui.add_space(4.0);
                    for step in [
                        "5. Pick a spot on the floor you can find again, for example a piece of tape: your floor mark.",
                        "6. Put the left controller on the mark, crouch next to it so the headset sees it, and hold the Create button for about 3 seconds until it buzzes.",
                    ] {
                        ui.label(step);
                    }
                    ui.add_space(4.0);
                    ui.label(
                        egui::RichText::new(
                            "Your room is now saved. Each time you start SteamVR, do step 6 on the same mark to bring it back; until then you play without a saved room.",
                        )
                        .color(theme::SLATE)
                        .size(12.0),
                    );
                    ui.add_space(10.0);
                    if ui.add(theme::primary("OK")).clicked() {
                        open = false;
                    }
                });
            if !open {
                self.headset_prompt = false;
            }
        }
        Panel::top("header")
            .frame(egui::Frame::new().inner_margin(egui::Margin::symmetric(20, 16)))
            .show_inside(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.add_space(8.0);
                        ui.label(egui::RichText::new("PSVR2-DriverKit").font(theme::bold(24.0)).color(theme::GRAPHITE));
                        #[cfg(windows)]
                        ui.label(egui::RichText::new("PlayStation VR2 on Windows").color(theme::SLATE).size(13.0));
                        #[cfg(target_os = "macos")]
                        ui.label(egui::RichText::new("PlayStation VR2 on macOS").color(theme::SLATE).size(13.0));
                        #[cfg(target_os = "linux")]
                        ui.label(egui::RichText::new("PlayStation VR2 on Linux").color(theme::SLATE).size(13.0));
                    });
                    ui.add_space(24.0);
                    // The three tiles share the rest of the row evenly.
                    let gap = ui.spacing().item_spacing.x;
                    let w = ((ui.available_width() - 2.0 * gap) / 3.0).floor();
                    theme::device(ui, w, self.pictures[0].as_ref(), Some(st.headset), None, "Headset");
                    theme::device(ui, w, self.pictures[1].as_ref(), st.left, st.battery[0], "Left controller");
                    theme::device(ui, w, self.pictures[2].as_ref(), st.right, st.battery[1], "Right controller");
                });
                ui.add_space(10.0);
                ui.horizontal(|ui| {
                    for (tab, label) in [(Tab::Launcher, "Launcher"), (Tab::Settings, "Settings"), #[cfg(target_os = "linux")] (Tab::Compile, "Compile Driver"), #[cfg(any(windows, target_os = "macos"))] (Tab::Compile, "Driver")] {
                        let on = self.tab == tab;
                        let text = egui::RichText::new(label).font(theme::bold(14.0)).color(if on { theme::NAVY } else { theme::GRAPHITE });
                        let b = egui::Button::new(text)
                            .fill(if on { egui::Color32::WHITE } else { egui::Color32::TRANSPARENT })
                            .stroke(egui::Stroke::new(1.0, if on { egui::Color32::WHITE } else { theme::VISOR }))
                            .corner_radius(egui::CornerRadius::same(15));
                        if ui.add(b).clicked() {
                            self.tab = tab;
                        }
                    }
                });
            });
        Panel::bottom("message")
            .frame(egui::Frame::new().fill(egui::Color32::from_rgba_premultiplied(0x02, 0x05, 0x28, 0xC0)).inner_margin(egui::Margin::symmetric(20, 8)))
            .show_inside(ui, |ui| {
                let text = if self.message.is_empty() { "Ready." } else { self.message.as_str() };
                ui.label(egui::RichText::new(text).color(theme::SLATE).size(13.0));
            });
        egui::CentralPanel::default()
            .frame(egui::Frame::new().inner_margin(egui::Margin::symmetric(20, 8)))
            .show_inside(ui, |ui| {
                egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| match self.tab {
                    Tab::Launcher => self.launcher_tab(ui, &st),
                    Tab::Settings => self.settings_tab(ui, &st),
                    Tab::Compile => self.compile_tab(ui, &st),
                });
            });
    }
}

/// A render size on its way to the running monado-service, and what came of the last one.
#[derive(Default)]
struct LiveScale {
    sending: bool,
    done: Option<Result<u32, String>>,
}

/// As below; it says so if monado-ctl.exe is missing.
#[cfg(windows)]
fn send_render_scale(ctl: &Path, percent: u32, tries: u32) -> Result<(), String> {
    win::launcher::send_render_scale(ctl, percent, tries)
}

#[cfg(unix)]
/// Tells the running monado-service the size games started from now on render at (monado-ctl, from the same build as the
/// service). Games already running keep theirs. A service still starting can't be reached yet: asked again every half
/// second, @p tries times.
fn send_render_scale(ctl: &Path, percent: u32, tries: u32) -> Result<(), String> {
    let restart = "Restart Monado to use the new render size";
    for n in 1..=tries {
        let out = Command::new(ctl)
            .args(["--render-scale", &percent.to_string()])
            .stdin(Stdio::null())
            .output()
            .map_err(|_| format!("{restart} (this driver has no monado-ctl: compile it again)."))?;
        if out.status.success() {
            return Ok(());
        }
        // 1: it answered, or this monado-ctl doesn't know the option (compiled before 2026-12-19). Else: not reached.
        if out.status.code() == Some(1) {
            let old = String::from_utf8_lossy(&out.stderr).contains("unknown");
            return Err(format!("{restart}{}", if old { " (compile the driver again to change it while Monado runs)." } else { "." }));
        }
        if n < tries {
            thread::sleep(Duration::from_millis(500));
        }
    }
    Err(format!("{restart}."))
}

/// What was done with the Headset Modes controls in this frame, and where they are.
struct ModeControls {
    /// A choice to save: a refresh rate, or a size once the slider is let go (not at every step of a drag).
    picked: bool,
    #[cfg_attr(not(test), allow(dead_code))]
    refresh: egui::Rect,
    #[cfg_attr(not(test), allow(dead_code))]
    size: egui::Rect,
}

fn mode_controls(ui: &mut egui::Ui, refresh_hz: &mut String, render_scale: &mut u32) -> ModeControls {
    let mut out = ModeControls { picked: false, refresh: egui::Rect::NOTHING, size: egui::Rect::NOTHING };
    egui::Grid::new("headset_modes").num_columns(2).spacing([14.0, 10.0]).show(ui, |ui| {
        ui.label("Refresh rate");
        let label = REFRESH_RATES.iter().find(|(v, _)| v == refresh_hz).map_or("", |(_, l)| *l);
        let list = egui::ComboBox::from_id_salt("refresh_rate").selected_text(label).show_ui(ui, |ui| {
            for (v, l) in REFRESH_RATES {
                out.picked |= ui.selectable_value(refresh_hz, v.to_string(), l).changed();
            }
        });
        out.refresh = list.response.rect;
        ui.end_row();
        ui.label("Render size per eye");
        ui.horizontal(|ui| {
            ui.spacing_mut().slider_width = 320.0;
            let r = ui
                .add(egui::Slider::new(render_scale, RENDER_SCALE).step_by(5.0).suffix("%"))
                .on_hover_text("The size games are asked to draw at. 100% is the headset's own 2000 x 2040 per eye. Lower is faster, higher is sharper and heavier.");
            out.picked |= r.drag_stopped() || (r.changed() && !r.dragged());
            out.size = r.rect;
            let (w, h) = render_size(*render_scale);
            ui.label(egui::RichText::new(format!("{w} x {h}")).color(theme::SLATE));
        });
        ui.end_row();
    });
    out
}

impl Launcher {
    /// Headset Modes: the refresh rate and render size SteamVR and monado-service use from their next start. A new render
    /// size also goes to a running monado-service, for the games started after it.
    fn headset_modes(&mut self, ui: &mut egui::Ui, steamvr: bool, monado: bool) {
        if self.saved_scale == 0 {
            self.saved_scale = self.cfg.render_scale;
        }
        let picked = theme::section(ui, "Headset Modes", |ui| {
            #[cfg(windows)]
            theme::note(ui, if steamvr || monado { "For both SteamVR and Monado. Restart the one that runs to use a change." } else { "For both SteamVR and Monado, from their next start." });
            #[cfg(target_os = "linux")]
            theme::note(ui, if monado {
                "For both SteamVR and Monado. The next game you start uses a new render size. Restart Monado to use a new refresh rate."
            } else if steamvr {
                "For both SteamVR and Monado. Restart SteamVR to use a change."
            } else {
                "For both SteamVR and Monado, from their next start."
            });
            #[cfg(target_os = "macos")]
            // There is none.
            let _ = steamvr;
            mode_controls(ui, &mut self.cfg.refresh_hz, &mut self.cfg.render_scale).picked
        });
        if picked {
            self.modes_to_steamvr = true;
            #[cfg(target_os = "macos")]
            let saved = save_config(&self.cfg).and_then(|_| self.write_conf());
            #[cfg(not(target_os = "macos"))]
            let saved = save_config(&self.cfg).and_then(|_| write_kept_modes(&config_dir().join("driver-settings.env"), &self.cfg));
            if let Err(e) = saved {
                self.message = format!("Couldn't save the headset modes: {e}");
            }
            self.scale_to_monado |= monado && self.cfg.render_scale != self.saved_scale;
            self.saved_scale = self.cfg.render_scale;
        }
        self.render_scale_to_monado(ui.ctx(), monado);
    }

    /// A newly picked render size to the running monado-service, one at a time, the last one picked last.
    fn render_scale_to_monado(&mut self, ctx: &egui::Context, monado: bool) {
        let mut live = self.live_scale.lock().unwrap();
        match live.done.take() {
            Some(Ok(percent)) if monado => {
                let (w, h) = render_size(percent);
                self.message = format!("The next game you start on Monado renders at {w} x {h} per eye ({percent}%). Games already open keep their size.");
            }
            Some(Err(e)) if monado => self.message = e,
            _ => {}
        }
        if !monado {
            self.scale_to_monado = false; // it's read at its next start
        }
        if !self.scale_to_monado || live.sending {
            return;
        }
        self.scale_to_monado = false;
        live.sending = true;
        #[cfg(windows)]
        let ctl = Path::new(&self.cfg.monado_build).join(r"bin\monado-ctl.exe");
        #[cfg(unix)]
        let ctl = Path::new(&self.cfg.monado_build).join("src/xrt/targets/ctl/monado-ctl");
        let (percent, state, ctx) = (self.cfg.render_scale, self.live_scale.clone(), ctx.clone());
        thread::spawn(move || {
            let r = send_render_scale(&ctl, percent, 20).map(|_| percent);
            *state.lock().unwrap() = LiveScale { sending: false, done: Some(r) };
            ctx.request_repaint();
        });
    }

    /// Newly picked modes into SteamVR's own settings, once SteamVR is closed.
    fn modes_into_steamvr(&mut self, steamvr: bool) {
        if !self.modes_to_steamvr || steamvr {
            return;
        }
        #[cfg(windows)]
        let Some(_turn) = win::steamvr::turn(&win::steamvr::runs) else { return };
        self.modes_to_steamvr = false;
        let file = steamvr_settings_file(&self.cfg.steam_root);
        if file.exists() {
            #[cfg(windows)]
            let done = win::before::changing(&file, |f| set_steamvr_modes(f, &self.cfg.refresh_hz));
            #[cfg(unix)]
            let done = set_steamvr_modes(&file, &self.cfg.refresh_hz);
            if let Err(e) = done {
                self.message = format!("Couldn't put the headset modes in SteamVR's settings (Start SteamVR does it): {e}");
            }
        }
    }

    /// Opens a file (App) or folder (InstallDir) dialog on its own thread; one at a time.
    fn open_picker(&mut self, ctx: &egui::Context, what: PickFor) {
        {
            let mut p = self.picker.lock().unwrap();
            if p.open {
                return;
            }
            p.open = true;
        }
        let state = self.picker.clone();
        let ctx = ctx.clone();
        let dir = self.cfg.install_dir.clone();
        thread::spawn(move || {
            let r = match what {
                PickFor::App | PickFor::AppSettings => rfd::FileDialog::new().pick_file(),
                PickFor::InstallDir => rfd::FileDialog::new().set_directory(&dir).pick_folder(),
                #[cfg(windows)]
                PickFor::Package => rfd::FileDialog::new().add_filter("PSVR2-DriverKit package", &["zip"]).pick_file(),
            };
            let mut p = state.lock().unwrap();
            p.open = false;
            p.picked = r.map(|path| (what, path));
            ctx.request_repaint();
        });
    }

    /// The path the dialog thread picked, into the field it was for.
    fn apply_picked(&mut self) {
        let picked = self.picker.lock().unwrap().picked.take();
        match picked {
            Some((PickFor::App, p)) => self.app_path = p.display().to_string(),
            Some((PickFor::AppSettings, p)) => {
                if let Some(d) = &mut self.app_settings {
                    d.add(&[p], self.cfg.render_scale);
                }
            }
            Some((PickFor::InstallDir, p)) => self.cfg.install_dir = p.display().to_string(),
            #[cfg(windows)]
            Some((PickFor::Package, p)) => self.install_package(&p),
            None => {}
        }
    }

    /// The Settings tab's own section at its very top (every platform's page): the Calibration Joystick, separate
    /// from the two runtimes' settings — one centred stick for both, its settings edited in the pop-up alone.
    fn stick_calibration_section(&mut self, ui: &mut egui::Ui) {
        theme::section(ui, "Joystick Calibration", |ui| {
            theme::note(
                ui,
                "Every stick rests a little off zero; the driver learns that rest point and reads 0 from it, for SteamVR and OpenXR alike. Calibrate the sticks and watch their centres and deadzones in the pop-up.",
            );
            ui.add_space(4.0);
            if ui
                .button("Calibration Joystick")
                .on_hover_text("Calibrate the controllers' joysticks: watch each stick's rest centre and deadzone live, recalibrate, and set the mode and the deadzone.")
                .clicked()
            {
                self.stick_calibration = Some(stick_calibration::Dialog::new(&self.cfg.settings));
            }
        });
    }

    /// The Calibration Joystick pop-up, over everything: the sticks' live state from the driver's files, and the
    /// settings the driver reads at its start.
    fn stick_calibration_ui(&mut self, ctx: &egui::Context) {
        let Some(dialog) = &mut self.stick_calibration else { return };
        let st = self.status.lock().unwrap().clone();
        match dialog.ui(ctx, &mut self.cfg.settings, &st) {
            stick_calibration::Action::None => {}
            stick_calibration::Action::Close => self.stick_calibration = None,
            stick_calibration::Action::Save => match save_config(&self.cfg) {
                Ok(()) => dialog.note = Some(("Saved. SteamVR or monado-service reads the settings at its start: the new values apply from its next start.".into(), false)),
                Err(e) => dialog.note = Some((format!("Couldn't save: {e}"), true)),
            },
        }
    }

    /// The App Settings pop-up, over everything.
    fn app_settings_ui(&mut self, ctx: &egui::Context) {
        let picking = self.picker.lock().unwrap().open;
        let Some(dialog) = &mut self.app_settings else { return };
        let dropped = std::mem::take(&mut self.dropped);
        dialog.add(&dropped, self.cfg.render_scale);
        match dialog.ui(ctx, self.drag_over, picking) {
            app_settings::Action::None => {}
            app_settings::Action::Browse => self.open_picker(ctx, PickFor::AppSettings),
            app_settings::Action::Close => self.app_settings = None,
            app_settings::Action::Save => {
                self.cfg.apps = dialog.apps.clone();
                #[cfg(target_os = "macos")]
                // Its arguments may be others now.
                self.args_of.clear();
                match save_config(&self.cfg).and_then(|_| app_settings::write_sizes(&app_settings::sizes_file(), &self.cfg.apps)) {
                    Ok(()) => dialog.now_saved(),
                    Err(e) => dialog.note = Some((format!("Couldn't save: {e}"), true)),
                }
                self.args_of.clear(); // the app in the tab may be one of them
            }
        }
    }

    /// An app dropped on the tab, into the App field.
    fn take_dropped_app(&mut self) {
        if self.app_settings.is_some() {
            return;
        }
        if let Some(p) = std::mem::take(&mut self.dropped).first() {
            match app_settings::check_app(p) {
                Ok(()) => {
                    self.app_path = p.display().to_string();
                    self.message.clear();
                }
                Err(e) => self.message = e,
            }
        }
    }

    /// The arguments an app has in App Settings, once it's the one in the App field.
    fn fill_arguments(&mut self) {
        if self.args_of == self.app_path {
            return;
        }
        self.args_of = self.app_path.clone();
        if let Some(a) = app_settings::find(&self.cfg.apps, &self.app_path) {
            self.app_args = a.args.clone();
        }
    }

    #[cfg(target_os = "linux")]
    fn launcher_tab(&mut self, ui: &mut egui::Ui, st: &Status) {
        self.apply_picked();
        self.take_dropped_app();
        self.fill_arguments();
        let steamvr = st.steamvr || self.steamvr.is_some();
        self.headset_modes(ui, steamvr, st.service || self.service.is_some());
        self.modes_into_steamvr(steamvr);
        theme::section(ui, "SteamVR with our driver", |ui| {
            theme::note(ui, "Starts SteamVR with the PS VR2 driver. Games you start from Steam then run in the headset.");
            ui.horizontal(|ui| {
                let state = if st.steamvr { "Running" } else if self.steamvr.is_some() { "Starting" } else { "Stopped" };
                if ui.add_enabled(!steamvr, theme::primary("Start SteamVR")).clicked() {
                    self.start_steamvr();
                }
                if ui.add_enabled(steamvr, egui::Button::new("Stop SteamVR")).clicked() {
                    self.stop_steamvr();
                }
                ui.label(egui::RichText::new(state).color(if st.steamvr { theme::LIT } else { theme::SLATE }).font(theme::bold(14.0)));
            });
            ui.horizontal(|ui| {
                if ui.button("Detect Steam").on_hover_text("Find Steam's and SteamVR's install folders.").clicked() {
                    let (root, vr, note) = detect_steam();
                    if let Some(root) = root {
                        self.cfg.steam_root = root.display().to_string();
                    }
                    self.cfg.steamvr_dir = vr.map(|v| v.display().to_string()).unwrap_or_default();
                    self.compositor = None;
                    let saved = save_config(&self.cfg).map(|_| " (saved)").unwrap_or(" (couldn't save the settings)");
                    self.message = format!("{note}{saved}");
                }
                theme::note(ui, &format!(
                    "Steam: {}   SteamVR: {}",
                    if self.cfg.steam_root.is_empty() { "default" } else { &self.cfg.steam_root },
                    if self.cfg.steamvr_dir.is_empty() { "default" } else { &self.cfg.steamvr_dir }
                ));
            });
        });

        theme::section(ui, "Play area", |ui| {
            theme::note(ui, "Use the square from Settings, or draw your own room in SteamVR's Room Setup.");
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!steamvr, egui::Button::new("Set Default Play Area"))
                    .on_hover_text("SteamVR gets the square play area from Settings again (your drawn room is backed up).")
                    .on_disabled_hover_text("Close SteamVR first: it owns the play area file while running.")
                    .clicked()
                {
                    self.set_default_play_area();
                }
                if ui
                    .add_enabled(!st.service, egui::Button::new("Set Custom Play Area"))
                    .on_hover_text("How to open SteamVR's Room Setup in the headset: set the floor, then trace your play area (starts SteamVR if needed).")
                    .on_disabled_hover_text("Stop Monado OpenXR first: SteamVR needs the headset.")
                    .clicked()
                {
                    self.set_custom_play_area(steamvr);
                }
                if ui
                    .add_enabled(!st.service, egui::Button::new("Set Custom Play Area (legacy)"))
                    .on_hover_text("SteamVR's older desktop Room Setup tool (starts SteamVR if needed).")
                    .on_disabled_hover_text("Stop Monado OpenXR first: SteamVR needs the headset.")
                    .clicked()
                {
                    self.set_custom_play_area_legacy(steamvr);
                }
            });
        });

        theme::section(ui, "OpenXR with Monado", |ui| {
            theme::note(ui, "Runs Monado's own OpenXR service instead of SteamVR, for native OpenXR apps.");
            ui.horizontal(|ui| {
                let running = st.service || self.service.is_some();
                if ui.add_enabled(!running, theme::primary("Start Monado OpenXR")).clicked() {
                    self.start_service();
                }
                if ui.add_enabled(running, egui::Button::new("Stop Monado OpenXR")).clicked() {
                    self.stop_service();
                }
                let state = if st.service { "Running" } else if self.service.is_some() { "Starting" } else { "Stopped" };
                ui.label(egui::RichText::new(state).color(if st.service { theme::LIT } else { theme::SLATE }).font(theme::bold(14.0)));
            });
            ui.horizontal(|ui| {
                if ui
                    .button("Detect Xrizer")
                    .on_hover_text("Looks for Xrizer on this PC. Xrizer runs OpenVR (SteamVR) games on an OpenXR runtime, here Monado.")
                    .clicked()
                {
                    self.detect_xrizer();
                }
                let found = !self.cfg.xrizer_path.is_empty();
                let mut use_xrizer = found && self.cfg.use_xrizer;
                let running = st.service || self.service.is_some();
                if ui
                    .add_enabled(found, egui::Checkbox::new(&mut use_xrizer, "Use Xrizer"))
                    .on_hover_text("On: while Monado OpenXR runs, Xrizer is the OpenVR runtime, so SteamVR games (OpenVR) run on Monado through it. Off (default): Monado runs OpenXR apps; Windows OpenXR games in any Proton reach it through DriverKit's Proton VR setup, which runs no OpenVR games. OpenVR's runtime list is put back when Monado stops.")
                    .on_disabled_hover_text("Detect Xrizer first: it has to be installed.")
                    .changed()
                {
                    self.cfg.use_xrizer = use_xrizer;
                    let _ = save_config(&self.cfg);
                    if running {
                        // Xrizer, or the Proton VR setup in its place (the list as it was before Monado kept).
                        self.give_back_openvr();
                        self.take_openvr();
                    }
                }
                if found {
                    ui.label(egui::RichText::new(&self.cfg.xrizer_path).color(theme::SLATE));
                }
            });
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label("App");
                let w = (ui.available_width() - 100.0).max(200.0);
                let field = ui.add(egui::TextEdit::singleline(&mut self.app_path).hint_text("Path to an OpenXR app, or drop one here").desired_width(w));
                // Files dragged over the tab go here, wherever they're let go: lit, and brought into view.
                if self.drag_over && self.app_settings.is_none() {
                    field.scroll_to_me(None);
                    ui.painter().rect(field.rect, egui::CornerRadius::same(8), theme::TILE, egui::Stroke::new(2.0, theme::LIT), egui::StrokeKind::Outside);
                    let text = ui.painter().layout_no_wrap("Drop it to pick it".into(), egui::FontId::proportional(14.0), theme::GRAPHITE);
                    ui.painter().galley(egui::pos2(field.rect.left() + 8.0, field.rect.center().y - text.size().y / 2.0), text, theme::GRAPHITE);
                }
                let picking = self.picker.lock().unwrap().open;
                if ui.add_enabled(!picking, egui::Button::new("Browse...")).clicked() {
                    self.open_picker(ui.ctx(), PickFor::App);
                }
            });
            ui.horizontal(|ui| {
                ui.label("Arguments");
                let w = (ui.available_width()).max(200.0);
                ui.add(egui::TextEdit::singleline(&mut self.app_args).desired_width(w));
            });
            ui.horizontal(|ui| {
                let running = self.app.is_some();
                if ui.add_enabled(!running, egui::Button::new("Launch app")).clicked() {
                    self.launch_app();
                }
                if ui.add_enabled(running, egui::Button::new("Stop app")).clicked() {
                    self.stop_app();
                }
                if ui.button("App Settings").on_hover_text("A render size and arguments of its own for an app.").clicked() {
                    self.app_settings = Some(app_settings::Dialog::new(&self.cfg.apps));
                }
            });
            ui.add_space(6.0);
            theme::note(ui, "Native OpenXR apps started elsewhere (monado-service must be running):");
            // Only real paths: blank until a compiled build (Monado's OpenXR runtime file) is found on this PC.
            let manifest = self.cfg.manifest();
            let built = manifest.is_file();
            let xr = format!("XR_RUNTIME_JSON={}", manifest.display());
            copy_row(ui, if built { &xr } else { "" });
            theme::note(ui, "Steam games on Monado: nothing to add while monado-service runs from here (it is the OpenXR runtime meanwhile, and games in Proton's container reach it). With a driver from before 2026-12-17, or monado-service started elsewhere, Properties > Launch Options:");
            let pv = format!("PRESSURE_VESSEL_FILESYSTEMS_RW={}/monado_comp_ipc", runtime_dir());
            let steam = format!("{xr} {pv} %command%");
            copy_row(ui, if built { &steam } else { "" });
        });
    }

    /// The driver to register: the first build SteamVR can load inside Steam's runtime container (the Compile Driver
    /// tab's install, this app's driver build, the kit's container build next to it).
    fn registrable_plugin(&mut self) -> Option<PathBuf> {
        if let Some((t, p)) = &self.reg_cache {
            if t.elapsed() < Duration::from_secs(5) {
                return p.clone();
            }
        }
        let p = self.find_registrable_plugin();
        self.reg_cache = Some((Instant::now(), p.clone()));
        p
    }

    #[cfg(target_os = "linux")]
    fn find_registrable_plugin(&self) -> Option<PathBuf> {
        let mut builds: Vec<PathBuf> = driver_env().into_iter().filter(|(k, _)| k == "MONADO_BUILD").map(|(_, v)| PathBuf::from(v)).collect();
        builds.push(PathBuf::from(&self.cfg.monado_build));
        builds.push(Path::new(&self.cfg.test_kit).join("../trial/build-steamvr"));
        builds
            .into_iter()
            .map(|b| b.join("steamvr-monado-psvr2"))
            .map(|p| p.canonicalize().unwrap_or(p))
            .find(|p| container_problems(p).is_ok_and(|m| m.is_empty()))
    }

    #[cfg(target_os = "linux")]
    /// Compile and install on a thread: the compile script built into this app (build-driver.sh, so an AppImage of
    /// DriverKit can install and update everything), source always our GitHub repository. Its output drives the
    /// progress bar. When it's done, this app uses the new build and kit (saved), and driver.env tells the scripts.
    fn start_compile(&mut self, steamvr_running: bool) {
        if steamvr_running {
            self.message = "Close SteamVR first: it has the driver loaded.".into();
            return;
        }
        let dest = self.cfg.install_dir.trim().to_string();
        if dest.is_empty() {
            self.message = "Pick an install location first.".into();
            return;
        }
        if let Err(e) = fs::create_dir_all(&dest) {
            self.message = format!("Can't create {dest}: {e}");
            return;
        }
        let script = Path::new(&dest).join("build-driver.sh");
        if let Err(e) = fs::write(&script, BUILD_SCRIPT) {
            self.message = format!("Can't write {}: {e}", script.display());
            return;
        }
        let _ = save_config(&self.cfg);
        *self.build.lock().unwrap() = BuildState { running: true, ..Default::default() };
        let state = self.build.clone();
        let compile_ref = self.cfg.compile_ref.trim().to_string();
        // v0.1 has no hand tracking: the checkbox is greyed out for it, and the flag isn't passed.
        let hand_tracking = self.cfg.compile_hand_tracking && ref_has_hand_tracking(&compile_ref);
        let recolor = self.cfg.compile_recolor && ref_has_recolor(&compile_ref);
        let log = Path::new(&dest).join("compile-output.log");
        self.message = format!("Compiling into {dest} (log {})", log.display());
        thread::spawn(move || {
            // All that is shown, errors too.
            let out = Arc::new(Mutex::new(fs::File::create(&log).ok()));
            let mut cmd = Command::new("bash");
            cmd.arg(&script).args(["--dest", &dest]);
            cmd.arg(if hand_tracking { "--hand-tracking" } else { "--no-hand-tracking" });
            if recolor {
                cmd.arg("--recolor");
            }
            if !compile_ref.is_empty() {
                cmd.args(["--ref", &compile_ref]);
            }
            let child = cmd
                .stdin(Stdio::null())
                .stdout(Stdio::piped())
                .stderr(Stdio::piped())
                .spawn();
            let mut child = match child {
                Ok(c) => c,
                Err(e) => {
                    let mut st = state.lock().unwrap();
                    st.running = false;
                    let why = format!("couldn't run {}: {e}", script.display());
                    if let Some(f) = out.lock().unwrap().as_mut() {
                        let _ = writeln!(f, "ERROR: {why}");
                    }
                    st.result = Some(Err(why));
                    return;
                }
            };
            let stderr = child.stderr.take();
            let (st2, out2) = (state.clone(), out.clone());
            let err_thread = thread::spawn(move || {
                use std::io::BufRead;
                if let Some(e) = stderr {
                    for line in std::io::BufReader::new(e).lines().map_while(Result::ok) {
                        if let Some(f) = out2.lock().unwrap().as_mut() {
                            let _ = writeln!(f, "{line}");
                        }
                        st2.lock().unwrap().lines.push(line);
                    }
                }
            });
            {
                use std::io::BufRead;
                let stdout = child.stdout.take().expect("piped stdout");
                for line in std::io::BufReader::new(stdout).lines().map_while(Result::ok) {
                    if let Some(f) = out.lock().unwrap().as_mut() {
                        let _ = writeln!(f, "{line}");
                    }
                    let mut st = state.lock().unwrap();
                    if let Some(n) = line.strip_prefix("STEP ").and_then(|r| r.split('/').next()).and_then(|n| n.parse().ok()) {
                        st.step = n;
                    }
                    if let Some((d, t)) = ninja_progress(&line) {
                        st.done = d;
                        st.total = t;
                    } else {
                        st.lines.push(line);
                        let n = st.lines.len();
                        if n > 400 {
                            st.lines.drain(0..n - 400);
                        }
                    }
                }
            }
            let _ = err_thread.join();
            let ok = child.wait().map(|s| s.success()).unwrap_or(false);
            let mut st = state.lock().unwrap();
            st.running = false;
            st.result = Some(if ok {
                Ok(dest)
            } else {
                Err(st.lines.iter().rev().find(|l| l.starts_with("ERROR")).cloned().unwrap_or_else(|| "The compile failed: see the log.".into()))
            });
        });
    }

    #[cfg(target_os = "linux")]
    /// Install dependencies: install-deps.sh (built into this app) as root through pkexec, which asks for the password
    /// in a desktop dialog; with --hand-tracking when Compile Hand Tracking is ticked. Its output shows below.
    fn start_install_deps(&mut self) {
        let script = config_dir().join("install-deps.sh");
        // Our copy of the xr-hardware udev rules goes beside it: install-deps.sh installs it from udev/ next to itself.
        let rules = config_dir().join("udev").join("70-xrhardware.rules");
        if let Err(e) = fs::create_dir_all(config_dir().join("udev"))
            .and_then(|_| fs::write(&script, DEPS_SCRIPT))
            .and_then(|_| fs::write(&rules, UDEV_RULES))
        {
            self.message = format!("Can't write {} and {}: {e}", script.display(), rules.display());
            return;
        }
        let ht = self.cfg.compile_hand_tracking;
        let rc = self.cfg.compile_recolor && ref_has_recolor(&self.cfg.compile_ref);
        let rc_script = config_dir().join("install-recolor.sh");
        if rc {
            if let Err(e) = fs::write(&rc_script, RECOLOR_SCRIPT) {
                self.message = format!("Can't write {}: {e}", rc_script.display());
                return;
            }
        }
        let _ = save_config(&self.cfg);
        let mut args = vec![script.display().to_string()];
        args.push(if ht { "--hand-tracking" } else { "--no-hand-tracking" }.into());
        if rc {
            args.push("--recolor".into());
        }
        if Command::new("pkexec").arg("--version").stdout(Stdio::null()).stderr(Stdio::null()).status().is_err() {
            self.message = format!("pkexec isn't installed: run this in a terminal instead: bash {}", args.join(" "));
            return;
        }
        let mut cmd = vec!["bash".to_string()];
        cmd.extend(args);
        // Recolor's runtime and model go into your home folder as you, after the packages (curl) are in.
        let then = if rc { Some(vec!["bash".to_string(), rc_script.display().to_string()]) } else { None };
        run_as_root(self.deps.clone(), "Installing dependencies...", cmd, then, |st, code| match code {
            Some(0) => Ok(if st.lines.iter().any(|l| l.contains("everything is installed")) {
                "Everything needed is already installed.".to_string()
            } else {
                format!("Dependencies installed. {}", st.controllers.unwrap_or_default()).trim_end().to_string()
            }),
            // pkexec: 126 = the password dialog was dismissed, 127 = not authorized
            Some(126) | Some(127) => Err("Not installed: the password wasn't given.".to_string()),
            _ => Err(st.lines.iter().rev().find(|l| l.starts_with("ERROR")).cloned().unwrap_or_else(|| "Installing the dependencies failed: see the output.".into())),
        });
    }

    #[cfg(target_os = "linux")]
    /// Set XR Hardware Rules: our copy of the xr-hardware udev rules (built into this app) as
    /// /etc/udev/rules.d/70-xrhardware.rules, always, then udev reloads its rules and the controllers that are on are turned
    /// off, so they connect with them. Install dependencies skips the rules when the file is already the same, and then didn't reload either:
    /// a user's controllers (2026-12-06) stayed unusable with "[ok] udev rules" until the rules were installed again.
    /// The only place (with Install dependencies) that asks for a password: saving a setting never does.
    fn start_set_udev_rules(&mut self) {
        let rules = config_dir().join("udev").join("70-xrhardware.rules");
        if let Err(e) = fs::create_dir_all(config_dir().join("udev")).and_then(|_| fs::write(&rules, UDEV_RULES)) {
            self.message = format!("Can't write {}: {e}", rules.display());
            return;
        }
        self.gamepad_rules_at = None;
        // (71: the version of 2026-12-20 had the gamepad's rule there.)
        let script = format!(
            "set -e; mkdir -p /etc/udev/rules.d; install -m 644 '{}' /etc/udev/rules.d/70-xrhardware.rules; \
             rm -f /etc/udev/rules.d/71-psvr2-sense-gamepad.rules; \
             echo 'udev rules installed: /etc/udev/rules.d/70-xrhardware.rules'; udevadm control --reload-rules; \
             udevadm trigger; echo 'udev reloaded'",
            rules.display()
        );
        if Command::new("pkexec").arg("--version").stdout(Stdio::null()).stderr(Stdio::null()).status().is_err() {
            self.message = format!(
                "pkexec isn't installed: run this in a terminal instead: sudo install -m 644 {} /etc/udev/rules.d/70-xrhardware.rules && sudo udevadm control --reload-rules && sudo udevadm trigger",
                rules.display()
            );
            return;
        }
        run_as_root(self.deps.clone(), "Setting the XR hardware rules...", vec!["sh".into(), "-c".into(), script], None, |st, code| match code {
            Some(0) => Ok(format!("XR hardware rules set. {}", st.controllers.unwrap_or_default()).trim_end().to_string()),
            Some(126) | Some(127) => Err("Not set: the password wasn't given.".to_string()),
            _ => Err(st.lines.last().cloned().unwrap_or_else(|| "Setting the XR hardware rules failed: see the output.".into())),
        });
    }

    #[cfg(target_os = "linux")]
    fn compile_tab(&mut self, ui: &mut egui::Ui, st: &Status) {
        self.apply_picked();
        let steamvr = st.steamvr || self.steamvr.is_some();
        let (running, frac, done, total, step, result, tail) = {
            let b = self.build.lock().unwrap();
            let tail: Vec<String> = b.lines.iter().rev().take(10).rev().cloned().collect();
            (b.running, b.fraction(), b.done, b.total, b.step, b.result.clone(), tail)
        };
        theme::section(ui, "Compile the driver", |ui| {
            theme::note(ui, "Downloads PSVR2-DriverKit from GitHub (the latest, or a release you pick under Version) and builds everything into one folder: the SteamVR driver, Monado's OpenXR service, the launch scripts and tools, and a new PSVR2-DriverKit app. This app then uses that folder.");
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                ui.label("Install location");
                let w = (ui.available_width() - 200.0).max(240.0);
                ui.add(egui::TextEdit::singleline(&mut self.cfg.install_dir).desired_width(w));
                let picking = self.picker.lock().unwrap().open;
                if ui.add_enabled(!picking, egui::Button::new("Browse...")).clicked() {
                    self.open_picker(ui.ctx(), PickFor::InstallDir);
                }
                if ui.button("Default").on_hover_text(default_install_dir()).clicked() {
                    self.cfg.install_dir = default_install_dir();
                }
            });
            // Version: nightly (the latest on main, the default) or a release to roll back to.
            {
                let mut rel = self.releases.lock().unwrap();
                if !rel.fetched && !rel.running {
                    rel.running = true;
                    let state = self.releases.clone();
                    thread::spawn(move || {
                        let r = list_releases();
                        let mut st = state.lock().unwrap();
                        st.running = false;
                        st.fetched = true;
                        match r {
                            Ok(t) => {
                                st.tags = t;
                                st.error = None;
                            }
                            Err(e) => st.error = Some(e),
                        }
                    });
                }
            }
            let (tags, rel_running, rel_error) = {
                let rel = self.releases.lock().unwrap();
                (rel.tags.clone(), rel.running, rel.error.clone())
            };
            ui.horizontal(|ui| {
                ui.label("Version:");
                let shown = if self.cfg.compile_ref.is_empty() { "Nightly".to_string() } else { format!("Release {}", self.cfg.compile_ref) };
                // As wide as its longest entry.
                let mut names = vec!["Nightly".to_string(), shown.clone()];
                names.extend(tags.iter().map(|t| format!("Release {t}")));
                let text = names
                    .into_iter()
                    .map(|n| egui::WidgetText::from(n).into_galley(ui, None, f32::INFINITY, egui::TextStyle::Button).size().x)
                    .fold(0.0, f32::max);
                let space = ui.spacing();
                let width = (text + 2.0 * space.button_padding.x + space.icon_spacing + space.icon_width).ceil();
                ui.add_enabled_ui(!running, |ui| {
                    egui::ComboBox::from_id_salt("compile_ref").selected_text(shown).width(width).show_ui(ui, |ui| {
                        ui.selectable_value(&mut self.cfg.compile_ref, String::new(), "Nightly");
                        // The saved choice stays selectable even when the list couldn't be fetched (offline).
                        let mut all = tags.clone();
                        if !self.cfg.compile_ref.is_empty() && !all.contains(&self.cfg.compile_ref) {
                            all.push(self.cfg.compile_ref.clone());
                        }
                        for t in all {
                            let label = format!("Release {t}");
                            ui.selectable_value(&mut self.cfg.compile_ref, t, label);
                        }
                    });
                });
                if ui.add_enabled(!running && !rel_running, egui::Button::new("Refresh")).on_hover_text("Fetch the list of releases from GitHub again.").clicked() {
                    self.releases.lock().unwrap().fetched = false;
                }
                if rel_running {
                    ui.spinner();
                }
            });
            if let Some(e) = rel_error {
                theme::note(ui, &format!("Release list: {e}. Nightly still works."));
            }
            if self.cfg.compile_ref.is_empty() {
                theme::note(ui, &format!("Source: {REPO_WEB}, the latest on the main branch (nightly)."));
            } else {
                theme::note(ui, &format!("Builds release {}: its driver, scripts and its own DriverKit, which replaces this one. Older releases don't get fixes. To come back to the latest, press Compile Driver in that DriverKit (it builds nightly), then restart it.", self.cfg.compile_ref));
            }
            ui.add_space(6.0);
            let deps_running = self.deps.lock().unwrap().running;
            let ht_ok = ref_has_hand_tracking(&self.cfg.compile_ref);
            // A release without hand tracking shows the box unticked (it won't be built), keeping the saved choice for nightly.
            let mut ht_none = false;
            let ht_value = if ht_ok { &mut self.cfg.compile_hand_tracking } else { &mut ht_none };
            ui.add_enabled(!running && !deps_running && ht_ok, egui::Checkbox::new(ht_value, "Compile Hand Tracking"))
                .on_disabled_hover_text(if ht_ok { "Busy..." } else { "This release has no hand tracking: it came with v0.2." })
                .on_hover_text("Builds Monado's Mercury hand tracking into the driver: needs OpenCV and onnxruntime (Install dependencies adds them; Debian 13, Ubuntu 25.04, Fedora 43 or newer, or any Arch based system), downloads its two models, and the driver gets several hundred MB bigger. A distribution without onnxruntime gets the driver without it. Settings: Hand tracking turns it on and off.");
            let rc_ok = ref_has_recolor(&self.cfg.compile_ref);
            let mut rc_none = false;
            let rc_value = if rc_ok { &mut self.cfg.compile_recolor } else { &mut rc_none };
            ui.add_enabled(!running && !deps_running && rc_ok, egui::Checkbox::new(rc_value, "Compile Camera Recolor (experimental)"))
                .on_disabled_hover_text(if rc_ok { "Busy..." } else { "This release has no recolor: it came with v0.4." })
                .on_hover_text("Experimental, off by default. Builds recolor into the driver: an AI model that colours the headset's black-and-white camera picture for Mixed Reality games, running on your GPU through WebGPU (Vulkan: AMD, Intel or NVIDIA). Install dependencies then also downloads what it needs into your home folder (ONNX Runtime, its WebGPU plugin and the model, about 290 MB, each checked against its SHA-256). Settings: Recolor camera turns it on, for SteamVR (with Direct mode) and Monado.");
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!running && !deps_running, egui::Button::new("Install dependencies"))
                    .on_hover_text(if self.cfg.compile_hand_tracking {
                        if self.cfg.compile_recolor {
                            "Installs the packages compiling needs, with hand tracking's (OpenCV and onnxruntime), using your system's package manager (pacman, apt or dnf), then recolor's ONNX Runtime, WebGPU plugin and model into your home folder. Asks for your password."
                        } else {
                            "Installs the packages compiling needs, with hand tracking's (OpenCV and onnxruntime), using your system's package manager (pacman, apt or dnf). Asks for your password."
                        }
                    } else {
                        "Installs the packages compiling needs, using your system's package manager (pacman, apt or dnf). Asks for your password."
                    })
                    .clicked()
                {
                    self.start_install_deps();
                }
                if ui
                    .add_enabled(!running && !deps_running, egui::Button::new("Set XR Hardware Rules"))
                    .on_hover_text("Installs our udev rules for the PS VR2 and the Sense controllers (/etc/udev/rules.d/70-xrhardware.rules) again and turns off the Sense controllers that are on, because the rules only count from when they connect: press PS on each to turn it on again. For controllers that connect but aren't found. Asks for your password.")
                    .clicked()
                {
                    self.start_set_udev_rules();
                }
                if ui
                    .add_enabled(!running && !steamvr && !deps_running, theme::primary("Compile Driver"))
                    .on_disabled_hover_text(if steamvr { "Close SteamVR first: it has the driver loaded." } else { "Compiling..." })
                    .clicked()
                {
                    self.start_compile(steamvr);
                }
                let checking = self.check.lock().unwrap().running;
                if ui
                    .add_enabled(!running && !checking, egui::Button::new("Check for Updates"))
                    .on_hover_text("Is the installed build the latest on GitHub, is there a newer one, or is nothing installed yet?")
                    .clicked()
                {
                    let dest = PathBuf::from(self.cfg.install_dir.trim());
                    *self.check.lock().unwrap() = CheckState { running: true, result: None };
                    let state = self.check.clone();
                    thread::spawn(move || {
                        let r = check_build(&dest);
                        *state.lock().unwrap() = CheckState { running: false, result: Some(r) };
                    });
                }
                if running || checking {
                    ui.spinner();
                }
            });
            if let Some(r) = self.check.lock().unwrap().result.clone() {
                let (color, text) = match r {
                    CheckResult::UpToDate(t) => (theme::LIT, t),
                    CheckResult::NewBuild(t) => (theme::PS_BLUE.gamma_multiply(1.4), t),
                    CheckResult::NotInstalled(t) => (theme::SLATE, t),
                    CheckResult::Failed(t) => (theme::FAULT, t),
                };
                ui.label(egui::RichText::new(text).color(color).font(theme::bold(13.0)));
            }
            {
                let d = self.deps.lock().unwrap();
                if d.running {
                    ui.horizontal(|ui| {
                        ui.spinner();
                        ui.label(d.busy.as_str());
                    });
                }
                if let Some(r) = &d.result {
                    match r {
                        Ok(t) => ui.colored_label(theme::LIT, t),
                        Err(e) => ui.colored_label(theme::FAULT, e),
                    };
                }
                if d.running || d.result.is_some() {
                    let tail: Vec<&String> = d.lines.iter().rev().take(8).collect();
                    if !tail.is_empty() {
                        egui::Frame::new().fill(theme::FIELD).corner_radius(egui::CornerRadius::same(8)).inner_margin(egui::Margin::same(10)).show(ui, |ui| {
                            ui.set_width(ui.available_width());
                            for l in tail.into_iter().rev() {
                                ui.label(egui::RichText::new(l).monospace().size(12.0).color(theme::SLATE));
                            }
                        });
                    }
                }
            }
            if running || result.is_some() {
                let text = match (running, &result) {
                    (true, _) if step == 3 && total > 0 => format!("Compiling {done} of {total}"),
                    (true, _) => ["Starting", "Downloading the source", "Configuring", "Compiling", "Building PSVR2-DriverKit and tools", "Saving the install location"][step.min(5) as usize].to_string(),
                    (false, Some(Ok(_))) => "Done".to_string(),
                    _ => "Failed".to_string(),
                };
                ui.add(egui::ProgressBar::new(frac).text(egui::RichText::new(text).color(theme::GRAPHITE)).fill(theme::PS_BLUE).corner_radius(egui::CornerRadius::same(6)));
            }
            if let Some(r) = &result {
                match r {
                    Ok(dest) => {
                        let build = Path::new(dest).join("build");
                        let kit = Path::new(dest).join("kit");
                        if self.cfg.monado_build != build.display().to_string() {
                            // Everything launched from here uses the new build and kit from now on.
                            self.cfg.monado_build = build.display().to_string();
                            if kit.join("launch-steamvr.sh").exists() {
                                self.cfg.test_kit = kit.display().to_string();
                            }
                            let _ = save_config(&self.cfg);
                            self.message = format!("Compiled into {dest}. SteamVR and monado-service now start from there.");
                        }
                        match app_not_updated(&tail) {
                            None => ui.colored_label(theme::LIT, format!("Installed in {dest}. The new app is {}/PSVR2-DriverKit.", kit.display())),
                            Some(why) => ui.colored_label(theme::LIT, format!("The driver is installed in {dest}. Warning: the DriverKit app wasn't updated, {why}. See below.")),
                        };
                    }
                    Err(e) => {
                        ui.colored_label(theme::FAULT, e);
                    }
                }
            }
            if !tail.is_empty() {
                egui::Frame::new().fill(theme::FIELD).corner_radius(egui::CornerRadius::same(8)).inner_margin(egui::Margin::same(10)).show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    for l in &tail {
                        ui.label(egui::RichText::new(l).monospace().size(12.0).color(theme::SLATE));
                    }
                });
            }
        });

        theme::section(ui, "Register with SteamVR", |ui| {
            let plugin = self.registrable_plugin().unwrap_or_else(|| Path::new(&self.cfg.monado_build).join("steamvr-monado-psvr2"));
            let list = external_drivers().map(|(_, l)| l).unwrap_or_default();
            let ours = list.iter().any(|p| p.trim_end_matches('/').ends_with("steamvr-monado-psvr2"));
            // Registered, but not this (container-ready) copy: Register replaces it.
            let current = list.iter().any(|p| Path::new(p.trim_end_matches('/')) == plugin.as_path());
            let sony = list.iter().any(|p| p.contains("PlayStation VR2 App"));
            theme::note(ui, "When our driver is registered, Steam starts SteamVR with it, from the Library or from any game. Unregister only removes our driver; it doesn't register any other.");
            ui.horizontal(|ui| {
                let (color, text) = match (ours, sony) {
                    (true, _) if !current => (theme::FAULT, "The registered copy of our driver can't load when Steam starts SteamVR: Register replaces it with this one"),
                    (true, _) => (theme::LIT, "Our driver is registered"),
                    (false, true) => (theme::SLATE, "Sony's PS VR2 driver is registered"),
                    _ => (theme::SLATE, "No PS VR2 driver is registered"),
                };
                ui.label(egui::RichText::new(text).color(color).font(theme::bold(14.0)));
            });
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!steamvr && !current && plugin.join("driver.vrdrivermanifest").exists(), theme::primary("Register our driver"))
                    .on_disabled_hover_text(if steamvr { "Close SteamVR first." } else if current { "Already registered." } else { "Compile the driver first." })
                    .clicked()
                {
                    self.message = match container_problems(&plugin) {
                        Ok(m) if m.is_empty() => register_driver(&plugin).unwrap_or_else(|e| format!("Couldn't register: {e}")),
                        Ok(m) => format!(
                            "Not registered: SteamVR started by Steam runs inside Steam's runtime, which lacks {} needed by {}. Compile the driver on this tab first (it bundles them).",
                            m.join(", "),
                            plugin.display()
                        ),
                        Err(e) => format!("Not registered: {e}"),
                    };
                }
                if ui
                    .add_enabled(!steamvr && ours, egui::Button::new("Unregister"))
                    .on_disabled_hover_text(if steamvr { "Close SteamVR first." } else { "Our driver isn't registered." })
                    .clicked()
                {
                    self.message = unregister_driver().unwrap_or_else(|e| format!("Couldn't unregister: {e}"));
                }
            });
            ui.label(egui::RichText::new(format!("Driver: {}", plugin.display())).color(theme::SLATE).size(12.0));
        });

        theme::section(ui, "SteamVR features", |ui| {
            theme::note(ui, "Turns on SteamVR's camera features for the PS VR2, permanently: the camera, Room View as the full camera picture (headset button or double-press PS), and the camera when you get near your play-area walls. Room setup needs nothing here: the driver offers it itself.");
            let file = steamvr_settings_file(&self.cfg.steam_root);
            let on = fs::read_to_string(&file)
                .ok()
                .and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok())
                .map(|v| psvr2_settings_on(&v))
                .unwrap_or(0);
            let all = on == PSVR2_STEAMVR_SETTINGS.len();
            ui.label(egui::RichText::new(if all { "All PS VR2 camera features are on".to_string() } else { format!("{on} of {} PS VR2 camera features are on", PSVR2_STEAMVR_SETTINGS.len()) })
                .font(theme::bold(14.0))
                .color(if all { theme::LIT } else { theme::SLATE }));
            let backup = config_dir().join("steamvr.vrsettings.before-psvr2");
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!steamvr && !all, theme::primary("Turn on PS VR2 features"))
                    .on_disabled_hover_text(if steamvr { "Close SteamVR first: it rewrites its settings while running." } else { "Already on." })
                    .clicked()
                {
                    self.message = apply_psvr2_settings(&file).unwrap_or_else(|e| format!("Couldn't change SteamVR's settings: {e}"));
                }
                if ui
                    .add_enabled(!steamvr && backup.exists(), egui::Button::new("Undo"))
                    .on_hover_text("Puts SteamVR's settings back from the backup made when the features were turned on.")
                    .on_disabled_hover_text(if steamvr { "Close SteamVR first." } else { "Nothing to undo." })
                    .clicked()
                {
                    self.message = undo_psvr2_settings(&file).unwrap_or_else(|e| format!("Couldn't undo: {e}"));
                }
            });
            ui.label(egui::RichText::new(format!("Settings file: {}", file.display())).color(theme::SLATE).size(12.0));
            ui.add_space(8.0);
            // The GPU queue SteamVR's compositor may use: CAP_SYS_NICE on its launcher, changed only when the user presses
            // a button (never by default). Games aren't affected.
            let (launcher, state) = self.compositor();
            let mut wanted = None;
            ui.horizontal(|ui| {
                ui.label(egui::RichText::new("GPU queue:").font(theme::bold(14.0)));
                for (high, name, about) in [
                    (true, "High Priority", "SteamVR's own setup step: gives its compositor launcher the CAP_SYS_NICE capability, so SteamVR can render ahead of the game and reproject frames a game misses (without it they can show as a bright/dark flicker). Only SteamVR's compositor gets it, not games. Asks for your password. A SteamVR update can undo it; press it again then."),
                    (false, "Regular Priority", "Takes the CAP_SYS_NICE capability away from SteamVR's compositor launcher again: SteamVR renders at the same priority as games, without reprojection, so frames a game misses can flicker. Asks for your password."),
                ] {
                    if ui
                        .add_enabled(state == Ok(!high), egui::Button::new(name).selected(state == Ok(high)))
                        .on_hover_text(about)
                        .on_disabled_hover_text(state.err().unwrap_or("In use now."))
                        .clicked()
                    {
                        wanted = Some(high);
                    }
                }
            });
            if let Err(why) = state {
                theme::note(ui, &format!("{why}."));
            }
            if let (Some(high), Some(launcher)) = (wanted, launcher) {
                let change = if high { "CAP_SYS_NICE=eip" } else { "-r" };
                self.message = match Command::new("pkexec").args(["setcap", change]).arg(&launcher).status() {
                    Ok(s) if s.success() => {
                        self.compositor = None; // check again now
                        format!("GPU queue: {} for SteamVR's compositor. Restart SteamVR.", if high { "High Priority" } else { "Regular Priority" })
                    }
                    Ok(s) if matches!(s.code(), Some(126) | Some(127)) => "Not changed: the password wasn't given.".to_string(),
                    Ok(s) => format!("setcap failed ({s}): is libcap installed (Install dependencies)?"),
                    Err(e) => format!("Couldn't run pkexec: {e}"),
                };
            }
        });

        theme::section(ui, "Packages needed to compile", |ui| {
            theme::note(ui, "Install dependencies (above) installs these for you. To do it by hand, copy the line for your distribution into a terminal. With Compile Hand Tracking, also: Arch: opencv onnxruntime-cpu; Debian 13 / Ubuntu 25.04 or newer: libopencv-dev libonnxruntime-dev; Fedora 43 or newer: opencv-devel onnxruntime-devel.");
            for (distro, cmd) in PACKAGES {
                ui.add_space(4.0);
                ui.label(egui::RichText::new(distro).font(theme::bold(14.0)));
                copy_row(ui, cmd);
            }
        });
    }

    #[cfg(target_os = "linux")]
    fn settings_tab(&mut self, ui: &mut egui::Ui, st: &Status) {
        self.stick_calibration_section(ui);
        if self.gamepad_rules_at.is_none_or(|t| t.elapsed() >= Duration::from_secs(1)) {
            let dir = Path::new("/etc/udev/rules.d");
            self.gamepad_rules = gamepad_rules_installed(dir) && !gamepad_rules_old(dir);
            self.gamepad_rules_old = gamepad_rules_old(dir);
            self.gamepad_rules_at = Some(Instant::now());
        }
        theme::section(ui, "Window", |ui| {
            ui.checkbox(&mut self.cfg.keep_running, "Keep running when the window is closed").on_hover_text(
                "DriverKit stays in the tray (KDE, Hyprland and Sway bars, Cinnamon, XFCE, GNOME with the AppIndicator extension). Without a tray, start it again to get the window back. What it started keeps running either way only while DriverKit does: monado-service ends with it.",
            );
        });
        theme::section(ui, "Folders", |ui| {
            let w = (ui.available_width() - 200.0).max(240.0);
            egui::Grid::new("paths").num_columns(2).spacing([12.0, 8.0]).show(ui, |ui| {
                ui.label("Launch scripts and logs");
                ui.add(egui::TextEdit::singleline(&mut self.cfg.test_kit).desired_width(w));
                ui.end_row();
                ui.label("Driver build");
                ui.add(egui::TextEdit::singleline(&mut self.cfg.monado_build).desired_width(w));
                ui.end_row();
                ui.label("Steam");
                ui.add(egui::TextEdit::singleline(&mut self.cfg.steam_root).hint_text("found by Detect Steam").desired_width(w));
                ui.end_row();
                ui.label("SteamVR");
                ui.add(egui::TextEdit::singleline(&mut self.cfg.steamvr_dir).hint_text("default").desired_width(w));
                ui.end_row();
            });
        });
        let sections = [
            (Target::SteamVR, "SteamVR driver settings",
             "Used when SteamVR starts from here, and by the games you then start from Steam."),
            (Target::Monado, "OpenXR service settings",
             "Used by monado-service started from here, and the OpenXR apps on it."),
        ];
        for (target, title, what) in sections {
            theme::section(ui, title, |ui| {
                theme::note(ui, what);
                settings_rows(ui, title, &mut self.cfg.settings, target, (self.gamepad_rules, self.gamepad_rules_old));
                ui.add_space(4.0);
                theme::note(ui, "Environment these settings give:");
                let env: Vec<String> = self.cfg.env(target).iter().map(|(k, v)| format!("{k}={v}")).collect();
                copy_row(ui, &env.join(" "));
            });
        }
        ui.horizontal(|ui| {
            if ui.add(theme::primary("Save settings")).clicked() {
                match save_config(&self.cfg) {
                    Ok(()) => {
                        self.saved_at = Some(Instant::now());
                        self.message = format!("Saved {}", config_path().display());
                        // The rule is looked at when a controller connects: off with them, unless SteamVR is using them.
                        let on = wants_gamepad(&self.cfg);
                        if on != self.gamepad_saved {
                            self.gamepad_saved = on;
                            if !st.steamvr && bt_adapter(Path::new("/sys/class/bluetooth")) {
                                thread::spawn(|| turn_controllers_off(&bluetoothctl, Duration::from_secs(5)));
                            }
                        }
                    }
                    Err(e) => self.message = format!("Couldn't save: {e}"),
                }
            }
            if ui.button("Restore defaults").clicked() {
                let d = Config::default();
                self.cfg.settings = d.settings;
                self.message = "Defaults restored. Save settings to keep them.".into();
            }
        });
        ui.add_space(12.0);
        self.eye_calibration(ui, st);
    }

    /// Optional, so last on the page.
    fn eye_calibration(&mut self, ui: &mut egui::Ui, st: &Status) {
        let state = self.eyes.lock().unwrap().clone();
        theme::section(ui, "Eye tracking", |ui| {
            theme::note(
                ui,
                "Optional, not needed: eye tracking works without it. Calibrating fits it to your own eyes.",
            );
            theme::note(
                ui,
                "With the headset on, look at each dot until it moves (about 30 seconds). Kept only if it makes your eye tracking better.",
            );
            ui.add_space(4.0);
            let program = eye_calibration::program(&self.cfg.monado_build);
            let steamxr = self.compositor().0.unwrap_or_default();
            #[cfg(windows)]
            let steamxr = steamxr.ancestors().nth(3).unwrap_or(Path::new("")).join("steamxr_win64.json");
            #[cfg(unix)]
            let steamxr = steamxr.ancestors().nth(3).unwrap_or(Path::new("")).join("steamxr_linux64.json");
            let runtime = eye_calibration::runtime(st.steamvr, st.service, &steamxr, &self.cfg.manifest());
            #[cfg(windows)]
            let why = if !program.exists() { Some(win::texts::NO_EYE_CALIBRATION) } else { runtime.as_ref().err().copied() };
            #[cfg(unix)]
            let why = if !program.exists() {
                Some("Compile the driver first (Compile Driver tab): this build has no calibration yet.")
            } else {
                runtime.as_ref().err().copied()
            };
            ui.horizontal(|ui| {
                if state.running {
                    if ui.button("Stop").clicked() {
                        eye_calibration::stop(&self.eyes);
                    }
                } else if ui.add_enabled(why.is_none(), egui::Button::new("Calibrate eyes")).clicked() {
                    if let Ok(r) = &runtime {
                        eye_calibration::start(&self.eyes, &program, r);
                    }
                }
                let file = eye_calibration::file();
                if !state.running && file.exists() && ui.button("Remove calibration").clicked() {
                    let line = match fs::remove_file(&file) {
                        Ok(()) => "Calibration removed: eye tracking is as it comes from the headset.".into(),
                        Err(e) => format!("Couldn't remove {}: {e}", file.display()),
                    };
                    self.eyes.lock().unwrap().line = line;
                }
            });
            if state.running {
                ui.ctx().request_repaint_after(Duration::from_millis(200));
            }
            match why {
                _ if !state.line.is_empty() => theme::note(ui, &state.line),
                Some(w) => theme::note(ui, w),
                None => {}
            }
        });
    }
}

impl Launcher {
    fn take_screenshot(&mut self, ctx: &egui::Context) {
        let Some((path, t0, asked)) = self.screenshot.clone() else {
            return;
        };
        ctx.request_repaint();
        if !asked && t0.elapsed() > Duration::from_millis(1500) {
            ctx.send_viewport_cmd(egui::ViewportCommand::Screenshot(egui::UserData::default()));
            self.screenshot = Some((path.clone(), t0, true));
        }
        let shot = ctx.input(|i| {
            i.raw.events.iter().find_map(|e| match e {
                egui::Event::Screenshot { image, .. } => Some(image.clone()),
                _ => None,
            })
        });
        if let Some(img) = shot {
            if let Ok(f) = fs::File::create(&path) {
                let mut enc = png::Encoder::new(std::io::BufWriter::new(f), img.size[0] as u32, img.size[1] as u32);
                enc.set_color(png::ColorType::Rgba);
                enc.set_depth(png::BitDepth::Eight);
                if let Ok(mut w) = enc.write_header() {
                    let _ = w.write_image_data(img.as_raw());
                }
            }
            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        }
    }
}

#[cfg(target_os = "linux")]
/// The compile script (psvr2-test/build-driver.sh), built into the app: DriverKit can compile and update everything
/// on its own (e.g. as an AppImage), without a copy of the kit.
const BUILD_SCRIPT: &str = include_str!("../../build-driver.sh");

#[cfg(target_os = "linux")]
/// Runs @p cmd as root through pkexec (which asks for the password in a desktop dialog) on a thread, its output into
/// @p state; @p finish turns the exit code into the result line.
fn run_as_root(
    state: Arc<Mutex<DepsState>>,
    busy: &str,
    cmd: Vec<String>,
    then: Option<Vec<String>>,
    finish: fn(&DepsState, Option<i32>) -> Result<String, String>,
) {
    *state.lock().unwrap() = DepsState { running: true, busy: busy.to_string(), ..Default::default() };
    thread::spawn(move || {
        use std::io::BufRead;
        let child = Command::new("pkexec")
            .args(&cmd)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn();
        let mut child = match child {
            Ok(c) => c,
            Err(e) => {
                let mut st = state.lock().unwrap();
                st.running = false;
                st.result = Some(Err(format!("couldn't run pkexec: {e}")));
                return;
            }
        };
        let stderr = child.stderr.take();
        let st2 = state.clone();
        let err_thread = thread::spawn(move || {
            if let Some(e) = stderr {
                for line in std::io::BufReader::new(e).lines().map_while(Result::ok) {
                    st2.lock().unwrap().lines.push(line);
                }
            }
        });
        if let Some(out) = child.stdout.take() {
            for line in std::io::BufReader::new(out).lines().map_while(Result::ok) {
                let mut st = state.lock().unwrap();
                st.lines.push(line);
                let n = st.lines.len();
                if n > 400 {
                    st.lines.drain(0..n - 400);
                }
            }
        }
        let _ = err_thread.join();
        let mut code = child.wait().ok().and_then(|s| s.code());
        // New udev rules (both scripts say so). Not under the lock: the window reads the state as it draws.
        if state.lock().unwrap().lines.iter().any(|l| l.contains("udev rules installed")) && bt_adapter(Path::new("/sys/class/bluetooth")) {
            let left = turn_controllers_off(&bluetoothctl, Duration::from_secs(5));
            state.lock().unwrap().controllers = Some(left);
        }
        // Then, if that worked, a step as you (not root), its output below the first's: recolor's packages.
        if let (Some(0), Some(then)) = (code, then) {
            let out = Command::new(&then[0]).args(&then[1..]).stdin(Stdio::null()).output();
            let mut st = state.lock().unwrap();
            match out {
                Ok(o) => {
                    for l in String::from_utf8_lossy(&o.stdout).lines().chain(String::from_utf8_lossy(&o.stderr).lines()) {
                        st.lines.push(l.to_string());
                    }
                    if !o.status.success() {
                        st.lines.push("ERROR: recolor's packages weren't installed (see above)".into());
                        code = Some(1);
                    }
                }
                Err(e) => {
                    st.lines.push(format!("ERROR: couldn't run {}: {e}", then.join(" ")));
                    code = Some(1);
                }
            }
        }
        let mut st = state.lock().unwrap();
        st.running = false;
        let r = finish(&st, code);
        st.result = Some(r);
    });
}

#[cfg(target_os = "linux")]
/// The dependency installer (psvr2-test/install-deps.sh), built into the app like the compile script.
const DEPS_SCRIPT: &str = include_str!("../../install-deps.sh");
#[cfg(target_os = "linux")]
/// Recolor's runtime, WebGPU plugin and model, installed as you (psvr2-test/install-recolor.sh).
const RECOLOR_SCRIPT: &str = include_str!("../../install-recolor.sh");
/// Our copy of Monado's xr-hardware udev rules (udev/70-xrhardware.rules), installed by install-deps.sh.
const UDEV_RULES: &str = include_str!("../../udev/70-xrhardware.rules");
/// Our rules hide the two gamepads Linux makes of the Sense controllers while this file is there, so they needn't change
/// with the setting. In memory only: made again when DriverKit or the SteamVR driver starts.
const GAMEPAD_FLAG: &str = "/dev/shm/psvr2-sense-gamepad";

/// Makes or removes it. No password: anyone may write there.
fn set_gamepad_flag(flag: &Path, on: bool) -> std::io::Result<()> {
    if on {
        fs::write(flag, "")
    } else {
        match fs::remove_file(flag) {
            Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e),
            _ => Ok(()),
        }
    }
}

/// The versions of 2026-12-20 and 21 hid them without looking at that file, in either of these.
fn gamepad_rules_old(dir: &Path) -> bool {
    dir.join("71-psvr2-sense-gamepad.rules").exists()
        || fs::read_to_string(dir.join("70-xrhardware.rules")).is_ok_and(|s| {
            s.lines().any(|l| l.starts_with("SUBSYSTEM==\"input\"") && l.contains("054C:0E45") && !l.contains(GAMEPAD_FLAG))
        })
}

/// Whether the installed rules look at that file (rules from before 2026-12-21 don't).
fn gamepad_rules_installed(dir: &Path) -> bool {
    fs::read_to_string(dir.join("70-xrhardware.rules"))
        .is_ok_and(|s| s.lines().any(|l| l.starts_with("SUBSYSTEM==\"input\"") && l.contains(GAMEPAD_FLAG)))
}
const REPO_WEB: &str = "github.com/mkooner/PSVR2-DriverKit";

fn main() -> eframe::Result<()> {
    // --check [install folder]: what the Compile tab's Check button reports, printed (default: the saved install folder)
    let args: Vec<String> = std::env::args().collect();
    #[cfg(windows)]
    if let Some(code) = win::start(&args) {
        std::process::exit(code);
    }
    #[cfg(target_os = "macos")]
    if let Some(code) = macos::start(&args) {
        std::process::exit(code);
    }
    #[cfg(windows)]
    if let Some(r) = win::setup::run(&args) {
        return r;
    }
    if let Some(i) = args.iter().position(|a| a == "--check") {
        let dest = args.get(i + 1).cloned().unwrap_or_else(|| load_config().install_dir);
        let text = match check_build(Path::new(&dest)) {
            CheckResult::UpToDate(t) | CheckResult::NewBuild(t) | CheckResult::NotInstalled(t) | CheckResult::Failed(t) => t,
        };
        println!("{text}");
        return Ok(());
    }
    if std::env::args().any(|a| a == "--status") {
        // What the launcher sees, without the window (for checks and scripts).
        let mut st = poll_status();
        (st.left, st.right) = bt_controllers();
        let show = |s: Option<bool>| match s {
            Some(true) => "connected",
            Some(false) => "not connected",
            None => "not paired",
        };
        let cfg = load_config();
        println!("headset (USB 054c:0cde): {}", show(Some(st.headset)));
        println!("left controller: {}", show(st.left));
        println!("right controller: {}", show(st.right));
        println!("SteamVR running: {}, monado-service running: {}", st.steamvr, st.service);
        println!("XR_RUNTIME_JSON={}", cfg.manifest().display());
        println!("Steam detection: {}", detect_steam().2);
        for launch in [Target::SteamVR, Target::Monado] {
            let env: Vec<String> = cfg.env(launch).iter().map(|(k, v)| format!("{k}={v}")).collect();
            println!("settings environment for {}: {}", launch.label(), env.join(" "));
        }
        return Ok(());
    }
    // --screenshot: a tall window, so a whole tab fits in the picture.
    let height = if std::env::args().any(|a| a == "--screenshot") { 1500.0 } else { 760.0 };
    let args: Vec<String> = std::env::args().collect();
    let shot = args.iter().position(|a| a == "--screenshot").and_then(|i| {
        let tab = match args.get(i + 2).map(String::as_str) {
            Some("settings") => Tab::Settings,
            #[cfg(any(windows, target_os = "macos"))]
            Some("driver") => Tab::Compile,
            Some("compile") | Some("reload") => Tab::Compile,
            _ => Tab::Launcher,
        };
        args.get(i + 1).map(|p| (PathBuf::from(p), tab))
    });
    if shot.is_none() && background::show_running(&background::socket_path()) {
        println!("DriverKit is running already: its window was asked to show");
        return Ok(());
    }
    let back = Rc::new(RefCell::new(background::start()));
    let wake = back.borrow().wake.clone();
    let app = Rc::new(RefCell::new(Launcher::new(wake.clone())));
    if let Some((path, tab)) = shot {
        let mut a = app.borrow_mut();
        a.tab = tab;
        a.screenshot = Some((path, Instant::now(), false));
        a.quit = true;
        if args.iter().any(|x| x == "reload") {
            a.reload_ask = Some(PathBuf::from("PSVR2-DriverKit"));
        }
    }
    // --background: start without a window (e.g. with the desktop).
    let mut window = !args.iter().any(|a| a == "--background");
    let mut events = None;
    loop {
        if window {
            show_window(&mut events, height, &app, &back, &wake)?;
            let reload = app.borrow_mut().reload.take();
            if let Some(new) = reload {
                #[cfg(windows)]
                let Err(e) = win::launcher::start_after(&new, app.borrow().win.uninstall) else {
                    return Ok(());
                };
                #[cfg(unix)]
                let e = replace_with(&new);
                let mut a = app.borrow_mut();
                a.message = format!("Couldn't start {}: {e}", new.display());
                a.quit = false;
                continue;
            }
            if app.borrow().quit {
                return Ok(());
            }
        }
        window = match wait_without_window(&app, &back) {
            background::Msg::Show => true,
            #[cfg(windows)]
            background::Msg::Quit if app.borrow_mut().quit_waits() => true,
            background::Msg::Quit => return Ok(()),
        };
    }
}

/// Until the window is closed.
fn show_window(
    events: &mut Option<winit::event_loop::EventLoop<eframe::UserEvent>>,
    height: f32,
    app: &Rc<RefCell<Launcher>>,
    back: &Rc<RefCell<background::Background>>,
    wake: &background::Wake,
) -> eframe::Result<()> {
    // The icon is for X11. Wayland's taskbars take the menu entry's, found by the app id (build-driver.sh installs it).
    let icon = eframe::icon_data::from_png_bytes(include_bytes!("../assets/icon/256.png")).unwrap_or_default();
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size([980.0, height])
            .with_min_inner_size([720.0, 520.0])
            .with_title("PSVR2-DriverKit")
            .with_app_id("PSVR2-DriverKit")
            .with_icon(icon),
        ..Default::default()
    };
    let (app, back, wake2) = (app.clone(), back.clone(), wake.clone());
    let link = Rc::new(RefCell::new(window::Link::default()));
    let link2 = link.clone();
    let result = window::run(
        events,
        options,
        &link,
        Box::new(move |cc| {
            app.borrow_mut().attach(cc);
            wake2.set(Some(cc.egui_ctx.clone()));
            link2.borrow_mut().ctx = Some(cc.egui_ctx.clone());
            Ok(Box::new(Window { app, back, link: link2, drops_asked: false }))
        }),
    );
    wake.set(None);
    result
}

/// No window: what was started is looked after, until the tray or another DriverKit wants something.
fn wait_without_window(app: &Rc<RefCell<Launcher>>, back: &Rc<RefCell<background::Background>>) -> background::Msg {
    loop {
        let m = back.borrow().rx.recv_timeout(Duration::from_millis(500));
        match m {
            Ok(m) => return m,
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {
                let mut a = app.borrow_mut();
                a.reap();
                a.pictures = [None, None, None];
                back.borrow_mut().set_text(a.tray_text());
            }
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => return background::Msg::Show,
        }
    }
}
