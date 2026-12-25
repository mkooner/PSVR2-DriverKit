// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The Driver tab: on Windows the driver comes ready-made, so this is where Linux has Compile Driver. Install, update, repair,
//! uninstall; what Windows needs besides; the hand tracking models; registration with SteamVR and its camera features.

use super::{checks, launcher::Task, package, texts};
use crate::{
    apply_psvr2_settings, config_dir, container_problems, default_install_dir, external_drivers, psvr2_settings_on, register_driver, save_config, steamvr_settings_file, theme, undo_psvr2_settings,
    unregister_driver, Launcher, PickFor, Status, PSVR2_STEAMVR_SETTINGS,
};
use eframe::egui;
use std::fs;
use std::path::{Path, PathBuf};
use std::thread;

fn strong(text: &str, color: egui::Color32) -> egui::RichText {
    egui::RichText::new(text).font(theme::bold(14.0)).color(color)
}

impl Launcher {
    pub fn compile_tab(&mut self, ui: &mut egui::Ui, st: &Status) {
        self.apply_picked();
        let steamvr = st.steamvr || self.steamvr.is_some();
        let used = if st.service || self.service.is_some() {
            Some("Stop Monado OpenXR first: it uses the driver.")
        } else if steamvr {
            Some("Close SteamVR first: it can have the driver loaded.")
        } else {
            None
        };
        self.driver_section(ui, used);
        self.models_section(ui);
        self.checks_section(ui);
        self.register_section(ui, steamvr);
        self.features_section(ui, steamvr);
    }

    /// What is in the install location, read once until something changes.
    fn installed(&mut self) -> Option<package::Package> {
        let dir = PathBuf::from(self.cfg.install_dir.trim());
        if self.win.installed.as_ref().is_none_or(|(d, _)| *d != dir) {
            self.win.installed = Some((dir.clone(), package::Package::read(&dir).ok()));
        }
        self.win.installed.as_ref().and_then(|(_, p)| p.clone())
    }

    /// Work on the driver's files; not while they're used (looked at again when it starts: the status is up to a second old).
    fn work(&mut self, what: &'static str, f: impl FnOnce(&Task) -> Result<String, String> + Send + 'static) {
        let _ = save_config(&self.cfg);
        self.message = format!("{what}...");
        self.win.task.start(what, true, move |t| match package::in_use() {
            Some(why) => Err(why.into()),
            None => f(t),
        });
    }

    /// A package the user picked (a zip).
    pub fn install_package(&mut self, zip: &Path) {
        let (zip, to) = (zip.to_path_buf(), PathBuf::from(self.cfg.install_dir.trim()));
        self.work("Installing the driver", move |t| package::install_zip(&zip, &to, None, t));
    }

