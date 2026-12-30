// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! Starting and stopping an app through the scripts, what they say, and keeping what was typed.

use super::checks::{self, Check};
use super::day::{Day, Said};
use super::scripts::{self, Call, Screen, ServiceStatus, Status};
use super::store;
use super::tools::{self, Tools};
use crate::{app_settings, save_config, theme, Config, Launcher, Tab, Target};
use eframe::egui;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::Duration;
use std::{process, thread};

pub const NO_SCRIPTS: &str = "DriverKit's scripts (macos/app) weren't found beside this program, so nothing can be started.";
const NO_DRIVER: &str = "Choose a complete driver in the Driver tab.";

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Job {
    Launch,
    Stop,
    Logs,
    /// The mode a screen had before a headset day run.
    PutBack,
    /// macos/service.sh: monado-service started or stopped.
    ServiceStart,
    ServiceStop,
    /// macos/pcvr.sh: a tool for Windows games downloaded, chosen or removed.
    Tools,
}

pub enum News {
    Status(Status),
    /// None: the tool that lists them isn't there.
    Screens(Option<Vec<Screen>>),
    Done(Job, i32, String),
    Checked(Check),
    /// Whether the driver in use takes Metal apps.
    Metal(Option<bool>),
    Day(Said),
    /// What macos/service.sh says of monado-service.
    Service(ServiceStatus),
    Tools(Tools),
}

/// What the thread that asks for the status needs to know.
struct Ask {
    call: Option<Call>,
    focused: bool,
    /// The Driver tab is open: the tools for Windows games are listed too.
    tools: bool,
}

pub struct State {
    /// None: the scripts weren't found, so nothing can be done.
    pub root: Option<PathBuf>,
    pub status: Option<Status>,
    /// macos.conf as it was last read, and the settings the window showed for it. None: read it.
    conf: Option<BTreeMap<String, String>>,
    shown: Vec<(String, String)>,
    /// The real headset, on this screen; else the simulated one. Chosen by itself: the real one while it is connected, until `picked`.
    pub real: bool,
    /// The user chose between the two.
    pub picked: bool,
    pub screen: Option<u32>,
    pub screens: Vec<Screen>,
    pub screens_known: bool,
    pub ask_real: bool,
    pub job: Option<Job>,
    /// It didn't end when asked: ending it by force is offered.
    pub stubborn: bool,
    /// A field has the keyboard: what is in it isn't finished.
    pub typing: bool,
    pub unsaved: bool,
    /// The file dialog is open for the Windows program.
    pub pick_windows: bool,
    /// The driver's folder that was last used.
    pub folder: String,
    pub checked: Option<Check>,
    pub checking: bool,
    pub metal: Option<bool>,
    /// What macos/service.sh says of monado-service, and whether it was started asking for the simulated headset.
    pub service: ServiceStatus,
    pub service_simulated: bool,
    /// None: not listed yet.
    pub tools: Option<Tools>,
    /// By tool: a version picked that isn't downloaded yet.
    pub picks: BTreeMap<String, String>,
    pub day: Day,
    close_asked: bool,
    pub to: Sender<News>,
    from: Receiver<News>,
    ask: Arc<Mutex<Ask>>,
    ask_now: Arc<AtomicBool>,
    pub ctx: egui::Context,
}

impl Default for State {
    fn default() -> Self {
        let (to, from) = channel();
        State {
            root: scripts::find_root(),
            status: None,
            conf: None,
            shown: vec![],
            real: false,
            picked: false,
            screen: None,
            screens: vec![],
            screens_known: true,
            ask_real: false,
            job: None,
            stubborn: false,
            typing: false,
            unsaved: false,
            pick_windows: false,
            folder: String::new(),
            checked: None,
            checking: false,
            metal: None,
            service: Default::default(),
            service_simulated: false,
            tools: None,
            picks: BTreeMap::new(),
            day: Day::default(),
            close_asked: false,
            to,
            from,
            ask: Arc::new(Mutex::new(Ask { call: None, focused: true, tools: false })),
            ask_now: Arc::default(),
            ctx: egui::Context::default(),
        }
    }
}

