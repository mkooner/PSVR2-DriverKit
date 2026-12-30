// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The Launcher and Settings tabs on Windows: main.rs's, with what Windows has in place of Linux's, and what it lacks shown
//! and explained, not left out.

use super::{launcher::powershell_env, texts};
use crate::{app_settings, choices, config_path, copy_row, detect_steam, dropdown, save_config, theme, Config, Kind, Launcher, PickFor, Setting, Status, Target, HAND_MODES};
use eframe::egui;
use std::time::Instant;

fn why_not(ui: &mut egui::Ui, why: Option<&str>) {
    if let Some(why) = why {
        ui.label(egui::RichText::new(why).font(theme::bold(13.0)).color(theme::SLATE));
    }
}

/// One runtime's settings, a row each: main.rs's, with what Windows doesn't have yet switched off and saying why.
fn settings_rows(ui: &mut egui::Ui, title: &str, settings: &mut [Setting], target: Target) {
    egui::Grid::new(title).num_columns(3).striped(true).spacing([14.0, 6.0]).show(ui, |ui| {
        let passthrough = settings.iter().any(|s| s.key == "PSVR2_PASSTHROUGH" && s.enabled);
        let (mut modes, rows): (Vec<_>, Vec<_>) =
            settings.iter_mut().filter(|s| s.target == target).partition(|s| HAND_MODES.contains(&s.key.as_str()));
        for s in rows {
            let (list, none) = (choices(&s.key), texts::without_effect(s));
            let hint = format!("{}\n\n{}", s.help, s.key);
            if list.is_some() {
                // A dropdown: always one of the list, nothing to switch off.
                s.enabled = true;
                ui.label(&s.label).on_hover_text(hint);
            } else {
                if none.is_some() {
                    s.enabled = false;
                }
                ui.add_enabled(none.is_none(), egui::Checkbox::new(&mut s.enabled, &s.label)).on_hover_text(hint).on_disabled_hover_text(none.unwrap_or_default());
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
                let why = none.or((s.key == "PSVR2_SKYBOX" && !passthrough).then_some("Needs Camera passthrough: turn that on first."));
                if let Some(why) = why {
                    ui.add(egui::Label::new(egui::RichText::new(why).strong().size(12.0)).wrap());
                }
                ui.add(egui::Label::new(egui::RichText::new(&s.help).color(theme::SLATE).size(12.0)).wrap());
            });
            ui.end_row();
        }
    });
}

