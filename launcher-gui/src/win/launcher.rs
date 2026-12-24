// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! monado-service and OpenXR apps on Windows. What differs from Linux: monado-service has no Ctrl+C signal, it ends properly
//! when its stdin is closed (older ones: on a key in their console); the active OpenXR runtime is the whole PC's and only an
//! administrator can change it, so DriverKit only shows it and gives its own apps XR_RUNTIME_JSON.

use super::{active_openxr_runtime, checks, files, first_file, package, press_key, processes_of, quiet, service_listens, shell, stamp, texts, tray};
use crate::{background, controllers_warning, copy_row, theme, Config, Launcher, Tab, Target};
use eframe::egui;
use std::fs;
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::os::windows::io::{AsHandle, AsRawHandle, OwnedHandle};
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};
use windows_sys::Win32::Foundation::{CloseHandle, WAIT_OBJECT_0};
use windows_sys::Win32::System::Threading::{OpenProcess, TerminateProcess, WaitForSingleObject, CREATE_NEW_PROCESS_GROUP, PROCESS_SYNCHRONIZE, PROCESS_TERMINATE};

/// How long monado-service may take to end: closing the headset, then each controller's own time.
const ENDS_WITHIN: Duration = Duration::from_secs(30);
/// How long it may take to listen, once started.
const LISTENS_WITHIN: Duration = Duration::from_secs(60);

/// monado-service's stdin, which ends it when it's closed: by us, or by Windows when DriverKit is gone, however that
/// happened. So it never goes on alone with the headset in use.
pub struct Lifeline(Arc<Mutex<Option<ChildStdin>>>);

/// The service that runs, for the end of the session (end_with_windows): its lifeline, and itself to wait for.
static RUNS: Mutex<Option<(Arc<Mutex<Option<ChildStdin>>>, OwnedHandle)>> = Mutex::new(None);

impl Lifeline {
    fn of(c: &mut Child) -> Lifeline {
        let line = Arc::new(Mutex::new(c.stdin.take()));
        *RUNS.lock().unwrap() = c.as_handle().try_clone_to_owned().ok().map(|p| (line.clone(), p));
        Lifeline(line)
    }

    fn cut(&self) {
        self.0.lock().unwrap().take();
    }
}

impl Drop for Lifeline {
    fn drop(&mut self) {
        self.cut();
    }
}

fn wait_for_end(process: &OwnedHandle, time: Duration) -> bool {
    // SAFETY: an open handle.
    unsafe { WaitForSingleObject(process.as_raw_handle(), time.as_millis() as u32) == WAIT_OBJECT_0 }
}

/// Whether a service of ours runs, for Windows' question whether the session may end.
pub fn service_runs() -> bool {
    RUNS.lock().unwrap().as_ref().is_some_and(|(_, p)| !wait_for_end(p, Duration::ZERO))
}

/// The user logs off, or the PC is turned off: ends the service properly, and waits for it.
pub fn end_with_windows() {
    let runs = RUNS.lock().unwrap().take();
    if let Some((line, process)) = runs {
        line.lock().unwrap().take();
        wait_for_end(&process, ENDS_WITHIN);
    }
}

/// The log of the service started here, read as it grows: a service that couldn't set up the headset doesn't end, it waits
/// for somebody who tries again, and looks as if it ran.
struct Watch {
    log: PathBuf,
    at: u64,
    /// The last error that says something.
    error: String,
    /// Why nothing can be shown.
    trouble: Option<String>,
    looked: Instant,
}

/// The line that says so (ipc_server_process.c), and those before it that only repeat that something failed.
const NO_SYSTEM: &str = "xrt_instance_create_system failed";
const NO_REASON: [&str; 1] = ["Failed to init compositor"];

impl Watch {
    fn new(log: &Path) -> Watch {
        Watch { log: log.into(), at: 0, error: String::new(), trouble: None, looked: Instant::now() }
    }

    fn look(&mut self) {
        let mut new = vec![];
        let read = fs::File::open(&self.log).and_then(|mut f| f.seek(SeekFrom::Start(self.at)).and_then(|_| f.take(1 << 20).read_to_end(&mut new)));
        let Some(end) = read.ok().and_then(|_| new.iter().rposition(|b| *b == b'\n')) else { return };
        self.at += end as u64 + 1;
        for line in String::from_utf8_lossy(&new[..end]).lines() {
            let Some((_, said)) = line.split_once("ERROR [").and_then(|(_, l)| l.split_once("] ")) else { continue };
            if said.contains(NO_SYSTEM) {
                let why = if self.error.is_empty() { said } else { &self.error };
                self.trouble = Some(texts::no_picture(why));
            } else if !NO_REASON.iter().any(|n| said.contains(n)) {
                self.error = said.trim().into();
            }
        }
    }
}

/// The Driver tab's work (installing, updating, ...): on its own thread, seen from the window. Its log is install.log beside
/// the settings.
#[derive(Clone, Default)]
pub struct Task(Arc<Mutex<Work>>);

#[derive(Default)]
pub struct Work {
    pub running: bool,
    /// What it does, for the bar and the tray.
    pub what: &'static str,
    pub done: usize,
    pub total: usize,
    pub lines: Vec<String>,
    pub result: Option<Result<String, String>>,
    /// It changes the driver's files: nothing is started meanwhile, and DriverKit doesn't quit.
    files: bool,
    /// It may have changed which driver is in use, or this program: the window looks once.
    changed: bool,
    log: Option<fs::File>,
}