/// The driver's folder: the chosen one, else the one this app came with, else empty (the scripts' own).
fn driver_folder(cfg: &Config) -> String {
    let chosen = cfg.install_dir.trim();
    if chosen.is_empty() { scripts::own_driver() } else { store::path_of(chosen).display().to_string() }
}

pub fn status_call(root: PathBuf, cfg: &Config) -> Call {
    Call { root, script: "status.sh", args: vec![], build_dir: driver_folder(cfg), folder: None, size: None }
}

impl Launcher {
    /// With the window: from now on the status is asked for again and again, every 2 seconds, or 10 when it isn't in front.
    pub fn watch(&mut self, ctx: &egui::Context) {
        super::quit_closes_the_window();
        self.first_look(ctx);
        if let Some(size) = super::window_size(&std::env::args().collect::<Vec<_>>()) {
            ctx.send_viewport_cmd(egui::ViewportCommand::InnerSize(size));
        }
        let Some(root) = self.mac.root.clone() else { return };
        let (ask, now, to, ctx) = (self.mac.ask.clone(), self.mac.ask_now.clone(), self.mac.to.clone(), ctx.clone());
        let service = scripts::service_call(root.clone(), &["status"]);
        let mut looked = None;
        thread::spawn(move || loop {
            let (call, focused, tools) = {
                let a = ask.lock().unwrap();
                (a.call.clone(), a.focused, a.tools)
            };
            if let Some(call) = call {
                let (code, text) = call.run();
                let status = scripts::read_status(code, &text);
                // Reading all of the driver takes a moment: only when it is another one.
                let driver = (status.build.clone(), checks::age(Path::new(&status.build)));
                if looked.as_ref() != Some(&driver) {
                    let _ = to.send(News::Metal(checks::metal(Path::new(&status.build))));
                    looked = Some(driver);
                }
                let (scode, stext) = service.run();
                let sent = to.send(News::Status(status))
                    .and_then(|_| to.send(News::Service(scripts::read_service_status(scode, &stext))))
                    .and_then(|_| to.send(News::Screens(scripts::screens(&root))));
                if tools {
                    let (code, text) = tools::call(root.clone(), &["list"]).run();
                    if code == 0 {
                        let _ = to.send(News::Tools(tools::read(&text)));
                    }
                }
                if sent.is_err() {
                    return;
                }
                ctx.request_repaint();
            }
            for _ in 0..if focused { 10 } else { 50 } {
                if now.swap(false, Ordering::Relaxed) {
                    break;
                }
                thread::sleep(Duration::from_millis(200));
            }
        });
    }

    /// What was kept, into the window.
    pub fn first_look(&mut self, ctx: &egui::Context) {
        self.mac.ctx = ctx.clone();
        self.app_path = self.cfg.mac.app.clone();
        self.mac.folder = self.cfg.install_dir.clone();
        self.ask_status();
        if self.mac.root.is_none() {
            self.message = NO_SCRIPTS.into();
        }
    }

    /// Asks for the status soon, of the driver that is chosen now.
    fn ask_status(&mut self) {
        self.mac.ask.lock().unwrap().call = self.mac.root.clone().map(|r| status_call(r, &self.cfg));
        self.mac.ask_now.store(true, Ordering::Relaxed);
    }

