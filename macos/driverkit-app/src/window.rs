// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The window: a top part with the headset, three tabs, and a line of text at the bottom.

use crate::scripts::{self, Call, Status};
use crate::store::{self, Typed};
use crate::{missing, theme};
use eframe::egui;
use egui::{Color32, RichText};
use std::collections::{BTreeMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use std::{fs, process, thread};

/// A second DriverKit makes this file in the state folder to show the first one's window.
pub const SHOW: &str = "show-window";

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Tab {
    Launcher,
    Settings,
    Driver,
}

impl Tab {
    pub fn named(name: &str) -> Option<Tab> {
        [("launcher", Tab::Launcher), ("settings", Tab::Settings), ("driver", Tab::Driver)].iter().find(|t| t.0 == name).map(|t| t.1)
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Job {
    Launch,
    Stop,
    Packages,
    Compile,
    Logs,
}

impl Job {
    fn text(self) -> &'static str {
        match self {
            Job::Launch => "Starting the program...",
            Job::Stop => "Stopping the program...",
            Job::Packages => "Looking for the packages...",
            Job::Compile => "Compiling the driver...",
            Job::Logs => "Collecting the logs...",
        }
    }
}

enum News {
    Status(Status),
    /// None: the tool that lists them isn't built.
    Screens(Option<Vec<(u32, String)>>),
    Show,
    Done(Job, i32, String),
    Line(String),
    Compiled(i32),
}

/// What the thread that asks for the status needs to know.
struct Ask {
    call: Call,
    focused: bool,
}

pub fn status_call(root: &Path, typed: &Typed) -> Call {
    Call { root: root.into(), script: "status.sh", args: vec![], build_dir: typed.build_dir.clone(), folder: None, size: None }
}

pub struct Window {
    /// None: the scripts weren't found, so nothing can be done.
    root: Option<PathBuf>,
    tab: Tab,
    typed: Typed,
    saved: Typed,
    typed_file: PathBuf,
    arguments: String,
    conf_file: PathBuf,
    conf: BTreeMap<String, String>,
    status: Option<Status>,
    /// The real headset, on this screen; None: the simulated one. Never kept: every start of DriverKit begins with the simulated one.
    real: bool,
    screen: Option<u32>,
    screens: Vec<(u32, String)>,
    screens_known: bool,
    ask_real: bool,
    job: Option<Job>,
    /// The compile script's process group, and what it said.
    compile: Option<u32>,
    lines: VecDeque<String>,
    progress: Option<(u32, u32)>,
    compiled: Option<bool>,
    packages: Option<(bool, String)>,
    /// It didn't end when asked: ending it by force is offered.
    stubborn: bool,
    message: String,
    bad: bool,
    close_asked: bool,
    to: Sender<News>,
    from: Receiver<News>,
    ask: Arc<Mutex<Ask>>,
    ask_now: Arc<AtomicBool>,
    picture: Option<egui::TextureHandle>,
    shot: Option<(PathBuf, Instant, bool)>,
}

/// macOS's own fonts; theme.rs looks for Linux's.
fn fonts(ctx: &egui::Context) {
    let mut f = egui::FontDefinitions::default();
    let mut add = |name: &str, file: &str, index: u32, family: egui::FontFamily| {
        if let Ok(bytes) = fs::read(file) {
            let mut data = egui::FontData::from_owned(bytes);
            data.index = index;
            f.font_data.insert(name.into(), Arc::new(data));
            f.families.entry(family).or_default().insert(0, name.into());
        }
    };
    let bold = egui::FontFamily::Name("bold".into());
    add("ui", "/System/Library/Fonts/HelveticaNeue.ttc", 0, egui::FontFamily::Proportional);
    add("mono", "/System/Library/Fonts/Menlo.ttc", 0, egui::FontFamily::Monospace);
    add("ui-bold", "/System/Library/Fonts/HelveticaNeue.ttc", 1, bold.clone());
    let rest = f.families[&egui::FontFamily::Proportional].clone();
    f.families.entry(bold).or_default().extend(rest);
    ctx.set_fonts(f);
}

/// Quit in the menu (Cmd+Q) closes the window, which can ask first and keeps what was typed. By itself it ends the program at once.
fn quit_closes_the_window() {
    let Some(main) = objc2::MainThreadMarker::new() else { return };
    let Some(menu) = objc2_app_kit::NSApplication::sharedApplication(main).mainMenu() else { return };
    for top in menu.itemArray().iter() {
        for item in top.submenu().iter().flat_map(|m| m.itemArray().to_vec()) {
            if item.action() == Some(objc2::sel!(terminate:)) {
                // SAFETY: a method that every window has, with the one argument that menu items send.
                unsafe { item.setAction(Some(objc2::sel!(performClose:))) };
            }
        }
    }
}

impl Window {
    pub fn new(cc: &eframe::CreationContext<'_>, shot: Option<(PathBuf, Tab)>) -> Self {
        let mut w = Self::with(&cc.egui_ctx, scripts::find_root(), store::typed_file(), store::conf_file());
        if let Some((file, tab)) = shot {
            w.tab = tab;
            w.shot = Some((file, Instant::now(), false));
        }
        w.watch(cc.egui_ctx.clone());
        quit_closes_the_window();
        w
    }

    fn with(ctx: &egui::Context, root: Option<PathBuf>, typed_file: PathBuf, conf_file: PathBuf) -> Self {
        theme::install(ctx);
        fonts(ctx);
        let typed = store::read_typed(&typed_file);
        let (to, from) = channel();
        let ask = Ask { call: status_call(&root.clone().unwrap_or_default(), &typed), focused: true };
        Self {
            tab: Tab::Launcher,
            arguments: typed.arguments.get(&typed.program).cloned().unwrap_or_default(),
            saved: typed.clone(),
            typed,
            typed_file,
            conf: store::read_conf(&conf_file),
            conf_file,
            status: None,
            real: false,
            screen: None,
            screens: vec![],
            screens_known: true,
            ask_real: false,
            job: None,
            compile: None,
            lines: VecDeque::new(),
            progress: None,
            compiled: None,
            packages: None,
            stubborn: false,
            message: if root.is_some() { String::new() } else { "DriverKit's scripts (macos/app) weren't found beside this program, so nothing can be started. Build it inside the project's folder.".into() },
            bad: root.is_none(),
            root,
            close_asked: false,
            to,
            from,
            ask: Arc::new(Mutex::new(ask)),
            ask_now: Arc::default(),
            picture: theme::texture(ctx, "headset", include_bytes!("../../../launcher-gui/assets/headset.png")),
            shot: None,
        }
    }

    /// Asks for the status again and again: every 2 seconds, or 10 when the window isn't in front.
    fn watch(&self, ctx: egui::Context) {
        let Some(root) = self.root.clone() else { return };
        let (ask, now, to) = (self.ask.clone(), self.ask_now.clone(), self.to.clone());
        thread::spawn(move || loop {
            let (call, focused) = {
                let a = ask.lock().unwrap();
                (a.call.clone(), a.focused)
            };
            let (code, text) = call.run();
            let sent = to.send(News::Status(scripts::read_status(code, &text))).and_then(|_| to.send(News::Screens(scripts::screens(&root))));
            if sent.is_err() {
                return;
            }
            ctx.request_repaint();
            for _ in 0..if focused { 10 } else { 50 } {
                if fs::remove_file(store::state_dir().join(SHOW)).is_ok() {
                    let _ = to.send(News::Show);
                    ctx.request_repaint();
                }
                if now.swap(false, Ordering::Relaxed) {
                    break;
                }
                thread::sleep(Duration::from_millis(200));
            }
        });
    }

    fn say(&mut self, text: impl Into<String>) {
        (self.message, self.bad) = (text.into(), false);
    }

    fn complain(&mut self, text: impl Into<String>) {
        (self.message, self.bad) = (text.into(), true);
    }

    fn running(&self) -> bool {
        self.status.as_ref().is_some_and(|s| s.running)
    }

    fn call(&self, script: &'static str, args: &[&str]) -> Option<Call> {
        Some(Call { root: self.root.clone()?, script, args: args.iter().map(|a| a.to_string()).collect(), build_dir: self.typed.build_dir.clone(), folder: None, size: None })
    }

    /// Runs a script to its end, beside the window.
    fn start(&mut self, ctx: &egui::Context, job: Job, call: Option<Call>) {
        let (Some(call), None) = (call, self.job) else { return };
        self.job = Some(job);
        self.say(job.text());
        let (to, ctx) = (self.to.clone(), ctx.clone());
        thread::spawn(move || {
            let (code, text) = call.run();
            let _ = to.send(News::Done(job, code, text));
            ctx.request_repaint();
        });
    }

    fn launch(&mut self, ctx: &egui::Context) {
        let args = match store::split_args(&self.arguments) {
            Ok(a) => a,
            Err(e) => return self.complain(e),
        };
        let program = store::path_of(&self.typed.program);
        if !program.is_absolute() {
            return self.complain("Choose the program with its full path: Browse, or drop it on the window.");
        }
        if self.real && self.screen.is_none() {
            return self.complain("The headset's screen isn't there any more.");
        }
        let screen = self.screen.unwrap_or_default().to_string();
        let Some(mut call) = (if self.real { self.call("launch.sh", &["--headset", "--display-id", &screen]) } else { self.call("launch.sh", &["--simulated"]) }) else { return };
        call.args.push(program.display().to_string());
        call.args.extend(args);
        // As DriverKit does on Linux: a program finds what lies beside it.
        call.folder = program.parent().map(Path::to_path_buf);
        call.size = self.typed.sizes.get(&self.typed.program).copied();
        self.stubborn = false;
        self.start(ctx, Job::Launch, Some(call));
    }

    fn has_source(&self) -> bool {
        self.root.as_ref().is_some_and(|r| r.join("macos/build-macos.sh").is_file() && r.join("monado/CMakeLists.txt").is_file())
    }

    fn compile(&mut self, ctx: &egui::Context) {
        let (Some(call), None) = (self.call("build.sh", &[]), self.job) else { return };
        // The last message has to wake the window too
        let (c1, c2) = (ctx.clone(), ctx.clone());
        let line = move |l| {
            c1.request_repaint_after(Duration::from_millis(50));
            News::Line(l)
        };
        let end = move |code| {
            c2.request_repaint_after(Duration::from_millis(50));
            News::Compiled(code)
        };
        match call.follow(self.to.clone(), line, end) {
            Ok(id) => {
                self.lines.clear();
                (self.job, self.compile, self.progress, self.compiled) = (Some(Job::Compile), Some(id), None, None);
                self.say(Job::Compile.text());
            }
            Err(e) => self.complain(e),
        }
    }

    fn hear(&mut self, ctx: &egui::Context) {
        while let Ok(n) = self.from.try_recv() {
            match n {
                News::Status(s) => {
                    self.stubborn &= s.running;
                    self.status = Some(s);
                    self.conf = store::read_conf(&self.conf_file); // it can be changed in an editor too
                }
                News::Screens(s) => {
                    self.screens_known = s.is_some();
                    let s = s.unwrap_or_default();
                    if !s.iter().any(|(n, _)| Some(*n) == self.screen) {
                        self.screen = None;
                        self.ask_real = false;
                    }
                    self.screens = s;
                }
                News::Show => {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Minimized(false));
                    ctx.send_viewport_cmd(egui::ViewportCommand::Focus);
                }
                News::Line(l) => {
                    self.progress = scripts::progress(&l).or(self.progress);
                    self.lines.push_back(l);
                    if self.lines.len() > 200 {
                        self.lines.pop_front();
                    }
                }
                News::Compiled(code) => {
                    (self.job, self.compile, self.compiled) = (None, None, Some(code == 0));
                    self.ask_now.store(true, Ordering::Relaxed);
                    match code {
                        0 => self.say("The driver is compiled. The next program you launch uses it."),
                        -1 => self.say("Compiling was stopped. The next time it goes on from there."),
                        6 => self.complain("There is no source code here to compile."),
                        _ => {
                            let last = self.lines.back().map(|l| scripts::for_window(l)).unwrap_or_default();
                            self.complain(if last.is_empty() { format!("The driver couldn't be compiled (code {code}).") } else { last });
                        }
                    }
                }
                News::Done(job, code, text) => {
                    self.job = None;
                    self.ask_now.store(true, Ordering::Relaxed);
                    if job == Job::Packages {
                        self.packages = Some((code == 0, text.clone()));
                    }
                    self.stubborn = job == Job::Stop && code == 1 && text.contains("--force");
                    let text = scripts::for_window(&text);
                    let compile = if self.has_source() { "Compile it in the Compile Driver tab." } else { "Choose the folder of a finished build in the Compile Driver tab." };
                    match (job, code) {
                        (Job::Stop, 1) if self.stubborn => self.complain("It is still running. Wait, or end it by force: what it hasn't saved is lost then."),
                        (Job::Packages, 3 | 1) => self.complain("Something is missing: see the Compile Driver tab."),
                        (Job::Launch, 3) => self.complain(format!("{text}\n{compile}")),
                        (Job::Launch, 4) if !text.contains("certain") => self.complain(format!("{text} Stop it first.")),
                        (_, 0) => self.say(text),
                        _ if text.is_empty() => self.complain(format!("It ended without saying why (code {code}).")),
                        _ => self.complain(text),
                    }
                }
            }
        }
    }

    /// Keeps what was typed, once the field was left or a program is started.
    fn keep(&mut self) {
        if self.typed.program != self.saved.program {
            // Another program: its own arguments. Ones that were typed before any program was chosen are for this one.
            let own = self.typed.arguments.get(&self.typed.program).cloned();
            if own.is_some() || !self.saved.program.is_empty() {
                self.arguments = own.unwrap_or_default();
            }
        }
        if self.arguments.trim().is_empty() {
            self.typed.arguments.remove(&self.typed.program);
        } else if !self.typed.program.is_empty() {
            self.typed.arguments.insert(self.typed.program.clone(), self.arguments.clone());
        }
        if self.typed != self.saved {
            match store::write_typed(&self.typed_file, &self.typed) {
                Ok(()) => self.saved = self.typed.clone(),
                Err(e) => {
                    self.saved = self.typed.clone(); // said once
                    self.complain(format!("What you typed couldn't be saved: {e}"));
                }
            }
            self.ask.lock().unwrap().call.build_dir = self.typed.build_dir.clone();
            self.ask_now.store(true, Ordering::Relaxed);
        }
    }

    fn set(&mut self, key: &str, value: Option<&str>) {
        match store::write_conf(&self.conf_file, key, value) {
            Ok(()) => self.say("Saved. It counts from the next program you launch."),
            Err(e) => self.complain(format!("The setting couldn't be saved in {}: {e}", self.conf_file.display())),
        }
        self.conf = store::read_conf(&self.conf_file);
    }

    fn scale(&self) -> u32 {
        self.conf.get(store::RENDER_SCALE).and_then(|v| v.parse().ok()).unwrap_or(store::NORMAL_SCALE)
    }

    fn open(&mut self, what: &Path) {
        if !process::Command::new("/usr/bin/open").arg(what).status().is_ok_and(|s| s.success()) {
            self.complain(format!("{} couldn't be opened.", what.display()));
        }
    }

    fn draw(&mut self, ui: &mut egui::Ui) {
        let ctx = ui.ctx().clone();
        self.hear(&ctx);
        self.ask.lock().unwrap().focused = ctx.input(|i| i.focused);
        self.take_picture(&ctx);
        self.closing(&ctx);
        if let Some(file) = ctx.input(|i| i.raw.dropped_files.iter().find_map(|f| f.path.clone())) {
            self.keep(); // the arguments of the one before
            self.typed.program = file.display().to_string();
            self.tab = Tab::Launcher;
            self.keep();
        }
        theme::paint_background(ui);
        egui::Panel::top("header").frame(egui::Frame::new().inner_margin(egui::Margin::symmetric(20, 16))).show_inside(ui, |ui| self.header(ui));
        egui::Panel::bottom("message")
            .frame(egui::Frame::new().fill(Color32::from_rgba_premultiplied(0x02, 0x05, 0x28, 0xC0)).inner_margin(egui::Margin::symmetric(20, 8)))
            .show_inside(ui, |ui| {
                let text = if self.message.is_empty() { "Ready." } else { self.message.as_str() };
                ui.add(egui::Label::new(RichText::new(text).color(if self.bad { theme::FAULT } else { theme::SLATE }).size(13.0)).wrap());
            });
        egui::CentralPanel::default().frame(egui::Frame::new().inner_margin(egui::Margin::symmetric(20, 8))).show_inside(ui, |ui| {
            egui::ScrollArea::vertical().auto_shrink([false, false]).id_salt(self.tab as u8).show(ui, |ui| match self.tab {
                Tab::Launcher => self.launcher_tab(ui),
                Tab::Settings => self.settings_tab(ui),
                Tab::Driver => self.driver_tab(ui),
            });
        });
        self.real_prompt(&ctx);
    }

    fn header(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                ui.add_space(8.0);
                ui.label(RichText::new("PSVR2-DriverKit").font(theme::bold(24.0)).color(theme::GRAPHITE));
                ui.label(RichText::new("PlayStation VR2 on macOS").color(theme::SLATE).size(13.0));
            });
            ui.add_space(24.0);
            let connected = self.status.as_ref().is_some_and(|s| s.connected);
            theme::device(ui, 190.0, self.picture.as_ref(), Some(connected), None, "Headset");
            // More than yes or no: plugged in without power, or can't tell.
            if let Some(s) = self.status.as_ref().filter(|s| !s.connected && s.headset != "not connected.") {
                ui.add(egui::Label::new(RichText::new(format!("Headset: {}", s.headset)).color(theme::SLATE).size(12.0)).wrap());
            }
        });
        ui.add_space(10.0);
        ui.horizontal(|ui| {
            for (tab, label) in [(Tab::Launcher, "Launcher"), (Tab::Settings, "Settings"), (Tab::Driver, "Compile Driver")] {
                let on = self.tab == tab;
                let b = egui::Button::new(RichText::new(label).font(theme::bold(14.0)).color(if on { theme::NAVY } else { theme::GRAPHITE }))
                    .fill(if on { Color32::WHITE } else { Color32::TRANSPARENT })
                    .stroke(egui::Stroke::new(1.0_f32, if on { Color32::WHITE } else { theme::VISOR }))
                    .corner_radius(egui::CornerRadius::same(15));
                if ui.add(b).clicked() {
                    self.tab = tab;
                }
            }
        });
    }

    fn launcher_tab(&mut self, ui: &mut egui::Ui) {
        let ctx = ui.ctx().clone();
        let running = self.running();
        let free = self.job.is_none() && self.root.is_some();
        theme::section(ui, "OpenXR program", |ui| {
            theme::note(ui, "Starts a program with the PS VR2 driver in it. It goes on when this window is closed.");
            ui.horizontal(|ui| {
                ui.label("Program");
                let w = (ui.available_width() - 110.0).max(200.0);
                let field = ui.add(egui::TextEdit::singleline(&mut self.typed.program).hint_text("Path to an OpenXR program or app, or drop one here").desired_width(w));
                if ctx.input(|i| !i.raw.hovered_files.is_empty()) {
                    ui.painter().rect_stroke(field.rect, egui::CornerRadius::same(8), egui::Stroke::new(2.0_f32, theme::LIT), egui::StrokeKind::Outside);
                }
                if field.lost_focus() {
                    self.keep();
                }
                if ui.button("Browse...").clicked() {
                    if let Some(f) = rfd::FileDialog::new().set_title("Choose an OpenXR program").pick_file() {
                        self.keep();
                        self.typed.program = f.display().to_string();
                        self.keep();
                    }
                }
            });
            ui.horizontal(|ui| {
                ui.label("Arguments");
                let w = ui.available_width().max(200.0);
                let field = ui.add(egui::TextEdit::singleline(&mut self.arguments).hint_text("Kept for each program").desired_width(w));
                if field.lost_focus() || field.changed() && self.typed.program == self.saved.program {
                    self.keep();
                }
            });
            ui.horizontal(|ui| {
                ui.label("Render size");
                let program = self.typed.program.clone();
                let now = self.typed.sizes.get(&program).copied();
                let mut new = now;
                let shared = format!("As below ({} %)", self.scale());
                ui.add_enabled_ui(!program.trim().is_empty(), |ui| {
                    egui::ComboBox::from_id_salt("own size").selected_text(now.map_or(shared.clone(), |n| format!("{n} %"))).width(170.0).show_ui(ui, |ui| {
                        ui.selectable_value(&mut new, None, shared);
                        for n in store::RENDER_SCALES.step_by(10) {
                            ui.selectable_value(&mut new, Some(n), format!("{n} %"));
                        }
                    });
                });
                theme::note(ui, "Of this program only.");
                if new != now {
                    match new {
                        Some(n) => self.typed.sizes.insert(program, n),
                        None => self.typed.sizes.remove(&program),
                    };
                    self.keep();
                }
            });
            ui.horizontal(|ui| {
                ui.label("Headset");
                ui.add_enabled_ui(!running, |ui| {
                    ui.radio_value(&mut self.real, false, "Simulated, in a window on this Mac");
                    ui.radio_value(&mut self.real, true, "PS VR2").on_hover_text("Not tried with a headset yet.");
                });
            });
            let connected = self.status.as_ref().is_some_and(|s| s.connected);
            if self.real {
                ui.horizontal(|ui| {
                    ui.label("Its screen");
                    let now = self.screens.iter().find(|s| Some(s.0) == self.screen).map_or("Choose...".into(), |(n, a)| scripts::screen_name(*n, a));
                    egui::ComboBox::from_id_salt("screen").selected_text(now).width(360.0).show_ui(ui, |ui| {
                        for (n, about) in &self.screens {
                            ui.selectable_value(&mut self.screen, Some(*n), scripts::screen_name(*n, about));
                        }
                    });
                });
                if !connected {
                    theme::note(ui, "The headset isn't connected and on, so nothing can be launched on it.");
                } else if !self.screens_known {
                    theme::note(ui, "The tool that lists the screens isn't built. macos/driverkit-app/build.sh builds it.");
                } else if self.screens.is_empty() {
                    theme::note(ui, "macOS shows no external screen besides its main one. The headset's picture needs one.");
                }
            }
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                let ready = !self.typed.program.trim().is_empty() && (!self.real || connected && self.screen.is_some());
                if ui.add_enabled(free && !running && ready, theme::primary("Launch")).clicked() {
                    self.keep();
                    if self.real {
                        self.ask_real = true;
                    } else {
                        self.launch(&ctx);
                    }
                }
                if ui.add_enabled(free && running, egui::Button::new("Stop")).clicked() {
                    let c = self.call("stop.sh", &[]);
                    self.start(&ctx, Job::Stop, c);
                }
                if self.stubborn && ui.add_enabled(free, egui::Button::new(RichText::new("End by force").color(theme::FAULT))).on_hover_text("What it hasn't saved is lost.").clicked() {
                    let c = self.call("stop.sh", &["--force", "--wait", "2"]);
                    self.start(&ctx, Job::Stop, c);
                }
                ui.label(RichText::new(if running { "Running" } else { "Stopped" }).color(if running { theme::LIT } else { theme::SLATE }).font(theme::bold(14.0)));
                if self.job.is_some_and(|j| matches!(j, Job::Launch | Job::Stop)) {
                    ui.spinner();
                }
            });
            if let Some(s) = self.status.clone() {
                let mut text = s.program.clone();
                if let Some(first) = text.get_mut(..1) {
                    first.make_ascii_uppercase();
                }
                theme::note(ui, &text);
                if running {
                    theme::note(ui, &format!("Headset in use: {}", s.in_use));
                }
                if !s.log.is_empty() && ui.link("Open its log").on_hover_text(&s.log).clicked() {
                    self.open(Path::new(&s.log));
                }
                if !s.built {
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(&s.driver).color(theme::FAULT).size(13.0));
                        if ui.link("Compile Driver").clicked() {
                            self.tab = Tab::Driver;
                        }
                    });
                }
            }
        });

        theme::section(ui, "Picture", |ui| self.setting(ui, &store::SETTINGS[0]));

        theme::section(ui, "Programs started elsewhere", |ui| {
            theme::note(ui, "Put this in front of a program's name in a terminal. It gives that program our driver with the simulated headset.");
            match self.status.as_ref().filter(|s| s.built) {
                Some(s) => {
                    let line = format!("XR_RUNTIME_JSON={} SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1", store::quoted(&format!("{}/openxr_monado-dev.json", s.build)));
                    self.copy_row(ui, &line);
                }
                None => theme::note(ui, "It shows once the driver is compiled."),
            }
        });
    }

    fn copy_row(&mut self, ui: &mut egui::Ui, text: &str) {
        ui.horizontal(|ui| {
            let w = (ui.available_width() - 80.0).max(200.0);
            ui.add(egui::TextEdit::singleline(&mut &*text).font(egui::TextStyle::Monospace).desired_width(w));
            if ui.button("Copy").clicked() {
                ui.ctx().copy_text(text.into());
                self.say("Copied.");
            }
        });
    }

    fn setting(&mut self, ui: &mut egui::Ui, s: &store::Setting) {
        ui.horizontal(|ui| {
            ui.allocate_ui_with_layout(egui::vec2(130.0, 24.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                ui.set_min_width(130.0);
                ui.label(RichText::new(s.label).font(theme::bold(14.0)));
            });
            if s.choices.is_empty() {
                let id = ui.id().with(s.key);
                let mut n = ui.data(|d| d.get_temp(id)).unwrap_or(self.scale());
                let r = ui.add(egui::Slider::new(&mut n, store::RENDER_SCALES).suffix(" %"));
                // Saved when let go of, not at every step.
                let by_key = ui.input(|i| [egui::Key::ArrowLeft, egui::Key::ArrowRight].iter().any(|k| i.key_pressed(*k)));
                if r.changed() {
                    ui.data_mut(|d| d.insert_temp(id, n));
                }
                if ui.data(|d| d.get_temp::<u32>(id)).is_some() && !r.dragged() && (!ui.memory(|m| m.has_focus(r.id)) || by_key) {
                    ui.data_mut(|d| d.remove_temp::<u32>(id));
                    if n != self.scale() {
                        self.set(s.key, (n != store::NORMAL_SCALE).then_some(n.to_string()).as_deref());
                    }
                }
            } else {
                let now = self.conf.get(s.key).cloned().unwrap_or(s.choices[0].0.into());
                let mut new = now.clone();
                let shown = s.choices.iter().find(|c| c.0 == now).map_or("", |c| c.1);
                egui::ComboBox::from_id_salt(s.key).selected_text(shown).width(170.0).show_ui(ui, |ui| {
                    for (value, label) in s.choices {
                        ui.selectable_value(&mut new, value.to_string(), *label);
                    }
                });
                if new != now {
                    self.set(s.key, (new != s.choices[0].0).then_some(new.as_str()));
                }
            }
            if self.conf.contains_key(s.key) && ui.button("Normal").on_hover_text("Back to the normal value.").clicked() {
                self.set(s.key, None);
            }
        });
        theme::note(ui, s.help);
        ui.add_space(6.0);
    }

    fn settings_tab(&mut self, ui: &mut egui::Ui) {
        let ctx = ui.ctx().clone();
        theme::section(ui, "Driver settings", |ui| {
            theme::note(ui, "They count from the next program you launch, also with macos/app/launch.sh.");
            ui.add_space(4.0);
            for s in &store::SETTINGS {
                self.setting(ui, s);
            }
            ui.horizontal(|ui| {
                if ui.add_enabled(!self.conf.is_empty(), egui::Button::new("Restore defaults")).clicked() {
                    for s in &store::SETTINGS {
                        self.set(s.key, None);
                    }
                }
                let text = self.conf.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(" ");
                theme::note(ui, &if text.is_empty() { "Everything has its normal value.".into() } else { format!("Set: {text}") });
            });
        });
        theme::section(ui, "Files", |ui| {
            ui.horizontal(|ui| {
                if ui.button("Open the logs' folder").clicked() {
                    let _ = fs::create_dir_all(store::log_dir());
                    self.open(&store::log_dir());
                }
                if ui.add_enabled(self.job.is_none() && self.root.is_some(), egui::Button::new("Collect logs for a report")).clicked() {
                    let c = self.call("collect-logs.sh", &[]);
                    self.start(&ctx, Job::Logs, c);
                }
            });
            theme::note(ui, "The report stays on this Mac. Names, serial numbers and email addresses are taken out where they have a known form: read it before you send it.");
            theme::note(ui, &format!("Settings: {}", self.conf_file.display()));
        });
        theme::section(ui, "On Linux, not on a Mac", |ui| {
            for (title, list) in [("Waiting", &missing::LATER[..]), ("Not on macOS", &missing::NEVER[..])] {
                ui.label(RichText::new(title).font(theme::bold(14.0)));
                for (what, why) in list {
                    ui.add(egui::Label::new(what.to_string()).wrap());
                    theme::note(ui, why);
                }
                ui.add_space(6.0);
            }
        });
    }

    fn driver_tab(&mut self, ui: &mut egui::Ui) {
        let ctx = ui.ctx().clone();
        let free = self.job.is_none();
        let has_source = self.has_source();
        theme::section(ui, "Driver", |ui| {
            if let Some(s) = &self.status {
                theme::note(ui, &format!("Driver: {}", s.driver));
            }
            if !has_source {
                theme::note(ui, "This copy of DriverKit has no source code with it, so there is nothing to compile.");
            }
            ui.horizontal(|ui| {
                let running = self.running();
                let b = ui.add_enabled(free && has_source && !running, theme::primary("Compile Driver"));
                if b.on_disabled_hover_text(if running { "Stop the running program first: it uses the driver." } else { "Not now." }).clicked() {
                    self.keep();
                    self.compile(&ctx);
                }
                if let Some(id) = self.compile {
                    if ui.button("Stop compiling").clicked() {
                        scripts::end_group(id);
                    }
                }
            });
            theme::note(ui, "Compiles this folder's source. The first time takes one to a few minutes and most of an 8 GB Mac's memory. Nothing is installed or downloaded.");
            ui.horizontal(|ui| {
                ui.label("Build folder");
                let w = (ui.available_width() - 110.0).max(200.0);
                let field = ui.add_enabled(free, egui::TextEdit::singleline(&mut self.typed.build_dir).hint_text("The normal one: build-macos-metal in the project").desired_width(w));
                if field.lost_focus() {
                    if self.typed.build_dir.trim().is_empty() || store::path_of(&self.typed.build_dir).is_absolute() {
                        self.keep();
                    } else {
                        self.typed.build_dir = self.saved.build_dir.clone();
                        self.complain("The build folder needs its full path.");
                    }
                }
                if ui.add_enabled(free, egui::Button::new("Browse...")).clicked() {
                    if let Some(d) = rfd::FileDialog::new().set_title("Choose the build folder").pick_folder() {
                        self.typed.build_dir = d.display().to_string();
                        self.keep();
                    }
                }
            });
            if self.compile.is_some() {
                let bar = match self.progress {
                    Some((done, all)) => egui::ProgressBar::new(done as f32 / all as f32).text(format!("{done} of {all}")),
                    None => egui::ProgressBar::new(0.0).text("Preparing, or waiting for another build"),
                };
                ui.add(bar.fill(theme::PS_BLUE));
            }
            if !self.lines.is_empty() {
                let count = if self.compiled == Some(false) { 30 } else { 6 };
                for l in self.lines.iter().skip(self.lines.len().saturating_sub(count)) {
                    ui.add(egui::Label::new(RichText::new(l).monospace().size(11.0).color(theme::SLATE)).truncate());
                }
            }
        });
        theme::section(ui, "Packages needed to compile", |ui| {
            ui.horizontal(|ui| {
                if ui.add_enabled(free && self.root.is_some(), egui::Button::new("Check packages")).clicked() {
                    let c = self.call("check-packages.sh", &[]);
                    self.start(&ctx, Job::Packages, c);
                }
                theme::note(ui, "Says what is missing. You install it yourself, in Terminal.");
            });
            if let Some((ok, text)) = self.packages.clone() {
                ui.label(RichText::new(if ok { "Everything is there." } else { "Something is missing:" }).color(if ok { theme::LIT } else { theme::FAULT }));
                if !ok {
                    for l in text.lines() {
                        let command = l.trim();
                        if command.starts_with("brew ") || command.starts_with("xcode-select ") || command.starts_with("/opt/homebrew/") {
                            self.copy_row(ui, command);
                        } else {
                            theme::note(ui, l);
                        }
                    }
                }
            }
        });
    }

    /// The real headset hasn't been tried with this driver on a Mac: it is asked for every time.
    fn real_prompt(&mut self, ctx: &egui::Context) {
        if !self.ask_real {
            return;
        }
        egui::Window::new("Launch on the PS VR2?").collapsible(false).resizable(false).anchor(egui::Align2::CENTER_CENTER, egui::vec2(0.0, 0.0)).show(ctx, |ui| {
            ui.set_max_width(440.0);
            ui.label("This hasn't been tried with a headset on a Mac yet. The driver opens the headset and sends it the commands that it sends on Linux.");
            let about = self.screens.iter().find(|s| Some(s.0) == self.screen).cloned().unwrap_or_default();
            ui.label(format!("The picture covers all of this screen. {}.", scripts::screen_name(about.0, &about.1)));
            if !scripts::is_sony(&about.1) {
                ui.label(RichText::new("This doesn't look like the headset. If it is a monitor that you work on, cancel.").color(theme::FAULT));
            }
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                if ui.add(theme::primary("Launch")).clicked() {
                    self.ask_real = false;
                    self.launch(ctx);
                }
                if ui.button("Cancel").clicked() {
                    self.ask_real = false;
                }
            });
        });
    }

    /// A started program goes on without the window. Compiling doesn't, so closing then has to be meant.
    fn closing(&mut self, ctx: &egui::Context) {
        if !ctx.input(|i| i.viewport().close_requested()) || self.shot.is_some() {
            return;
        }
        if let (Some(id), true) = (self.compile, self.close_asked) {
            scripts::end_group(id);
        } else if self.compile.is_some() {
            self.close_asked = true;
            ctx.send_viewport_cmd(egui::ViewportCommand::CancelClose);
            self.complain("The driver is being compiled. Close the window again to stop that; the next time it goes on from there.");
            return;
        }
        self.keep();
    }

    fn take_picture(&mut self, ctx: &egui::Context) {
        let Some((file, since, asked)) = &mut self.shot else { return };
        ctx.request_repaint();
        if !*asked && since.elapsed() > Duration::from_millis(2500) {
            *asked = true;
            ctx.send_viewport_cmd(egui::ViewportCommand::Screenshot(egui::UserData::default()));
        }
        let image = ctx.input(|i| i.raw.events.iter().find_map(|e| if let egui::Event::Screenshot { image, .. } = e { Some(image.clone()) } else { None }));
        if let Some(image) = image {
            let written = fs::File::create(&*file).map_err(|e| e.to_string()).and_then(|f| {
                let mut p = png::Encoder::new(std::io::BufWriter::new(f), image.size[0] as u32, image.size[1] as u32);
                p.set_color(png::ColorType::Rgba);
                p.write_header().and_then(|mut w| w.write_image_data(image.as_raw())).map_err(|e| e.to_string())
            });
            if let Err(e) = written {
                eprintln!("{}: {e}", file.display());
                process::exit(1);
            }
            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        }
    }
}

