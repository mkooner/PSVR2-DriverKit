// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! Windows PCVR Tools, at the top of the Driver tab: what Windows VR games need, several versions of each. macos/pcvr.sh does
//! the work.

use super::launcher::{Job, News, State};
use super::scripts::Call;
use super::{store, tabs};
use crate::{copy_row, theme, Launcher};
use eframe::egui;
use std::path::{Path, PathBuf};

const SCRIPT: &str = "../pcvr.sh";
const ROSETTA: &str = "softwareupdate --install-rosetta";
/// The script's names, the window's, and what each is for.
const NAMES: [(&str, &str, &str); 5] = [
    ("wine", "Wine", "Runs Windows programs."),
    ("bridge", "OpenXR bridge", "Connects Windows VR games to our driver."),
    ("dxmt", "DXMT", "DirectX 10 and 11 games."),
    ("vulkan", "Vulkan", "MoltenVK, for Vulkan games."),
    ("xrizer", "Xrizer", "SteamVR games."),
];

/// The MoltenVK that is a part of Wine: always there, never removed.
const WITH_WINE: &str = "with-wine";

/// One version of a tool, a line of "pcvr.sh list".
#[derive(Clone, Debug, PartialEq)]
pub struct Version {
    pub tool: String,
    pub version: String,
    pub here: bool,
    /// How much of it is downloaded, while it is being downloaded.
    pub percent: Option<u32>,
    pub chosen: bool,
    pub tested: bool,
    /// The oldest macOS it works on, if that is known, and whether this Mac has it.
    pub macos: String,
    pub fits: bool,
    pub date: String,
    pub bytes: u64,
}

#[derive(Clone, Debug, PartialEq, Default)]
pub struct Tools {
    pub versions: Vec<Version>,
    pub no_rosetta: bool,
}

pub fn call(root: PathBuf, args: &[&str]) -> Call {
    Call { root, script: SCRIPT, args: args.iter().map(|a| a.to_string()).collect(), build_dir: String::new(), folder: None, size: None }
}

pub fn read(text: &str) -> Tools {
    let mut t = Tools::default();
    for line in text.lines() {
        match line.split('|').collect::<Vec<_>>()[..] {
            ["rosetta", there] => t.no_rosetta = there == "no",
            [tool, version, state, chosen, tested, macos, fits, date, bytes] => t.versions.push(Version {
                tool: tool.into(),
                version: version.into(),
                here: state == "here",
                percent: state.parse().ok(),
                chosen: chosen == "chosen",
                tested: tested == "tested",
                macos: macos.into(),
                fits: fits == "fits",
                date: date.into(),
                bytes: bytes.parse().unwrap_or(0),
            }),
            _ => {}
        }
    }
    t
}

fn mb(bytes: u64) -> String {
    format!("{} MB", bytes.div_ceil(1_000_000))
}

impl Version {
    /// Builds without a version number have the day they were made and the start of their name.
    fn name(&self) -> String {
        if self.version == WITH_WINE {
            "Comes with Wine".into()
        } else if self.version.len() == 12 && self.version.chars().all(|c| c.is_ascii_hexdigit()) {
            format!("{} ({})", self.date, &self.version[..7])
        } else {
            self.version.clone()
        }
    }

    fn line(&self) -> String {
        let more = [(self.tested, "recommended".to_string()), (self.here && self.version != WITH_WINE, "downloaded".into()), (!self.fits, format!("needs macOS {}", self.macos))];
        more.iter().filter(|m| m.0).fold(self.name(), |line, m| format!("{line}, {}", m.1))
    }
}

/// The Windows drive, once there is one: Steam, games and what they save.
fn drive() -> PathBuf {
    store::home().join("Library/Application Support/PSVR2-DriverKit/pcvr/windows/drive_c")
}

impl State {
    fn versions(&self, tool: &str) -> Vec<Version> {
        self.tools.iter().flat_map(|t| &t.versions).filter(|v| v.tool == tool).cloned().collect()
    }
}

impl Launcher {
    fn pcvr(&mut self, args: &[&str], says: &str) {
        let c = self.mac.root.clone().map(|r| call(r, args));
        if self.mac.job.is_none() {
            self.run_script(Job::Tools, c);
            if self.mac.job == Some(Job::Tools) {
                self.message = says.into();
            }
        }
    }

    pub fn windows_tools(&mut self, ui: &mut egui::Ui) {
        theme::section(ui, "Windows PCVR Tools", |ui| {
            let Some(tools) = self.mac.tools.clone() else {
                ui.label(tabs::strong(if self.mac.root.is_some() { "Looking..." } else { super::launcher::NO_SCRIPTS }, theme::SLATE));
                return;
            };
            let free = self.free();
            for (tool, name, what) in NAMES {
                self.tool_row(ui, tool, name, what, free);
            }
            if tools.no_rosetta {
                ui.label(egui::RichText::new("Rosetta isn't installed. Windows games need it. Put this in Terminal:").color(theme::FAULT).size(13.0));
                copy_row(ui, ROSETTA);
            }
            ui.add_space(4.0);
            ui.horizontal_wrapped(|ui| {
                let missing: u64 = tools.versions.iter().filter(|v| v.chosen && !v.here).map(|v| v.bytes).sum();
                if missing > 0 && ui.add_enabled(free, theme::primary(&format!("Download all ({})", mb(missing)))).clicked() {
                    self.mac.picks.clear();
                    self.pcvr(&["get-chosen"], "Downloading...");
                }
                if tools.versions.iter().any(|v| v.chosen && !v.tested) && ui.add_enabled(free, egui::Button::new("Use recommended versions")).clicked() {
                    self.pcvr(&["use-tested"], "Changing the tools...");
                }
                if self.mac.job == Some(Job::Tools) {
                    if tools.versions.iter().any(|v| v.percent.is_some()) && ui.button("Cancel").clicked() {
                        if let Some(c) = self.mac.root.clone().map(|r| call(r, &["cancel"])) {
                            std::thread::spawn(move || c.run());
                        }
                    }
                    ui.spinner();
                }
                let drive = drive();
                if drive.is_dir() && ui.button("Open the Windows drive").on_hover_text("Steam, games and their saves. They stay when tools are changed or removed.").clicked() {
                    self.open(&drive);
                }
            });
        });
    }

