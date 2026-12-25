// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The Driver tab: on Windows the driver comes ready-made, so this is where Linux has Compile Driver. Install, update, repair,
//! uninstall; what Windows needs besides; the hand tracking models; registration with SteamVR and its camera features.

use super::{checks, launcher::Task, package, same_path, steamvr, texts};
use crate::{
    apply_psvr2_settings, config_dir, default_install_dir, external_drivers, psvr2_settings_on, save_config, steamvr_settings_file, theme, undo_psvr2_settings,
    Launcher, PickFor, Status, PSVR2_STEAMVR_SETTINGS,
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
        let in_place = own.as_ref().is_some_and(|d| same_path(d, &to));
        let busy = self.win.task.see(|w| w.running);
        theme::section(ui, "PS VR2 driver", |ui| {
            theme::note(ui, "Monado's OpenXR service with the PS VR2 driver, hand tracking included, and this app, ready to use. Installed for you alone, without an administrator.");
            ui.label(match &installed {
                Some(p) => strong(&format!("Installed: {}", p.title()), theme::LIT),
                None => strong("Not installed", theme::SLATE),
            });
            let mine = Path::new(&self.cfg.monado_build);
            if let Some(what) = package::missing(mine, &[&package::OPENXR_PARTS[..], &package::STEAMVR_PARTS[..]].concat()) {
                ui.colored_label(theme::FAULT, what);
            }
            if let Some(other) = package::for_a_terminal(mine) {
                theme::note(ui, &other);
            }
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
                    // Said before the scripts go: package::uninstall wants it so.
                    let aside = steamvr::set_aside();
                    if let Some(steps) = steamvr::by_hand(&aside) {
                        ui.colored_label(theme::FAULT, format!("Do this first: {steps}"));
                    }
                    ui.horizontal(|ui| {
                        if ui.add_enabled(!busy && used.is_none(), egui::Button::new("Yes, uninstall")).on_disabled_hover_text(used.unwrap_or("Busy...")).clicked() {
                            self.win.uninstall_asked = false;
                            let dir = to.clone();
                            self.win.removed = Some(to.clone());
                            self.work("Uninstalling", move |t| package::uninstall(&dir, &aside, t));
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
                if let Some(note) = c.note {
                    theme::note(ui, note);
                }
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
            let ours = list.iter().any(|p| steamvr::is_a_copy_of_ours(p));
            let current = plugin.as_ref().is_some_and(|plugin| list.iter().any(|p| same_path(p, plugin)));
            let others = steamvr::others(&list, plugin.as_deref().unwrap_or(Path::new("")));
            let copy = others.iter().any(|p| steamvr::is_a_copy_of_ours(p));
            theme::note(ui, "When our driver is registered, Steam starts SteamVR with it, from the Library or from any game. Unregister only removes our driver; it doesn't register any other.");
            if plugin.is_none() {
                theme::note(ui, texts::NO_STEAMVR);
            }
            let (color, text) = match (current, others.is_empty()) {
                (true, true) => (theme::LIT, "Our driver is registered"),
                (true, false) => (theme::FAULT, "Our driver is registered, but so is another PS VR2 driver: press Register to take that off"),
                (false, false) if copy => (theme::FAULT, "Another copy of our driver is registered: Register asks to replace it with this one"),
                (false, false) => (theme::SLATE, "Sony's PS VR2 driver is registered"),
                (false, true) => (theme::SLATE, "No PS VR2 driver is registered"),
            };
            ui.label(strong(text, color));
            ui.horizontal(|ui| {
                let done = current && others.is_empty();
                let why = if steamvr { "Close SteamVR first." } else if done { "Already registered." } else { texts::NO_STEAMVR };
                if ui.add_enabled(!steamvr && !done && plugin.is_some(), theme::primary("Register our driver")).on_disabled_hover_text(why).clicked() {
                    self.register(plugin.as_deref().unwrap_or(Path::new("")), &[]);
                }
                if ui.add_enabled(!steamvr && ours, egui::Button::new("Unregister")).on_disabled_hover_text(if steamvr { "Close SteamVR first." } else { "Our driver isn't registered." }).clicked() {
                    self.message = steamvr::in_turn(&steamvr::runs, steamvr::unregister);
                }
            });
            if let Some(shown) = self.win.register_asked.clone() {
                ui.label(steamvr::question(&shown));
                ui.horizontal(|ui| {
                    let why = if steamvr { "Close SteamVR first." } else { texts::NO_STEAMVR };
                    if ui.add_enabled(!steamvr && plugin.is_some(), egui::Button::new(steamvr::YES)).on_disabled_hover_text(why).clicked() {
                        self.register(plugin.as_deref().unwrap_or(Path::new("")), &shown);
                    }
                    if ui.button("Cancel").clicked() {
                        self.win.register_asked = None;
                        self.message = "Nothing was changed: SteamVR's list is as it was.".into();
                    }
                });
            }
            if let Some(p) = &plugin {
                ui.label(egui::RichText::new(format!("Driver: {}", p.display())).color(theme::SLATE).size(12.0));
            }
        });
    }

    /// Register, or the yes to its question about the drivers in @p shown.
    fn register(&mut self, plugin: &Path, shown: &[String]) {
        match steamvr::register(plugin, shown, &steamvr::runs) {
            steamvr::Registered::Done(said, off) => {
                self.win.register_asked = None;
                self.message = said;
                if !off.is_empty() {
                    let known = &mut self.cfg.replaced_drivers;
                    let new: Vec<String> = off.into_iter().filter(|o| !known.iter().any(|k| same_path(k, o))).collect();
                    known.extend(new);
                    if let Err(e) = save_config(&self.cfg) {
                        self.message += &format!(" (That couldn't be noted in the settings: {e})");
                    }
                }
            }
            steamvr::Registered::Ask(others) => {
                self.message = if shown.is_empty() {
                    "Nothing was changed yet: another PS VR2 driver is registered. See the question on the Driver tab."
                } else {
                    "Nothing was changed: SteamVR's list isn't as you were shown any more. See the question again."
                }
                .into();
                self.win.register_asked = Some(others);
            }
            steamvr::Registered::No(why) => self.message = why,
        }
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
                    self.message = steamvr::in_turn(&steamvr::runs, || apply_psvr2_settings(&file).unwrap_or_else(|e| format!("Couldn't change SteamVR's settings: {e}")));
                }
                if ui
                    .add_enabled(!steamvr && backup.exists(), egui::Button::new("Undo"))
                    .on_hover_text(texts::UNDO)
                    .on_disabled_hover_text(if steamvr { closed } else { "Nothing to undo." })
                    .clicked()
                {
                    self.message = steamvr::in_turn(&steamvr::runs, || undo_psvr2_settings(&file).unwrap_or_else(|e| format!("Couldn't undo: {e}")));
                }
            });
            ui.label(egui::RichText::new(format!("Settings file: {}", file.display())).color(theme::SLATE).size(12.0));
        });
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::win::{
        package::tests::{make, Home, ONE},
        tests::PROFILE,
    };
    use crate::{background, openvrpaths_file};

    /// One picture of a part of the tab, after @p events: every text in it, and where that is.
    pub fn draw(ctx: &egui::Context, events: Vec<egui::Event>, part: &mut dyn FnMut(&mut egui::Ui)) -> Vec<(String, egui::Pos2)> {
        let input = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, egui::vec2(1200.0, 4000.0))),
            events,
            ..Default::default()
        };
        #[allow(deprecated)]
        let out = ctx.run(input, |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| part(ui));
        });
        fn texts(s: &egui::Shape, out: &mut Vec<(String, egui::Pos2)>) {
            match s {
                egui::Shape::Text(t) => out.push((t.galley.text().to_string(), t.pos + t.galley.size() / 2.0)),
                egui::Shape::Vec(v) => v.iter().for_each(|s| texts(s, out)),
                _ => {}
            }
        }
        let mut all = vec![];
        out.shapes.iter().for_each(|s| texts(&s.shape, &mut all));
        all
    }

    fn click(ctx: &egui::Context, text: &str, part: &mut dyn FnMut(&mut egui::Ui)) {
        draw(ctx, vec![], part);
        let at = draw(ctx, vec![], part).iter().rev().find(|(t, _)| t == text).unwrap_or_else(|| panic!("no {text} there")).1;
        let button = |pressed| egui::Event::PointerButton { pos: at, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() };
        for e in [egui::Event::PointerMoved(at), button(true), button(false)] {
            draw(ctx, vec![e], part);
        }
    }

    pub fn screen() -> egui::Context {
        let ctx = egui::Context::default();
        theme::install(&ctx);
        ctx
    }

    /// Every button that writes SteamVR's files: not while its setup has still to be put back, and as ever after that.
    #[test]
    fn the_buttons_wait_for_their_turn() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("buttons");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        l.cfg.monado_build = h.1.join("driver").display().to_string();
        let plugin = h.1.join("driver").join("steamvr-monado-psvr2");
        fs::create_dir_all(plugin.join(r"bin\win64")).unwrap();
        fs::write(plugin.join(r"bin\win64\driver_monado_psvr2.dll"), "").unwrap();
        fs::write(plugin.join("driver.vrdrivermanifest"), "{}").unwrap();
        let (vrpath, settings) = (openvrpaths_file(), h.1.join("config").join("steamvr.vrsettings"));
        fs::create_dir_all(vrpath.parent().unwrap()).unwrap();
        fs::create_dir_all(h.1.join("config")).unwrap();
        fs::write(&settings, "{}").unwrap();
        fs::write(&vrpath, serde_json::json!({ "config": [h.1.join("config")], "external_drivers": [r"C:\other\driver"] }).to_string()).unwrap();
        for (button, file) in [("Register our driver", &vrpath), ("Unregister", &vrpath), ("Turn on PS VR2 features", &settings), ("Undo", &settings)] {
            let before = fs::read_to_string(file).unwrap();
            let mut press = || {
                l.message.clear();
                click(&ctx, button, &mut |ui| {
                    l.register_section(ui, false);
                    l.features_section(ui, false);
                });
                l.message.clone()
            };
            let record = steamvr::tests::leave_a_record();
            assert_eq!(press(), steamvr::NOT_NOW, "{button}");
            assert_eq!(fs::read_to_string(file).unwrap(), before, "{button}");
            fs::remove_file(record).unwrap();
            let said = press();
            assert_ne!(fs::read_to_string(file).unwrap(), before, "{button}: {said}");
        }
    }

    /// Another PS VR2 driver on SteamVR's list: asked about by name and folder. Cancel changes nothing, nor does a yes to
    /// another question than the one that was shown; what goes off the list is noted.
    #[test]
    fn register_asks_about_another_ps_vr2_driver() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("asks");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        let plugin = steamvr::tests::a_plugin(&h.1);
        l.cfg.monado_build = h.1.display().to_string();
        let (sony, old, other) = (r"D:\Steam\steamapps\common\PlayStation VR2 App\SteamVR_Plug-In", r"C:\old\steamvr-monado-psvr2", r"C:\other\driver");
        let page = |l: &mut Launcher| {
            draw(&ctx, vec![], &mut |ui| l.register_section(ui, false));
            draw(&ctx, vec![], &mut |ui| l.register_section(ui, false)).into_iter().map(|(t, _)| t).collect::<Vec<_>>()
        };
        let press = |l: &mut Launcher, button: &str| click(&ctx, button, &mut |ui| l.register_section(ui, false));
        let file = steamvr::tests::listed(&[sony, other]);
        let before = fs::read_to_string(&file).unwrap();
        let asks = |l: &mut Launcher| page(l).into_iter().find(|t| t.contains("can't both run the headset"));
        assert_eq!(asks(&mut l), None);
        press(&mut l, "Register our driver");
        let q = asks(&mut l).expect("not asked");
        assert!(q.contains("Sony's") && q.contains(sony) && !q.contains(other) && q.contains("None of its files are deleted"), "{q}");
        press(&mut l, "Cancel");
        assert_eq!((asks(&mut l), fs::read_to_string(&file).unwrap()), (None, before));

        press(&mut l, "Register our driver");
        steamvr::tests::listed(&[sony, other, old]);
        let before = fs::read_to_string(&file).unwrap();
        press(&mut l, steamvr::YES);
        let q = asks(&mut l).expect("not asked again");
        assert!(q.contains(sony) && q.contains(old), "{q}");
        assert_eq!(fs::read_to_string(&file).unwrap(), before);
        press(&mut l, steamvr::YES);
        let ours = plugin.display().to_string();
        assert_eq!(external_drivers().unwrap().1, [other, ours.as_str()], "{}", l.message);
        assert_eq!(asks(&mut l), None);
        assert_eq!(crate::load_config().replaced_drivers, [sony, old]);
        assert!(page(&mut l).iter().any(|t| t == "Our driver is registered"));

        // Back beside ours (Sony's app can do that): it can be pressed, and asks, again.
        steamvr::tests::listed(&[sony, &ours]);
        press(&mut l, "Register our driver");
        assert!(asks(&mut l).is_some());
        press(&mut l, steamvr::YES);
        assert_eq!(external_drivers().unwrap().1, [ours]);
        assert_eq!(l.cfg.replaced_drivers, [sony, old], "each once");
    }

    /// The button is there for an entry of ours in another spelling too, and takes it off.
    #[test]
    fn unregister_in_another_spelling() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("spelling");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        for ours in [r"C:\DK\STEAMVR-MONADO-PSVR2", r"C:\dk\steamvr-monado-psvr2\"] {
            steamvr::tests::listed(&[ours, r"C:\other\driver"]);
            click(&ctx, "Unregister", &mut |ui| l.register_section(ui, false));
            assert_eq!(external_drivers().unwrap().1, [r"C:\other\driver"], "{ours}: {}", l.message);
        }
    }

    /// The pointer on Undo: it says what is lost with it.
    #[test]
    fn undo_says_what_is_lost() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("undo");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        fs::create_dir_all(config_dir()).unwrap();
        fs::write(config_dir().join("steamvr.vrsettings.before-psvr2"), "{}").unwrap();
        ctx.all_styles_mut(|s| s.interaction.tooltip_delay = 0.0);
        let mut part = |ui: &mut egui::Ui| l.features_section(ui, false);
        draw(&ctx, vec![], &mut part);
        let at = draw(&ctx, vec![], &mut part).into_iter().find(|(t, _)| t == "Undo").expect("no Undo there").1;
        let mut seen = draw(&ctx, vec![egui::Event::PointerMoved(at)], &mut part);
        // It has to rest there for a few pictures.
        for _ in 0..30 {
            seen = draw(&ctx, vec![], &mut part);
        }
        assert!(seen.iter().any(|(t, _)| t.contains("changed in SteamVR's settings since then is lost")), "{seen:?}");
    }

    /// What isn't beside this app, and that scripts in a terminal use another driver, a line each; neither when all is well.
    #[test]
    fn the_tab_says_which_driver() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("which driver");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        let (own, other) = (h.1.join("own"), h.1.join("other"));
        l.cfg.monado_build = own.display().to_string();
        let mut said = |what: &str| {
            let mut part = |ui: &mut egui::Ui| l.driver_section(ui, None);
            draw(&ctx, vec![], &mut part);
            draw(&ctx, vec![], &mut part).iter().any(|(t, _)| t.contains(what))
        };
        assert!(said("unpack the whole package together") && !said("from a terminal"));
        for f in package::OPENXR_PARTS.iter().chain(&package::STEAMVR_PARTS) {
            assert!(said(f), "{f}");
            fs::create_dir_all(own.join(f).parent().unwrap()).unwrap();
            fs::write(own.join(f), "").unwrap();
            assert!(!said(f), "{f}");
        }
        assert!(!said("unpack the whole package together"));
        let recorded = |dir: &Path| {
            fs::create_dir_all(config_dir()).unwrap();
            fs::write(config_dir().join("driver.env"), format!("MONADO_BUILD=\"{}\"\n", dir.display())).unwrap();
        };
        recorded(&other);
        assert!(said("from a terminal") && said(&other.display().to_string()));
        recorded(&own);
        assert!(!said("from a terminal"));
    }

    /// With a damaged record set aside, the question before Uninstall has the steps by hand.
    #[test]
    fn uninstall_asks_with_the_steps_by_hand() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("question");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        make(&h.1.join("to"), "0.5", &ONE);
        l.cfg.install_dir = h.1.join("to").display().to_string();
        l.win.uninstall_asked = true;
        let mut said = || {
            let mut part = |ui: &mut egui::Ui| l.driver_section(ui, None);
            draw(&ctx, vec![], &mut part);
            let all = draw(&ctx, vec![], &mut part);
            assert!(all.iter().any(|(t, _)| t == "Yes, uninstall"));
            all.iter().any(|(t, _)| t.contains("playstation_vr2"))
        };
        assert!(!said());
        let record = steamvr::tests::leave_a_record();
        fs::rename(&record, format!("{}.unreadable-20261224-120000", record.display())).unwrap();
        assert!(said());
    }
}
