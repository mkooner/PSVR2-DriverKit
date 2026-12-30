// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The Launcher tab's second launcher: a Windows program, with DirectX or Vulkan. The versions of what it needs are chosen in
//! the Driver tab (tools.rs). It always goes through monado-service, which has the headset.

use super::launcher::Job;
use super::{store, tabs, tools};
use crate::{theme, Launcher, PickFor};
use eframe::egui;
use std::path::PathBuf;

pub const LABEL: &str = "Direct Windows Executable:";
const NOT_WINDOWS: &str = "That isn't a Windows program (.exe).";

impl Launcher {
    /// Whether what runs is a Windows program.
    pub fn runs_windows(&self) -> bool {
        self.running() && self.mac.status.as_ref().is_some_and(|s| s.program.to_lowercase().contains(".exe is running"))
    }

    /// A Windows program that was picked or dropped goes into its own field. Before the shared code takes it for the other one.
    pub fn take_windows_program(&mut self) {
        let mut found = None;
        {
            let mut picker = self.picker.lock().unwrap();
            // The flag lasts until the file dialog has closed.
            let for_windows = self.mac.pick_windows;
            self.mac.pick_windows &= picker.open;
            if matches!(&picker.picked, Some((PickFor::App, p)) if for_windows || tools::is_windows(p)) {
                found = picker.picked.take().map(|(_, p)| p);
            }
        }
        if self.app_settings.is_none() && self.dropped.first().is_some_and(|p| tools::is_windows(p)) {
            found = std::mem::take(&mut self.dropped).into_iter().next();
        }
        match found {
            Some(p) if tools::is_windows(&p) => {
                self.cfg.mac.windows_app = p.display().to_string();
                self.mac.unsaved = true;
                self.message.clear();
            }
            Some(_) => self.message = NOT_WINDOWS.into(),
            None => {}
        }
    }

    pub fn windows_launcher(&mut self, ui: &mut egui::Ui) {
        let (running, free, before) = (self.running(), self.free(), (self.cfg.mac.windows_app.clone(), self.cfg.mac.vulkan));
        ui.add_space(8.0);
        ui.label(tabs::strong(LABEL, theme::GRAPHITE));
        ui.horizontal(|ui| {
            ui.label("App");
            let w = (ui.available_width() - 110.0).max(200.0);
            let field = ui.add(egui::TextEdit::singleline(&mut self.cfg.mac.windows_app).hint_text("Path to an .exe, or drop one here").desired_width(w));
            self.mac.typing |= field.has_focus();
            let picking = self.picker.lock().unwrap().open;
            if ui.add_enabled(!picking, egui::Button::new("Browse...")).clicked() {
                self.mac.pick_windows = true;
                self.open_picker(ui.ctx(), PickFor::App);
            }
        });
        ui.horizontal(|ui| {
            ui.label("Graphics");
            ui.radio_value(&mut self.cfg.mac.vulkan, false, "DirectX");
            ui.radio_value(&mut self.cfg.mac.vulkan, true, "Vulkan");
        });
        self.mac.unsaved |= before != (self.cfg.mac.windows_app.clone(), self.cfg.mac.vulkan);
        ui.horizontal(|ui| {
            let ready = !self.cfg.mac.windows_app.trim().is_empty();
            if ui.add_enabled(free && !running && ready, theme::primary("Launch Windows app")).clicked() {
                self.launch_windows();
            }
            let ours = self.runs_windows();
            if ui.add_enabled(free && ours, egui::Button::new("Stop Windows app")).clicked() {
                self.stop_launched(false);
            }
            if ours && self.mac.stubborn && ui.add_enabled(free, egui::Button::new(egui::RichText::new("End by force").color(theme::FAULT))).on_hover_text("What it hasn't saved is lost.").clicked() {
                self.stop_launched(true);
            }
            let (state, color) = if ours { ("Running", theme::LIT) } else { ("Stopped", theme::SLATE) };
            ui.label(tabs::strong(state, color));
        });
        if self.runs_windows() {
            self.state_lines(ui, true);
        }
    }

    fn launch_windows(&mut self) {
        let app: PathBuf = store::path_of(&self.cfg.mac.windows_app);
        if !app.is_absolute() {
            self.message = "Choose the program with its full path: Browse, or drop it on the window.".into();
            return;
        }
        if !tools::is_windows(&app) {
            self.message = NOT_WINDOWS.into();
            return;
        }
        let graphics = if self.cfg.mac.vulkan { "vulkan" } else { "directx" };
        let mut how = vec!["--graphics", graphics];
        how.extend(self.xrizer_option());
        let Some(mut call) = self.call("launch.sh", &how) else { return };
        call.args.push(app.display().to_string());
        self.mac.stubborn = false;
        self.run_script(Job::Launch, Some(call));
    }
}
