// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! App Settings (Launcher tab): a render size and arguments of its own for an app, by its file.
//!
//! They're kept in DriverKit's settings. The sizes also go to the file monado-service reads each time an app starts
//! (app_render_sizes.json, docs/per-app-render-size.md): it knows the app by the file its process runs, also when a launcher,
//! Steam or Proton starts it. The arguments are for Launch app.

use crate::theme;
use eframe::egui;
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AppSettings {
    pub path: String,
    #[serde(default)]
    pub args: String,
    pub percent: u32,
}

impl AppSettings {
    /// What it's called in the list: its file's name.
    pub fn name(&self) -> String {
        let p = Path::new(&self.path);
        p.file_stem().or(p.file_name()).map_or_else(|| self.path.clone(), |n| n.to_string_lossy().into())
    }

    /// Not one DriverKit can't start: that's for Linux.
    #[cfg(windows)]
    fn windows(&self) -> bool {
        false
    }

    #[cfg(unix)]
    fn windows(&self) -> bool {
        is_windows(Path::new(&self.path))
    }
}

fn is_windows(p: &Path) -> bool {
    p.extension().is_some_and(|e| e.eq_ignore_ascii_case("exe"))
}

/// The settings of the app at @p path, if it has any (the same file, also through a link).
pub fn find<'a>(apps: &'a [AppSettings], path: &str) -> Option<&'a AppSettings> {
    let path = path.trim();
    let real = fs::canonicalize(path).ok();
    apps.iter().find(|a| a.path == path || (real.is_some() && fs::canonicalize(&a.path).ok() == real))
}

#[cfg(target_os = "macos")]
pub use crate::macos::check_app;

/// Can it be an app: a program or a script?
#[cfg(windows)]
pub fn check_app(p: &Path) -> Result<(), String> {
    let name = p.file_name().unwrap_or_default().to_string_lossy().to_string();
    let Ok(m) = fs::metadata(p) else {
        return Err(format!("{} isn't there.", p.display()));
    };
    if m.is_dir() {
        return Err(format!("{name} is a folder. Add the app's program in it."));
    }
    match p.extension().unwrap_or_default().to_string_lossy().to_lowercase().as_str() {
        "exe" | "bat" | "cmd" | "com" => Ok(()),
        "lnk" | "url" => Err(format!("{name} is a shortcut. Add the program it starts.")),
        _ => Err(format!("{name} isn't a program.")),
    }
}

#[cfg(target_os = "linux")]
/// Can it be an app: a program, a script, an AppImage or a Windows program?
pub fn check_app(p: &Path) -> Result<(), String> {
    use std::os::unix::fs::PermissionsExt;
    let name = p.file_name().unwrap_or_default().to_string_lossy().to_string();
    let Ok(m) = fs::metadata(p) else {
        return Err(format!("{} isn't there.", p.display()));
    };
    if m.is_dir() {
        return Err(format!("{name} is a folder. Add the app's program in it."));
    }
    let ext = p.extension().unwrap_or_default().to_string_lossy().to_lowercase();
    if ext == "desktop" {
        return Err(format!("{name} is a shortcut. Add the program it starts."));
    }
    if m.permissions().mode() & 0o111 == 0 && !["exe", "appimage"].contains(&ext.as_str()) {
        return Err(format!("{name} isn't a program."));
    }
    // On a Windows disk every file counts as a program.
    const NOT_APPS: [&str; 18] =
        ["txt", "md", "pdf", "png", "jpg", "jpeg", "gif", "webp", "mp3", "mp4", "zip", "rar", "7z", "iso", "dll", "so", "json", "ini"];
    if NOT_APPS.contains(&ext.as_str()) {
        return Err(format!("{name} isn't a program."));
    }
    Ok(())
}