impl Task {
    pub fn see<R>(&self, f: impl FnOnce(&Work) -> R) -> R {
        f(&self.0.lock().unwrap())
    }

    pub fn say(&self, line: &str) {
        let mut w = self.0.lock().unwrap();
        if let Some(f) = &mut w.log {
            let _ = writeln!(f, "{line}");
        }
        w.lines.push(line.into());
        let n = w.lines.len();
        if n > 400 {
            w.lines.drain(0..n - 400);
        }
    }

    pub fn count(&self, done: usize, total: usize) {
        let mut w = self.0.lock().unwrap();
        (w.done, w.total) = (done, total);
    }

    /// Whether the driver's files are being changed now.
    pub fn changes_files(&self) -> bool {
        self.see(|w| w.running && w.files)
    }

    /// Runs @p work, unless something still does. @p files: it changes the driver's.
    pub fn start(&self, what: &'static str, files: bool, work: impl FnOnce(&Task) -> Result<String, String> + Send + 'static) {
        {
            let mut w = self.0.lock().unwrap();
            if w.running {
                return;
            }
            let file = crate::config_dir().join("install.log");
            let _ = fs::create_dir_all(crate::config_dir());
            *w = Work { running: true, what, files, log: fs::File::create(file).ok(), ..Default::default() };
        }
        let me = self.clone();
        thread::spawn(move || {
            me.say(&format!("{what} ({})", stamp()));
            let r = work(&me);
            match &r {
                Ok(t) => me.say(t),
                Err(e) => me.say(&format!("ERROR: {e}")),
            }
            let mut w = me.0.lock().unwrap();
            (w.running, w.changed, w.log, w.result) = (false, true, None, Some(r));
        });
    }

    fn take_changed(&self) -> bool {
        std::mem::take(&mut self.0.lock().unwrap().changed)
    }
}

/// What Launcher has on Windows only.
#[derive(Default)]
pub struct State {
    pub task: Task,
    /// The package in the install location, read again after a change.
    pub installed: Option<(PathBuf, Option<package::Package>)>,
    /// What Check for Updates found.
    pub release: Arc<Mutex<Option<Result<package::Release, String>>>>,
    /// The checks, and whether they're running.
    pub checks: Arc<Mutex<(bool, Option<Vec<checks::Check>>)>>,
    /// Uninstall was pressed: asked once more.
    pub uninstall_asked: bool,
    /// The install folder of the last uninstall: this app goes from it when it ends.
    pub removed: Option<PathBuf>,
    /// This program as it was at the start, to know when it was replaced.
    app_hash: Option<String>,
    looked_after: bool,
    /// Launch app: on its way (waiting for monado-service), and what came of it.
    launching: Arc<Mutex<(bool, Option<Result<(Child, String), String>>)>>,
    /// monado-services that were asked to end and didn't.
    stuck: Arc<Mutex<Vec<u32>>>,
    /// What the service started here says of itself.
    watch: Option<Watch>,
    /// The PC's active OpenXR runtime, looked at every few seconds.
    runtime: Option<(Instant, Option<PathBuf>)>,
}

impl Config {
    /// An installed driver (build-driver.ps1 -Install), or a build folder.
    pub fn manifest(&self) -> PathBuf {
        first_file(Path::new(&self.monado_build), &["openxr_monado.json", "openxr_monado-dev.json", r"bin\openxr_monado.json"])
    }

    fn service_program(&self) -> PathBuf {
        first_file(Path::new(&self.monado_build), &[r"bin\monado-service.exe", r"src\xrt\targets\service\monado-service.exe"])
    }
}

impl Launcher {
    /// With every frame, and twice a second without a window: what threads have finished.
    pub fn look_after(&mut self) {
        super::icon::keep_on_window();
        // From Installed apps: asked about on the Driver tab, as its own button does.
        if tray::ASKED_TO_UNINSTALL.swap(false, Ordering::SeqCst) {
            self.tab = Tab::Compile;
            if let Some(dir) = shell::installed_in() {
                self.cfg.install_dir = dir;
                self.win.installed = None;
            }
            self.win.uninstall_asked = true;
        }
        self.app_launched();
        if !std::mem::replace(&mut self.win.looked_after, true) {
            // What a crash left half done, before anything of it is used.
            for dir in package::own().into_iter().chain([PathBuf::from(self.cfg.install_dir.trim())]) {
                if let Some(said) = files::recover(&dir) {
                    self.message = said;
                }
            }
            if let Some(said) = package::DAMAGED.lock().unwrap().take() {
                self.message = said;
            }
            self.win.app_hash = std::env::current_exe().ok().and_then(|e| package::hash_of(&e).ok());
        }
        if self.win.task.take_changed() {
            self.win.installed = None;
            package::use_installed(&mut self.cfg);
            self.reg_cache = None;
            self.win.checks.lock().unwrap().1 = None;
            // This program has a newer one in its place: asked about, as after a compile on Linux.
            // Only if all went well: else it's the old one still, or not to be trusted.
            let result = self.win.task.see(|w| w.result.clone());
            let me = std::env::current_exe().ok().filter(|e| e.file_name().is_some_and(|n| n.eq_ignore_ascii_case(package::APP)) && matches!(result, Some(Ok(_))));
            self.reload_ask = me.filter(|e| package::hash_of(e).is_ok_and(|h| Some(h) != self.win.app_hash));
            if let Some(r) = result {
                self.message = r.unwrap_or_else(|e| e);
            }
        }
    }