    /// At the start of every frame: what the threads have to say.
    pub fn look_after(&mut self) {
        let focused = self.mac.ctx.input(|i| i.focused);
        let left = std::mem::replace(&mut self.mac.ask.lock().unwrap().focused, focused) && !focused;
        if left {
            self.settle(); // Quit in the Dock and logging out end DriverKit without asking the window
        }
        let shown = self.tab == Tab::Compile;
        if std::mem::replace(&mut self.mac.ask.lock().unwrap().tools, shown) != shown && shown {
            self.mac.ask_now.store(true, Ordering::Relaxed);
        }
        while let Ok(n) = self.mac.from.try_recv() {
            match n {
                News::Status(s) => {
                    self.mac.stubborn &= s.running;
                    if self.mac.status.as_ref().is_some_and(|old| old.build != s.build) {
                        self.mac.checked = None;
                    }
                    self.mac.status = Some(s);
                    if self.mac.conf.as_ref() != Some(&store::read_conf(&store::conf_file())) {
                        self.mac.conf = None; // changed in an editor
                    }
                }
                News::Screens(s) => {
                    self.mac.screens_known = s.is_some();
                    self.mac.screens = s.unwrap_or_default();
                    if !self.mac.screens.iter().any(|s| Some(s.number) == self.mac.screen) {
                        self.mac.screen = None;
                        self.mac.ask_real = false;
                    }
                }
                News::Checked(c) => (self.mac.checking, self.mac.checked) = (false, Some(c)),
                News::Metal(m) => self.mac.metal = m,
                News::Service(s) => self.mac.service = s,
                News::Tools(t) => self.mac.tools = Some(t),
                News::Day(said) => self.day_says(said),
                News::Done(job, code, text) => self.done(job, code, &text),
            }
        }
        // Not under a slider that is being dragged.
        if self.mac.conf.is_none() && !self.mac.ctx.input(|i| i.pointer.any_down()) {
            let conf = store::read_conf(&store::conf_file());
            store::show(&mut self.cfg, &conf);
            self.saved_scale = self.cfg.render_scale;
            (self.mac.shown, self.mac.conf) = (store::shown(&self.cfg), Some(conf));
        }
        if !self.mac.picked && !self.running() && !self.mac.ask_real {
            self.mac.real = self.mac.status.as_ref().is_some_and(|s| s.connected) && self.mac.screens.iter().any(|s| s.is_sony());
        }
        if self.mac.real && self.mac.screen.is_none() {
            self.mac.screen = self.mac.screens.iter().find(|s| s.is_sony()).map(|s| s.number);
        }
        // The shared tile shows it.
        self.status.lock().unwrap().headset = self.mac.status.as_ref().is_some_and(|s| s.connected);
    }

    fn done(&mut self, job: Job, code: i32, said: &str) {
        self.mac.job = None;
        self.mac.ask_now.store(true, Ordering::Relaxed);
        self.mac.stubborn = job == Job::Stop && code == 1 && said.contains("--force");
        let text = store::short(&scripts::for_window(said));
        if (job, code) == (Job::PutBack, 0) {
            self.mode_is_back();
        }
        if (job, code) == (Job::Tools, 0) {
            self.mac.picks.clear();
        }
        self.message = match (job, code) {
            (Job::Stop, 1) if self.mac.stubborn => "It is still running. Wait, or end it by force: what it hasn't saved is lost then.".into(),
            (Job::Launch, 3) => format!("{text} {NO_DRIVER}").trim().into(),
            (Job::Launch, 4) if !said.contains("certain") => format!("{text} Stop it first."),
            (Job::Tools, 143) => "The download was stopped.".into(),
            _ if text.is_empty() && code != 0 => format!("It ended without saying why (code {code})."),
            _ => text,
        };
    }

    pub fn running(&self) -> bool {
        self.mac.status.as_ref().is_some_and(|s| s.running)
    }

    /// Nothing else is being done, and the scripts are there.
    pub fn free(&self) -> bool {
        self.mac.job.is_none() && self.mac.root.is_some() && !self.mac.day.running()
    }

    pub fn call(&self, script: &'static str, args: &[&str]) -> Option<Call> {
        Some(Call { script, args: args.iter().map(|a| a.to_string()).collect(), ..status_call(self.mac.root.clone()?, &self.cfg) })
    }