#[cfg(unix)]
/// Arguments as a shell splits them: at spaces, but not inside quotes or after a backslash.
pub fn split_args(text: &str) -> Vec<String> {
    let (mut out, mut word, mut quote, mut in_word) = (Vec::new(), String::new(), None, false);
    let mut chars = text.chars();
    while let Some(c) = chars.next() {
        match (quote, c) {
            (Some(q), c) if c == q => quote = None,
            (Some('\''), c) => word.push(c),
            (None, '"' | '\'') => (quote, in_word) = (Some(c), true),
            (_, '\\') => {
                in_word = true;
                match chars.next() {
                    // In double quotes it is only for these, elsewhere for anything.
                    Some(n) if quote.is_some() && !matches!(n, '"' | '\\' | '$' | '`') => word.extend(['\\', n]),
                    Some(n) => word.push(n),
                    None => word.push('\\'),
                }
            }
            (None, c) if c.is_whitespace() => {
                if in_word {
                    out.push(std::mem::take(&mut word));
                }
                in_word = false;
            }
            (_, c) => {
                word.push(c);
                in_word = true;
            }
        }
    }
    if in_word {
        out.push(word);
    }
    out
}

#[cfg(target_os = "macos")]
/// None: there is no monado-service, and Launch app gives the program its size itself.
pub fn sizes_file() -> PathBuf {
    PathBuf::new()
}

/// monado-service's file of sizes.
#[cfg(windows)]
pub fn sizes_file() -> PathBuf {
    crate::win::local_app_data().join("monado").join("app_render_sizes.json")
}

#[cfg(target_os = "linux")]
/// monado-service's file of sizes.
pub fn sizes_file() -> PathBuf {
    let home = || PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".config");
    std::env::var("XDG_CONFIG_HOME").map_or_else(|_| home(), PathBuf::from).join("monado/app_render_sizes.json")
}

/// The apps' sizes into monado-service's file. Entries by a name (not ours: put there by hand) stay.
pub fn write_sizes(file: &Path, apps: &[AppSettings]) -> Result<(), String> {
    #[cfg(target_os = "macos")]
    if file.as_os_str().is_empty() {
        return Ok(());
    }
    let old: serde_json::Value = fs::read_to_string(file).ok().and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_default();
    let by_hand = old["apps"].as_array().into_iter().flatten().filter(|e| e.get("name").is_some() && e.get("path").is_none());
    let ours = apps.iter().map(|a| serde_json::json!({ "path": a.path, "percent": a.percent }));
    let list: Vec<serde_json::Value> = by_hand.cloned().chain(ours).collect();
    if list.is_empty() && !file.exists() {
        return Ok(());
    }
    if let Some(dir) = file.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    let text = serde_json::to_string_pretty(&serde_json::json!({ "version": 1, "apps": list })).map_err(|e| e.to_string())? + "\n";
    crate::replace_file(file, &text).map_err(|e| format!("{}: {e}", file.display()))
}

/// What the user did in a frame of the pop-up.
#[derive(Debug, PartialEq)]
pub enum Action {
    None,
    Browse,
    Save,
    Close,
}

/// The pop-up while it's open: the list as edited, nothing of it used before Save.
pub struct Dialog {
    pub apps: Vec<AppSettings>,
    saved: Vec<AppSettings>,
    /// What came of the last thing done, and whether it went wrong.
    pub note: Option<(String, bool)>,
    /// An app to bring into view (just added, or added before).
    show: Option<usize>,
    #[cfg(target_os = "macos")]
    /// Arguments typed in the Launcher tab for apps that aren't in the list yet.
    pub typed: std::collections::BTreeMap<String, String>,
    /// Where things are, for the tests.
    #[cfg(test)]
    pub places: Places,
}

#[cfg(test)]
#[derive(Default, Clone, Debug)]
pub struct Places {
    pub window: Option<egui::Rect>,
    pub browse: Option<egui::Rect>,
    pub save: Option<egui::Rect>,
    pub close: Option<egui::Rect>,
    pub list: Option<egui::Rect>,
    pub trash: Vec<egui::Rect>,
    pub sliders: Vec<egui::Rect>,
    pub args: Vec<egui::Rect>,
}

impl Dialog {
    pub fn new(apps: &[AppSettings]) -> Self {
        Dialog {
            apps: apps.to_vec(),
            saved: apps.to_vec(),
            note: None,
            show: None,
            #[cfg(target_os = "macos")]
            typed: Default::default(),
            #[cfg(test)]
            places: Places::default(),
        }
    }

    pub fn changed(&self) -> bool {
        self.apps != self.saved
    }

    /// It was saved.
    pub fn now_saved(&mut self) {
        self.saved = self.apps.clone();
        self.note = Some(("Saved. An app uses its new size the next time it starts.".into(), false));
    }