    /// The service runs, but can't show anything in the headset: why.
    pub fn no_picture(&mut self) -> Option<String> {
        if self.service.is_none() {
            self.win.watch = None;
        }
        let w = self.win.watch.as_mut()?;
        if w.trouble.is_none() && w.looked.elapsed() > Duration::from_millis(500) {
            w.looked = Instant::now();
            w.look();
        }
        w.trouble.clone()
    }

    /// Quitting has to wait: the driver's files are being changed. Said in the window.
    pub fn quit_waits(&mut self) -> bool {
        let waits = self.win.task.changes_files();
        if waits {
            self.quit = false;
            self.message = format!("{}: DriverKit can be closed when that's done.", self.win.task.see(|w| w.what));
        }
        waits
    }

    /// The window was asked to close, and DriverKit would end with it: not now.
    pub fn close_waits(&mut self, ctx: &egui::Context) -> bool {
        let waits = ctx.input(|i| i.viewport().close_requested()) && (self.quit || !self.cfg.keep_running) && self.quit_waits();
        if waits {
            ctx.send_viewport_cmd(egui::ViewportCommand::CancelClose);
        }
        waits
    }

    pub fn tray_text(&self) -> &'static str {
        let st = self.status.lock().unwrap();
        self.win.task.see(|w| if w.running { w.what } else { background::summary(st.steamvr, st.service, false) })
    }

    /*
     * SteamVR, through the kit's scripts (windows/driverkit-app.md says what they get).
     */

    fn plugin(&self) -> PathBuf {
        Path::new(&self.cfg.monado_build).join("steamvr-monado-psvr2")
    }

    fn script(&self, name: &str) -> PathBuf {
        Path::new(&self.cfg.test_kit).join(name)
    }

    /// Why SteamVR can't be started with our driver from here; None: it can.
    pub fn no_steamvr(&self) -> Option<&'static str> {
        if crate::container_problems(&self.plugin()).is_err() {
            Some(texts::NO_STEAMVR)
        } else if !self.script("launch-steamvr.ps1").is_file() || !self.script(r"tools\stop-steamvr.ps1").is_file() {
            Some("The scripts that start and stop SteamVR are missing: repair the driver (Driver tab).")
        } else {
            None
        }
    }

    pub fn find_registrable_plugin(&self) -> Option<PathBuf> {
        Some(self.plugin()).filter(|p| crate::container_problems(p).is_ok())
    }

    pub fn start_steamvr_with(&mut self, extra_env: &[(&str, &str)]) {
        if let Some(why) = self.no_steamvr() {
            self.message = why.into();
            return;
        }
        if self.status.lock().unwrap().service {
            self.message = "Stop Monado OpenXR first: it holds the headset.".into();
            return;
        }
        if self.quit_waits() {
            self.message = "The driver is being installed: start SteamVR when that's done.".into();
            return;
        }
        let script = self.script("launch-steamvr.ps1");
        let log = self.logs_dir().join(format!("launcher-steamvr-{}.log", stamp()));
        let Ok(f) = fs::File::create(&log) else {
            self.message = format!("Can't write {}", log.display());
            return;
        };
        let mut cmd = powershell(&script);
        cmd.envs(self.cfg.env(Target::SteamVR)).env("MONADO_BUILD", &self.cfg.monado_build).envs(extra_env.iter().copied());
        for (key, folder) in [("STEAM_ROOT", &self.cfg.steam_root), ("STEAMVR_DIR", &self.cfg.steamvr_dir)] {
            if !folder.is_empty() {
                cmd.env(key, folder);
            }
        }
        if let Ok(f2) = f.try_clone() {
            cmd.stderr(f2);
        }
        match cmd.stdout(f).spawn() {
            Ok(c) => {
                self.steamvr = Some(c);
                self.message = format!("SteamVR starting (log {})", log.display());
            }
            Err(e) => self.message = format!("Couldn't start {}: {e}", script.display()),
        }
    }

    /// The script that started it notices that SteamVR has ended, and cleans up.
    pub fn stop_steamvr(&mut self) {
        let script = self.script(r"tools\stop-steamvr.ps1");
        thread::spawn(move || powershell(&script).stdout(Stdio::null()).stderr(Stdio::null()).status());
        self.message = "Stopping SteamVR...".into();
    }

    pub fn set_custom_play_area_legacy(&mut self, steamvr_running: bool) {
        if !steamvr_running {
            self.start_steamvr_with(&[("ROOM_SETUP", "1")]);
            if self.steamvr.is_some() {
                self.message = "SteamVR starting; Room Setup opens once it is up.".into();
            }
            return;
        }
        let tool = self.script(r"tools\vrlaunch.exe");
        self.message = match quiet(Command::new(&tool).arg("openvr.tool.steamvr_room_setup")).stdin(Stdio::null()).spawn() {
            Ok(_) => "Opening Room Setup in SteamVR...".into(),
            Err(e) => format!("Couldn't run {} ({e}); open Room Setup from SteamVR.", tool.display()),
        };
    }

    /*
     * monado-service and OpenXR apps.
     */

    pub fn start_service(&mut self) -> bool {
        let status = self.status.lock().unwrap().clone();
        if status.steamvr {
            self.message = "Stop SteamVR first: it holds the headset.".into();
            return false;
        }
        if self.service.is_some() || status.service {
            return true;
        }
        if self.win.task.changes_files() {
            self.message = "The driver is being installed: start Monado OpenXR when that's done.".into();
            return false;
        }
        let bin = self.cfg.service_program();
        if !bin.is_file() {
            self.message = format!("No monado-service in {}: install the driver first (Driver tab), or set the Driver folder in Settings.", self.cfg.monado_build);
            return false;
        }
        let log = self.logs_dir().join(format!("monado-{}.log", stamp()));
        let Ok(f) = fs::File::create(&log) else {
            self.message = format!("Can't write {}", log.display());
            return false;
        };
        let mut cmd = Command::new(&bin);
        // The same log lines as on Linux (start_service in main.rs). A setting of the same name still wins.
        cmd.envs(["XRT_LOG", "PSVR2_LOG", "CONSTELLATION_TRACKER_LOG"].map(|k| (k, "info")));
        // With it the service wouldn't look for a key, and couldn't be asked to end.
        cmd.env_remove("XRT_NO_STDIN");
        cmd.envs(self.cfg.env(Target::Monado)).stdin(Stdio::piped());
        if let Ok(f2) = f.try_clone() {
            cmd.stderr(f2);
        }
        cmd.stdout(f);
        if let Some(dir) = bin.parent() {
            cmd.current_dir(dir);
        }
        // A console that isn't shown, for the key that ends a driver from before 2026-12-25, which doesn't look at stdin.
        match quiet(&mut cmd).spawn() {
            Ok(mut c) => {
                let line = Lifeline::of(&mut c);
                self.service = Some((c, line));
                self.win.watch = Some(Watch::new(&log));
                self.message = format!("monado-service starting (log {})", log.display());
                let hands = self.cfg.settings.iter().any(|s| s.key == "PSVR2_HAND_TRACKING" && s.target == Target::Monado && s.enabled);
                if let Some(w) = controllers_warning(status.left, status.right).filter(|_| !hands) {
                    self.message = format!("{w} {}", self.message);
                }
                if hands && package::mercury_missing() {
                    self.win.task.start("Getting the hand tracking models", false, package::get_mercury);
                    self.message = "Hand tracking needs two more models, which are downloaded now (Driver tab): it works from the next start of Monado OpenXR.".into();
                }
                true
            }
            Err(e) => {
                self.message = format!("Couldn't start {}: {e}", bin.display());
                false
            }
        }
    }

    /// Asks it to end, and says so when it doesn't: ended by force it leaves the headset and the controllers on, so that's
    /// the user's choice (stuck_service). Only the one started here, or one of this same driver that a DriverKit before this
    /// one left; another's is left alone.
    pub fn stop_service(&mut self) {
        let (mut ours, line) = self.service.take().map_or((None, None), |(c, l)| (Some(c), Some(l)));
        let program = self.cfg.service_program();
        let pids = ours.as_ref().map_or_else(|| processes_of(&program), |c| vec![c.id()]);
        if pids.is_empty() {
            self.message = "The monado-service that runs isn't this driver's: end it where it was started.".into();
            return;
        }
        let stuck = self.win.stuck.clone();
        stuck.lock().unwrap().clear();
        thread::spawn(move || {
            drop(line);
            let (end, mut key) = (Instant::now() + ENDS_WITHIN, false);
            loop {
                let left = match &mut ours {
                    Some(c) => if let Ok(None) = c.try_wait() { vec![c.id()] } else { vec![] },
                    None => running(&program, &pids),
                };
                if left.is_empty() {
                    return;
                }
                // One that isn't ours, or an older driver's, waits for a key.
                if !key && (ours.is_none() || end - Instant::now() < ENDS_WITHIN - Duration::from_secs(2)) {
                    key = true;
                    left.iter().for_each(|pid| {
                        press_key(*pid);
                    });
                }
                if Instant::now() >= end {
                    *stuck.lock().unwrap() = left;
                    return;
                }
                thread::sleep(Duration::from_millis(100));
            }
        });
        self.message = "Stopping monado-service...".into();
    }

    /// Under the buttons: a monado-service that didn't end.
    pub fn stuck_service(&mut self, ui: &mut egui::Ui, service_runs: bool) {
        let pids = self.win.stuck.lock().unwrap().clone();
        if pids.is_empty() {
            return;
        }
        if !service_runs {
            self.win.stuck.lock().unwrap().clear(); // it ended after all
            return;
        }
        ui.horizontal(|ui| {
            ui.colored_label(theme::FAULT, format!("monado-service didn't end within {} s.", ENDS_WITHIN.as_secs()));
            if ui.button("End it by force").on_hover_text("The headset's display and the controllers can stay on: unplug the headset, and hold PS on each controller.").clicked() {
                for pid in running(&self.cfg.service_program(), &pids) {
                    end_by_force(pid);
                }
                self.win.stuck.lock().unwrap().clear();
                self.message = "monado-service was ended by force.".into();
            }
        });
    }

    pub fn launch_app(&mut self) {
        let path = self.app_path.trim().to_string();
        if path.is_empty() || !Path::new(&path).exists() {
            self.message = "Pick an app first.".into();
            return;
        }
        if let Err(e) = crate::app_settings::check_app(Path::new(&path)) {
            self.message = e;
            return;
        }
        if self.win.launching.lock().unwrap().0 || !self.start_service() {
            return;
        }
        if let Some(why) = self.no_picture() {
            self.message = format!("The app wasn't started. {why}");
            return;
        }
        *self.win.launching.lock().unwrap() = (true, None);
        let (state, args, manifest) = (self.win.launching.clone(), self.app_args.trim().to_string(), self.cfg.manifest());
        let pid = self.service.as_ref().map(|(c, _)| c.id());
        let program = self.cfg.service_program();
        self.message = format!("Waiting for monado-service, then {path}");
        thread::spawn(move || {
            // Not one that ended again at once.
            let r = if wait_for_service(&|| pid.is_none_or(|p| !running(&program, &[p]).is_empty())) {
                start_app(&path, &args, &manifest).map(|c| (c, path.clone())).map_err(|e| format!("Couldn't start {path}: {e}"))
            } else {
                Err("monado-service didn't come up (see its log).".into())
            };
            *state.lock().unwrap() = (false, Some(r));
        });
    }

    /// Launch app's result, looked at with every frame.
    pub fn app_launched(&mut self) {
        match self.win.launching.lock().unwrap().1.take() {
            Some(Ok((c, path))) => {
                self.app = Some(c);
                self.message = format!("Running {path}");
            }
            Some(Err(e)) => self.message = e,
            None => {}
        }
    }

    pub fn app_launching(&self) -> bool {
        self.win.launching.lock().unwrap().0
    }

    /// How apps started elsewhere reach Monado.
    pub fn apps_from_elsewhere(&mut self, ui: &mut egui::Ui) {
        if self.win.runtime.as_ref().is_none_or(|(t, _)| t.elapsed() > Duration::from_secs(5)) {
            self.win.runtime = Some((Instant::now(), active_openxr_runtime()));
        }
        let active = self.win.runtime.as_ref().and_then(|(_, r)| r.clone());
        let manifest = self.cfg.manifest();
        theme::note(ui, &match &active {
            Some(r) if *r == manifest => "OpenXR apps started elsewhere, from Steam too, use Monado: it's this PC's OpenXR runtime.".to_string(),
            Some(r) => format!("OpenXR apps started elsewhere, from Steam too, use this PC's OpenXR runtime, which isn't Monado: {}", r.display()),
            None => "This PC has no active OpenXR runtime: apps started elsewhere find none.".to_string(),
        });
        theme::note(ui, "To start one on Monado yourself (monado-service must be running), first enter this in the same PowerShell window:");
        copy_row(ui, &if manifest.is_file() { powershell_env("XR_RUNTIME_JSON", &manifest.display().to_string()) } else { String::new() });
    }
}