    /// Runs a script to its end, beside the window.
    pub fn run_script(&mut self, job: Job, call: Option<Call>) {
        if self.mac.day.running() {
            self.message = "Not while the headset day run is going on.".into();
            return;
        }
        let (Some(call), None) = (call, self.mac.job) else { return };
        self.mac.job = Some(job);
        self.message = match job {
            Job::Launch => "Starting the app...",
            Job::Stop => "Stopping the app...",
            Job::Logs => "Collecting the logs...",
            Job::PutBack => "Putting the screen's earlier mode back...",
            Job::ServiceStart => "Starting the service...",
            Job::ServiceStop => "Stopping the service...",
            Job::Tools => "Working on the tools...",
        }
        .into();
        let (to, ctx) = (self.mac.to.clone(), self.mac.ctx.clone());
        thread::spawn(move || {
            let (code, text) = call.run();
            let _ = to.send(News::Done(job, code, text));
            ctx.request_repaint();
        });
    }

    pub fn launch_app(&mut self) {
        self.settle();
        let app = store::path_of(&self.app_path);
        if super::tools::is_windows(&app) {
            self.message = format!("That is a Windows program: put it under \"{}\"", super::windows::LABEL);
            return;
        }
        if !app.is_absolute() {
            self.message = "Choose the app with its full path: Browse, or drop it on the window.".into();
            return;
        }
        let args = app_settings::split_args(&self.app_args);
        // One more word doesn't make one more argument: it went into a quotation that is still open.
        if app_settings::split_args(&format!("{} x", self.app_args)).len() == args.len() {
            self.message = "The arguments end inside a quotation mark, or with a backslash.".into();
            return;
        }
        let screen = self.mac.screen.map(|n| n.to_string());
        let how = match (self.mac.real, &screen) {
            (false, _) => vec!["--simulated"],
            (true, Some(n)) => vec!["--headset", "--display-id", n],
            (true, None) => {
                self.message = "The headset's screen isn't there any more.".into();
                return;
            }
        };
        let Some(mut call) = self.call("launch.sh", &how) else { return };
        // Through the service, when it runs: the app is a client of it, so the runtime is the service's build.
        if self.running_service() {
            if let Some(root) = self.mac.root.clone() {
                call.build_dir = scripts::service_build(&root).display().to_string();
            }
        }
        call.args.push(app.display().to_string());
        call.args.extend(args);
        // As on Linux: an app finds what lies beside it.
        call.folder = app.parent().map(Path::to_path_buf);
        call.size = app_settings::find(&self.cfg.apps, &store::full(&self.app_path)).map(|a| a.percent);
        self.mac.stubborn = false;
        self.run_script(Job::Launch, Some(call));
    }

    pub fn stop_launched(&mut self, force: bool) {
        let c = self.call("stop.sh", if force { &["--force", "--wait", "2"] } else { &[] });
        self.run_script(Job::Stop, c);
    }

    /// Whether monado-service runs, as macos/service.sh says.
    pub fn running_service(&self) -> bool {
        self.mac.service.running
    }

    /// Whether the service's build is there; its buttons work only then, and the reason shown has the build command.
    pub fn service_built(&self) -> bool {
        self.mac.root.as_ref().is_some_and(|r| scripts::service_built(r))
    }

    /// The settings a start gets: the headset's screen when it is there, so the service draws on it and waits for the
    /// headset's USB; else a window on this Mac with the simulated headset, as the Launcher tab's default is.
    /// And the sky's and the controller models' (WP-27, WP-29): both are monado-service's, and it reads these when it starts.
    fn service_settings(&self) -> Vec<String> {
        let mut v = self
            .chosen_screen()
            .or_else(|| self.mac.screens.iter().find(|s| s.is_sony()))
            .map_or_else(|| vec!["XRT_MACOS_WINDOWED=1".to_string(), "SIMULATED_ENABLE=1".to_string()], |s| vec![format!("XRT_MACOS_DISPLAY_ID={}", s.number)]);
        // The Headset Modes and the OpenXR settings, as launch.sh reads them for an app of its own.
        v.extend(super::store::shown(&self.cfg).into_iter().map(|(k, v)| format!("{k}={v}")));
        v.extend(
            self.cfg
                .env(Target::Monado)
                .into_iter()
                .filter(|(k, _)| super::store::SERVICE_ONLY.contains(&k.as_str()))
                .map(|(k, v)| format!("{k}={v}")),
        );
        v
    }

