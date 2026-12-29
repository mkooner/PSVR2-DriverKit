// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The three tabs on macOS: main.rs's, in its order, with what works on a Mac, and greyed out what doesn't (grey.rs).

use super::grey::{self, Place};
use super::scripts::Screen;
use super::{checks, scripts, store};
use crate::{app_settings, config_path, copy_row, eye_calibration, settings_rows, theme, Launcher, PickFor, Status, Tab, Target};
use eframe::egui;
use std::fs;
use std::path::Path;

pub const UPDATES: &str = "Updates come here once a Mac version is published.";

/// Why the service's buttons are greyed when its build isn't there: the reason and the command that makes it, the
/// service script's own. Never silent, never removed.
const SERVICE_NOT_BUILT: &str = "The service isn't built yet. Build it with: macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir \"$PWD/build-macos-service\" -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON -DXRT_MODULE_IPC=ON -DXRT_FEATURE_SERVICE=ON";

/// KI-25: a service started with the simulated headset keeps it. Said when the headset's screen turns up after that.
const SERVICE_SIMULATED: &str = "The service is using the simulated headset. The PS VR2's screen is there now: Stop the service and Start it again to use the headset.";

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
            self.service_controls(ui);
            grey::controls(ui, Place::Xrizer);
            ui.add_space(6.0);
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
                        match self.chosen_screen().and_then(|s| self.not_offered(s)) {
                            Some(why) => self.message = why,
                            None => self.mac.ask_real = true,
                        }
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
            if self.mac.day.running() {
                theme::note(ui, "A headset day run is going on. Apps can be launched when it has ended.");
            }
            self.metal_note(ui);
            self.state_lines(ui, running);
            ui.add_space(6.0);
            if self.running_service() {
                theme::note(ui, "Apps you launch go through monado-service, which keeps the headset between them. OpenXR apps started elsewhere: put this in front of the app's name in a terminal.");
                let line = self.mac.root.as_ref().map(|r| format!("XR_RUNTIME_JSON={}", store::quoted(&format!("{}/{}", scripts::service_build(r).display(), scripts::MANIFEST))));
                copy_row(ui, &line.unwrap_or_default());
            } else {
                theme::note(ui, "OpenXR apps started elsewhere: put this in front of the app's name in a terminal. It gives that app our driver with the simulated headset.");
                let line = self.mac.status.as_ref().filter(|s| s.built).map(|s| {
                    format!("XR_RUNTIME_JSON={} SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1", store::quoted(&format!("{}/{}", s.build, scripts::MANIFEST)))
                });
                copy_row(ui, &line.unwrap_or_default());
            }
            ui.add_space(6.0);
            grey::controls(ui, Place::SteamGames);
        });
    }

    fn which_headset(&mut self, ui: &mut egui::Ui, running: bool) {
        ui.horizontal(|ui| {
            ui.label("Headset");
            ui.add_enabled_ui(!running, |ui| {
                self.mac.picked |= ui.radio_value(&mut self.mac.real, false, "Simulated, in a window on this Mac").clicked();
                self.mac.picked |= ui.radio_value(&mut self.mac.real, true, "PS VR2").on_hover_text("VR hasn't been tried with a headset on a Mac yet.").clicked();
            });
        });
        if !self.mac.real {
            return;
        }
        self.choose_screen(ui, "Choose...");
        if !running && !self.running_service() {
            theme::note(ui, "Start Monado OpenXR first for hand tracking, controllers that you turn on later, and the sky between apps.");
        }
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

    pub fn choose_screen(&mut self, ui: &mut egui::Ui, none: &str) {
        ui.horizontal(|ui| {
            ui.label("Its screen");
            let now = self.chosen_screen().map_or(none.into(), Screen::name);
            egui::ComboBox::from_id_salt("screen").selected_text(now).width(360.0).show_ui(ui, |ui| {
                for s in &self.mac.screens {
                    ui.selectable_value(&mut self.mac.screen, Some(s.number), s.name());
                }
            });
        });
    }

    pub fn chosen_screen(&self) -> Option<&Screen> {
        self.mac.screens.iter().find(|s| Some(s.number) == self.mac.screen)
    }

    fn is_flat(&self) -> bool {
        self.cfg.settings.iter().any(|s| s.key == store::FLAT && s.enabled)
    }

    /// The mode that launch.sh sets the headset's screen to: size and rate.
    fn wanted(&self) -> (&str, &str) {
        if self.is_flat() { ("1920x1080", "60") } else { (&self.cfg.mac.panel_size, &self.cfg.refresh_hz) }
    }

    /// Why nothing can start on this screen. A screen whose modes aren't known is left to launch.sh.
    pub fn not_offered(&self, s: &Screen) -> Option<String> {
        let (size, hz) = self.wanted();
        let other = if self.is_flat() { "Turn Flat screen off (Settings tab) for VR." } else { "Choose another picture size or refresh rate, or turn Flat screen on (Settings tab)." };
        (!s.modes.is_empty() && !s.offers(size, hz)).then(|| format!("macOS doesn't offer {size} at {hz} Hz for the headset's screen, so nothing was started. {other}"))
    }

    /// For the question before a launch with the PS VR2.
    pub fn what_is_set(&self, s: &Screen) -> String {
        let (size, hz) = self.wanted();
        let what = if self.is_flat() { "Flat screen is on, so this isn't VR." } else { "VR, with the lens correction." };
        match &s.now {
            Some(m) if m.is(size, hz) => format!("It is at {size}, {hz} Hz already and stays so. {what}"),
            now => format!("It is set to {size} at {hz} Hz for this app.{} {what}", now.as_ref().map(|m| format!(" Its mode now, {m}, comes back when the app ends.")).unwrap_or_default()),
        }
    }

    /// In Headset Modes: the size of the picture that goes to the headset, and which sizes and rates its screen offers.
    pub fn picture_size(&mut self, ui: &mut egui::Ui) {
        let before = (self.cfg.mac.panel_size.clone(), self.is_flat());
        // As wide as the first column under it.
        let w = ui.painter().layout_no_wrap("Render size per eye".into(), egui::TextStyle::Body.resolve(ui.style()), theme::GRAPHITE).size().x;
        egui::Grid::new("picture_size").num_columns(2).min_col_width(w).spacing([14.0, 10.0]).show(ui, |ui| {
            ui.label("Picture size");
            let size = &mut self.cfg.mac.panel_size;
            let name = store::PANEL_SIZES.iter().find(|s| s.0 == size).map_or("", |s| s.1);
            egui::ComboBox::from_id_salt("panel_size").selected_text(name).width(240.0).show_ui(ui, |ui| {
                for (value, name) in store::PANEL_SIZES {
                    ui.selectable_value(size, value.into(), name);
                }
            }).response.on_hover_text("Both eyes side by side. A smaller one is for a Mac that can't send the full one.");
            ui.end_row();
        });
        let mut notes = vec![];
        if !self.mac.real {
            if self.cfg.mac.panel_size != store::PANEL_SIZES[0].0 {
                notes.push("The picture size does nothing now: the simulated headset is chosen below.".to_string());
            }
        } else if self.is_flat() {
            notes.push("Flat screen is on (Settings tab): the headset's screen is set to 1920 x 1080 at 60 Hz. The picture size and the refresh rate don't count.".into());
        } else if let Some(s) = self.chosen_screen() {
            notes.extend(self.not_offered(s).map(|_| format!("The headset's screen doesn't offer {} at {} Hz: nothing can be launched on it like this.", self.wanted().0, self.wanted().1)));
        }
        for n in notes {
            ui.label(egui::RichText::new(n).color(theme::FAULT).size(13.0));
        }
        if self.mac.real && self.is_flat() && ui.button("Turn Flat screen off").clicked() {
            self.cfg.settings.iter_mut().filter(|s| s.key == store::FLAT).for_each(|s| s.enabled = false);
        }
        // The chosen screen, or the one that looks like the headset's.
        if let Some(s) = self.chosen_screen().or_else(|| self.mac.screens.iter().find(|s| s.is_sony())).filter(|s| !s.modes.is_empty()) {
            let offers = store::PANEL_SIZES.iter().map(|(size, name)| {
                let rates: Vec<&str> = crate::REFRESH_RATES.iter().filter(|r| s.offers(size, r.0)).map(|r| r.1).collect();
                format!("{}: {}", name.split(',').next().unwrap_or(name), if rates.is_empty() { "no".into() } else { rates.join(" and ") })
            });
            theme::note(ui, &format!("Screen {} offers {}.", s.number, offers.collect::<Vec<_>>().join("; ")));
        }
        if (self.cfg.mac.panel_size.clone(), self.is_flat()) != before {
            self.keep_settings();
        }
        ui.add_space(6.0);
    }

    /// Only when it is so: nothing to say about a driver that has Metal.
    fn metal_note(&self, ui: &mut egui::Ui) {
        if self.mac.metal == Some(false) {
            theme::note(ui, checks::NO_METAL);
        }
    }

    /// Start, stop and the state of monado-service, through macos/service.sh. Greyed with the reason when its build
    /// isn't there; the buttons work only when it is.
    fn service_controls(&mut self, ui: &mut egui::Ui) {
        let (built, running, free) = (self.service_built(), self.running_service(), self.free());
        ui.horizontal(|ui| {
            let why = if built { "The service is running.".to_string() } else { SERVICE_NOT_BUILT.into() };
            let start = ui.add_enabled(built && !running && free, theme::primary("Start Monado OpenXR")).on_disabled_hover_text(why);
            if start.clicked() {
                self.start_service();
            }
            let stop = ui.add_enabled(built && running && free, egui::Button::new("Stop Monado OpenXR"))
                .on_disabled_hover_text(if built { "The service isn't running." } else { SERVICE_NOT_BUILT });
            if stop.clicked() {
                self.stop_service();
            }
            let (state, color) = if running { ("Running", theme::LIT) } else { ("Stopped", theme::SLATE) };
            ui.label(strong(state, color));
            if running && ui.link("Open its log").on_hover_text("What the service did with the headset, and why.").clicked() {
                self.open(&store::log_dir().join("monado-service.log"));
            }
        });
        if !built {
            theme::note(ui, SERVICE_NOT_BUILT);
        } else if running && self.mac.service_simulated && self.mac.screens.iter().any(|s| s.is_sony()) {
            theme::note(ui, SERVICE_SIMULATED);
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
        if !s.screen.is_empty() {
            ui.label(egui::RichText::new(&s.screen).color(theme::FAULT).size(13.0));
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
            self.metal_note(ui);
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
        self.eye_section(ui);
    }

    /// As on Linux and Windows (main.rs), on monado-service: there is no SteamVR here. The program is in the service's build.
    fn eye_section(&mut self, ui: &mut egui::Ui) {
        let state = self.eyes.lock().unwrap().clone();
        theme::section(ui, "Eye tracking", |ui| {
            theme::note(ui, "Optional, not needed: eye tracking works without it. Calibrating fits it to your own eyes.");
            theme::note(ui, "With the headset on, look at each dot until it moves (about 30 seconds). Kept only if it makes your eye tracking better.");
            ui.add_space(4.0);
            let build = self.mac.root.as_ref().map(|r| scripts::service_build(r)).unwrap_or_default();
            let program = eye_calibration::program(&build.display().to_string());
            let why = if !program.exists() {
                Some("The driver here has no calibration program.")
            } else if !self.running_service() || self.mac.service_simulated {
                Some("Connect the headset and start Monado OpenXR first (Launcher tab), without an app.")
            } else {
                None
            };
            ui.horizontal(|ui| {
                if state.running {
                    if ui.button("Stop").clicked() {
                        eye_calibration::stop(&self.eyes);
                    }
                } else if ui.add_enabled(why.is_none(), egui::Button::new("Calibrate eyes")).clicked() {
                    eye_calibration::start(&self.eyes, &program, &build.join(scripts::MANIFEST));
                }
                let file = eye_calibration::file();
                if !state.running && file.exists() && ui.button("Remove calibration").clicked() {
                    self.eyes.lock().unwrap().line = match fs::remove_file(&file) {
                        Ok(()) => "Calibration removed: eye tracking is as it comes from the headset.".into(),
                        Err(e) => format!("Couldn't remove {}: {e}", store::short(&file.display().to_string())),
                    };
                }
            });
            if state.running {
                ui.ctx().request_repaint_after(std::time::Duration::from_millis(200));
            }
            if !state.line.is_empty() {
                theme::note(ui, &state.line);
            } else if let Some(w) = why {
                theme::note(ui, w);
            }
        });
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
            let metal = self.mac.metal.map(checks::metal_check);
            for c in self.mac.checked.iter().chain(&metal).chain(&rest) {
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