fn powershell(script: &Path) -> Command {
    let mut cmd = Command::new("powershell.exe");
    cmd.args(["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File"]).arg(script).stdin(Stdio::null());
    quiet(&mut cmd);
    cmd
}

/// As on Linux (main.rs), but the driver for Windows has no monado-ctl yet.
pub fn send_render_scale(ctl: &Path, percent: u32, tries: u32) -> Result<(), String> {
    let restart = "Restart Monado to use the new render size";
    if !ctl.exists() {
        return Err(format!("{restart}: on Windows it can't be changed yet while Monado runs."));
    }
    for n in 1..=tries {
        let out = quiet(Command::new(ctl).args(["--render-scale", &percent.to_string()])).stdin(Stdio::null()).output().map_err(|e| format!("{restart} ({e})."))?;
        if out.status.success() {
            return Ok(());
        }
        // 1: it answered. Else: not reached, it may still be starting.
        if out.status.code() == Some(1) {
            break;
        }
        if n < tries {
            thread::sleep(Duration::from_millis(500));
        }
    }
    Err(format!("{restart}."))
}

/// DriverKit ends: its monado-service with it (its lifeline goes with the field), and what it had to leave in the install
/// folder because it runs from there. Not in the middle of changing files.
impl Drop for Launcher {
    fn drop(&mut self) {
        let end = Instant::now() + Duration::from_secs(120);
        while self.win.task.changes_files() && Instant::now() < end {
            thread::sleep(Duration::from_millis(100));
        }
        let service = self.service.take();
        if let Some((mut c, line)) = service {
            line.cut();
            let t0 = Instant::now();
            while matches!(c.try_wait(), Ok(None)) && t0.elapsed() < Duration::from_secs(2) {
                thread::sleep(Duration::from_millis(50));
            }
            if let Ok(None) = c.try_wait() {
                press_key(c.id()); // an older driver's
            }
        }
        for dir in self.win.removed.take().into_iter().chain(package::own()) {
            package::clean_after_us(&dir);
        }
    }
}