    /// Adds the apps picked or dropped, at the size of the Render size slider (@p percent) to begin with.
    pub fn add(&mut self, files: &[PathBuf], percent: u32) {
        for p in files {
            let path = std::path::absolute(p).unwrap_or_else(|_| p.clone()).to_string_lossy().to_string();
            if let Some(i) = find(&self.apps, &path).and_then(|a| self.apps.iter().position(|b| b == a)) {
                self.note = Some((format!("{} is in the list already.", self.apps[i].name()), false));
                self.show = Some(i);
                continue;
            }
            match check_app(Path::new(&path)) {
                Ok(()) => {
                    #[cfg(target_os = "macos")]
                    let typed = self.typed.get(&path).cloned().unwrap_or_default();
                    self.apps.push(AppSettings { path, args: String::new(), percent });
                    #[cfg(target_os = "macos")]
                    {
                        self.apps.last_mut().unwrap().args = typed;
                    }
                    self.show = Some(self.apps.len() - 1);
                    self.note = None;
                }
                Err(e) => self.note = Some((e, true)),
            }
        }
    }

    /// Draws it over the window. @p over: files are being dragged over it; @p picking: the file dialog is open.
    pub fn ui(&mut self, ctx: &egui::Context, over: bool, picking: bool) -> Action {
        let mut action = Action::None;
        let screen = crate::theme::window_rect(ctx);
        const MARGIN: f32 = 20.0;
        #[cfg(test)]
        {
            self.places = Places::default();
        }
        let modal = egui::Modal::new("app_settings".into())
            .frame(
                egui::Frame::new()
                    .fill(theme::NAVY_GLOW)
                    .stroke(egui::Stroke::new(1.0, theme::VISOR))
                    .corner_radius(egui::CornerRadius::same(12))
                    .inner_margin(egui::Margin::same(MARGIN as i8)),
            )
            .show(ctx, |ui| {
                ui.set_width((screen.width() - 2.0 * MARGIN - 48.0).min(640.0));
                let top = ui.cursor().top();
                ui.label(egui::RichText::new("App Settings").font(theme::bold(17.0)).color(theme::GRAPHITE));
                theme::note(ui, "Give an app its own render size on Monado, instead of the Render size slider's, and the arguments Launch app starts it with.");
                #[cfg(windows)]
                theme::note(ui, "On Windows the driver doesn't use the sizes yet: they're saved, and every app gets the slider's.");
                ui.add_space(4.0);
                if self.drop_area(ui, over, picking) {
                    action = Action::Browse;
                }
                ui.add_space(6.0);
                // What's left of the window for the list, after the line and the buttons under it: they always show.
                let under = ui.spacing().interact_size.y + 3.0 * ui.spacing().item_spacing.y + 8.0;
                let used = ui.cursor().top() - top;
                let height = (screen.height() - 2.0 * MARGIN - 32.0 - used - under).clamp(60.0, 400.0);
                self.list(ui, height);
                ui.separator();
                ui.horizontal(|ui| {
                    let save = ui.add(theme::primary("Save"));
                    let close = ui.button("Close");
                    #[cfg(test)]
                    {
                        self.places.save = Some(save.rect);
                        self.places.close = Some(close.rect);
                    }
                    if save.clicked() {
                        action = Action::Save;
                    }
                    if close.clicked() {
                        action = Action::Close;
                    }
                    let (text, color) = match &self.note {
                        Some((t, true)) => (t.as_str(), theme::FAULT),
                        Some((t, false)) if !self.changed() => (t.as_str(), theme::SLATE),
                        Some((t, false)) if t.contains("already") => (t.as_str(), theme::SLATE),
                        _ if self.changed() => ("Not saved yet", theme::SLATE),
                        _ => ("", theme::SLATE),
                    };
                    ui.add(egui::Label::new(egui::RichText::new(text).color(color).size(13.0)).truncate());
                });
            });
        #[cfg(test)]
        {
            self.places.window = Some(modal.response.rect);
        }
        // Escape or a click beside it closes it too, but not over changes that would be lost.
        if modal.should_close() && action == Action::None && !self.changed() && !over && !picking {
            action = Action::Close;
        }
        action
    }

