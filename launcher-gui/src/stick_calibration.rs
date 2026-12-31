// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The Calibration Joystick pop-up (the Settings tab's button at its very top): each stick's live state as the pssense
//! driver writes it, the centre-calibration and deadzone settings the driver reads when it starts, and the marker
//! that asks for a new centre.
//!
//! Contract (memory/joystick-drift-investigation.md, "Part 2 contract"): while a controller is connected, its device
//! writes <config>/stick-calibration-L.json and -R.json about every 100 ms; the UI creates the empty marker
//! <config>/stick-calibration-recalibrate-L (or -R) and the driver resets its learned centre and deletes it. The
//! files live in the driver's config directory (crate::config_dir(): LOCALAPPDATA on Windows, XDG_CONFIG_HOME or
//! ~/.config elsewhere) — the same one settings.conf and settings.json are in, so the paths are the same everywhere.

use crate::{theme, Kind, Setting, Status};
use eframe::egui;
use serde::Deserialize;
use std::fs;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

/// The settings the pop-up edits (default_settings in main.rs, Target::Both); the driver reads them at its start.
const KEY_CALIBRATION: &str = "PSSENSE_STICK_CALIBRATION";
/// Each stick's own manual centre (left, right), x and y. Empty: that stick has none and learns, in manual mode too.
const KEY_CENTERS: [[&str; 2]; 2] = [
    ["PSSENSE_STICK_CENTER_LEFT_X", "PSSENSE_STICK_CENTER_LEFT_Y"],
    ["PSSENSE_STICK_CENTER_RIGHT_X", "PSSENSE_STICK_CENTER_RIGHT_Y"],
];
/// What the pop-up has around the part that scrolls: its title, a note of up to two lines, the buttons, and the
/// space to the window's edge.
const AROUND: f32 = 170.0;
const KEY_DEADZONE: &str = "PSSENSE_STICK_DEADZONE";

/// The state file counts as stale from this old: the driver writes it about every 100 ms while its controller is
/// connected, so anything older means the controller is off or SteamVR / monado-service stopped.
const STALE_MS: i64 = 5_000;
/// A stick within this of its centre counts as still: once a centre is learned and the stick was still for a second, it
/// is calibrated (measured resting offsets are 0.023 to 0.047, above this; a pressed stick is far above it).
const STILL: f64 = 0.02;
/// How often the state files are read while the pop-up is open (the driver writes them about every 100 ms).
const POLL: Duration = Duration::from_millis(100);
/// The deadzone slider: 0 to 0.3 in steps of 0.005. The driver allows up to 0.5; the slider stops at 0.3 because a
/// deadzone that large makes the stick stop answering to small, careful movements — the centre calibration fixes
/// drift without it.
const DZ_MAX: f32 = 0.3;

const NO_DATA: &str = "No controller data — start SteamVR or monado-service with the controller on.";
const NO_DATA_STOPPED: &str = "No controller data — neither SteamVR nor monado-service is running. Start one (Launcher tab) with the controller on.";

/// One controller's state file as the driver writes it: raw = the decoded stick before centring, stick = what the
/// game sees (after centring and deadzone), updated_ms = unix milliseconds.
#[derive(Clone, Deserialize)]
struct State {
    updated_ms: i64,
    #[serde(default)]
    mode: String,
    #[serde(default)]
    learned: bool,
    #[serde(default)]
    center_x: f64,
    #[serde(default)]
    center_y: f64,
    #[serde(default)]
    deadzone: f64,
    #[serde(default)]
    raw_x: f64,
    #[serde(default)]
    raw_y: f64,
    #[serde(default)]
    stick_x: f64,
    #[serde(default)]
    stick_y: f64,
    #[serde(default)]
    touch: bool,
}

fn parse_state(text: &str) -> Option<State> {
    serde_json::from_str(text).ok()
}

/// The state file of one controller. None: missing, half-written or not the schema — the driver may be older than
/// this pop-up, or the file is being rewritten (it comes about every 100 ms, so the next poll recovers).
fn read_state(side: char) -> Option<State> {
    let path = crate::config_dir().join(format!("stick-calibration-{side}.json"));
    parse_state(&fs::read_to_string(path).ok()?)
}