/// A line that sets this in a PowerShell window.
pub fn powershell_env(key: &str, value: &str) -> String {
    format!("$env:{key} = '{}'", value.replace('\'', "''"))
}

/// Which of these still run (and are still that program, not one that got the number since).
fn running(program: &Path, pids: &[u32]) -> Vec<u32> {
    let now = processes_of(program);
    pids.iter().filter(|p| now.contains(p)).copied().collect()
}

fn end_by_force(pid: u32) {
    // SAFETY: the handle is checked and closed.
    unsafe {
        let p = OpenProcess(PROCESS_TERMINATE, 0, pid);
        if !p.is_null() {
            TerminateProcess(p, 1);
            CloseHandle(p);
        }
    }
}

/// Until it listens. False: it ended, or takes too long.
fn wait_for_service(runs: &dyn Fn() -> bool) -> bool {
    let t0 = Instant::now();
    while !service_listens() {
        if t0.elapsed() > LISTENS_WITHIN || !runs() {
            return false;
        }
        thread::sleep(Duration::from_millis(200));
    }
    true
}

/// @p args as typed: a Windows program splits them itself. In a group of its own, for Stop app.
fn start_app(path: &str, args: &str, manifest: &Path) -> std::io::Result<Child> {
    let mut cmd = Command::new(path);
    if !args.is_empty() {
        cmd.raw_arg(args);
    }
    if let Some(dir) = Path::new(path).parent() {
        cmd.current_dir(dir);
    }
    cmd.env("XR_RUNTIME_JSON", manifest).creation_flags(CREATE_NEW_PROCESS_GROUP).spawn()
}