impl Launcher {
    pub fn launcher_tab(&mut self, ui: &mut egui::Ui, st: &Status) {
        self.apply_picked();
        self.take_dropped_app();
        self.fill_arguments();
        let steamvr = st.steamvr || self.steamvr.is_some();
        let service = st.service || self.openxr_on();
        self.headset_modes(ui, steamvr, service);
        let no_steamvr = self.no_steamvr();
        let ready = no_steamvr.is_none();
        if ready {
            self.modes_into_steamvr(steamvr);
        }
        theme::section(ui, "SteamVR with our driver", |ui| {
            theme::note(ui, "Starts SteamVR with the PS VR2 driver. Games you start from Steam then run in the headset.");
            why_not(ui, no_steamvr);
            ui.horizontal(|ui| {
                let state = if st.steamvr { "Running" } else if self.steamvr.is_some() { "Starting" } else { "Stopped" };
                if ui.add_enabled(ready && !steamvr, theme::primary("Start SteamVR")).clicked() {
                    self.start_steamvr();
                }
                let stopping = self.win.stop.waits().is_some();
                if ui.add_enabled(ready && steamvr && !stopping, egui::Button::new("Stop SteamVR")).clicked() {
                    self.stop_steamvr();
                }
                ui.label(egui::RichText::new(state).color(if st.steamvr { theme::LIT } else { theme::SLATE }).font(theme::bold(14.0)));
            });
            self.stop_line(ui, steamvr);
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
                let or_default = |s: &str| if s.is_empty() { "default".to_string() } else { s.to_string() };
                theme::note(ui, &format!("Steam: {}   SteamVR: {}", or_default(&self.cfg.steam_root), or_default(&self.cfg.steamvr_dir)));
            });
        });

        theme::section(ui, "Play area", |ui| {
            theme::note(ui, "Use the square from Settings, or draw your own room in SteamVR's Room Setup.");
            why_not(ui, no_steamvr);
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(ready && !steamvr, egui::Button::new("Set Default Play Area"))
                    .on_hover_text("SteamVR gets the square play area from Settings again (your drawn room is backed up).")
                    .on_disabled_hover_text(no_steamvr.unwrap_or("Close SteamVR first: it owns the play area file while running."))
                    .clicked()
                {
                    self.set_default_play_area();
                }
                let first = no_steamvr.unwrap_or("Stop Monado OpenXR first: SteamVR needs the headset.");
                if ui
                    .add_enabled(ready && !service, egui::Button::new("Set Custom Play Area"))
                    .on_hover_text("How to open SteamVR's Room Setup in the headset: set the floor, then trace your play area (starts SteamVR if needed).")
                    .on_disabled_hover_text(first)
                    .clicked()
                {
                    self.set_custom_play_area(steamvr);
                }
                if ui
                    .add_enabled(ready && !service, egui::Button::new("Set Custom Play Area (legacy)"))
                    .on_hover_text("SteamVR's older desktop Room Setup tool (starts SteamVR if needed).")
                    .on_disabled_hover_text(first)
                    .clicked()
                {
                    self.set_custom_play_area_legacy(steamvr);
                }
            });
        });

        theme::section(ui, "OpenXR with Monado", |ui| {
            theme::note(ui, "Runs Monado's own OpenXR service instead of SteamVR, for OpenXR apps.");
            let trouble = self.no_picture();
            ui.horizontal(|ui| {
                if ui.add_enabled(!service, theme::primary("Start Monado OpenXR")).clicked() {
                    self.start_service();
                }
                if ui.add_enabled(service, egui::Button::new("Stop Monado OpenXR")).clicked() {
                    self.stop_service();
                }
                let state = if trouble.is_some() { "Not working" } else if st.service { "Running" } else if self.openxr_on() { "Starting" } else { "Stopped" };
                let colour = if trouble.is_some() { theme::FAULT } else if st.service { theme::LIT } else { theme::SLATE };
                ui.label(egui::RichText::new(state).color(colour).font(theme::bold(14.0)));
            });
            if let Some(why) = &trouble {
                ui.colored_label(theme::FAULT, why);
            }
            self.stuck_service(ui, st.service);
            self.report_to_send(ui);
            ui.horizontal(|ui| {
                let why = "Not available on Windows yet. Xrizer runs OpenVR (SteamVR) games on Monado.";
                ui.add_enabled(false, egui::Button::new("Detect Xrizer")).on_disabled_hover_text(why);
                ui.add_enabled(false, egui::Checkbox::new(&mut false, "Use Xrizer")).on_disabled_hover_text(why);
                theme::note(ui, "Not available on Windows yet.");
            });
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label("App");
                let w = (ui.available_width() - 100.0).max(200.0);
                let field = ui.add(egui::TextEdit::singleline(&mut self.app_path).hint_text("Path to an OpenXR app, or drop one here").desired_width(w));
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
                let w = (ui.available_width()).max(200.0);
                ui.add(egui::TextEdit::singleline(&mut self.app_args).desired_width(w));
            });
            ui.horizontal(|ui| {
                let running = self.app.is_some();
                if ui.add_enabled(!running && !self.app_launching(), egui::Button::new("Launch app")).clicked() {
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
            self.apps_from_elsewhere(ui);
        });
    }

    /// How Stop SteamVR gets on, and why it couldn't, as long as SteamVR runs.
    pub fn stop_line(&self, ui: &mut egui::Ui, steamvr: bool) {
        if let Some(text) = self.win.stop.waits() {
            ui.horizontal_wrapped(|ui| {
                ui.spinner();
                ui.label(text);
            });
        } else if let Some(why) = self.win.stop.trouble().filter(|_| steamvr) {
            ui.colored_label(theme::FAULT, why);
        }
    }

    pub fn settings_tab(&mut self, ui: &mut egui::Ui, st: &Status) {
        self.stick_calibration_section(ui);
        theme::section(ui, "Window", |ui| {
            ui.checkbox(&mut self.cfg.keep_running, "Keep running when the window is closed").on_hover_text(
                "DriverKit stays in the taskbar's corner (maybe behind the arrow there). Starting it again brings the window back, too. monado-service ends with DriverKit.",
            );
        });
        theme::section(ui, "Folders", |ui| {
            let w = (ui.available_width() - 200.0).max(240.0);
            egui::Grid::new("paths").num_columns(2).spacing([12.0, 8.0]).show(ui, |ui| {
                for (label, hint, folder) in [
                    ("Steam", "found by Detect Steam", &mut self.cfg.steam_root),
                    ("SteamVR", "default", &mut self.cfg.steamvr_dir),
                ] {
                    ui.label(label);
                    ui.add(egui::TextEdit::singleline(folder).hint_text(hint).desired_width(w));
                    ui.end_row();
                }
            });
            theme::note(ui, &format!(r"The driver is the one in DriverKit's own folder, {}; logs are in kit\logs there.", self.cfg.monado_build));
        });
        let no_steamvr = self.no_steamvr();
        for (target, title, what) in [
            (Target::SteamVR, "SteamVR driver settings", "Used when SteamVR starts from here, and by the games you then start from Steam."),
            (Target::Monado, "OpenXR service settings", "Used by monado-service started from here, and the OpenXR apps on it."),
        ] {
            theme::section(ui, title, |ui| {
                theme::note(ui, what);
                if let Some(why) = no_steamvr.filter(|_| target == Target::SteamVR) {
                    why_not(ui, Some(&format!("Saved now, used once SteamVR can be started from here. {why}")));
                }
                settings_rows(ui, title, &mut self.cfg.settings, target);
                ui.add_space(4.0);
                theme::note(ui, "Environment these settings give (for a PowerShell window):");
                copy_row(ui, &self.cfg.env(target).iter().map(|(k, v)| powershell_env(k, v)).collect::<Vec<_>>().join("; "));
            });
        }
        ui.horizontal(|ui| {
            if ui.add(theme::primary("Save settings")).clicked() {
                match save_config(&self.cfg) {
                    Ok(()) => {
                        self.saved_at = Some(Instant::now());
                        self.message = format!("Saved {}", config_path().display());
                        self.models_for_hands();
                    }
                    Err(e) => self.message = format!("Couldn't save: {e}"),
                }
            }
            if ui.button("Restore defaults").clicked() {
                self.cfg.settings = Config::default().settings;
                self.message = "Defaults restored. Save settings to keep them.".into();
            }
        });
        ui.add_space(12.0);
        self.eye_calibration(ui, st);
    }

    /// Hand tracking is on for monado-service: its two models that no package has are downloaded, unless they're there.
    fn models_for_hands(&mut self) {
        let on = self.cfg.settings.iter().any(|s| s.key == "PSVR2_HAND_TRACKING" && s.target == Target::Monado && s.enabled);
        if on && super::package::mercury_missing() {
            self.win.task.start("Getting the hand tracking models", false, super::package::get_mercury);
            self.message += ". Hand tracking needs two more models, which are downloaded now (Driver tab).";
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::win::driver_tab::tests::{draw, screen};
    use crate::{config_dir, load_config};
    use std::fs;

    /// The driver's folder isn't a setting: it's this app's own. The page says what isn't in it.
    #[test]
    fn no_folder_to_pick_for_the_driver() {
        let _turn = crate::win::tests::PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = crate::win::package::tests::Home::new("settings page");
        let (ctx, mut l) = (screen(), Launcher::new(crate::background::Wake::default()));
        let own = h.1.join("own").display().to_string();
        (l.cfg.monado_build, l.cfg.test_kit) = (own.clone(), h.1.join("own").join("kit").display().to_string());
        l.cfg.steamvr_dir = h.1.join("no SteamVR").display().to_string();
        let mut part = |ui: &mut egui::Ui| l.settings_tab(ui, &Status::default());
        draw(&ctx, vec![], &mut part);
        let page = draw(&ctx, vec![], &mut part);
        assert!(page.iter().any(|(t, _)| t == "Steam") && page.iter().any(|(t, _)| t == "SteamVR"));
        assert!(!page.iter().any(|(t, _)| t == "Driver" || t == "Launch scripts and logs"));
        for says in [own.as_str(), "driver_monado_psvr2.dll", "psvr2-eye-calibration.exe"] {
            assert!(page.iter().any(|(t, _)| t.contains(says)), "{says}");
        }
        assert!(!page.iter().any(|(t, _)| t.contains("still being ported")));
    }

    /// main.rs's hand_modes_picked_on_the_page for Windows' page and folder: the two dropdowns in the hand tracking row, one
    /// runtime's picks saved for that one alone, in its environment and in the file SteamVR's driver reads.
    #[test]
    fn hand_modes_picked_on_the_page() {
        let _turn = crate::win::tests::PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let before = std::env::var("LOCALAPPDATA").ok();
        let dir = std::env::temp_dir().join(format!("dk-hands-{}", std::process::id()));
        std::env::set_var("LOCALAPPDATA", &dir);
        assert!(config_path().starts_with(&dir));
        let mut old = Config::default();
        old.settings.retain(|s| !HAND_MODES.contains(&s.key.as_str()));
        save_config(&old).unwrap();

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
                    egui::CentralPanel::default().show(ctx, |ui| settings_rows(ui, "page", &mut cfg.settings, target));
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
            let file = fs::read_to_string(config_dir().join("settings.conf")).unwrap();
            assert!(file.lines().any(|l| l == "PSVR2_HAND_RATE=30") && file.lines().any(|l| l == "PSVR2_HAND_CAMERAS=2"));
        }
        let _ = fs::remove_dir_all(&dir);
        match before {
            Some(v) => std::env::set_var("LOCALAPPDATA", v),
            None => std::env::remove_var("LOCALAPPDATA"),
        }
    }
}