    /// Where apps are dropped, with the button for who'd rather browse. True: it was pressed.
    fn drop_area(&mut self, ui: &mut egui::Ui, over: bool, picking: bool) -> bool {
        let size = egui::vec2(ui.available_width(), 56.0);
        let (rect, _) = ui.allocate_exact_size(size, egui::Sense::hover());
        let (fill, line) = if over { (theme::TILE, theme::LIT) } else { (theme::FIELD, theme::VISOR) };
        ui.painter().rect_filled(rect, egui::CornerRadius::same(8), fill);
        let r = rect.shrink(1.0);
        let corners = [r.left_top(), r.right_top(), r.right_bottom(), r.left_bottom(), r.left_top()];
        ui.painter().extend(egui::Shape::dashed_line(&corners, egui::Stroke::new(1.5, line), 6.0, 5.0));
        let mut inner = ui.new_child(egui::UiBuilder::new().max_rect(rect.shrink2(egui::vec2(16.0, 10.0))).layout(egui::Layout::left_to_right(egui::Align::Center)));
        inner.label(egui::RichText::new(if over { "Drop it to add it" } else { "Drop an app here, or" }).color(theme::GRAPHITE));
        let mut clicked = false;
        if !over {
            let b = inner.add_enabled(!picking, egui::Button::new("Browse..."));
            clicked = b.clicked();
            #[cfg(test)]
            {
                self.places.browse = Some(b.rect);
            }
        }
        clicked
    }

    fn list(&mut self, ui: &mut egui::Ui, height: f32) {
        let mut remove = None;
        let show = self.show.take();
        let out = egui::ScrollArea::vertical().max_height(height).min_scrolled_height(height).auto_shrink([false, false]).show(ui, |ui| {
            // Clear of the scroll bar.
            ui.set_max_width(ui.available_width() - 12.0);
            if self.apps.is_empty() {
                ui.add_space(12.0);
                theme::note(ui, "No apps yet. They all use the Render size slider.");
            }
            for (i, a) in self.apps.iter_mut().enumerate() {
                let r = egui::Frame::new()
                    .fill(theme::PANEL)
                    .stroke(egui::Stroke::new(1.0, theme::VISOR))
                    .corner_radius(egui::CornerRadius::same(8))
                    .inner_margin(egui::Margin::symmetric(14, 10))
                    .show(ui, |ui| {
                        ui.push_id(i, |ui| {
                            ui.horizontal(|ui| {
                                let text = ui.available_width() - 44.0;
                                ui.allocate_ui(egui::vec2(text, 36.0), |ui| {
                                    ui.set_min_width(text);
                                    ui.vertical(|ui| {
                                        ui.spacing_mut().item_spacing.y = 2.0;
                                        ui.add(egui::Label::new(egui::RichText::new(a.name()).font(theme::bold(14.0)).color(theme::GRAPHITE)).truncate());
                                        let there = Path::new(&a.path).exists();
                                        let path = egui::RichText::new(if there { a.path.clone() } else { format!("Not there any more: {}", a.path) });
                                        ui.add(egui::Label::new(path.size(12.0).color(if there { theme::SLATE } else { theme::FAULT })).truncate()).on_hover_text(&a.path);
                                    });
                                });
                                let t = trash_button(ui).on_hover_text(format!("Remove {}", a.name()));
                                if t.clicked() {
                                    remove = Some(i);
                                }
                                #[cfg(test)]
                                self.places.trash.push(t.rect);
                            });
                            egui::Grid::new("fields").num_columns(2).spacing([14.0, 6.0]).show(ui, |ui| {
                                ui.label("Render size per eye");
                                ui.horizontal(|ui| {
                                    ui.spacing_mut().slider_width = (ui.available_width() - 170.0).clamp(120.0, 260.0);
                                    let s = ui.add(egui::Slider::new(&mut a.percent, crate::RENDER_SCALE).step_by(5.0).suffix("%"));
                                    let (w, h) = crate::render_size(a.percent);
                                    ui.label(egui::RichText::new(format!("{w} x {h}")).color(theme::SLATE));
                                    #[cfg(test)]
                                    self.places.sliders.push(s.rect);
                                    let _ = s;
                                });
                                ui.end_row();
                                ui.label("Arguments");
                                let windows = a.windows();
                                let hint = if windows { "Set them where you start it, such as in Steam" } else { "" };
                                let e = ui.add_enabled(!windows, egui::TextEdit::singleline(&mut a.args).hint_text(hint).desired_width(f32::INFINITY));
                                #[cfg(test)]
                                self.places.args.push(e.rect);
                                let _ = e;
                                ui.end_row();
                            });
                        });
                    });
                if show == Some(i) {
                    r.response.scroll_to_me(Some(egui::Align::Center));
                }
            }
        });
        #[cfg(test)]
        {
            self.places.list = Some(out.inner_rect);
        }
        let _ = out;
        if let Some(i) = remove {
            self.apps.remove(i);
            self.note = None;
        }
    }
}

