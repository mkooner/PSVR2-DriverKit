// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The three tabs on macOS: main.rs's, in its order, with what works on a Mac, and greyed out what doesn't (grey.rs).

use super::grey::{self, Place};
use super::{checks, scripts, store};
use crate::{app_settings, config_path, copy_row, settings_rows, theme, Launcher, PickFor, Status, Tab, Target};
use eframe::egui;
use std::fs;
use std::path::Path;

pub const UPDATES: &str = "Updates come here once a Mac version is published.";

fn strong(text: &str, color: egui::Color32) -> egui::RichText {
    egui::RichText::new(text).font(theme::bold(14.0)).color(color)
}

impl Launcher {
    pub fn launcher_tab(&mut self, ui: &mut egui::Ui, _st: &Status) {
        self.remember_arguments();
        let before = self.app_path.clone();
        self.apply_picked();
        self.take_dropped_app();
        // Not while a path is being typed: half of one is no app.
        if !self.mac.typing || self.app_path != before {
            self.arguments_of_the_app();
            self.keep_typed();
        }
        self.headset_modes(ui, false, false);
        grey::section(ui, "SteamVR with our driver", &[Place::SteamVr]);
        grey::section(ui, "Play area", &[Place::PlayArea]);
        let (running, free) = (self.running(), self.free());
        theme::section(ui, "OpenXR with Monado", |ui| {
            theme::note(ui, "Starts an OpenXR app with the PS VR2 driver in it. It goes on when this window is closed.");
            for p in [Place::Service, Place::Xrizer] {
                grey::controls(ui, p);
                ui.add_space(6.0);
            }
            ui.horizontal(|ui| {
                ui.label("App");
                let w = (ui.available_width() - 110.0).max(200.0);
                let field = ui.add(egui::TextEdit::singleline(&mut self.app_path).hint_text("Path to an OpenXR app, or drop one here").desired_width(w));
                self.mac.typing = field.has_focus();
                // Files dragged over the tab go here, wherever they're let go: lit, and brought into view.
                if self.drag_over && self.app_settings.is_none() {
                    field.scroll_to_me(None);
                    ui.painter().rect(field.rect, egui::CornerRadius::same(8), theme::TILE, egui::Stroke::new(2.0_f32, theme::LIT), egui::StrokeKind::Outside);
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
                let w = ui.available_width().max(200.0);
                let field = ui.add(egui::TextEdit::singleline(&mut self.app_args).hint_text("Kept for each app").desired_width(w));
                self.mac.typing |= field.has_focus();
            });
            self.which_headset(ui, running);
            ui.horizontal(|ui| {
                let connected = self.mac.status.as_ref().is_some_and(|s| s.connected);
                let ready = !self.app_path.trim().is_empty() && (!self.mac.real || connected && self.mac.screen.is_some());
                if ui.add_enabled(free && !running && ready, theme::primary("Launch app")).clicked() {
                    if self.mac.real {
                        self.mac.ask_real = true;
                    } else {
                        self.launch_app();
                    }
                }
                if ui.add_enabled(free && running, egui::Button::new("Stop app")).clicked() {
                    self.stop_launched(false);
                }
                if self.mac.stubborn && ui.add_enabled(free, egui::Button::new(egui::RichText::new("End by force").color(theme::FAULT))).on_hover_text("What it hasn't saved is lost.").clicked() {
                    self.stop_launched(true);
                }
                if ui.button("App Settings").on_hover_text("A render size and arguments of its own for an app.").clicked() {
                    let mut d = app_settings::Dialog::new(&self.cfg.apps);
                    d.typed = self.cfg.mac.args.clone();
                    self.app_settings = Some(d);
                }
                match &self.mac.status {
                    None => ui.label(strong(if self.mac.root.is_some() { "Looking..." } else { "Can't start anything" }, theme::SLATE)),
                    Some(_) if running => ui.label(strong("Running", theme::LIT)),
                    Some(_) => ui.label(strong("Stopped", theme::SLATE)),
                };
                if self.mac.job.is_some() {
                    ui.spinner();
                }
            });
            self.state_lines(ui, running);
            ui.add_space(6.0);
            theme::note(ui, "OpenXR apps started elsewhere: put this in front of the app's name in a terminal. It gives that app our driver with the simulated headset.");
            let line = self.mac.status.as_ref().filter(|s| s.built).map(|s| {
                format!("XR_RUNTIME_JSON={} SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1", store::quoted(&format!("{}/{}", s.build, scripts::MANIFEST)))
            });
            copy_row(ui, &line.unwrap_or_default());
            ui.add_space(6.0);
            grey::controls(ui, Place::SteamGames);
        });
    }

    fn which_headset(&mut self, ui: &mut egui::Ui, running: bool) {
        ui.horizontal(|ui| {
            ui.label("Headset");
            ui.add_enabled_ui(!running, |ui| {
                ui.radio_value(&mut self.mac.real, false, "Simulated, in a window on this Mac");
                ui.radio_value(&mut self.mac.real, true, "PS VR2").on_hover_text("Not tried with a headset yet.");
            });
        });
        if !self.mac.real {
            return;
        }
        ui.horizontal(|ui| {
            ui.label("Its screen");
            let now = self.mac.screens.iter().find(|s| Some(s.0) == self.mac.screen).map_or("Choose...".into(), |(n, a)| scripts::screen_name(*n, a));
            egui::ComboBox::from_id_salt("screen").selected_text(now).width(360.0).show_ui(ui, |ui| {
                for (n, about) in &self.mac.screens {
                    ui.selectable_value(&mut self.mac.screen, Some(*n), scripts::screen_name(*n, about));
                }
            });
        });
        match &self.mac.status {
            Some(s) if s.connected => {
                if self.mac.screens.is_empty() {
                    theme::note(ui, &checks::screens(self.mac.screens_known, 0).says);
                }
            }
            // More than yes or no, such as plugged in without power
            Some(s) => theme::note(ui, &format!("Headset: {} Nothing can be launched on it until it is connected and on.", s.headset)),
            None => {}
        }
    }

    fn state_lines(&mut self, ui: &mut egui::Ui, running: bool) {
        let Some(s) = self.mac.status.clone() else { return };
        let mut text = s.program;
        if let Some(first) = text.get_mut(..1) {
            first.make_ascii_uppercase();
        }
        theme::note(ui, &store::short(&text));
        if running {
            theme::note(ui, &format!("Headset in use: {}", s.in_use));
        }
        if !s.log.is_empty() && ui.link("Open its log").on_hover_text(store::short(&s.log)).clicked() {
            self.open(Path::new(&s.log));
        }
        if !s.built {
            ui.horizontal(|ui| {
                ui.label(egui::RichText::new(store::short(&s.driver)).color(theme::FAULT).size(13.0));
                if ui.link("Choose a driver").clicked() {
                    self.tab = Tab::Compile;
                }
            });
        }
    }

    pub fn settings_tab(&mut self, ui: &mut egui::Ui, _st: &Status) {
        grey::section(ui, "Window", &[Place::Window]);
        theme::section(ui, "Folders", |ui| {
            grey::controls(ui, Place::Folders);
            ui.horizontal(|ui| {
                if ui.button("Open the logs' folder").clicked() {
                    let _ = fs::create_dir_all(store::log_dir());
                    self.open(&store::log_dir());
                }
                if ui.add_enabled(self.free(), egui::Button::new("Collect logs for a report")).clicked() {
                    self.collect_logs();
                }
            });
            theme::note(ui, "The report stays on this Mac. Names, serial numbers and email addresses are taken out where they have a known form: read it before you send it.");
            theme::note(ui, &store::short(&format!("The driver's folder is in the Driver tab. Settings: {} and {}", store::conf_file().display(), config_path().display())));
        });
        theme::section(ui, "SteamVR driver settings", |ui| {
            settings_rows(ui, "SteamVR driver settings", &mut self.cfg.settings, Target::SteamVR, (true, false));
        });
        theme::section(ui, "OpenXR settings", |ui| {
            theme::note(ui, "Used by the apps you launch from here, from their next start. Saved at once.");
            settings_rows(ui, "OpenXR settings", &mut self.cfg.settings, Target::Monado, (true, false));
            ui.add_space(4.0);
            theme::note(ui, "Environment these settings and the Headset Modes give:");
            let env: Vec<String> = store::shown(&self.cfg).iter().map(|(k, v)| format!("{k}={v}")).collect();
            copy_row(ui, &env.join(" "));
            ui.add_space(4.0);
            if ui.button("Restore defaults").on_hover_text("Also of the Headset Modes.").clicked() {
                self.restore_defaults();
            }
        });
        self.keep_settings();
        grey::section(ui, "Eye tracking", &[Place::Eyes]);
    }

    /// The Driver tab, as on Windows: the driver comes ready-made.
    pub fn compile_tab(&mut self, ui: &mut egui::Ui, _st: &Status) {
        self.apply_picked();
        let status = self.mac.status.clone();
        theme::section(ui, "PS VR2 driver", |ui| {
            theme::note(ui, "Monado's OpenXR runtime with the PS VR2 driver. It is loaded into the app you launch; nothing is set up for the whole Mac.");
            match &status {
                Some(s) if s.built => ui.label(strong("The driver is complete", theme::LIT)),
                Some(s) => ui.label(strong(&store::short(&s.driver), theme::FAULT)),
                None if self.mac.root.is_none() => ui.label(strong(super::launcher::NO_SCRIPTS, theme::FAULT)),
                None => ui.label(strong("Looking...", theme::SLATE)),
            };
            if let Some(s) = status.as_ref().filter(|s| s.built) {
                theme::note(ui, &format!("In use: {}", store::short(&s.build)));
            }
            ui.add_space(4.0);
            let mut typing = false;
            ui.horizontal(|ui| {
                ui.label("Another driver");
                let w = (ui.available_width() - 210.0).max(200.0);
                let hint = "Empty: the one that came with DriverKit";
                typing = ui.add(egui::TextEdit::singleline(&mut self.cfg.install_dir).hint_text(hint).desired_width(w)).has_focus();
                let picking = self.picker.lock().unwrap().open;
                if ui.add_enabled(!picking, egui::Button::new("Browse...")).on_hover_text(format!("The folder of a ready-made driver: {} is in it.", scripts::MANIFEST)).clicked() {
                    self.open_picker(ui.ctx(), PickFor::InstallDir);
                }
                if ui.button("Default").on_hover_text("The driver that came with DriverKit. In a copy of the project: the one built there.").clicked() {
                    self.cfg.install_dir.clear();
                }
            });
            if !typing {
                self.use_folder();
                self.keep_typed();
            }
            ui.add_space(4.0);
            grey::controls(ui, Place::Updates);
        });
        theme::section(ui, "What macOS needs", |ui| {
            theme::note(ui, "Looked at without opening the headset.");
            let Some(s) = &status else { return grey::controls(ui, Place::Rules) };
            if self.mac.checked.is_none() && !self.mac.checking {
                self.check_driver();
            }
            let rest = [checks::headset(s), checks::screens(self.mac.screens_known, self.mac.screens.len())];
            for c in self.mac.checked.iter().chain(&rest) {
                ui.horizontal_wrapped(|ui| {
                    let (mark, color) = if c.ok { ("OK", theme::LIT) } else { ("not ready", theme::FAULT) };
                    ui.label(strong(&format!("{}: {mark}.", c.name), color));
                    ui.label(&c.says);
                });
            }
            ui.horizontal(|ui| {
                if ui.add_enabled(!self.mac.checking, egui::Button::new("Check again")).clicked() {
                    self.mac.checked = None;
                }
                if self.mac.checking {
                    ui.spinner();
                }
            });
            theme::note(ui, "The simulated headset needs only the driver.");
            grey::controls(ui, Place::Rules);
        });
        grey::section(ui, "Register with SteamVR", &[Place::Register]);
        grey::section(ui, "SteamVR features", &[Place::Features, Place::GpuQueue]);
    }
}