    /// macos/service.sh start: the service takes the headset and keeps it between apps.
    pub fn start_service(&mut self) {
        let Some(root) = self.mac.root.clone() else { return };
        let settings = self.service_settings();
        self.mac.service_simulated = settings.iter().any(|s| s == "SIMULATED_ENABLE=1");
        let mut args: Vec<&str> = vec!["start"];
        args.extend(settings.iter().map(String::as_str));
        self.run_script(Job::ServiceStart, Some(scripts::service_call(root, &args)));
    }

    /// macos/service.sh stop.
    pub fn stop_service(&mut self) {
        let Some(root) = self.mac.root.clone() else { return };
        self.mac.service_simulated = false;
        self.run_script(Job::ServiceStop, Some(scripts::service_call(root, &["stop"])));
    }

    pub fn collect_logs(&mut self) {
        let c = self.call("collect-logs.sh", &[]);
        self.run_script(Job::Logs, c);
    }

    /*
     * What was typed.
     */

    /// The arguments in the tab belong to `args_of`: into App Settings if it is there, else beside it. Before anything else can
    /// change the app.
    pub fn remember_arguments(&mut self) {
        let app = store::full(&self.args_of);
        if app.is_empty() {
            return;
        }
        if let Some(i) = app_settings::find(&self.cfg.apps, &app).map(|a| a.path.clone()).and_then(|p| self.cfg.apps.iter().position(|b| b.path == p)) {
            self.mac.unsaved |= self.cfg.mac.args.remove(&app).is_some() || self.cfg.apps[i].args != self.app_args;
            self.cfg.apps[i].args = self.app_args.clone();
        } else if self.app_args.trim().is_empty() {
            self.mac.unsaved |= self.cfg.mac.args.remove(&app).is_some();
        } else if self.cfg.mac.args.get(&app) != Some(&self.app_args) {
            self.cfg.mac.args.insert(app, self.app_args.clone());
            self.mac.unsaved = true;
        }
    }

    /// Another app in the App field, once it is all there: its own arguments. Ones typed before any app was chosen are for this one.
    pub fn arguments_of_the_app(&mut self) {
        if self.app_path == self.args_of {
            return;
        }
        let app = store::full(&self.app_path);
        let own = app_settings::find(&self.cfg.apps, &app).map(|a| a.args.clone()).or_else(|| self.cfg.mac.args.get(&app).cloned());
        if own.is_some() || !self.args_of.is_empty() {
            self.app_args = own.unwrap_or_default();
        }
        self.args_of = self.app_path.clone();
        if self.cfg.mac.app != self.app_path {
            self.cfg.mac.app = self.app_path.clone();
            self.mac.unsaved = true;
        }
        self.remember_arguments();
    }

    pub fn keep_typed(&mut self) {
        if !self.mac.unsaved {
            return;
        }
        self.mac.unsaved = false; // said once
        if let Err(e) = save_config(&self.cfg) {
            self.message = format!("What you typed couldn't be saved: {e}");
        }
    }

    /// Everything typed so far counts, also what is still being typed.
    fn settle(&mut self) {
        // While the App field has the keyboard, the arguments still are the app's before it.
        self.remember_arguments();
        self.arguments_of_the_app();
        self.use_folder();
        self.keep_typed();
    }

    /// The driver's folder as typed or picked, if it can be one.
    pub fn use_folder(&mut self) {
        if self.cfg.install_dir == self.mac.folder {
            return;
        }
        if self.cfg.install_dir.trim().is_empty() || store::path_of(&self.cfg.install_dir).is_absolute() {
            self.mac.folder = self.cfg.install_dir.clone();
            self.mac.unsaved = true;
            self.ask_status();
        } else {
            self.cfg.install_dir = self.mac.folder.clone();
            self.message = "The driver's folder needs its full path.".into();
        }
    }

    /// Settings changed in the window, into macos.conf: only those, so that a change made in an editor stays.
    pub fn write_conf(&mut self) -> Result<(), String> {
        let now = store::shown(&self.cfg);
        let changed: Vec<_> = now.into_iter().filter(|v| !self.mac.shown.contains(v)).collect();
        self.put_in_conf(&changed)
    }