/// A button with a trash can, drawn (no font has to have one).
fn trash_button(ui: &mut egui::Ui) -> egui::Response {
    let (rect, r) = ui.allocate_exact_size(egui::vec2(34.0, 34.0), egui::Sense::click());
    r.widget_info(|| egui::WidgetInfo::labeled(egui::WidgetType::Button, ui.is_enabled(), "Remove"));
    let v = ui.style().interact(&r);
    let color = if r.hovered() || r.has_focus() { theme::FAULT } else { theme::GRAPHITE };
    let p = ui.painter();
    p.rect(rect.shrink(1.0), v.corner_radius, v.weak_bg_fill, v.bg_stroke, egui::StrokeKind::Inside);
    let (c, line) = (rect.center(), egui::Stroke::new(1.5, color));
    let at = |x: f32, y: f32| c + egui::vec2(x, y);
    p.line_segment([at(-7.0, -5.0), at(7.0, -5.0)], line); // the lid, its handle, the can, its ribs
    p.add(egui::Shape::line(vec![at(-2.5, -5.0), at(-2.5, -8.0), at(2.5, -8.0), at(2.5, -5.0)], line));
    p.add(egui::Shape::line(vec![at(-5.0, -5.0), at(-4.2, 7.5), at(4.2, 7.5), at(5.0, -5.0)], line));
    for x in [-1.6, 1.6] {
        p.line_segment([at(x, -2.0), at(x, 4.8)], egui::Stroke::new(1.2, color));
    }
    r
}

#[cfg(test)]
mod tests {
    use super::*;
    #[cfg(unix)]
    use std::os::unix::fs::PermissionsExt;