/// Asks the driver to forget the centre and learn it again: the empty marker file it looks for and deletes.
fn ask_recalibrate(side: char) -> Result<(), String> {
    let path = crate::config_dir().join(format!("stick-calibration-recalibrate-{side}"));
    if let Some(dir) = path.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    fs::write(&path, "").map_err(|e| format!("{}: {e}", path.display()))
}

/// The value of a setting, or "" when it isn't there (the macOS port keeps only the settings its driver reads).
fn get(settings: &[Setting], key: &str) -> String {
    settings
        .iter()
        .find(|s| s.key == key)
        .and_then(|s| match &s.kind {
            Kind::Value { value } => Some(value.trim().to_string()),
            _ => None,
        })
        .unwrap_or_default()
}

/// Puts @p value into a setting and turns it on. False when the setting isn't there: nothing is made up.
fn set(settings: &mut [Setting], key: &str, value: &str) -> bool {
    match settings.iter_mut().find(|s| s.key == key) {
        Some(s) => {
            s.enabled = true;
            if let Kind::Value { value: v } = &mut s.kind {
                *v = value.to_string();
            }
            true
        }
        None => false,
    }
}

/// The defaults: mode auto (learned), deadzone 0, the manual centres cleared.
fn reset_to_defaults(settings: &mut [Setting]) {
    let _ = set(settings, KEY_CALIBRATION, "auto");
    let _ = set(settings, KEY_DEADZONE, "0");
    for key in KEY_CENTERS.iter().flatten() {
        let _ = set(settings, key, "");
    }
}

fn now_ms() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_millis() as i64)
}

/// What the user did in a frame of the pop-up.
#[derive(Debug, PartialEq)]
pub enum Action {
    None,
    Save,
    Close,
}

/// One controller's pad: its last state file, and when the stick was last seen still (for "Calibrated").
#[derive(Default)]
struct Pad {
    data: Option<State>,
}

/// The pop-up while it's open. The settings it edits go straight into @p settings (as the Settings tab's own controls
/// do); Save writes them to disk, and a running SteamVR or monado-service keeps the ones it started with.
pub struct Dialog {
    /// The deadzone as edited (the slider); the pad squares and the setting follow it.
    dz: f32,
    pads: [Pad; 2],
    /// When the stick was first seen still (left, right): "Calibrated" once it has been for a second.
    still: [Option<Instant>; 2],
    /// When the state files were last read (throttled to POLL); None: not read yet.
    poll_at: Option<Instant>,
    /// What came of the last thing done, and whether it went wrong (main.rs sets it after a Save).
    pub note: Option<(String, bool)>,
}

impl State {
    /// Whether the driver has learned this stick's centre from its rest: only in auto, and only after the first rest.
    fn has_learned(&self) -> bool {
        self.mode == "auto" && self.learned
    }
}

impl Dialog {
    pub fn new(settings: &[Setting]) -> Self {
        Dialog {
            dz: get(settings, KEY_DEADZONE).parse::<f32>().unwrap_or(0.0).clamp(0.0, DZ_MAX),
            pads: [Pad::default(), Pad::default()],
            still: [None, None],
            poll_at: None,
            note: None,
        }
    }