    fn put_in_conf(&mut self, values: &[(String, String)]) -> Result<(), String> {
        let file = store::conf_file();
        self.mac.conf = None; // what is in the file then is shown
        self.mac.shown = store::shown(&self.cfg); // tried once, not at every frame
        values.iter().try_for_each(|(k, v)| store::write_conf(&file, k, v)).map_err(|e| store::short(&format!("{}: {e}", file.display())))
    }

    /// Settings have no Save button here: a change counts from the next launch.
    pub fn keep_settings(&mut self) {
        if self.mac.conf.is_some() && store::shown(&self.cfg) != self.mac.shown {
            let done = self.write_conf();
            self.said_saved(done);
        }
    }

    pub fn restore_defaults(&mut self) {
        let done = self.put_in_conf(&store::NORMAL.map(|(k, v)| (k.to_string(), v.to_string())));
        self.said_saved(done);
    }

    fn said_saved(&mut self, done: Result<(), String>) {
        self.message = match done {
            Ok(()) => "Saved. It counts from the next app you launch.".into(),
            Err(e) => format!("Couldn't save: {e}"),
        };
    }

    /// The window was asked to close, also by Quit in the menu: DriverKit ends with it, an app that was launched goes on.
    pub fn closing(&mut self, _tray_shown: bool) -> bool {
        self.settle();
        if self.day_ends_first() {
            return false;
        }
        if let Some(d) = self.app_settings.as_mut().filter(|d| d.changed() && !self.mac.close_asked) {
            d.note = Some(("Not saved yet: Save, or close the window again to leave it.".into(), true));
            self.mac.close_asked = true;
            return false;
        }
        self.quit = true;
        true
    }

    /// The real headset hasn't been tried with this driver on a Mac: it is asked for every time.
    pub fn real_prompt(&mut self, ctx: &egui::Context) {
        self.day_prompt(ctx);
        if !self.mac.ask_real {
            return;
        }
        egui::Window::new("Launch on the PS VR2?").collapsible(false).resizable(false).anchor(egui::Align2::CENTER_CENTER, egui::vec2(0.0, 0.0)).show(ctx, |ui| {
            ui.set_max_width(440.0);
            ui.label("This hasn't been tried with a headset on a Mac yet. The driver opens the headset and sends it the commands that it sends on Linux.");
            let Some(screen) = self.chosen_screen().cloned() else { return };
            ui.label(format!("The picture covers all of this screen. {}.", screen.name()));
            ui.label(self.what_is_set(&screen));
            if !screen.is_sony() {
                ui.label(egui::RichText::new("This doesn't look like the headset. If it is a monitor that you work on, cancel.").color(theme::FAULT));
            }
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                if ui.add(theme::primary("Launch")).clicked() {
                    self.mac.ask_real = false;
                    self.launch_app();
                }
                if ui.button("Cancel").clicked() {
                    self.mac.ask_real = false;
                }
            });
        });
    }

    /*
     * Asked for by shared code that a Mac never gets to: its buttons are greyed out (grey.rs).
     */

    pub fn start_steamvr_with(&mut self, _extra: &[(&str, &str)]) {}

    pub fn find_registrable_plugin(&self) -> Option<PathBuf> {
        None
    }

    /// There is no icon in the menu bar.
    pub fn tray_text(&self) -> &str {
        ""
    }

    pub fn open(&mut self, what: &Path) {
        if !process::Command::new("/usr/bin/open").arg(what).status().is_ok_and(|s| s.success()) {
            self.message = format!("{} couldn't be opened.", what.display());
        }
    }

    pub fn check_driver(&mut self) {
        let Some(status) = self.mac.status.clone() else { return };
        self.mac.checking = true;
        let (to, ctx) = (self.mac.to.clone(), self.mac.ctx.clone());
        thread::spawn(move || {
            let _ = to.send(News::Checked(super::checks::driver(&status)));
            ctx.request_repaint();
        });
    }
}