const AFTER: &str = "--after";

/// Starts @p app in this DriverKit's place: it waits until this one has ended (after_the_other).
pub fn start_after(app: &Path) -> std::io::Result<()> {
    Command::new(app).args([AFTER, &std::process::id().to_string()]).spawn().map(|_| ())
}

/// main: started by a DriverKit that is ending, waits for that.
pub fn after_the_other(args: &[String]) {
    let Some(pid) = args.iter().position(|a| a == AFTER).and_then(|i| args.get(i + 1)?.parse().ok()) else { return };
    // SAFETY: the handle is checked and closed.
    unsafe {
        let p = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
        if !p.is_null() {
            WaitForSingleObject(p, 15_000);
            CloseHandle(p);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn folder(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("dk-win-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn render_size_to_the_running_monado() {
        let dir = folder("scale");
        let ctl = |name: &str, body: &str| {
            let p = dir.join(name).with_extension("cmd");
            fs::write(&p, format!("@echo off\r\n{body}\r\n")).unwrap();
            p
        };
        let got = dir.join("got");
        assert_eq!(send_render_scale(&ctl("ok", &format!("echo %*>\"{}\"", got.display())), 70, 1), Ok(()));
        assert_eq!(fs::read_to_string(&got).unwrap().trim(), "--render-scale 70");
        assert_eq!(send_render_scale(&ctl("refused", "exit 1"), 70, 3).unwrap_err(), "Restart Monado to use the new render size.");
        assert!(send_render_scale(&ctl("never", "exit 255"), 70, 2).is_err());
        assert!(send_render_scale(&dir.join("monado-ctl.exe"), 70, 20).unwrap_err().contains("on Windows it can't be changed yet"));
        let _ = fs::remove_dir_all(&dir);
    }

    /// Start and Stop SteamVR with stand-ins for the kit's scripts: what they get, and that nothing starts without them.
    #[test]
    fn steamvr_through_the_scripts() {
        let _turn = crate::win::tests::PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let d = folder("steamvr kit");
        let before = std::env::var("LOCALAPPDATA").ok();
        std::env::set_var("LOCALAPPDATA", d.join("local"));
        let mut l = Launcher::new(background::Wake::default());
        (l.cfg.monado_build, l.cfg.test_kit, l.cfg.steam_root) = (d.display().to_string(), d.join("kit").display().to_string(), r"C:\my steam".into());
        assert_eq!(l.no_steamvr(), Some(texts::NO_STEAMVR));
        l.start_steamvr_with(&[]);
        assert!(l.steamvr.is_none());
        fs::create_dir_all(l.plugin().join(r"bin\win64")).unwrap();
        fs::write(l.plugin().join(r"bin\win64\driver_monado_psvr2.dll"), "").unwrap();
        assert!(l.no_steamvr().unwrap().contains("scripts"));
        fs::create_dir_all(d.join(r"kit\tools")).unwrap();
        fs::write(d.join(r"kit\launch-steamvr.ps1"), "\"$env:MONADO_BUILD|$env:STEAM_ROOT|$env:ROOM_SETUP|$env:PSVR2_REFRESH_HZ|$env:PLAY_AREA\"\r\n$end = (Get-Date).AddSeconds(30)\r\nwhile (-not (Test-Path \"$PSScriptRoot\\stopped\") -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 50 }\r\n'cleaned up'\r\n").unwrap();
        fs::write(d.join(r"kit\tools\stop-steamvr.ps1"), "Set-Content \"$PSScriptRoot\\..\\stopped\" 1\r\n").unwrap();
        assert_eq!(l.no_steamvr(), None);
        l.status.lock().unwrap().service = false;
        l.start_steamvr_with(&[("ROOM_SETUP", "1")]);
        assert!(l.steamvr.is_some(), "{}", l.message);
        l.stop_steamvr();
        let t0 = Instant::now();
        while l.steamvr.is_some() {
            assert!(t0.elapsed() < Duration::from_secs(40));
            thread::sleep(Duration::from_millis(50));
            l.reap();
        }
        let log = fs::read_dir(l.logs_dir()).unwrap().flatten().next().unwrap();
        let text = fs::read_to_string(log.path()).unwrap();
        assert!(log.file_name().to_string_lossy().starts_with("launcher-steamvr-"));
        assert!(text.contains(&format!(r"{}|C:\my steam|1|89.91|2", d.display())) && text.contains("cleaned up"), "{text}");
        match before {
            Some(v) => std::env::set_var("LOCALAPPDATA", v),
            None => std::env::remove_var("LOCALAPPDATA"),
        }
        let _ = fs::remove_dir_all(&d);
    }

    /// Both an installed driver and a build folder, the installed one first.
    #[test]
    fn where_the_driver_is() {
        let d = folder("driver");
        let cfg = Config { monado_build: d.display().to_string(), ..Default::default() };
        assert_eq!(cfg.service_program(), d.join(r"bin\monado-service.exe"));
        for f in [r"src\xrt\targets\service\monado-service.exe", "openxr_monado-dev.json", r"bin\monado-service.exe", "openxr_monado.json"] {
            fs::create_dir_all(d.join(f).parent().unwrap()).unwrap();
            fs::write(d.join(f), "").unwrap();
            assert_eq!(if f.ends_with("exe") { cfg.service_program() } else { cfg.manifest() }, d.join(f));
        }
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn a_line_for_powershell() {
        assert_eq!(powershell_env("A", r"C:\it's here\x.json"), r"$env:A = 'C:\it''s here\x.json'");
    }

    /// The arguments as typed, the runtime, and the app's own folder.
    #[test]
    fn an_app_gets_what_was_typed() {
        let d = folder("my app");
        let app = d.join("app.cmd");
        fs::write(&app, "@echo off\r\n(echo %*&echo %XR_RUNTIME_JSON%&cd)>out.txt\r\n").unwrap();
        let mut c = start_app(&app.display().to_string(), r#"-g Vulkan2 --save "C:\my games\a.dat""#, Path::new(r"C:\m.json")).unwrap();
        c.wait().unwrap();
        let out = fs::read_to_string(d.join("out.txt")).unwrap();
        let lines: Vec<_> = out.lines().map(str::trim).collect();
        assert_eq!(lines, [r#"-g Vulkan2 --save "C:\my games\a.dat""#, r"C:\m.json", &d.display().to_string()]);
        let _ = fs::remove_dir_all(&d);
    }

    /// The new DriverKit waits for the old one: a copy of this test ends, then the other goes on.
    #[test]
    fn a_new_one_waits_for_the_old() {
        let mut old = Command::new("ping");
        old.args(["-n", "3", "127.0.0.1"]).stdout(Stdio::null());
        let mut old = quiet(&mut old).spawn().unwrap();
        let t0 = Instant::now();
        after_the_other(&["app".into(), AFTER.into(), old.id().to_string()]);
        assert!(t0.elapsed() > Duration::from_secs(1) && matches!(old.try_wait(), Ok(Some(_))));
        after_the_other(&["app".into()]); // nobody to wait for
        assert_eq!(start_after(Path::new(r"C:\not there\x.exe")).unwrap_err().kind(), std::io::ErrorKind::NotFound);
    }

    /// Lines of the first try on the real headset (2026-12-24, D1), in pieces as they arrive.
    #[test]
    fn a_service_without_a_picture_is_noticed() {
        let d = folder("watch");
        let f = d.join("monado.log");
        let mut w = Watch::new(&f);
        w.look(); // not there yet
        let add = |t: &str| fs::OpenOptions::new().create(true).append(true).open(&f).unwrap().write_all(t.as_bytes()).unwrap();
        add("[    0.146] DEBUG [comp_main_create_system_compositor] Doing init 00000281D01FD540\n[    0.146] ERROR [compositor_init_window_pre_vulkan] The PS VR2's display wasn't found, or something");
        w.look();
        add(" else uses it. Check that the headset is on.\n[    0.146] ERROR [comp_main_create_system_compositor] Failed to init compositor 00000281D01FD540\n");
        w.look();
        assert_eq!(w.trouble, None);
        add("[    1.308] ERROR [ipc_server_init_system_if_available_locked] xrt_instance_create_system failed: XRT_ERROR_VULKAN [ipc_server_process.c:872]\n[    1.308] ERROR [ipc_server_main_common] ipc_server_init_system_if_available_locked failed: XRT_ERROR_VULKAN [ipc_server_process.c:1210]\n");
        w.look();
        let said = w.trouble.clone().unwrap();
        assert!(said.contains("on Windows yet") && said.contains("Stop Monado OpenXR"), "{said}");
        // Another reason is said as it is, and without one the line itself.
        fs::write(&f, "[1] ERROR [psvr2_usb_start] Couldn't open the headset\n[1] ERROR [x] xrt_instance_create_system failed: XRT_ERROR_DEVICE_CREATION_FAILED\n").unwrap();
        let mut w = Watch::new(&f);
        w.look();
        assert!(w.trouble.unwrap().ends_with("Couldn't open the headset"));
        fs::write(&f, "[1] ERROR [x] xrt_instance_create_system failed: XRT_ERROR_VULKAN\n").unwrap();
        let mut w = Watch::new(&f);
        w.look();
        assert!(w.trouble.unwrap().contains("XRT_ERROR_VULKAN"));
        let _ = fs::remove_dir_all(&d);
    }

    /// A real headset can be plugged in: with this, the prober asks the builder of the simulated one before ours, and takes it
    /// (target_lists.c, p_create_system), so ours never opens anything. No window either. Not with controllers connected:
    /// the app itself reads their battery.
    fn simulated() {
        assert!(crate::win::hid::find("0E45").is_none() && crate::win::hid::find("0E46").is_none());
        std::env::set_var("SIMULATED_ENABLE", "true");
        std::env::set_var("XRT_COMPOSITOR_NULL", "true");
    }

    fn was_simulated(log: &str) {
        assert!(log.contains("Using builder simulated") && !log.contains("psvr2_open_system"), "{log}");
    }

    /// DriverKit gone without a word (a copy of this test that starts the service and aborts), and the end of the session:
    /// the service ends properly each time. As a_real_service_and_app.
    #[test]
    #[ignore = "needs a compiled driver"]
    fn the_service_never_stays_alone() {
        let build = std::env::var("DRIVERKIT_TEST_BUILD").unwrap();
        simulated();
        let start = |d: &Path| {
            let mut l = Launcher::new(crate::background::Wake::default());
            (l.cfg.monado_build, l.cfg.test_kit) = (build.clone(), d.display().to_string());
            assert!(l.start_service(), "{}", l.message);
            let t0 = Instant::now();
            while !service_listens() {
                assert!(t0.elapsed() < Duration::from_secs(60));
                thread::sleep(Duration::from_millis(100));
            }
            thread::sleep(Duration::from_secs(1));
            l
        };
        if let Ok(d) = std::env::var("DRIVERKIT_TEST_CRASH") {
            let l = start(Path::new(&d));
            fs::write(Path::new(&d).join("pid"), l.service.as_ref().unwrap().0.id().to_string()).unwrap();
            std::process::abort();
        }
        assert!(!service_listens(), "someone's service runs");
        let program = first_file(Path::new(&build), &[r"bin\monado-service.exe"]);
        let log = |d: &Path| String::from_utf8_lossy(&fs::read(fs::read_dir(d.join("logs")).unwrap().flatten().next().unwrap().path()).unwrap()).to_string();
        let ended = |pid: u32, d: &Path| {
            let t0 = Instant::now();
            while !running(&program, &[pid]).is_empty() {
                assert!(t0.elapsed() < Duration::from_secs(30), "{}", log(d));
                thread::sleep(Duration::from_millis(50));
            }
            assert!(log(d).contains("stdin closed! exiting") && log(d).contains("Server exiting: '0'"), "{}", log(d));
            was_simulated(&log(d));
            println!("ended properly after {:.1} s", t0.elapsed().as_secs_f32());
        };
        let d = folder("crash");
        let me = std::env::current_exe().unwrap();
        let out = Command::new(me).args(["--exact", "win::launcher::tests::the_service_never_stays_alone", "--ignored"]).env("DRIVERKIT_TEST_CRASH", &d).stdin(Stdio::null()).output().unwrap();
        assert!(!out.status.success());
        ended(fs::read_to_string(d.join("pid")).unwrap().parse().unwrap(), &d);
        // The end of the session, as Windows says it to the icon's window.
        let d2 = folder("session");
        let back = background::start();
        let l = start(&d2);
        let pid = l.service.as_ref().unwrap().0.id();
        assert!(service_runs());
        crate::win::tray::tests::end_the_session(&back);
        assert!(!service_runs());
        ended(pid, &d2);
        drop(l);
        let _ = fs::remove_dir_all(&d);
        let _ = fs::remove_dir_all(&d2);
    }

    /// The real thing, on a driver build (DRIVERKIT_TEST_BUILD) with Monado's simulated headset, and an OpenXR app
    /// (DRIVERKIT_TEST_APP, DRIVERKIT_TEST_ARGS).
    #[test]
    #[ignore = "needs a compiled driver"]
    fn a_real_service_and_app() {
        let build = std::env::var("DRIVERKIT_TEST_BUILD").unwrap();
        simulated();
        assert!(!service_listens(), "someone's service runs");
        let d = folder("service");
        let mut l = Launcher::new(crate::background::Wake::default());
        (l.cfg.monado_build, l.cfg.test_kit) = (build, d.display().to_string());
        let program = l.cfg.service_program();
        let log = |l: &Launcher| {
            let f = fs::read_dir(l.logs_dir()).unwrap().flatten().map(|e| e.path()).max().unwrap();
            String::from_utf8_lossy(&fs::read(f).unwrap()).to_string()
        };
        let until = |l: &mut Launcher, what: &str, done: &dyn Fn(&mut Launcher) -> bool| {
            let t0 = Instant::now();
            while !done(l) {
                assert!(t0.elapsed() < Duration::from_secs(60), "{what}: {}\n{}", l.message, log(l));
                l.reap();
                thread::sleep(Duration::from_millis(100));
            }
            println!("{what}: {:.1} s", t0.elapsed().as_secs_f32());
        };
        let app = std::env::var("DRIVERKIT_TEST_APP").unwrap_or_default();
        if app.is_empty() {
            assert!(l.start_service(), "{}", l.message);
            until(&mut l, "listens", &|_| service_listens());
        } else {
            (l.app_path, l.app_args) = (app, std::env::var("DRIVERKIT_TEST_ARGS").unwrap_or_default());
            l.launch_app();
            until(&mut l, "app started", &|l| l.app.is_some());
            until(&mut l, "app connected", &|l| log(l).contains("connected"));
            thread::sleep(Duration::from_secs(3));
            assert!(matches!(l.app.as_mut().unwrap().try_wait(), Ok(None)), "the app runs on");
            l.stop_app();
            until(&mut l, "app stopped", &|l| l.app.is_none());
        }
        let pid = l.service.as_ref().unwrap().0.id();
        l.stop_service();
        until(&mut l, "service ended", &|_| running(&program, &[pid]).is_empty());
        let text = log(&l);
        assert!(text.contains("stdin closed! exiting") && text.contains("Server exiting: '0'"), "{text}");
        assert_eq!(l.no_picture(), None);
        was_simulated(&text);
        assert!(l.win.stuck.lock().unwrap().is_empty());
        // DriverKit ending ends it too.
        thread::sleep(Duration::from_millis(1100)); // another log file, and the status is looked at again
        until(&mut l, "status", &|l| !l.status.lock().unwrap().service);
        assert!(l.start_service(), "{}", l.message);
        until(&mut l, "listens again", &|_| service_listens());
        let pid = l.service.as_ref().unwrap().0.id();
        drop(l);
        let t0 = Instant::now();
        while !running(&program, &[pid]).is_empty() {
            assert!(t0.elapsed() < Duration::from_secs(30));
            thread::sleep(Duration::from_millis(100));
        }
        println!("ended with DriverKit: {:.1} s", t0.elapsed().as_secs_f32());
        let _ = fs::remove_dir_all(&d);
    }
}