    /// Draws it over the window, as App Settings does. @p settings: the settings the buttons and slider edit; @p st:
    /// whether SteamVR or monado-service runs, for the "no controller data" hint.
    pub fn ui(&mut self, ctx: &egui::Context, settings: &mut [Setting], st: &Status) -> Action {
        if self.poll_at.is_none_or(|t| t.elapsed() >= POLL) {
            self.poll_at = Some(Instant::now());
            self.poll();
        }
        let mut action = Action::None;
        let screen = crate::theme::window_rect(ctx);
        const MARGIN: f32 = 20.0;
        let modal = egui::Modal::new("stick_calibration".into())
            .frame(
                egui::Frame::new()
                    .fill(theme::NAVY_GLOW)
                    .stroke(egui::Stroke::new(1.0, theme::VISOR))
                    .corner_radius(egui::CornerRadius::same(12))
                    .inner_margin(egui::Margin::same(MARGIN as i8)),
            )
            .show(ctx, |ui| {
                ui.set_width((screen.width() - 2.0 * MARGIN - 48.0).min(720.0));
                ui.label(egui::RichText::new("Calibration Joystick").font(theme::bold(17.0)).color(theme::GRAPHITE));
                // What doesn't fit scrolls; the note and the buttons under it are always in the window.
                let room = (screen.height() - 2.0 * MARGIN - AROUND).max(120.0);
                egui::ScrollArea::vertical().max_height(room).min_scrolled_height(room).auto_shrink([false, true]).show(ui, |ui| {
                    // Clear of the scroll bar.
                    ui.set_max_width(ui.available_width() - 12.0);
                    theme::note(ui, "Every stick rests a little off zero; the driver learns that rest point and reads 0 from it. The pads show what the driver sees while a controller is connected. The settings apply when SteamVR or monado-service starts: Save, then restart the one that runs.");
                    ui.add_space(4.0);
                    theme::note(ui, "To calibrate: hold the controller naturally. Do not touch the stick for a few seconds — the centre is learned from rest.");
                    ui.add_space(6.0);
                    for (i, side) in ['L', 'R'].into_iter().enumerate() {
                        self.pad(ui, i, side, settings, st);
                        ui.add_space(8.0);
                    }
                    self.mode(ui, settings);
                    self.deadzone(ui, settings);
                });
                ui.separator();
                if let Some((text, wrong)) = &self.note {
                    let color = if *wrong { theme::FAULT } else { theme::SLATE };
                    ui.add(egui::Label::new(egui::RichText::new(text).color(color).size(13.0)).wrap());
                }
                ui.horizontal(|ui| {
                    if ui
                        .button("Reset to default")
                        .on_hover_text("Centre calibration auto (learned by itself), deadzone 0, the manual centres cleared.")
                        .clicked()
                    {
                        reset_to_defaults(settings);
                        self.dz = 0.0;
                        self.note = Some(("Reset to the defaults: mode auto, deadzone 0, manual centres cleared. Save to keep; the next start of SteamVR or monado-service uses them.".into(), false));
                    }
                    if ui.add(theme::primary("Save")).clicked() {
                        action = Action::Save;
                    }
                    if ui.button("Close").clicked() {
                        action = Action::Close;
                    }
                });
                // The state files come about every 100 ms: redraw as often, so the pads keep up with the stick.
                ui.ctx().request_repaint_after(POLL);
            });
        // Escape or a click beside it closes it too. What was edited is already in the settings (as on the Settings
        // tab itself): closing leaves nothing of the pop-up behind, and Save is there for writing them to disk.
        if modal.should_close() && action == Action::None {
            action = Action::Close;
        }
        action
    }

    /// Reads the state files and tracks the still stick ("Calibrated").
    fn poll(&mut self) {
        let now = now_ms();
        for (i, side) in ['L', 'R'].into_iter().enumerate() {
            let data = read_state(side);
            // Fresh: written within the last STALE_MS (and not by a clock ahead of ours).
            let fresh = data.as_ref().is_some_and(|s| (0..=STALE_MS).contains(&(now - s.updated_ms)));
            let still = fresh && data.as_ref().is_some_and(|s| s.has_learned() && s.stick_x.abs() < STILL && s.stick_y.abs() < STILL);
            if still {
                self.still[i].get_or_insert_with(Instant::now);
            } else {
                self.still[i] = None;
            }
            self.pads[i].data = data;
        }
    }