    fn driver_section(&mut self, ui: &mut egui::Ui, used: Option<&'static str>) {
        let (installed, own) = (self.installed(), package::own());
        let to = PathBuf::from(self.cfg.install_dir.trim());
        let own_package = own.as_ref().and_then(|d| package::Package::read(d).ok());
        let in_place = own.as_ref().is_some_and(|d| *d == to);
        let busy = self.win.task.see(|w| w.running);
        theme::section(ui, "PS VR2 driver", |ui| {
            theme::note(ui, "Monado's OpenXR service with the PS VR2 driver, hand tracking included, and this app, ready to use. Installed for you alone, without an administrator.");
            ui.label(match &installed {
                Some(p) => strong(&format!("Installed: {}", p.title()), theme::LIT),
                None => strong("Not installed", theme::SLATE),
            });
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                ui.label("Install location");
                let w = (ui.available_width() - 200.0).max(240.0);
                ui.add_enabled(!busy, egui::TextEdit::singleline(&mut self.cfg.install_dir).desired_width(w));
                let picking = self.picker.lock().unwrap().open;
                if ui.add_enabled(!picking && !busy, egui::Button::new("Browse...")).clicked() {
                    self.open_picker(ui.ctx(), PickFor::InstallDir);
                }
                if ui.add_enabled(!busy, egui::Button::new("Default")).on_hover_text(default_install_dir()).clicked() {
                    self.cfg.install_dir = default_install_dir();
                }
            });
            ui.horizontal_wrapped(|ui| {
                let free = !busy && used.is_none();
                let why = used.unwrap_or("Busy...");
                // This app came with a driver: that one. Else a package the user has.
                if let (Some(from), Some(p)) = (own.clone().filter(|_| !in_place), &own_package) {
                    let (name, about) = match &installed {
                        Some(i) if i.commit == p.commit && i.version == p.version => ("Repair", "Puts back every file that is missing or was changed."),
                        Some(_) => ("Install this version", "Puts the version this app came with in the place of the installed one."),
                        None => ("Install", "Copies the driver and this app to the install location."),
                    };
                    let (from2, to2) = (from.clone(), to.clone());
                    if ui.add_enabled(free, theme::primary(name)).on_hover_text(about).on_disabled_hover_text(why).clicked() {
                        self.work("Installing the driver", move |t| package::install(&from2, &to2, t));
                    }
                    if installed.is_none()
                        && ui.add_enabled(free, egui::Button::new("Use it where it is")).on_hover_text("Copies nothing: the driver runs from the folder this app is in.").on_disabled_hover_text(why).clicked()
                    {
                        self.cfg.install_dir = from.display().to_string();
                        self.work("Setting the driver up", move |t| package::install(&from, &from, t));
                    }
                }
                if in_place && installed.is_some() {
                    let dir = to.clone();
                    let about = "Compares every file with the package's list. To put damaged ones back, install the same version again from its zip.";
                    if ui.add_enabled(free, egui::Button::new("Check files")).on_hover_text(about).on_disabled_hover_text(why).clicked() {
                        self.work("Checking the driver's files", move |t| package::install(&dir, &dir, t));
                    }
                }
                let picking = self.picker.lock().unwrap().open;
                if ui
                    .add_enabled(free && !picking, egui::Button::new("Install from a zip..."))
                    .on_hover_text("A PSVR2-DriverKit package you downloaded: installs it, also over another version, or repairs the same one.")
                    .on_disabled_hover_text(why)
                    .clicked()
                {
                    let _ = save_config(&self.cfg);
                    self.open_picker(ui.ctx(), PickFor::Package);
                }
                if ui.add_enabled(free && installed.is_some(), egui::Button::new("Uninstall...")).on_disabled_hover_text(used.unwrap_or("Nothing is installed there.")).clicked() {
                    self.win.uninstall_asked = true;
                }
            });
            if self.win.uninstall_asked {
                if let Some(p) = &installed {
                    ui.label(format!(
                        "Remove the {} files of version {} from {}, the hand tracking models DriverKit put in place, and the entries in the Start menu and Installed apps? Your settings, logs and other files there stay.",
                        p.files.len(),
                        p.title(),
                        to.display()
                    ));
                    ui.horizontal(|ui| {
                        if ui.add_enabled(!busy && used.is_none(), egui::Button::new("Yes, uninstall")).on_disabled_hover_text(used.unwrap_or("Busy...")).clicked() {
                            self.win.uninstall_asked = false;
                            let dir = to.clone();
                            self.win.removed = Some(to.clone());
                            self.work("Uninstalling", move |t| package::uninstall(&dir, t));
                        }
                        if ui.button("No").clicked() {
                            self.win.uninstall_asked = false;
                        }
                    });
                }
            }
            ui.add_space(4.0);
            self.updates(ui, &to, installed.as_ref(), busy, used);
            self.progress(ui);
        });
    }

    fn updates(&mut self, ui: &mut egui::Ui, to: &Path, installed: Option<&package::Package>, busy: bool, used: Option<&'static str>) {
        let release = self.win.release.lock().unwrap().clone();
        ui.horizontal(|ui| {
            let checking = self.check.lock().unwrap().running;
            if ui.add_enabled(!checking && !busy, egui::Button::new("Check for Updates")).on_hover_text("Asks GitHub for the latest version for Windows.").clicked() {
                self.check.lock().unwrap().running = true;
                let (state, found, ctx) = (self.check.clone(), self.win.release.clone(), ui.ctx().clone());
                thread::spawn(move || {
                    let r = package::latest();
                    *found.lock().unwrap() = Some(r);
                    state.lock().unwrap().running = false;
                    ctx.request_repaint();
                });
            }
            if checking {
                ui.spinner();
            }
            if let Some(Ok(r)) = &release {
                let name = if installed.is_some() { "Update" } else { "Download and install" };
                if installed.is_none_or(|p| package::is_newer(p, r)) && ui.add_enabled(!busy && used.is_none(), theme::primary(name)).on_disabled_hover_text(used.unwrap_or("Busy...")).clicked() {
                    let (r, to) = (r.clone(), to.to_path_buf());
                    self.work("Updating the driver", move |t| package::update(&r, &to, t));
                }
            }
        });
        let (color, text) = match (installed, &release) {
            (_, None) => return,
            (_, Some(Err(e))) => (theme::FAULT, format!("Couldn't check for a new version: {e}.")),
            (Some(p), Some(Ok(r))) if !package::is_newer(p, r) => (theme::LIT, format!("Up to date: {} is the latest version.", p.title())),
            (_, Some(Ok(r))) => (theme::PS_BLUE.gamma_multiply(1.4), format!("Version {} is there ({:.0} MB).", r.version, r.size as f64 / 1e6)),
        };
        ui.label(egui::RichText::new(text).color(color).font(theme::bold(13.0)));
    }

    fn progress(&mut self, ui: &mut egui::Ui) {
        let (running, what, done, total, result, tail) =
            self.win.task.see(|w| (w.running, w.what, w.done, w.total, w.result.clone(), w.lines.iter().rev().take(8).rev().cloned().collect::<Vec<_>>()));
        if running {
            ui.ctx().request_repaint_after(std::time::Duration::from_millis(200));
        }
        if running || result.is_some() {
            let text = if running { what } else if result.as_ref().is_some_and(|r| r.is_ok()) { "Done" } else { "Failed" };
            let part = if result.is_some() { 1.0 } else if total > 0 { done as f32 / total as f32 } else { 0.0 };
            ui.add(egui::ProgressBar::new(part).text(egui::RichText::new(text).color(theme::GRAPHITE)).fill(theme::PS_BLUE).corner_radius(egui::CornerRadius::same(6)));
        }
        match &result {
            Some(Ok(t)) => {
                ui.colored_label(theme::LIT, t);
            }
            Some(Err(e)) => {
                ui.colored_label(theme::FAULT, e);
            }
            None => {}
        }
        if !tail.is_empty() {
            egui::Frame::new().fill(theme::FIELD).corner_radius(egui::CornerRadius::same(8)).inner_margin(egui::Margin::same(10)).show(ui, |ui| {
                ui.set_width(ui.available_width());
                for l in &tail {
                    ui.label(egui::RichText::new(l).monospace().size(12.0).color(theme::SLATE));
                }
            });
            theme::note(ui, &format!("Log: {}", config_dir().join("install.log").display()));
        }
    }

    fn models_section(&mut self, ui: &mut egui::Ui) {
        theme::section(ui, "Hand tracking and recolor", |ui| {
            theme::note(ui, "Hand tracking is always built in; Settings turns it on and off. The driver brings most of its models along (UmeTrack: for non-commercial use only, CC BY-NC 4.0; MediaPipe: Apache 2.0). Two more, Mercury's, state no licence, so they aren't in the package: they're downloaded from their projects' pages when hand tracking is first used, and checked.");
            let missing = package::mercury_missing();
            let busy = self.win.task.see(|w| w.running);
            ui.horizontal(|ui| {
                ui.label(if missing { strong("Mercury's models aren't there yet", theme::SLATE) } else { strong("Mercury's models are there", theme::LIT) });
                let size: u64 = package::MERCURY.iter().map(|(_, s, _)| s).sum();
                if missing && ui.add_enabled(!busy, egui::Button::new(format!("Download ({:.0} MB)", size as f64 / 1e6))).clicked() {
                    self.win.task.start("Getting the hand tracking models", false, package::get_mercury);
                }
            });
            ui.add_enabled(false, egui::Checkbox::new(&mut false, "Camera Recolor (experimental)"));
            theme::note(ui, texts::NO_RECOLOR);
        });
    }

    fn checks_section(&mut self, ui: &mut egui::Ui) {
        let (running, found) = self.win.checks.lock().unwrap().clone();
        let mut look = found.is_none() && !running;
        theme::section(ui, "What Windows needs", |ui| {
            theme::note(ui, "What can't come with the driver. Looked at without opening the headset or the controllers.");
            for c in found.iter().flatten() {
                let (mark, color) = match c.ok {
                    Some(true) => ("OK", theme::LIT),
                    Some(false) => ("not ready", theme::FAULT),
                    None => ("not known yet", theme::SLATE),
                };
                ui.horizontal_wrapped(|ui| {
                    ui.label(strong(&format!("{}: {mark}.", c.name), color));
                    ui.label(&c.says);
                });
                if c.ok != Some(true) {
                    theme::note(ui, c.fix);
                    if let Some((name, address)) = c.open {
                        if ui.button(name).on_hover_text(address).clicked() {
                            checks::open(address);
                        }
                    }
                }
            }
            ui.horizontal(|ui| {
                look |= ui.add_enabled(!running, egui::Button::new("Check again")).clicked();
                if running {
                    ui.spinner();
                }
            });
        });
        if look {
            self.win.checks.lock().unwrap().0 = true;
            let (state, driver, ctx) = (self.win.checks.clone(), PathBuf::from(&self.cfg.monado_build), ui.ctx().clone());
            thread::spawn(move || {
                let r = checks::all(&driver);
                *state.lock().unwrap() = (false, Some(r));
                ctx.request_repaint();
            });
        }
    }

    fn register_section(&mut self, ui: &mut egui::Ui, steamvr: bool) {
        theme::section(ui, "Register with SteamVR", |ui| {
            let plugin = self.registrable_plugin();
            let list = external_drivers().map(|(_, l)| l).unwrap_or_default();
            let bare = |p: &str| p.trim_end_matches(['/', '\\']).to_string();
            let ours = list.iter().any(|p| bare(p).ends_with("steamvr-monado-psvr2"));
            let current = plugin.as_ref().is_some_and(|plugin| list.iter().any(|p| Path::new(&bare(p)) == plugin.as_path()));
            let sony = list.iter().any(|p| p.contains("PlayStation VR2 App"));
            theme::note(ui, "When our driver is registered, Steam starts SteamVR with it, from the Library or from any game. Unregister only removes our driver; it doesn't register any other.");
            if plugin.is_none() {
                theme::note(ui, texts::NO_STEAMVR);
            }
            let (color, text) = match (ours, sony) {
                (true, _) if !current => (theme::FAULT, "Another copy of our driver is registered: Register replaces it with this one"),
                (true, _) => (theme::LIT, "Our driver is registered"),
                (false, true) => (theme::SLATE, "Sony's PS VR2 driver is registered"),
                _ => (theme::SLATE, "No PS VR2 driver is registered"),
            };
            ui.label(strong(text, color));
            ui.horizontal(|ui| {
                let why = if steamvr { "Close SteamVR first." } else if current { "Already registered." } else { texts::NO_STEAMVR };
                if ui.add_enabled(!steamvr && !current && plugin.is_some(), theme::primary("Register our driver")).on_disabled_hover_text(why).clicked() {
                    let plugin = plugin.clone().unwrap_or_default();
                    self.message = match container_problems(&plugin) {
                        Ok(_) => register_driver(&plugin).unwrap_or_else(|e| format!("Couldn't register: {e}")),
                        Err(e) => format!("Not registered: {e}"),
                    };
                }
                if ui.add_enabled(!steamvr && ours, egui::Button::new("Unregister")).on_disabled_hover_text(if steamvr { "Close SteamVR first." } else { "Our driver isn't registered." }).clicked() {
                    self.message = unregister_driver().unwrap_or_else(|e| format!("Couldn't unregister: {e}"));
                }
            });
            if let Some(p) = &plugin {
                ui.label(egui::RichText::new(format!("Driver: {}", p.display())).color(theme::SLATE).size(12.0));
            }
        });
    }

    fn features_section(&mut self, ui: &mut egui::Ui, steamvr: bool) {
        let ready = self.registrable_plugin().is_some();
        theme::section(ui, "SteamVR features", |ui| {
            theme::note(ui, "Turns on SteamVR's camera features for the PS VR2, permanently: the camera, Room View as the full camera picture (headset button or double-press PS), and the camera when you get near your play-area walls. Room setup needs nothing here: the driver offers it itself.");
            if !ready {
                theme::note(ui, texts::NO_STEAMVR);
            }
            let file = steamvr_settings_file(&self.cfg.steam_root);
            let on = fs::read_to_string(&file).ok().and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok()).map_or(0, |v| psvr2_settings_on(&v));
            let all = on == PSVR2_STEAMVR_SETTINGS.len();
            ui.label(if all { strong("All PS VR2 camera features are on", theme::LIT) } else { strong(&format!("{on} of {} PS VR2 camera features are on", PSVR2_STEAMVR_SETTINGS.len()), theme::SLATE) });
            let backup = config_dir().join("steamvr.vrsettings.before-psvr2");
            ui.horizontal(|ui| {
                let closed = "Close SteamVR first: it rewrites its settings while running.";
                let why = if !ready { texts::NO_STEAMVR } else if steamvr { closed } else { "Already on." };
                if ui.add_enabled(ready && !steamvr && !all, theme::primary("Turn on PS VR2 features")).on_disabled_hover_text(why).clicked() {
                    self.message = apply_psvr2_settings(&file).unwrap_or_else(|e| format!("Couldn't change SteamVR's settings: {e}"));
                }
                if ui
                    .add_enabled(!steamvr && backup.exists(), egui::Button::new("Undo"))
                    .on_hover_text("Puts SteamVR's settings back from the backup made when the features were turned on.")
                    .on_disabled_hover_text(if steamvr { closed } else { "Nothing to undo." })
                    .clicked()
                {
                    self.message = undo_psvr2_settings(&file).unwrap_or_else(|e| format!("Couldn't undo: {e}"));
                }
            });
            ui.label(egui::RichText::new(format!("Settings file: {}", file.display())).color(theme::SLATE).size(12.0));
        });
    }
}
