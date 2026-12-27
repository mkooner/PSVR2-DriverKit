// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! What DriverKit has on Linux and a Mac hasn't, shown greyed out in its usual place with the reason. To take one away for good,
//! delete its line in CONTROLS or SETTINGS: a section without controls goes too. Nothing here can do anything: it is only drawn.

use crate::{choices, dropdown, theme, Kind, Setting};
use eframe::egui;

/// Three kinds, kept apart as in docs/macos-port/APP_MACOS.md.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Why {
    LinuxOnly(&'static str),
    NotBuilt(&'static str),
    WaitsForHeadset(&'static str),
}

impl Why {
    pub fn text(self) -> &'static str {
        match self {
            Why::LinuxOnly(t) | Why::NotBuilt(t) | Why::WaitsForHeadset(t) => t,
        }
    }
}

use Why::{LinuxOnly, NotBuilt, WaitsForHeadset};

const STEAMVR: Why = NotBuilt("Not on macOS: Valve ended SteamVR for the Mac in 2020.");
const SERVICE: Why = NotBuilt("Not on macOS: there is no service to start. The driver is loaded into the app you launch.");
const NOT_YET: Why = NotBuilt("Not built for macOS yet.");
const PASSTHROUGH: Why = NotBuilt("Not on macOS yet: only monado-service uses it, which isn't built for the Mac.");
const LATER: Why = WaitsForHeadset("Not on macOS yet: it comes after the first picture in the headset.");
const LINUX: Why = LinuxOnly("Not on macOS: it is a part of Linux.");
const WAYVR: Why = LinuxOnly("Not on macOS: WayVR is a program for Linux.");
const LINUX_STEAMVR: Why = LinuxOnly("Not on macOS: it is for SteamVR on Linux.");

/// On the controllers' tiles, in place of a state: nothing looks for them.
pub const CONTROLLERS: &str = "Not on macOS yet";

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Place {
    SteamVr,
    PlayArea,
    Service,
    Xrizer,
    SteamGames,
    Window,
    Folders,
    Eyes,
    Updates,
    Rules,
    Register,
    Features,
    GpuQueue,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum What {
    Button,
    Check,
    Field,
}

use What::{Button, Check, Field};

pub const CONTROLS: &[(Place, What, &str, Why)] = &[
    (Place::SteamVr, Button, "Start SteamVR", STEAMVR),
    (Place::SteamVr, Button, "Stop SteamVR", STEAMVR),
    (Place::SteamVr, Button, "Detect Steam", STEAMVR),
    (Place::PlayArea, Button, "Set Default Play Area", STEAMVR),
    (Place::PlayArea, Button, "Set Custom Play Area", STEAMVR),
    (Place::PlayArea, Button, "Set Custom Play Area (legacy)", STEAMVR),
    (Place::Service, Button, "Start Monado OpenXR", SERVICE),
    (Place::Service, Button, "Stop Monado OpenXR", SERVICE),
    (Place::Xrizer, Button, "Detect Xrizer", NOT_YET),
    (Place::Xrizer, Check, "Use Xrizer", NOT_YET),
    (Place::SteamGames, Button, "Copy the line for Steam games (Proton)", NOT_YET),
    (Place::Window, Check, "Keep running when the window is closed", NotBuilt("Not on macOS: nothing has to stay in the background. An app you launch goes on without the window.")),
    (Place::Folders, Field, "Steam", STEAMVR),
    (Place::Folders, Field, "SteamVR", STEAMVR),
    (Place::Eyes, Button, "Calibrate eyes", LATER),
    (Place::Eyes, Button, "Remove calibration", LATER),
    (Place::Updates, Button, "Check for Updates", NotBuilt(super::tabs::UPDATES)),
    (Place::Rules, Button, "Set XR Hardware Rules", LINUX),
    (Place::Register, Button, "Register our driver", STEAMVR),
    (Place::Register, Button, "Unregister", STEAMVR),
    (Place::Features, Button, "Turn on PS VR2 features", STEAMVR),
    (Place::Features, Button, "Undo", STEAMVR),
    (Place::GpuQueue, Button, "GPU queue: High Priority", LINUX_STEAMVR),
    (Place::GpuQueue, Button, "GPU queue: Regular Priority", LINUX_STEAMVR),
];

/// By key: in both runtimes' settings, where both have it. A setting that is neither here nor in store.rs isn't shown.
pub const SETTINGS: &[(&str, Why)] = &[
    ("ASYNC", LINUX_STEAMVR),
    ("LINUX_FIXES", LINUX_STEAMVR),
    ("PLAY_AREA", STEAMVR),
    ("OVRN_LEGACY_CONTROLLER", STEAMVR),
    ("OVRN_THEATER_GAMEPAD", STEAMVR),
    ("OVRN_CAMERA_HALF", STEAMVR),
    ("OVRN_CAMERA_MODE", STEAMVR),
    ("WAYVR", WAYVR),
    ("OVRN_DIRECT_MODE", STEAMVR),
    ("RECORD_DATASET", LATER),
    ("RECORD_SLAM", LATER),
    ("RECORD_CAMERA", LATER),
    ("PSVR2_HAND_TRACKING", LATER),
    ("PSVR2_HAND_RATE", LATER),
    ("PSVR2_HAND_CAMERAS", LATER),
    ("RECOLOR_CAMERA", LATER),
    ("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE", LATER),
    ("PSVR2_PASSTHROUGH", PASSTHROUGH),
    ("PSVR2_SKYBOX", PASSTHROUGH),
    ("PSVR2_CONTROLLER_MODELS", NotBuilt("Not on macOS: it is a part of monado-service, for WayVR.")),
];

/// Why this setting is greyed out; None: it isn't.
pub fn setting(key: &str) -> Option<Why> {
    SETTINGS.iter().find(|s| s.0 == key).map(|s| s.1)
}

/// This place's controls, and under them why.
pub fn controls(ui: &mut egui::Ui, place: Place) {
    let ours: Vec<_> = CONTROLS.iter().filter(|c| c.0 == place).collect();
    if ours.is_empty() {
        return;
    }
    ui.horizontal_wrapped(|ui| {
        for (_, what, name, why) in &ours {
            let shown = match what {
                Button => ui.add_enabled(false, egui::Button::new(*name)),
                Check => ui.add_enabled(false, egui::Checkbox::new(&mut false, *name)),
                Field => {
                    ui.add_enabled(false, egui::Label::new(*name));
                    ui.add_enabled(false, egui::TextEdit::singleline(&mut String::new()).desired_width(220.0))
                }
            };
            shown.on_disabled_hover_text(why.text());
        }
    });
    let mut said: Vec<&str> = vec![];
    for (.., why) in ours {
        if !said.contains(&why.text()) {
            said.push(why.text());
            theme::note(ui, why.text());
        }
    }
}

/// A section with nothing else in it.
pub fn section(ui: &mut egui::Ui, title: &str, places: &[Place]) {
    if CONTROLS.iter().any(|c| places.contains(&c.0)) {
        theme::section(ui, title, |ui| places.iter().for_each(|p| controls(ui, *p)));
    }
}

/// A setting's row: as it was saved, and it can't be changed. `modes` are drawn in the hand tracking row, as on Linux.
pub fn row(ui: &mut egui::Ui, s: &Setting, modes: &[&mut Setting], why: Why) {
    // Copies: a dropdown puts a value that isn't in its list right.
    let value = |ui: &mut egui::Ui, s: &Setting| {
        if let Kind::Value { value } = &s.kind {
            let mut v = value.clone();
            ui.add_enabled_ui(false, |ui| match choices(&s.key) {
                Some(list) => dropdown(ui, &s.key, &mut v, list),
                None => {
                    ui.add(egui::TextEdit::singleline(&mut v).desired_width(220.0));
                }
            });
        }
    };
    match choices(&s.key) {
        Some(_) => ui.add_enabled(false, egui::Label::new(&s.label)),
        None => ui.add_enabled(false, egui::Checkbox::new(&mut s.enabled.clone(), &s.label)),
    }
    .on_disabled_hover_text(why.text());
    // Both runtimes have some of them on one page.
    ui.push_id(s.target.label(), |ui| {
        ui.vertical(|ui| {
            value(ui, s);
            if s.key == "PSVR2_HAND_TRACKING" {
                modes.iter().filter(|m| setting(&m.key).is_some()).for_each(|m| value(ui, m));
            }
        });
    });
    ui.vertical(|ui| {
        ui.add(egui::Label::new(egui::RichText::new(why.text()).strong().size(12.0)).wrap());
        ui.add(egui::Label::new(egui::RichText::new(&s.help).color(theme::SLATE).size(12.0)).wrap());
    });
    ui.end_row();
}