    /// One stick: its name and state, its pad, and the two buttons of its own.
    fn pad(&mut self, ui: &mut egui::Ui, i: usize, side: char, settings: &mut [Setting], st: &Status) {
        let name = if side == 'L' { "Left stick" } else { "Right stick" };
        let data = self.pads[i].data.clone();
        let age = data.as_ref().map(|s| now_ms() - s.updated_ms);
        let fresh = age.is_some_and(|a| (0..=STALE_MS).contains(&a));
        let calibrated = self.still[i].is_some_and(|t| t.elapsed() >= Duration::from_secs(1));
        let status = match (&data, fresh) {
            (None, _) => (if st.steamvr || st.service { NO_DATA } else { NO_DATA_STOPPED }).to_string(),
            (Some(_), false) => format!("Data is {} s old — the controller may be off, or SteamVR or monado-service stopped.", age.unwrap_or(0) / 1000),
            (Some(s), true) => format!(
                "mode {} · learned {} · centre {:+.3}, {:+.3} · deadzone {:.3}",
                s.mode,
                if s.learned { "yes" } else { "no" },
                s.center_x,
                s.center_y,
                s.deadzone
            ),
        };
        egui::Frame::new()
            .fill(theme::PANEL)
            .stroke(egui::Stroke::new(1.0, theme::VISOR))
            .corner_radius(egui::CornerRadius::same(8))
            .inner_margin(egui::Margin::symmetric(12, 10))
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label(egui::RichText::new(name).font(theme::bold(14.0)).color(theme::GRAPHITE));
                    if calibrated {
                        ui.label(egui::RichText::new("Calibrated").font(theme::bold(13.0)).color(theme::HEALTHY));
                    }
                    ui.add(egui::Label::new(egui::RichText::new(&status).color(theme::SLATE).size(13.0)).wrap());
                });
                ui.horizontal(|ui| {
                    draw_pad(ui, data.as_ref(), self.dz);
                    ui.vertical(|ui| {
                        // A fixed centre, or none, has nothing to learn again.
                        let fixed = fresh && data.as_ref().is_some_and(|s| s.mode != "auto");
                        if ui
                            .add_enabled(!fixed, egui::Button::new("Recalibrate"))
                            .on_disabled_hover_text("The running driver doesn't learn this stick's centre: set Centre calibration to Auto, Save, and restart SteamVR or monado-service.")
                            .on_hover_text("Asks the driver to forget this stick's centre and learn it again: hold the controller naturally and do not touch the stick for a few seconds.")
                            .clicked()
                        {
                            self.still[i] = None; // whatever was learned is going: start the count again
                            self.note = match ask_recalibrate(side) {
                                Ok(()) => Some((format!("Recalibration asked: hold the {name} naturally and don't touch the stick for a few seconds — the centre is learned from rest."), false)),
                                Err(e) => Some((format!("Couldn't ask for recalibration: {e}"), true)),
                            };
                        }
                        let manual = ui
                            .add_enabled(fresh && data.as_ref().is_some_and(State::has_learned), egui::Button::new("Use learned centre as manual"))
                            .on_hover_text("Makes this stick's learned centre its fixed one and sets the mode to manual. The other stick keeps its own: a fixed one if it has one, else it goes on learning. Save to keep.")
                            .on_disabled_hover_text("No learned centre to copy yet: turn the controller on and leave the stick alone for a second.");
                        if manual.clicked() {
                            if let Some(s) = &data {
                                let _ = set(settings, KEY_CENTERS[i][0], &format!("{:.4}", s.center_x));
                                let _ = set(settings, KEY_CENTERS[i][1], &format!("{:.4}", s.center_y));
                                let _ = set(settings, KEY_CALIBRATION, "manual");
                                self.note = Some((format!("The {name}'s learned centre is now its manual centre (mode manual). Save to keep; it applies at the next start."), false));
                            }
                        }
                    });
                });
            });
    }

    /// The mode: auto (the default, learned from rest), manual (the centre in the settings), off (the stick as the
    /// controller sends it). The pop-up is the settings' only editor — they render in no settings section.
    fn mode(&mut self, ui: &mut egui::Ui, settings: &mut [Setting]) {
        ui.horizontal(|ui| {
            ui.label(
                egui::RichText::new("Centre calibration")
                    .font(theme::bold(14.0))
                    .color(theme::GRAPHITE),
            )
            .on_hover_text(
                "Auto (the default): the driver learns each stick's rest point while it isn't touched and reads 0 from there. Manual: each stick's fixed centre is used; a stick without one learns. Off: the stick is read as the controller sends it (the drift comes back).",
            );
            if let Some(list) = crate::choices(KEY_CALIBRATION) {
                if let Some(Kind::Value { value }) =
                    settings.iter_mut().find(|s| s.key == KEY_CALIBRATION).map(|s| &mut s.kind)
                {
                    crate::dropdown(ui, KEY_CALIBRATION, value, list);
                }
            }
        });
        if get(settings, KEY_CALIBRATION) == "manual" {
            let centre = |i: usize| match KEY_CENTERS[i].map(|k| get(settings, k).parse::<f64>()) {
                [Ok(x), Ok(y)] => format!("{x:+.3}, {y:+.3}"),
                _ => "none, it learns".to_string(),
            };
            theme::note(ui, &format!("Fixed centres: left {} · right {}.", centre(0), centre(1)));
        }
    }

    /// The deadzone slider: one setting for both sticks, as in the driver; the pad squares follow it live.
    fn deadzone(&mut self, ui: &mut egui::Ui, settings: &mut [Setting]) {
        ui.horizontal(|ui| {
            ui.label(egui::RichText::new("Deadzone").font(theme::bold(14.0)).color(theme::GRAPHITE)).on_hover_text(
                "How far around the centre the stick is ignored, so a resting stick reads exactly 0. 0 is off (the default).",
            );
            // The step is a literal, as the app's other sliders' are: it is then taken for whatever float egui's
            // step_by takes, in the old-egui build (0.32) as in this one.
            let slider = ui.add(egui::Slider::new(&mut self.dz, 0.0..=DZ_MAX).step_by(0.005));
            if slider.changed() {
                let _ = set(settings, KEY_DEADZONE, &format!("{:.3}", self.dz));
            }
            ui.label(egui::RichText::new(format!("{:.3}", self.dz)).monospace().color(theme::SLATE));
        });
        theme::note(ui, "The driver allows up to 0.5; the slider stops at 0.3: past that the stick stops answering to small, careful movements. The square on the pads is this deadzone.");
    }
}