impl eframe::App for Window {
    fn ui(&mut self, ui: &mut egui::Ui, _: &mut eframe::Frame) {
        self.draw(ui);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::store::tests::folder;
    use egui::{Event, Modifiers, PointerButton, Pos2, Rect};

    /// A window without a screen, with a mouse.
    struct Try {
        ctx: egui::Context,
        w: Window,
        texts: Vec<(String, Rect)>,
    }

    impl Try {
        fn new(root: &Path, home: &Path) -> Self {
            let ctx = egui::Context::default();
            let w = Window::with(&ctx, Some(root.into()), home.join("typed.json"), home.join("macos.conf"));
            let mut t = Try { ctx, w, texts: vec![] };
            t.frames(vec![]);
            t
        }

        fn frame(&mut self, events: Vec<Event>) {
            let input = egui::RawInput { screen_rect: Some(Rect::from_min_size(Pos2::ZERO, egui::vec2(980.0, 2400.0))), events, focused: true, ..Default::default() };
            let w = &mut self.w;
            let out = self.ctx.run_ui(input, |ui| w.draw(ui));
            self.texts.clear();
            for s in out.shapes {
                if let egui::Shape::Text(t) = s.shape {
                    self.texts.push((t.galley.text().into(), t.visual_bounding_rect()));
                }
            }
        }

        fn frames(&mut self, events: Vec<Event>) {
            self.frame(events);
            self.frame(vec![]);
            self.frame(vec![]);
        }

        fn sees(&self, text: &str) -> bool {
            self.texts.iter().any(|t| t.0.contains(text))
        }

        /// Clicks on the last text that is exactly this one.
        fn click(&mut self, text: &str) {
            let pos = self.texts.iter().rev().find(|t| t.0 == text).unwrap_or_else(|| panic!("no {text:?} in {:?}", self.texts)).1.center();
            let button = |pressed| Event::PointerButton { pos, button: PointerButton::Primary, pressed, modifiers: Modifiers::NONE };
            self.frame(vec![Event::PointerMoved(pos)]);
            self.frame(vec![button(true)]);
            self.frames(vec![button(false)]);
        }

        fn write(&mut self, field: &str, text: &str) {
            self.click(field);
            self.frames(vec![Event::Text(text.into())]);
        }

        fn status(&mut self) {
            let (code, text) = status_call(self.w.root.as_ref().unwrap(), &self.w.typed).run();
            self.w.to.send(News::Status(scripts::read_status(code, &text))).unwrap();
            self.frames(vec![]);
        }

        fn finish(&mut self) {
            for _ in 0..600 {
                self.frame(vec![]);
                if self.w.job.is_none() {
                    self.frames(vec![]);
                    return self.status();
                }
                thread::sleep(Duration::from_millis(50));
            }
            panic!("still busy: {}", self.w.message);
        }
    }

    /// Scripts that note how they were called, and answer like the real ones.
    fn stand_ins(root: &Path) -> impl Fn() -> String + use<> {
        let app = root.join("macos/app");
        fs::create_dir_all(&app).unwrap();
        fs::create_dir_all(root.join("monado")).unwrap();
        fs::write(root.join("monado/CMakeLists.txt"), "").unwrap();
        fs::write(root.join("macos/build-macos.sh"), "").unwrap();
        let note = "cd \"$(dirname \"$0\")\"; [ \"${0##*/}\" = status.sh ] || { printf '%s' \"${0##*/}\"; printf ' [%s]' \"$@\"; echo \" ${DRIVERKIT_BUILD_DIR:-}\"; } >>calls\n";
        for (name, text) in [
            ("status.sh", "if [ -e run ]; then r=0; echo 'Program: /x is running (process 5).'; echo 'Headset in use: the made-up one'; else r=1; echo 'Program: nothing is running.'; fi; echo 'Driver: built, in /b d'; echo \"Headset: $(cat headset 2>/dev/null || echo 'not connected.')\"; exit $r"),
            ("launch.sh", "touch run; echo 'Started /x (process 5).'; echo 'Stop it with: macos/app/stop.sh'"),
            ("stop.sh", "echo 'Stopping /x...'; [ $# -gt 0 ] || { echo 'It is still running. End it by force: macos/app/stop.sh --force' >&2; exit 1; }; rm run; echo Stopped"),
            ("check-packages.sh", "echo 'Missing: ninja'; echo '  brew install ninja'; exit 3"),
            ("build.sh", "echo '[1/4] one'; echo '[2/4] two'; echo 'it went wrong'; exit 5"),
            ("collect-logs.sh", "echo 'Made /r.txt'"),
        ] {
            fs::write(app.join(name), format!("{note}{text}\n")).unwrap();
        }
        move || fs::read_to_string(app.join("calls")).unwrap_or_default()
    }

    #[test]
    fn every_button_does_its_work() {
        let d = folder("buttons");
        let calls = stand_ins(&d);
        let mut t = Try::new(&d, &d);
        t.status();
        assert!(t.sees("Not connected") && t.sees("Stopped") && t.sees("Nothing is running."));
        // Without a program there is nothing to launch
        t.click("Launch");
        assert_eq!(calls(), "");
        t.write("Path to an OpenXR program or app, or drop one here", "/a b/x");
        t.write("Kept for each program", "-g 'V 2'");
        t.click("Launch");
        t.finish();
        assert_eq!(calls(), "launch.sh [--simulated] [/a b/x] [-g] [V 2] \n");
        assert!(t.sees("Running") && t.sees("Started /x (process 5).") && !t.sees("macos/app/stop.sh"));
        assert_eq!(store::read_typed(&d.join("typed.json")).arguments["/a b/x"], "-g 'V 2'");
        assert!(t.sees("XR_RUNTIME_JSON='/b d/openxr_monado-dev.json' SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1"));
        t.click("Launch"); // off while it runs
        assert!(!t.sees("End by force"));
        t.click("Stop");
        t.finish();
        assert!(t.sees("It is still running."));
        t.click("End by force");
        t.finish();
        assert!(t.sees("Stopped") && !t.sees("End by force"));
        assert_eq!(calls().lines().skip(1).collect::<Vec<_>>(), ["stop.sh [] ", "stop.sh [--force] [--wait] [2] "]);

        // Settings: each one, and back
        t.click("Settings");
        for (old, new, line) in [("90 Hz", "120 Hz", "PSVR2_REFRESH_HZ=119.88"), ("Off (flat screen)", "On", "XRT_MACOS_FLAT=0")] {
            t.click(old);
            t.click(new);
            assert!(fs::read_to_string(d.join("macos.conf")).unwrap().contains(line));
        }
        t.click("Restore defaults");
        assert_eq!(fs::read_to_string(d.join("macos.conf")).unwrap(), "");
        t.click("Collect logs for a report");
        t.finish();
        assert!(t.sees("Made /r.txt") && t.sees("SteamVR doesn't exist for macOS any more."));

        t.click("Compile Driver"); // the tab
        t.click("Check packages");
        t.finish();
        assert!(t.sees("Missing: ninja") && t.sees("brew install ninja"));
        t.write("The normal one: build-macos-metal in the project", "/my build");
        t.click("Compile Driver");
        t.finish();
        assert_eq!(calls().lines().last().unwrap(), "build.sh [] /my build");
        assert!(t.sees("it went wrong") && t.w.compiled == Some(false) && t.w.progress == Some((2, 4)));
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn the_real_headset_only_when_it_is_there_and_after_a_question() {
        let d = folder("real");
        let calls = stand_ins(&d);
        let mut t = Try::new(&d, &d);
        t.w.typed.program = "/x".into();
        t.status();
        t.click("PS VR2");
        assert!(t.sees("The headset isn't connected"));
        t.click("Launch");
        assert!(!t.w.ask_real);
        fs::write(d.join("macos/app/headset"), "connected and on (macOS sees it as a USB device).").unwrap();
        t.w.to.send(News::Screens(Some(vec![(3, "vendor 0x4DD9, model 1".into()), (4, "vendor 0x10AC, model 1".into())]))).unwrap();
        t.status();
        t.click("Launch"); // no screen chosen
        assert!(!t.w.ask_real);
        t.click("Choose...");
        t.click("Screen 3: looks like the PS VR2");
        t.click("Launch");
        assert!(t.w.ask_real);
        t.click("Cancel");
        assert_eq!(calls(), "");
        t.click("Launch");
        t.click("Launch"); // the question's own, drawn last
        t.finish();
        assert_eq!(calls(), "launch.sh [--headset] [--display-id] [3] [/x] \n");
        // Another monitor: said in the question
        fs::remove_file(d.join("macos/app/run")).unwrap();
        t.status();
        t.w.screen = Some(4);
        t.click("Launch");
        assert!(t.sees("This doesn't look like the headset."));
        // The screen went away: so does the question, and nothing starts
        t.w.to.send(News::Screens(Some(vec![]))).unwrap();
        t.frames(vec![]);
        assert!(t.w.screen.is_none() && !t.w.ask_real && t.sees("no external screen"));
        t.w.launch(&t.ctx.clone());
        assert_eq!(calls().lines().count(), 1);
        t.w.to.send(News::Screens(None)).unwrap();
        t.frames(vec![]);
        assert!(t.sees("The tool that lists the screens isn't built."));
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn answers_make_sense_in_a_window() {
        let d = folder("answers");
        let _ = stand_ins(&d);
        let mut t = Try::new(&d, &d);
        for (job, code, text, seen) in [
            (Job::Launch, 4, "/a b/x is already running. Stop it first: macos/app/stop.sh", "/a b/x is already running. Stop it first."),
            (Job::Launch, 4, "Not started. Something may be left, but this script can't be certain.", "Not started. Something may be left, but this script can't be certain."),
            (Job::Launch, 3, "The driver isn't built yet in /b.\nBuild it with: macos/app/build.sh", "The driver isn't built yet in /b.\nCompile it in the Compile Driver tab."),
            (Job::Stop, -1, "", "It ended without saying why (code -1)."),
        ] {
            t.w.to.send(News::Done(job, code, text.into())).unwrap();
            t.frames(vec![]);
            assert!(t.w.message == seen && t.w.bad, "{}", t.w.message);
        }
        fs::remove_file(d.join("monado/CMakeLists.txt")).unwrap();
        t.w.to.send(News::Done(Job::Launch, 3, "Not built.\nThere is no source to build here. Give it with --build-dir.".into())).unwrap();
        t.frames(vec![]);
        assert!(!t.w.message.contains("Compile it") && t.w.message.contains("finished build"));
        t.w.to.send(News::Line("Not built: /x is running with the driver. Stop it first: macos/app/stop.sh".into())).unwrap();
        t.w.to.send(News::Compiled(4)).unwrap();
        t.frames(vec![]);
        assert_eq!(t.w.message, "Not built: /x is running with the driver.");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn nothing_typed_is_lost_and_a_program_can_have_its_own_size() {
        let d = folder("kept");
        let calls = stand_ins(&d);
        let mut t = Try::new(&d, &d);
        t.status();
        t.w.typed.program = "/a".into();
        t.w.keep();
        t.frames(vec![]);
        // Typed and not left, then another program is dropped
        t.write("Kept for each program", "one two");
        let drop = egui::DroppedFile { path: Some("/b".into()), ..Default::default() };
        let input = egui::RawInput { dropped_files: vec![drop], ..Default::default() };
        let w = &mut t.w;
        let _ = t.ctx.run_ui(input, |ui| w.draw(ui));
        t.frames(vec![]);
        assert_eq!((t.w.typed.program.as_str(), t.w.arguments.as_str()), ("/b", ""));
        assert_eq!(store::read_typed(&d.join("typed.json")).arguments["/a"], "one two");
        // Its own size, only for this one
        t.click("As below (140 %)");
        t.click("70 %");
        assert_eq!(store::read_typed(&d.join("typed.json")).sizes, BTreeMap::from([("/b".into(), 70)]));
        fs::write(d.join("macos/app/launch.sh"), "echo \"size ${XRT_COMPOSITOR_SCALE_PERCENTAGE:-none}\"").unwrap();
        t.click("Launch");
        t.finish();
        assert_eq!(t.w.message, "size 70");
        t.w.typed.program = "/a".into();
        t.w.keep();
        t.click("Launch");
        t.finish();
        assert_eq!(t.w.message, "size none");
        // The file changed in an editor
        fs::write(d.join("macos.conf"), "XRT_COMPOSITOR_SCALE_PERCENTAGE=90\n").unwrap();
        t.status();
        assert!(t.sees("As below (90 %)"));
        assert_eq!(calls(), "");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn arguments_belong_to_their_program() {
        let d = folder("arguments");
        let mut t = Try::new(&d, &d);
        let mut pick = |program: &str, args: Option<&str>| {
            t.w.typed.program = program.into();
            t.w.keep();
            if let Some(a) = args {
                t.w.arguments = a.into();
                t.w.keep();
            }
            t.w.arguments.clone()
        };
        pick("", Some("first"));
        assert_eq!(pick("/a", None), "first");
        assert_eq!(pick("/b", Some("b")), "b");
        assert_eq!(pick("/a", None), "first");
        assert_eq!(pick("/c", None), "");
        assert_eq!(pick("/b", Some("")), "");
        assert_eq!(store::read_typed(&d.join("typed.json")).arguments, BTreeMap::from([("/a".into(), "first".into())]));
        fs::remove_dir_all(d).unwrap();
    }

    /// With the real scripts, driver and program: DRIVERKIT_TEST_PROGRAM=/path/to/hello_xr cargo test real_run -- --ignored
    /// A window with the simulated headset's picture shows for a few seconds. Uses the real state folder, so nothing may be running.
    #[test]
    #[ignore]
    fn real_run() {
        let d = folder("real run");
        let program = std::env::var("DRIVERKIT_TEST_PROGRAM").expect("DRIVERKIT_TEST_PROGRAM");
        let mut t = Try::new(&Path::new(env!("CARGO_MANIFEST_DIR")).join("../.."), &d);
        t.status();
        assert!(t.sees("Stopped") && t.w.status.as_ref().unwrap().built);
        t.write("Path to an OpenXR program or app, or drop one here", &program);
        t.write("Kept for each program", "-g Vulkan2");
        t.click("Launch");
        t.finish();
        println!("{}", t.w.message);
        thread::sleep(Duration::from_secs(4));
        t.status();
        println!("{:?}", t.w.status);
        assert!(t.sees("Running") && t.w.status.as_ref().unwrap().in_use.contains("simulated"));
        t.click("Stop");
        t.finish();
        println!("{}", t.w.message);
        assert!(t.sees("Stopped") && !t.w.bad);
        fs::remove_dir_all(d).unwrap();
    }
}