    fn folder(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("dk-apps-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[cfg(windows)]
    fn program(p: &Path) -> PathBuf {
        fs::write(p, "").unwrap();
        p.to_path_buf()
    }

    #[cfg(unix)]
    fn program(p: &Path) -> PathBuf {
        fs::write(p, "#!/bin/sh\n").unwrap();
        fs::set_permissions(p, fs::Permissions::from_mode(0o755)).unwrap();
        p.to_path_buf()
    }

    #[cfg(unix)]
    #[test]
    fn arguments_as_a_shell_splits_them() {
        let s = |t: &str| split_args(t);
        assert_eq!(s("  -g Vulkan2   --x "), ["-g", "Vulkan2", "--x"]);
        assert_eq!(s(r#"--save "/my games/a b.dat" 'c "d" $e' f\ g"#), ["--save", "/my games/a b.dat", r#"c "d" $e"#, "f g"]);
        assert_eq!(s(r#"--name="A B"c "" "\"q\" \n""#), ["--name=A Bc", "", r#""q" \n"#]);
        assert_eq!(s(r#"'not closed x"#), ["not closed x"]);
        assert_eq!(s(r"end\"), [r"end\"]);
        assert!(s("   ").is_empty());
    }

    #[cfg(windows)]
    #[test]
    fn only_programs_are_added_and_once() {
        let d = folder("add");
        let game = program(&d.join("My Game.exe"));
        let mut t = Dialog::new(&[]);
        t.add(&[game.clone()], 70);
        assert_eq!(t.apps, [AppSettings { path: game.display().to_string(), args: String::new(), percent: 70 }]);
        assert!(t.apps[0].name() == "My Game" && !t.apps[0].windows(), "its arguments can be set");
        // Again, and written differently: not twice.
        for p in [game.clone(), PathBuf::from(game.display().to_string().to_uppercase()), d.join(".").join("My Game.exe")] {
            t.add(&[p], 100);
            assert!(t.apps.len() == 1 && t.note.take().unwrap().0.contains("already"));
        }
        t.add(&[program(&d.join("start.BAT"))], 100);
        assert_eq!(t.apps.len(), 2);
        for n in ["readme.txt", "game.lnk", "no extension", "lib.dll"] {
            program(&d.join(n));
        }
        for n in ["readme.txt", "game.lnk", "no extension", "lib.dll", ".", "gone.exe"] {
            t.add(&[d.join(n)], 100);
            assert!(t.note.take().unwrap().1, "{n}");
        }
        assert_eq!(t.apps.len(), 2);
        let _ = fs::remove_dir_all(&d);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn only_apps_are_added_and_once() {
        let d = folder("add");
        let game = program(&d.join("My Game.x86_64"));
        let mut t = Dialog::new(&[]);
        t.add(&[game.clone()], 70);
        assert_eq!(t.apps, [AppSettings { path: game.display().to_string(), args: String::new(), percent: 70 }]);
        assert_eq!(t.apps[0].name(), "My Game");
        assert!(t.changed() && t.note.is_none());
        // Again, and through a link: not twice.
        std::os::unix::fs::symlink(&game, d.join("link")).unwrap();
        for p in [&game, &d.join("link")] {
            t.add(&[p.clone()], 100);
            assert!(t.apps.len() == 1 && t.note.take().unwrap().0.contains("already"));
        }
        // Windows programs and AppImages needn't be marked as programs.
        for n in ["Game.EXE", "A.AppImage"] {
            fs::write(d.join(n), "").unwrap();
            t.add(&[d.join(n)], 100);
        }
        assert_eq!(t.apps.len(), 3);
        // Nothing else.
        fs::write(d.join("a"), "").unwrap();
        for n in ["readme.txt", "x.desktop"] {
            program(&d.join(n));
        }
        for n in ["a", "readme.txt", "x.desktop", ".", "gone"] {
            t.add(&[d.join(n)], 100);
            assert!(t.note.take().unwrap().1, "{n}");
        }
        assert_eq!(t.apps.len(), 3);
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn sizes_go_to_monados_file() {
        let d = folder("sizes");
        let f = d.join("monado/app_render_sizes.json");
        let read = || serde_json::from_str::<serde_json::Value>(&fs::read_to_string(&f).unwrap()).unwrap()["apps"].clone();
        write_sizes(&f, &[]).unwrap();
        assert!(!f.exists(), "nothing to say, no file");
        let a = AppSettings { path: "/g/My \"Game\".exe".into(), args: "-x".into(), percent: 70 };
        write_sizes(&f, std::slice::from_ref(&a)).unwrap();
        assert_eq!(read(), serde_json::json!([{ "path": a.path, "percent": 70 }]));
        // One put there by hand stays; ours are replaced.
        fs::write(&f, r#"{"version": 1, "apps": [{"name": "By Hand", "percent": 50}, {"path": "/old", "percent": 60}]}"#).unwrap();
        write_sizes(&f, &[a.clone()]).unwrap();
        assert_eq!(read(), serde_json::json!([{ "name": "By Hand", "percent": 50 }, { "path": a.path, "percent": 70 }]));
        write_sizes(&f, &[]).unwrap();
        assert_eq!(read(), serde_json::json!([{ "name": "By Hand", "percent": 50 }]));
        fs::write(&f, "broken {").unwrap();
        write_sizes(&f, &[a.clone()]).unwrap();
        assert_eq!(read().as_array().unwrap().len(), 1);
        let _ = fs::remove_dir_all(&d);
    }

    /// The pop-up with a mouse: the buttons always in view, however many apps and however small the window; the trash can
    /// takes out its own app; nothing is closed over changes that aren't saved.
    #[test]
    fn the_pop_up_with_a_mouse() {
        let d = folder("ui");
        let ctx = egui::Context::default();
        theme::install(&ctx);
        let mut t = 0.0;
        let mut size = egui::vec2(720.0, 520.0);
        let mut frame = |dialog: &mut Dialog, size: egui::Vec2, events: Vec<egui::Event>| {
            t += 0.1;
            let input = egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, size)), time: Some(t), events, ..Default::default() };
            let mut out = Action::None;
            let _ = crate::theme::run_ui(&ctx, input, |ui| out = dialog.ui(ui.ctx(), false, false));
            out
        };
        let button = |pos, pressed| egui::Event::PointerButton { pos, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() };
        macro_rules! click {
            ($dialog:expr, $pos:expr) => {{
                let pos = $pos;
                let mut a = frame($dialog, size, vec![egui::Event::PointerMoved(pos)]);
                for p in [true, false] {
                    let b = frame($dialog, size, vec![button(pos, p)]);
                    a = if b == Action::None { a } else { b };
                }
                a
            }};
        }
        for (apps, s) in [(0, size), (1, size), (30, size), (30, egui::vec2(1600.0, 1000.0)), (3, egui::vec2(980.0, 760.0))] {
            let many: Vec<_> = (0..apps).map(|i| AppSettings { path: program(&d.join(format!("Game {i}"))).display().to_string(), args: String::new(), percent: 100 }).collect();
            let mut dialog = Dialog::new(&many);
            for _ in 0..5 {
                assert_eq!(frame(&mut dialog, s, vec![]), Action::None);
            }
            let p = dialog.places.clone();
            let (screen, window, list) = (egui::Rect::from_min_size(egui::Pos2::ZERO, s), p.window.unwrap(), p.list.unwrap());
            for (what, r) in [("save", p.save.unwrap()), ("close", p.close.unwrap()), ("browse", p.browse.unwrap())] {
                assert!(screen.contains_rect(r) && window.contains_rect(r) && !r.intersects(list), "{apps} apps at {s:?}: {what} {r:?} in {window:?}, list {list:?}");
            }
            assert!(screen.contains_rect(window), "{apps} apps at {s:?}: {window:?}");
            for r in p.trash.iter().chain(&p.sliders).chain(&p.args) {
                assert!(r.left() >= window.left() && r.right() <= window.right() - 10.0, "{r:?} in {window:?}");
            }
        }

        let game = |i: i32| AppSettings { path: d.join(format!("Game {i}")).display().to_string(), args: String::new(), percent: 100 };
        size = egui::vec2(980.0, 760.0);
        let mut dialog = Dialog::new(&[game(0), game(1), game(2)]);
        for _ in 0..5 {
            frame(&mut dialog, size, vec![]);
        }
        assert_eq!(click!(&mut dialog, dialog.places.browse.unwrap().center()), Action::Browse);
        // Its arguments, its size, then out with the one above it.
        click!(&mut dialog, dialog.places.args[1].center());
        frame(&mut dialog, size, vec![egui::Event::Text("-g Vulkan2".into())]);
        let bar = dialog.places.sliders[1];
        click!(&mut dialog, egui::pos2(bar.left() + 2.0, bar.center().y));
        assert_eq!((dialog.apps[1].args.as_str(), dialog.apps[1].percent), ("-g Vulkan2", 50));
        assert_eq!((dialog.apps[0].percent, dialog.apps[2].percent), (100, 100));
        click!(&mut dialog, dialog.places.trash[0].center());
        assert_eq!(dialog.apps.iter().map(|a| a.name()).collect::<Vec<_>>(), ["Game 1", "Game 2"]);
        assert_eq!(dialog.apps[0].args, "-g Vulkan2");
        // Changed: a click beside it or Escape doesn't close it, Close does.
        let esc = || vec![egui::Event::Key { key: egui::Key::Escape, physical_key: None, pressed: true, repeat: false, modifiers: Default::default() }];
        frame(&mut dialog, size, vec![]);
        assert_eq!(click!(&mut dialog, egui::pos2(5.0, 5.0)), Action::None);
        assert_eq!(frame(&mut dialog, size, esc()), Action::None);
        assert_eq!(click!(&mut dialog, dialog.places.close.unwrap().center()), Action::Close);
        assert_eq!(click!(&mut dialog, dialog.places.save.unwrap().center()), Action::Save);
        dialog.now_saved();
        assert!(!dialog.changed());
        frame(&mut dialog, size, vec![]);
        assert_eq!(frame(&mut dialog, size, esc()), Action::Close);
        let _ = fs::remove_dir_all(&d);
    }
}