/// One stick's pad: the [-1,1] square, the deadzone, the learned centre and the live stick.
///
/// The driver's +y is up (the stick pushed up reads +1, as the games read it); egui's y grows downwards, so the y is
/// mirrored here: a point is at the centre plus (x * half, -y * half).
fn draw_pad(ui: &mut egui::Ui, state: Option<&State>, deadzone: f32) {
    const SIZE: f32 = 160.0;
    let (rect, _) = ui.allocate_exact_size(egui::vec2(SIZE, SIZE), egui::Sense::hover());
    let p = ui.painter();
    p.rect(rect, egui::CornerRadius::same(8), theme::FIELD, egui::Stroke::new(1.0, theme::VISOR), egui::StrokeKind::Inside);
    let c = rect.center();
    let half = SIZE / 2.0 - 6.0; // a little room inside the border, so ±1 stays on the pad
    // The axes through the centre: the stick at 0, 0.
    p.line_segment([egui::pos2(c.x - half, c.y), egui::pos2(c.x + half, c.y)], egui::Stroke::new(1.0, theme::SLATE));
    p.line_segment([egui::pos2(c.x, c.y - half), egui::pos2(c.x, c.y + half)], egui::Stroke::new(1.0, theme::SLATE));
    // The deadzone: the driver's is per axis, so the ignored region is a square around the centre.
    let d = deadzone.max(0.0) * half;
    p.rect_filled(egui::Rect::from_center_size(c, egui::vec2(2.0 * d, 2.0 * d)), egui::CornerRadius::ZERO, egui::Color32::from_rgba_unmultiplied(0x2F, 0x7B, 0xFF, 46));
    let at = |x: f64, y: f64| c + egui::vec2((x as f32) * half, (-(y as f32)) * half);
    if let Some(s) = state {
        // The stick as the controller sends it, before the centre is taken out: what the calibration fixes.
        p.circle_filled(at(s.raw_x, s.raw_y), 3.0, theme::SLATE);
        // The learned centre.
        let centre = at(s.center_x, s.center_y);
        p.circle_stroke(centre, 5.0, egui::Stroke::new(1.5, theme::GRAPHITE));
        p.circle_filled(centre, 1.5, theme::GRAPHITE);
        // What the game sees now, and a ring while a finger is on the stick.
        let stick = at(s.stick_x, s.stick_y);
        p.circle_filled(stick, 5.0, theme::LIT);
        if s.touch {
            p.circle_stroke(stick, 7.0, egui::Stroke::new(1.5, theme::LIT));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The state file as the contract says it is read; one that isn't is no data, not a panic.
    #[test]
    fn the_state_file_is_read() {
        let s = parse_state(r#"{"updated_ms": 123, "mode": "auto", "learned": true, "center_x": 0.02, "center_y": 0.03, "deadzone": 0.0, "raw_x": 0.05, "raw_y": 0.08, "stick_x": 0.0, "stick_y": 0.0, "touch": false}"#).unwrap();
        assert_eq!((s.updated_ms, s.mode.as_str(), s.learned), (123, "auto", true));
        assert_eq!((s.center_x, s.center_y, s.raw_y), (0.02, 0.03, 0.08));
        assert!(!s.touch);
        assert!(parse_state("").is_none() && parse_state("not json").is_none() && parse_state("{}").is_none(), "updated_ms is what the age is worked from: without it, no data");
    }

    /// The settings the pop-up edits: read back what was put in, the defaults go to every one, and a setting that
    /// isn't there (the macOS port keeps only what its driver reads) is not made up.
    #[test]
    fn the_settings_are_edited() {
        let mut settings = vec![
            crate::value(KEY_CALIBRATION, "", "", "manual", true),
            crate::value(KEY_DEADZONE, "", "", "0.1", true),
        ];
        settings.extend(KEY_CENTERS.iter().flatten().map(|k| crate::value(k, "", "", "0.02", true)));
        assert_eq!(get(&settings, KEY_CALIBRATION), "manual");
        set(&mut settings, KEY_CALIBRATION, "auto");
        assert_eq!(get(&settings, KEY_CALIBRATION), "auto");
        assert!(!set(&mut settings, "NOT_THERE", "x"));
        reset_to_defaults(&mut settings);
        assert_eq!((get(&settings, KEY_CALIBRATION).as_str(), get(&settings, KEY_DEADZONE).as_str()), ("auto", "0"));
        assert!(KEY_CENTERS.iter().flatten().all(|k| get(&settings, k).is_empty()), "no fixed centre: a 0 would be one");
    }

    fn texts(s: &egui::Shape, out: &mut Vec<(String, egui::Rect)>) {
        match s {
            egui::Shape::Text(t) => out.push((t.galley.text().to_string(), egui::Rect::from_min_size(t.pos, t.galley.size()))),
            egui::Shape::Vec(v) => v.iter().for_each(|s| texts(s, out)),
            _ => {}
        }
    }

    /// The pop-up as it's drawn and clicked, without a screen or files: the state is put in instead of read.
    struct Try {
        ctx: egui::Context,
        size: egui::Vec2,
        t: f64,
        d: Dialog,
        settings: Vec<Setting>,
    }

    impl Try {
        fn new(w: f32, h: f32, left: State, right: State) -> Self {
            let ctx = egui::Context::default();
            theme::install(&ctx);
            let settings = crate::default_settings();
            let mut d = Dialog::new(&settings);
            d.pads = [Pad { data: Some(left) }, Pad { data: Some(right) }];
            Try { ctx, size: egui::vec2(w, h), t: 0.0, d, settings }
        }
        fn frame(&mut self, events: Vec<egui::Event>) -> (Action, Vec<(String, egui::Rect)>) {
            self.t += 0.1;
            self.d.poll_at = Some(Instant::now() + Duration::from_secs(60)); // no files
            let input = egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, self.size)), time: Some(self.t), events, ..Default::default() };
            let mut action = Action::None;
            #[allow(deprecated)]
            let out = self.ctx.run(input, |ctx| action = self.d.ui(ctx, &mut self.settings, &Status::default()));
            let mut all = Vec::new();
            out.shapes.iter().for_each(|s| texts(&s.shape, &mut all));
            (action, all)
        }
        fn click(&mut self, text: &str, nth: usize) -> Action {
            for _ in 0..3 {
                self.frame(vec![]);
            }
            let at = self.frame(vec![]).1.iter().filter(|(t, _)| t == text).nth(nth).unwrap_or_else(|| panic!("no {text}")).1.center();
            let button = |pressed| egui::Event::PointerButton { pos: at, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() };
            let mut done = Action::None;
            for events in [vec![egui::Event::PointerMoved(at)], vec![button(true)], vec![button(false)], vec![]] {
                let (a, _) = self.frame(events);
                if a != Action::None {
                    done = a;
                }
            }
            done
        }
        fn get(&self, key: &str) -> String {
            get(&self.settings, key)
        }
    }

    fn state(mode: &str, learned: bool, x: f64, y: f64) -> State {
        State { updated_ms: now_ms(), mode: mode.into(), learned, center_x: x, center_y: y, deadzone: 0.0, raw_x: x, raw_y: y, stick_x: 0.0, stick_y: 0.0, touch: false }
    }

    /// In every window size the app allows, with the longest note: title and buttons are in the window and clear of each other.
    #[test]
    fn the_buttons_are_in_the_window() {
        for (w, h) in [(720.0, 520.0), (980.0, 520.0), (980.0, 640.0), (980.0, 760.0), (1600.0, 1200.0)] {
            let mut t = Try::new(w, h, state("auto", true, 0.02, 0.04), state("auto", true, 0.01, 0.04));
            assert_eq!(t.click("Reset to default", 0), Action::None); // its note is the longest
            assert!(t.d.note.is_some(), "{w}x{h}");
            let (_, page) = t.frame(vec![]);
            let screen = egui::Rect::from_min_size(egui::Pos2::ZERO, t.size);
            for name in ["Calibration Joystick", "Reset to default", "Save", "Close"] {
                let r = page.iter().find(|(x, _)| x == name).unwrap_or_else(|| panic!("{w}x{h}: no {name}")).1;
                assert!(screen.shrink(8.0).contains_rect(r), "{w}x{h}: {name} at {r}");
            }
            let note = page.iter().find(|(x, _)| x.starts_with("Reset to the defaults")).unwrap().1;
            let save = page.iter().find(|(x, _)| x == "Save").unwrap().1;
            assert!(note.bottom() <= save.top() && screen.contains_rect(note), "{w}x{h}: note {note}, Save {save}");
            assert_eq!(t.click("Save", 0), Action::Save, "{w}x{h}");
            assert_eq!(t.click("Close", 0), Action::Close, "{w}x{h}");
        }
    }

    /// Each stick's centre goes to that stick alone, and there is nothing to copy before one is learned.
    #[test]
    fn a_learned_centre_becomes_the_sticks_own() {
        const COPY: &str = "Use learned centre as manual";
        let mut t = Try::new(980.0, 1400.0, state("auto", false, 0.0, 0.0), state("auto", true, 0.0078, 0.0391));
        t.click(COPY, 0);
        assert_eq!((t.get(KEY_CALIBRATION).as_str(), t.get(KEY_CENTERS[0][0]).as_str()), ("auto", ""), "not learned yet");
        t.click(COPY, 1);
        assert_eq!(t.get(KEY_CALIBRATION), "manual");
        assert_eq!(KEY_CENTERS.map(|k| k.map(|k| t.get(k))), [["", ""], ["0.0078", "0.0391"]]);
        t.d.pads[0].data = Some(state("auto", true, 0.0234, 0.0391));
        t.click(COPY, 0);
        assert_eq!(KEY_CENTERS.map(|k| k.map(|k| t.get(k))), [["0.0234", "0.0391"], ["0.0078", "0.0391"]]);
    }

    /// "Calibrated" is only said of a centre the driver has learned.
    #[test]
    fn learned_only_in_auto() {
        assert!(state("auto", true, 0.0, 0.0).has_learned());
        assert!(!state("auto", false, 0.0, 0.0).has_learned());
        assert!(!state("off", false, 0.0, 0.0).has_learned() && !state("manual", false, 0.0, 0.0).has_learned());
    }
}