    fn tool_row(&mut self, ui: &mut egui::Ui, tool: &str, name: &str, what: &str, free: bool) {
        let all = self.mac.versions(tool);
        let picked = self.mac.picks.get(tool).cloned();
        let Some(now) = all.iter().find(|v| Some(&v.version) == picked.as_ref()).or_else(|| all.iter().find(|v| v.chosen)).cloned() else { return };
        ui.horizontal(|ui| {
            ui.allocate_ui_with_layout(egui::vec2(110.0, 20.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                ui.set_min_width(110.0);
                ui.label(name).on_hover_text(what);
            });
            let mut wanted = None;
            ui.add_enabled_ui(free, |ui| {
                egui::ComboBox::from_id_salt(("pcvr", tool)).selected_text(now.line()).width(320.0).show_ui(ui, |ui| {
                    for v in &all {
                        if ui.add_enabled(v.fits, egui::Button::selectable(v.version == now.version, v.line())).clicked() {
                            wanted = Some(v.clone());
                        }
                    }
                });
            });
            // One that is here is used at once; another one after its download.
            match wanted {
                Some(v) if v.here => {
                    self.mac.picks.remove(tool);
                    if !v.chosen {
                        self.pcvr(&["use", tool, &v.version], "Changing the tools...");
                    }
                }
                Some(v) => {
                    self.mac.picks.insert(tool.into(), v.version);
                }
                None => {}
            }
            match now.percent {
                Some(n) => {
                    ui.label(tabs::strong(&format!("{n}%"), theme::SLATE));
                }
                None if now.here => {
                    ui.label(tabs::strong(if tool == "xrizer" { "Selected" } else { "In use" }, theme::LIT));
                    if now.version != WITH_WINE && ui.add_enabled(free, egui::Button::new("Remove")).clicked() {
                        self.pcvr(&["remove", tool, &now.version], "Removing...");
                    }
                }
                None => {
                    if ui.add_enabled(free && now.fits, egui::Button::new(format!("Download ({})", mb(now.bytes)))).clicked() {
                        self.pcvr(&["take", tool, &now.version], "Downloading...");
                    }
                }
            }
        });
    }
}

/*
 * Xrizer in the Launcher tab, as on Linux: found first, then used if it is checked. For both launchers.
 */
impl Launcher {
    pub fn xrizer_controls(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            if ui.button("Detect Xrizer").on_hover_text("Looks for the Xrizer that is selected in the Driver tab. Xrizer runs SteamVR games on our driver.").clicked() {
                self.look_for_xrizer();
            }
            let found = !self.cfg.xrizer_path.is_empty();
            let mut on = found && self.cfg.use_xrizer;
            let check = ui.add_enabled(found, egui::Checkbox::new(&mut on, "Use Xrizer"));
            if check.on_disabled_hover_text("Detect Xrizer first: it has to be downloaded in the Driver tab.").changed() {
                self.cfg.use_xrizer = on;
                self.mac.unsaved = true;
            }
            if found {
                ui.label(egui::RichText::new(store::short(&self.cfg.xrizer_path)).color(theme::SLATE));
            }
        });
    }

    fn look_for_xrizer(&mut self) {
        let Some(c) = self.mac.root.clone().map(|r| call(r, &["xrizer"])) else { return };
        let (to, ctx) = (self.mac.to.clone(), self.mac.ctx.clone());
        std::thread::spawn(move || {
            let (code, text) = c.run();
            let _ = to.send(News::Xrizer(if code == 0 { Ok(text) } else { Err(text) }));
            ctx.request_repaint();
        });
    }

    pub fn xrizer_found(&mut self, found: Result<String, String>) {
        self.message = match found {
            Ok(path) => {
                self.cfg.xrizer_path = path;
                format!("Xrizer found: {}", store::short(&self.cfg.xrizer_path))
            }
            Err(why) => {
                self.cfg.xrizer_path.clear();
                self.cfg.use_xrizer = false;
                store::short(&why)
            }
        };
        self.mac.unsaved = true;
    }

    /// Another version was selected, or it was removed: what was found isn't it any more. What is checked stays checked for a new one.
    pub fn forget_xrizer(&mut self, now: &Tools) {
        let there = now.versions.iter().any(|v| v.tool == "xrizer" && v.chosen && v.here && self.cfg.xrizer_path.contains(&format!("/xrizer/{}", v.version)));
        if there || self.cfg.xrizer_path.is_empty() {
            return;
        }
        if now.versions.iter().any(|v| v.tool == "xrizer" && v.chosen && v.here) {
            self.look_for_xrizer();
        } else {
            self.cfg.xrizer_path.clear();
            self.cfg.use_xrizer = false;
            self.mac.unsaved = true;
        }
    }

    /// For launch.sh.
    pub fn xrizer_option(&self) -> Option<&'static str> {
        (self.cfg.use_xrizer && !self.cfg.xrizer_path.is_empty()).then_some("--xrizer")
    }
}

/// A Windows program.
pub fn is_windows(p: &Path) -> bool {
    p.extension().is_some_and(|e| e.eq_ignore_ascii_case("exe"))
}
