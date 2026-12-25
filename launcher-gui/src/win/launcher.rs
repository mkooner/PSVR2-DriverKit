// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! monado-service and OpenXR apps on Windows. What differs from Linux: monado-service has no Ctrl+C signal, it ends properly
//! when its stdin is closed (older ones: on a key in their console); the active OpenXR runtime is the whole PC's and only an
//! administrator can change it, so DriverKit only shows it and gives its own apps XR_RUNTIME_JSON.

use super::{active_openxr_runtime, checks, files, headset, package, press_key, processes_of, quiet, service_listens, shell, stamp, steamvr, texts, tray};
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

/// Whether a service of ours runs, or the headset is switched over, for Windows' question whether the session may end.
pub fn service_runs() -> bool {
    headset::runs() || RUNS.lock().unwrap().as_ref().is_some_and(|(_, p)| !wait_for_end(p, Duration::ZERO))
}

/// The user logs off, or the PC is turned off: ends the service properly, and waits for it.
pub fn end_with_windows() {
    let runs = RUNS.lock().unwrap().take();
    if let Some((line, process)) = runs {
        line.lock().unwrap().take();
        wait_for_end(&process, ENDS_WITHIN);
    }
    headset::end_with_windows();
}

/// The log of the service started here, read as it grows: a service that couldn't set up the headset doesn't end, it waits
/// for an app that connects, tries again then, and looks as if it ran.
struct Watch {
    log: PathBuf,
    at: u64,
    /// The last error that says something.
    error: String,
    /// In this try it gave up the headset's display: the error before that is the reason, and stays it.
    dark: bool,
    /// Why nothing can be shown, after the last try.
    trouble: Option<String>,
    /// A try got nearly to its end, then.
    nearly: Option<Instant>,
    /// It has the headset, and keeps it: nothing more to look for.
    works: bool,
    /// Launch app has said what the trouble is.
    told: bool,
    looked: Instant,
}

/// The line that says so (ipc_server_process.c), and those around it that only repeat that something failed.
const NO_SYSTEM: &str = "xrt_instance_create_system failed";
const NO_REASON: [&str; 2] = ["Failed to init compositor", "ipc_server_init_system_if_available_locked failed"];
/// What the driver says after the reason why it can't use the headset's display (comp_compositor.c): advice for a terminal, or
/// only that it failed.
fn gave_up(said: &str) -> bool {
    let one_was_asked_for = said.starts_with("Failed to init ") && said.trim_end().ends_with(" backend!");
    said.contains("No picture in the PS VR2 itself") || said.contains("Window init_swapchain failed!") || one_was_asked_for
}
/// One of the last lines of every try that works (comp_vulkan.c), with or without a display; it has none that says "done".
/// What still fails after it does so at once.
const NEARLY: &str = "] Supported formats:";
const AT_ONCE: Duration = Duration::from_millis(500);
/// Before each new try, an app's.
const CONNECTED: &str = "[client_connected] ";

impl Watch {
    fn new(log: &Path) -> Watch {
        Watch { log: log.into(), at: 0, error: String::new(), dark: false, trouble: None, nearly: None, works: false, told: false, looked: Instant::now() }
    }

    fn look(&mut self) {
        self.looked = Instant::now();
        if self.works {
            return;
        }
        self.read();
        if self.nearly.is_some_and(|t| t.elapsed() >= AT_ONCE) {
            (self.works, self.trouble) = (true, None);
        }
    }

    fn read(&mut self) {
        let mut new = vec![];
        let read = fs::File::open(&self.log).and_then(|mut f| f.seek(SeekFrom::Start(self.at)).and_then(|_| f.take(1 << 20).read_to_end(&mut new)));
        let Some(end) = read.ok().and_then(|_| new.iter().rposition(|b| *b == b'\n')) else { return };
        self.at += end as u64 + 1;
        for line in String::from_utf8_lossy(&new[..end]).lines() {
            if line.contains(NEARLY) {
                self.nearly = Some(Instant::now());
            } else if line.contains(CONNECTED) {
                self.error.clear();
                self.dark = false;
            }
            let Some((_, said)) = line.split_once("ERROR [").and_then(|(_, l)| l.split_once("] ")) else { continue };
            if said.contains(NO_SYSTEM) {
                let why = if self.error.is_empty() { said } else { &self.error };
                self.trouble = Some(if self.dark { texts::no_picture(&self.error) } else { texts::no_headset(why) });
                self.nearly = None;
            } else if gave_up(said) {
                self.dark = true;
            } else if !self.dark && !NO_REASON.iter().any(|n| said.contains(n)) {
                self.error = said.trim().into();
            }
        }
    }

    /// Launch app was pressed after a try that failed. Some: what to say instead of starting the app; only the first time, as
    /// the service only tries again for an app.
    fn instead(&mut self) -> Option<String> {
        self.told = !self.told && self.trouble.is_some();
        self.trouble.as_ref().filter(|_| self.told).map(|why| texts::not_started(why))
    }
}

/// How long the first try may take. Longer: the app is started anyway, and finds out itself.
const TRIES_WITHIN: Duration = Duration::from_secs(20);

/// The service listens before it first tries to set up the headset: waits until that has worked. Err: why no app should be
/// started.
fn first_try(watch: &Mutex<Watch>, runs: &dyn Fn() -> bool, within: Duration) -> Result<(), String> {
    let t0 = Instant::now();
    loop {
        {
            let mut w = watch.lock().unwrap();
            w.look();
            if let Some(why) = w.instead() {
                return Err(why);
            }
            if w.works || t0.elapsed() > within {
                return Ok(());
            }
        }
        if !runs() {
            return Err("monado-service ended again (see its log).".into());
        }
        thread::sleep(Duration::from_millis(100));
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
    /// It may have changed the driver, or this program: the window looks once.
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

/// tools\vrlaunch.exe asking SteamVR to open Room Setup: up to 15 s, while SteamVR is busy. What it said goes to a file, as
/// there is no terminal here that would show it, and what came of it to the player.
#[derive(Clone, Default)]
struct RoomSetup(Arc<Mutex<(bool, Option<String>)>>);

impl RoomSetup {
    /// Nothing, if it's at it already.
    fn begin(&self, tool: &Path, log: PathBuf) {
        if std::mem::replace(&mut self.0.lock().unwrap().0, true) {
            return;
        }
        let (me, mut cmd) = (self.clone(), Command::new(tool));
        quiet(&mut cmd).arg("openvr.tool.steamvr_room_setup").stdin(Stdio::null());
        // Without a log it's asked all the same.
        let file = fs::File::create(&log).ok();
        cmd.stderr(file.as_ref().and_then(|f| f.try_clone().ok()).map_or_else(Stdio::null, Stdio::from));
        cmd.stdout(file.map_or_else(Stdio::null, Stdio::from));
        let tool = tool.display().to_string();
        thread::spawn(move || {
            let said = match cmd.status() {
                Ok(e) if e.success() => "SteamVR is opening Room Setup, in a window on the monitor.".into(),
                Ok(_) => {
                    let said = String::from_utf8_lossy(&fs::read(&log).unwrap_or_default()).to_string();
                    let why: Vec<_> = said.lines().map(|l| l.trim().trim_end_matches('.')).filter(|l| !l.is_empty() && !l.to_lowercase().contains("breakpad")).collect();
                    let why = if why.is_empty() { "vrlaunch.exe didn't say why".into() } else { why.join(". ") };
                    format!("Room Setup didn't open: {why}. You can open it from SteamVR's own menu.")
                }
                Err(e) => format!("Couldn't run {tool} ({e}); open Room Setup from SteamVR."),
            };
            *me.0.lock().unwrap() = (false, Some(said));
        });
    }

    /// What came of it, once.
    fn said(&self) -> Option<String> {
        self.0.lock().unwrap().1.take()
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
    /// Register was pressed with these other PS VR2 drivers on SteamVR's list (their folders): asked about.
    pub register_asked: Option<Vec<String>>,
    /// The install folder of the last uninstall: this app goes from it when it ends.
    pub removed: Option<PathBuf>,
    /// This program as it was at the start, to know when it was replaced.
    app_hash: Option<String>,
    looked_after: bool,
    /// Launch app: on its way (waiting for monado-service), and what came of it.
    launching: Arc<Mutex<(bool, Option<Result<(Child, String), String>>)>>,
    /// On an NVIDIA card: the headset's display, which monado-service needs.
    pub headset: headset::Headset,
    /// Launch app was pressed, and goes on once monado-service is started.
    launch_waits: bool,
    /// The last run's logs, for a tester to send.
    report: super::report::Report,
    /// monado-services that were asked to end and didn't.
    stuck: Arc<Mutex<Vec<u32>>>,
    /// What the service started here says of itself.
    watch: Option<Arc<Mutex<Watch>>>,
    /// Putting SteamVR's setup back, if the last session was cut off.
    pub steamvr_back: steamvr::AtStart,
    pub stop: steamvr::Stop,
    room_setup: RoomSetup,
    /// The PC's active OpenXR runtime, looked at every few seconds.
    runtime: Option<(Instant, Option<PathBuf>)>,
}

impl Config {
    pub fn manifest(&self) -> PathBuf {
        Path::new(&self.monado_build).join("openxr_monado.json")
    }

    fn service_program(&self) -> PathBuf {
        Path::new(&self.monado_build).join(r"bin\monado-service.exe")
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
        self.headset_switched();
        // (Not in tests: they look at what is in the folder.)
        if !cfg!(test) && self.screenshot.is_none() && tray::the_one() {
            // The switch's program writes its last lines after monado-service's end.
            let running = self.openxr_on() || headset::runs() || self.status.lock().unwrap().service;
            self.win.report.look(&self.logs_dir(), running);
        }
        if !std::mem::replace(&mut self.win.looked_after, true) {
            // What a crash left half done, before anything of it is used. To another DriverKit's work it looks the same:
            // only the one that runs does it, not one beside it (--screenshot can be).
            if self.screenshot.is_none() && tray::the_one() {
                for dir in package::own().into_iter().chain([PathBuf::from(self.cfg.install_dir.trim())]) {
                    match files::recover(&dir) {
                        Ok(None) => {}
                        Ok(Some(said)) | Err(said) => self.message = said,
                    }
                    package::sweep(&dir);
                }
                self.win.steamvr_back.begin(self.script("launch-steamvr.ps1"));
            }
            if let Some(said) = package::DAMAGED.lock().unwrap().take() {
                self.message = said;
            }
            self.win.app_hash = std::env::current_exe().ok().and_then(|e| package::hash_of(&e).ok());
        }
        if let Some(said) = self.win.steamvr_back.said() {
            self.message = said;
        }
        if let Some(said) = self.win.stop.said() {
            self.message = said;
        }
        if let Some(said) = self.win.room_setup.said() {
            self.message = said;
        }
        if self.win.task.take_changed() {
            self.win.installed = None;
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

    /// The headset is switched over: monado-service can start, and Launch app go on. Or it isn't, or no more.
    fn headset_switched(&mut self) {
        match self.win.headset.ready() {
            Some(Ok(())) => {
                let launch = std::mem::take(&mut self.win.launch_waits);
                if !self.run_service() {
                    self.win.headset.end();
                } else if launch {
                    self.launch_app();
                }
            }
            Some(Err(why)) => {
                self.win.launch_waits = false;
                self.message = why;
            }
            None => {}
        }
        if self.service.is_none() && !self.win.headset.switching() {
            self.win.headset.end();
        }
        if let Some(said) = self.win.headset.ended() {
            self.message = said;
        }
    }

    /// The service started here runs, or will in a moment.
    pub fn openxr_on(&self) -> bool {
        self.service.is_some() || self.win.headset.switching()
    }

    /// The service runs, but can't show anything in the headset: why.
    pub fn no_picture(&mut self) -> Option<String> {
        if self.service.is_none() {
            self.win.watch = None;
        }
        let mut w = self.win.watch.as_ref()?.lock().unwrap();
        if w.looked.elapsed() > Duration::from_millis(500) {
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
        } else if !self.script("launch-steamvr.ps1").is_file() {
            Some(texts::NO_LAUNCH_SCRIPT)
        } else if !self.script(r"tools\stop-steamvr.ps1").is_file() {
            Some(texts::NO_STOP_SCRIPT)
        } else {
            None
        }
    }

    pub fn find_registrable_plugin(&self) -> Option<PathBuf> {
        Some(self.plugin()).filter(|p| crate::container_problems(p).is_ok())
    }

    pub fn start_steamvr_with(&mut self, extra_env: &[(&str, &str)]) {
        if !self.openxr_on() && super::headset::runs() {
            self.message = texts::SWITCHES_BACK.into();
            return;
        }
        if let Some(why) = self.no_steamvr() {
            self.message = why.into();
            return;
        }
        if self.status.lock().unwrap().service || self.win.headset.switching() {
            self.message = "Stop Monado OpenXR first: it holds the headset.".into();
            return;
        }
        if self.quit_waits() {
            self.message = "The driver is being installed: start SteamVR when that's done.".into();
            return;
        }
        if self.win.steamvr_back.busy() {
            self.message = "SteamVR's setup from before the last session is being put back: start SteamVR in a moment.".into();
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
        let log = self.logs_dir().join("launcher-stop-steamvr.log");
        self.win.stop.begin(&self.script(r"tools\stop-steamvr.ps1"), log, steamvr::runs);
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
        self.message = "Opening Room Setup in SteamVR...".into();
        self.win.room_setup.begin(&self.script(r"tools\vrlaunch.exe"), self.logs_dir().join("launcher-room-setup.log"));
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
        if self.openxr_on() || status.service {
            return true;
        }
        if self.win.task.changes_files() {
            self.message = "The driver is being installed: start Monado OpenXR when that's done.".into();
            return false;
        }
        if let Some(what) = package::missing(Path::new(&self.cfg.monado_build), &package::OPENXR_PARTS) {
            self.message = what;
            return false;
        }
        if headset::nvidia_card() {
            let log = self.logs_dir().join(format!("headset-{}.log", stamp()));
            // On (it answers over USB), and there is another card that it can be on.
            let elsewhere = status.headset && headset::other_card();
            self.win.headset.begin(Path::new(&self.cfg.monado_build).join(headset::PROGRAM), log, elsewhere);
            self.message = texts::SWITCHING.into();
            return true;
        }
        self.run_service()
    }

    /// monado-service itself, once the headset's display is there for it.
    fn run_service(&mut self) -> bool {
        let status = self.status.lock().unwrap().clone();
        let bin = self.cfg.service_program();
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
                self.win.headset.service_runs(line.0.clone());
                self.service = Some((c, line));
                self.win.watch = Some(Arc::new(Mutex::new(Watch::new(&log))));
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
        self.win.launch_waits = false;
        if self.win.headset.switching() {
            self.win.headset.end();
            self.message = "Stopped: Monado OpenXR wasn't started.".into();
            return;
        }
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
        self.win.headset.end();
        self.message = "Stopping monado-service...".into();
    }

    /// Under the buttons, on a PC with an AMD or Intel card: the file that helps us, as we have none to try it on.
    pub fn report_to_send(&mut self, ui: &mut egui::Ui) {
        let Some(file) = self.win.report.file().filter(|_| headset::other_card()) else { return };
        ui.horizontal(|ui| {
            theme::note(ui, &format!("For testers with an AMD or Intel card: {} says what happened, without personal data.", file.file_name().unwrap_or_default().to_string_lossy()));
            if ui.button("Open its folder").clicked() {
                self.win.report.show();
            }
        });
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
        if self.app_launching() || !self.start_service() {
            return;
        }
        if self.win.headset.switching() {
            self.win.launch_waits = true;
            self.message = format!("{} Then {path} starts.", texts::SWITCHING);
            return;
        }
        let failed = self.no_picture().is_some();
        let watch = self.win.watch.clone();
        if let Some(said) = watch.as_ref().and_then(|w| w.lock().unwrap().instead()) {
            self.message = said;
            return;
        }
        *self.win.launching.lock().unwrap() = (true, None);
        let (state, args, manifest) = (self.win.launching.clone(), self.app_args.trim().to_string(), self.cfg.manifest());
        let pid = self.service.as_ref().map(|(c, _)| c.id());
        let program = self.cfg.service_program();
        self.message = format!("Waiting for monado-service, then {path}");
        thread::spawn(move || {
            // Not one that ended again at once.
            let runs = || pid.is_none_or(|p| !running(&program, &[p]).is_empty());
            let up = if wait_for_service(&runs) { Ok(()) } else { Err("monado-service didn't come up (see its log).".to_string()) };
            // After a try that failed, the app is what makes the service try again.
            let ready = up.and_then(|_| watch.filter(|_| !failed).map_or(Ok(()), |w| first_try(&w, &runs, TRIES_WITHIN)));
            let r = ready.and_then(|_| start_app(&path, &args, &manifest).map(|c| (c, path.clone())).map_err(|e| format!("Couldn't start {path}: {e}")));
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
        self.win.launch_waits || self.win.launching.lock().unwrap().0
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

pub fn powershell(script: &Path) -> Command {
    let mut cmd = Command::new("powershell.exe");
    cmd.args(["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File"]).arg(script).stdin(Stdio::null());
    quiet(&mut cmd);
    cmd
}

/// As on Linux (main.rs).
pub fn send_render_scale(ctl: &Path, percent: u32, tries: u32) -> Result<(), String> {
    let restart = "Restart Monado to use the new render size";
    if !ctl.exists() {
        return Err(format!("{restart}: {}, which tells a running Monado, isn't there. Unpack the whole package together.", ctl.display()));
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
        self.win.headset.end();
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
pub mod tests {
    use super::*;
    use crate::win::{
        package::tests::Home,
        process_ids,
        tests::{LISTENS, PROFILE},
    };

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
        assert!(send_render_scale(&dir.join("monado-ctl.exe"), 70, 20).unwrap_err().contains("Unpack the whole package together"));
        let _ = fs::remove_dir_all(&dir);
    }

    /// Set Custom Play Area (legacy) while SteamVR runs: what vrlaunch.exe says reaches the player.
    #[test]
    fn room_setup_says_how_it_went() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("room setup");
        let mut l = Launcher::new(crate::background::Wake::default());
        l.cfg.test_kit = h.1.display().to_string();
        let until_said = |l: &mut Launcher| {
            let t0 = Instant::now();
            while l.message == "Opening Room Setup in SteamVR..." {
                assert!(t0.elapsed() < Duration::from_secs(20));
                thread::sleep(Duration::from_millis(20));
                l.look_after();
            }
            l.message.clone()
        };
        // Not in the kit.
        l.set_custom_play_area_legacy(true);
        let said = until_said(&mut l);
        assert!(said.contains(r"tools\vrlaunch.exe") && said.contains("open Room Setup from SteamVR"), "{said}");
        // Stand-ins for it.
        let mut ask = |body: &str, times: usize| {
            let (tool, log) = (h.1.join("vrlaunch.cmd"), h.1.join("room-setup.log"));
            fs::write(&tool, format!("@echo off\r\necho %*>>\"%~dp0asked\"\r\n{body}\r\n")).unwrap();
            l.message = "Opening Room Setup in SteamVR...".into();
            (0..times).for_each(|_| l.win.room_setup.begin(&tool, log.clone()));
            until_said(&mut l)
        };
        assert_eq!(ask("ping -n 2 127.0.0.1 >nul\r\necho SteamVR is launching it", 2), "SteamVR is opening Room Setup, in a window on the monitor.");
        assert_eq!(fs::read_to_string(h.1.join("asked")).unwrap().lines().collect::<Vec<_>>(), ["openvr.tool.steamvr_room_setup"], "one at a time");
        let said = ask("echo Breakpad: on 1>&2\r\necho SteamVR couldn't launch it: LaunchInProgress 1>&2\r\necho Switch Home off. 1>&2\r\nexit 1", 1);
        assert_eq!(said, "Room Setup didn't open: SteamVR couldn't launch it: LaunchInProgress. Switch Home off. You can open it from SteamVR's own menu.");
        assert!(ask("exit 1", 1).contains("didn't say why"));
    }

    /// What the app and its scripts start from kit\tools (build-driver.ps1 builds them from tools\*.cpp).
    pub const OPENVR_TOOLS: [&str; 5] = ["vrlaunch", "vrframetiming", "vrposelog", "vrposeprobe", "vrhandlog"];

    /// Each of them, from an install folder or a package (DRIVERKIT_TEST_BUILD): without SteamVR it says so and ends, and never
    /// starts it. With DRIVERKIT_TEST_STEAMVR (SteamVR's folder) also with SteamVR there but not running.
    #[test]
    #[ignore = "needs a compiled driver"]
    fn the_openvr_tools_without_steamvr() {
        let tools = Path::new(&std::env::var("DRIVERKIT_TEST_BUILD").unwrap()).join(r"kit\tools");
        let steamvr_programs = || ["vrserver", "vrmonitor", "vrstartup"].map(process_ids).concat();
        let d = folder("openvr tools é");
        let start = |tool: &str, args: &[&str], registry: Option<&Path>| {
            let mut cmd = Command::new(tools.join(tool).with_extension("exe"));
            cmd.args(args).current_dir(&d).env("LOCALAPPDATA", d.join("local"));
            for v in ["STEAMVR_DIR", "VR_PATHREG_OVERRIDE", "VR_OVERRIDE"] {
                cmd.env_remove(v);
            }
            if let Some(f) = registry {
                cmd.env("VR_PATHREG_OVERRIDE", f);
            }
            quiet(&mut cmd).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn().unwrap_or_else(|e| panic!("{tool}: {e}"))
        };
        let end = |tool: &str, c: Child| {
            let o = c.wait_with_output().unwrap();
            let said = String::from_utf8_lossy(&o.stderr).to_string();
            println!("{tool}: {:?}, {}", o.status.code(), said.trim());
            assert_eq!(o.status.code(), Some(1), "{tool}: {said}");
            said
        };
        let args = |tool: &str| if tool == "vrlaunch" { vec!["openvr.tool.steamvr_room_setup"] } else { vec!["1", "out.csv"] };
        for t in OPENVR_TOOLS {
            // (vrlaunch goes on without: it has an app of its own to open.)
            assert!(t == "vrlaunch" || end(t, start(t, &[], None)).contains("usage: "), "{t}");
            assert!(end(t, start(t, &args(t), None)).contains("is SteamVR installed?"), "{t}");
        }
        if let Ok(steamvr) = std::env::var("DRIVERKIT_TEST_STEAMVR") {
            // With one running they'd connect to it: that is someone's session.
            assert!(steamvr_programs().is_empty(), "SteamVR runs: not now");
            // In a plain folder: SteamVR's DLL can't read VR_PATHREG_OVERRIDE with an é in it, and wouldn't find SteamVR.
            let plain = folder("openvr registry");
            let registry = plain.join("openvrpaths.vrpath");
            let list = serde_json::json!({"version": 1, "runtime": [steamvr], "config": [plain.join("config")], "log": [plain.join("logs")], "external_drivers": []});
            fs::write(&registry, list.to_string()).unwrap();
            // Side by side: two of them wait a minute for it.
            let all = OPENVR_TOOLS.map(|t| (t, start(t, &args(t), Some(registry.as_path()))));
            for (t, c) in all {
                let said = end(t, c);
                assert!(said.contains("SteamVR isn't running or refused") || said.contains("VR_Init failed: "), "{t}: {said}");
                assert!(!said.contains("Unable to read") && !said.contains("Installation path"), "{t} didn't get as far as looking for a running one: {said}");
            }
            let _ = fs::remove_dir_all(&plain);
            assert!(steamvr_programs().is_empty(), "they started SteamVR");
        } else {
            println!("NOT RUN: with SteamVR installed but not running. For that set DRIVERKIT_TEST_STEAMVR to SteamVR's folder.");
        }
        assert!(!d.join("out.csv").exists());
        let _ = fs::remove_dir_all(&d);
    }

    /// monado-ctl of a real driver (DRIVERKIT_TEST_BUILD): a new render size for a running monado-service, as the app sends it, and
    /// its other options. As a_real_service_and_app.
    #[test]
    #[ignore = "needs a compiled driver"]
    fn a_real_service_takes_a_render_size() {
        let build = std::env::var("DRIVERKIT_TEST_BUILD").unwrap();
        simulated();
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("render size");
        assert!(!service_listens(), "someone's service runs");
        let d = folder("render size");
        let ctl = Path::new(&build).join(r"bin\monado-ctl.exe");
        // Its exit code, and all it says.
        let run = |args: &[&str]| {
            let o = quiet(Command::new(&ctl).args(args)).stdin(Stdio::null()).output().unwrap();
            let said = format!("{}{}", String::from_utf8_lossy(&o.stdout), String::from_utf8_lossy(&o.stderr));
            println!("{args:?}: {:?}\n{said}", o.status.code());
            (o.status.code(), said)
        };
        // No service: not reached, which the app tries again after, and none is started by it.
        assert_eq!(run(&["--render-scale", "70"]).0, Some(-1));
        assert!(send_render_scale(&ctl, 70, 2).is_err());
        assert!(process_ids(crate::win::SERVICE).is_empty(), "it started a service");

        let mut l = Launcher::new(crate::background::Wake::default());
        (l.cfg.monado_build, l.cfg.test_kit) = (build, d.display().to_string());
        assert!(l.start_service(), "{}", l.message);
        // As soon as it's started: the app's tries last until it listens.
        assert_eq!(send_render_scale(&ctl, 70, 20), Ok(()));
        let size = |args: &[&str]| {
            let (code, said) = run(args);
            assert_eq!(code, Some(0), "{said}");
            let size = said.split_once("from now on: ").and_then(|(_, s)| s.split_once(" per eye")).unwrap_or_else(|| panic!("no size: {said}")).0;
            let (w, h) = size.split_once('x').unwrap();
            (w.parse::<u32>().unwrap(), h.parse::<u32>().unwrap())
        };
        let (small, big) = (size(&["--render-scale", "50"]), size(&["--render-scale=100"]));
        assert!(small.0.abs_diff(big.0 / 2) <= 1 && small.1.abs_diff(big.1 / 2) <= 1, "{small:?} {big:?}");
        let answers: [(&[&str], i32, &str); 9] = [
            (&[], 0, "Devices:"),
            (&["-c"], 0, ""),
            (&["--render-scale", "5"], 1, "50 to 200 percent"),
            (&["--render-scale"], 1, "unknown"),
            (&["--nonsense"], 1, "unknown"),
            (&["-x"], 1, "`-x' unknown"),
            (&["-p"], 1, "`-p' unknown"),
            (&["-p", "99"], 1, "active client to 99."),
            (&["-p99"], 1, "active client to 99."),
        ];
        for (args, code, says) in answers {
            let (got, said) = run(args);
            assert!(got == Some(code) && said.contains(says), "{args:?}: {got:?} {said}");
        }
        assert!(service_runs());
        let (program, pid) = (l.cfg.service_program(), l.service.as_ref().unwrap().0.id());
        l.stop_service();
        let t0 = Instant::now();
        while !running(&program, &[pid]).is_empty() {
            assert!(t0.elapsed() < Duration::from_secs(60));
            l.reap();
            thread::sleep(Duration::from_millis(100));
        }
        let log = fs::read_dir(l.logs_dir()).unwrap().flatten().next().unwrap().path();
        let log = String::from_utf8_lossy(&fs::read(log).unwrap()).to_string();
        assert!(log.contains("Server exiting: '0'"), "{log}");
        was_simulated(&log);
        drop(l);
        let _ = fs::remove_dir_all(&d);
    }

    /// Start and Stop SteamVR with stand-ins for the kit's scripts: what they get, and that nothing starts without them.
    #[test]
    fn steamvr_through_the_scripts() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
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
        assert_eq!(l.no_steamvr(), Some(texts::NO_STEAMVR));
        fs::write(l.plugin().join("driver.vrdrivermanifest"), "{}").unwrap();
        assert_eq!(l.no_steamvr(), Some(texts::NO_LAUNCH_SCRIPT));
        fs::create_dir_all(d.join(r"kit\tools")).unwrap();
        fs::write(d.join(r"kit\launch-steamvr.ps1"), "\"$env:MONADO_BUILD|$env:STEAM_ROOT|$env:ROOM_SETUP|$env:PSVR2_REFRESH_HZ|$env:PLAY_AREA\"\r\n$end = (Get-Date).AddSeconds(30)\r\nwhile (-not (Test-Path \"$PSScriptRoot\\stopped\") -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 50 }\r\n'cleaned up'\r\n").unwrap();
        assert_eq!(l.no_steamvr(), Some(texts::NO_STOP_SCRIPT));
        fs::write(d.join(r"kit\tools\stop-steamvr.ps1"), "Set-Content \"$PSScriptRoot\\..\\stopped\" 1\r\n").unwrap();
        assert_eq!(l.no_steamvr(), None);
        l.status.lock().unwrap().service = false;
        steamvr::tests::pretend(&l.win.steamvr_back, true);
        l.start_steamvr_with(&[]);
        assert!(l.steamvr.is_none() && l.message.contains("being put back"), "{}", l.message);
        steamvr::tests::pretend(&l.win.steamvr_back, false);
        l.start_steamvr_with(&[("ROOM_SETUP", "1")]);
        assert!(l.steamvr.is_some(), "{}", l.message);
        l.stop_steamvr();
        let t0 = Instant::now();
        while l.steamvr.is_some() {
            assert!(t0.elapsed() < Duration::from_secs(40));
            thread::sleep(Duration::from_millis(50));
            l.reap();
        }
        let log = fs::read_dir(l.logs_dir()).unwrap().flatten().find(|f| f.file_name().to_string_lossy().starts_with("launcher-steamvr-")).unwrap();
        let text = fs::read_to_string(log.path()).unwrap();
        assert!(text.contains(&format!(r"{}|C:\my steam|1|89.91|2", d.display())) && text.contains("cleaned up"), "{text}");
        match before {
            Some(v) => std::env::set_var("LOCALAPPDATA", v),
            None => std::env::remove_var("LOCALAPPDATA"),
        }
        let _ = fs::remove_dir_all(&d);
    }

    /// Only where the package has it, not in a build's folders.
    #[test]
    fn where_the_driver_is() {
        let d = folder("driver");
        let cfg = Config { monado_build: d.display().to_string(), ..Default::default() };
        for f in [r"src\xrt\targets\service\monado-service.exe", r"src\xrt\targets\steamvr_hand_view\psvr2-eye-calibration.exe", "openxr_monado-dev.json", r"bin\openxr_monado.json"] {
            fs::create_dir_all(d.join(f).parent().unwrap()).unwrap();
            fs::write(d.join(f), "").unwrap();
        }
        assert_eq!((cfg.service_program(), cfg.manifest()), (d.join(r"bin\monado-service.exe"), d.join("openxr_monado.json")));
        assert_eq!(crate::eye_calibration::program(&cfg.monado_build), d.join(r"bin\psvr2-eye-calibration.exe"));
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

    /// The errors in a source file of the driver, as the log has them (but for what is filled in).
    fn errors_in(code: &str) -> Vec<String> {
        let one = |call: &str| {
            let (mut said, mut depth, mut text, mut chars) = (String::new(), 1, false, call.chars());
            while let Some(c) = chars.next() {
                match c {
                    '"' => text = !text,
                    '\\' if text => said.extend(chars.next()),
                    _ if text => said.push(c),
                    '(' => depth += 1,
                    ')' => depth -= 1,
                    _ => {}
                }
                if depth == 0 {
                    break;
                }
            }
            said
        };
        code.split("COMP_ERROR(").skip(1).map(one).collect()
    }

    /// The driver's own words, from its source, for a headset without a picture: every reason it can give at the start, with the
    /// lines that follow it there, in their order. The app says the reason, not what comes after it.
    #[test]
    fn the_drivers_words_for_no_picture() {
        let main = Path::new(env!("CARGO_MANIFEST_DIR")).join(r"..\monado\src\xrt\compositor\main");
        let source = |name: &str| fs::read_to_string(main.join(name)).unwrap_or_else(|e| panic!("{name}: {e}")).replace("\r\n", "\n");
        // A function of a source file: from its name to the brace that ends it.
        let function = |code: &str, name: &str| {
            let start = format!("\n{name}(");
            // (Not where it's only declared.)
            let body = code.split(start.as_str()).skip(1).find(|rest| rest.find('{') < rest.find(';'));
            body.and_then(|rest| rest.split_once("\n}\n")).unwrap_or_else(|| panic!("the driver has no {name} any more")).0.to_string()
        };
        let compositor = source("comp_compositor.c");
        let line = |function_name: &str, has: &str| errors_in(&function(&compositor, function_name)).into_iter().find(|e| e.contains(has)).unwrap_or_else(|| panic!("{function_name} doesn't say {has} any more"));
        let advice = line("compositor_init_window_pre_vulkan", "XRT_COMPOSITOR_FORCE_MSWIN=true");
        let asked_for = line("compositor_init_window_pre_vulkan", "backend!").replace("%s", "direct");
        let swapchain = line("compositor_init_swapchain", "init_swapchain");
        let mut others: Vec<String> = fs::read_dir(&main).unwrap().flatten().map(|e| e.file_name().to_string_lossy().to_string()).filter(|n| n.starts_with("comp_window_direct_mswin") && n.ends_with(".c")).collect();
        others.sort();
        assert_eq!(others, ["comp_window_direct_mswin.c", "comp_window_direct_mswin_core.c"], "the driver has another way to the display: it belongs in this test");

        let (nvidia, all) = (source(&others[0]), source(&others[1]));
        let own_advice = errors_in(&function(&all, "log_no_picture")).remove(0);
        let reasons = |code: &str, names: &[&str]| -> Vec<String> { names.iter().flat_map(|n| errors_in(&function(code, n))).collect() };
        // Before there is Vulkan: another way isn't looked for (or one was asked for). After: no picture for its display.
        let before = |own: Option<&String>| [&advice, &asked_for].map(|then| own.into_iter().chain([then]).cloned().collect::<Vec<String>>());
        let after = |own: Option<&String>| own.into_iter().chain([&swapchain]).cloned().collect::<Vec<String>>();
        let mut tries: Vec<(String, Vec<String>)> = vec![];
        for why in reasons(&nvidia, &["comp_window_direct_mswin_find", "comp_window_direct_mswin_init"]) {
            tries.extend(before(None).map(|then| (why.clone(), then)));
        }
        for why in reasons(&nvidia, &["log_other_gpu", "comp_window_direct_mswin_log_on_desktop", "comp_window_direct_mswin_take", "comp_window_direct_mswin_init_swapchain"]) {
            tries.push((why, after(None)));
        }
        // Both ways look for the display with the same function.
        assert!(function(&nvidia, "comp_window_direct_mswin_init").contains("comp_window_direct_mswin_find(") && function(&all, "core_init_pre_vulkan").contains("comp_window_direct_mswin_find("));
        for why in reasons(&nvidia, &["comp_window_direct_mswin_find"]).into_iter().chain(reasons(&all, &["core_init_pre_vulkan", "log_why"])) {
            tries.extend(before(Some(&own_advice)).map(|then| (why.clone(), then)));
        }
        for why in reasons(&nvidia, &["comp_window_direct_mswin_log_on_desktop"]).into_iter().chain(reasons(&all, &["log_why", "check_gpu"])) {
            tries.push((why, after(Some(&own_advice))));
        }
        for why in reasons(&all, &["core_init_post_vulkan"]) {
            tries.push((why, after(None)));
        }
        for known in ["NVIDIA's driver keeps", "AMD's driver knows it", "PlayStation VR2 App", "Restart the PC", "as a monitor of the desktop", "needs Windows 11", "Remote Desktop", "vkAcquireWinrtDisplayNV", "no display plane", "create surface"] {
            assert!(tries.iter().any(|(why, _)| why.contains(known)), "the driver doesn't say it any more: {known}");
        }
        // That NVIDIA's driver hides the display is said in words the app knows.
        assert!(reasons(&nvidia, &["comp_window_direct_mswin_find"]).iter().any(|why| texts::no_picture(why).contains("Nothing is wrong with your headset")));

        let d = folder("driver's words");
        let log = d.join("monado.log");
        let says = |why: &str, then: &[String]| {
            let mut lines = vec!["The display mode 9 that was asked for can't be used, there are 2. Choosing one."];
            lines.push(why);
            lines.extend(then.iter().map(String::as_str));
            lines.extend(["Something that fails while it ends", "Failed to init compositor 0", "xrt_instance_create_system failed: XRT_ERROR_VULKAN"]);
            fs::write(&log, lines.iter().map(|l| format!("[    0.146] ERROR [f] {l}\n")).collect::<String>()).unwrap();
            let mut w = Watch::new(&log);
            w.look();
            w.trouble.unwrap()
        };
        for (why, then) in &tries {
            let said = says(why, then);
            let hidden = why.contains("NVIDIA's driver keeps");
            // The app switches a hidden display over at every start; nothing else gets better by that.
            let to_do = if hidden { "press Stop Monado OpenXR, then Start Monado OpenXR." } else { "press Stop Monado OpenXR." };
            assert!(said.starts_with("Monado OpenXR can't show a picture in the PS VR2: ") && said.ends_with(to_do), "{said}");
            assert!(said.contains(". OpenXR apps won't start") && !said.contains(".."), "{said}");
            for not in ["XRT_", ".md", "init_swapchain", "backend!", "while it ends", "Choosing one"] {
                assert!(!said.contains(not), "{not}: {said}");
            }
            assert_eq!(said.contains("Nothing is wrong with your headset"), hidden, "{said}");
            // Up to what is filled in, its first sentence.
            let start = why.split('%').next().unwrap().split(". ").next().unwrap();
            assert!(hidden || said.contains(start), "{start}: {said}");
        }
        // A driver without the code for it says so by the name of a setting for its build.
        let without = says(&line("compositor_init_window_pre_vulkan", "it was made without"), &[advice.clone()]);
        assert!(without.contains("made without the part that shows pictures") && !without.contains("XRT_"), "{without}");
        assert!(texts::no_picture("").contains("it can't use the headset's display."));
        let _ = fs::remove_dir_all(&d);
    }

    /// Lines of a try on the real headset, in pieces as they arrive.
    #[test]
    fn a_service_without_a_picture_is_noticed() {
        let d = folder("watch");
        let f = d.join("monado.log");
        let mut w = Watch::new(&f);
        w.look(); // not there yet
        let add = |t: &str| fs::OpenOptions::new().create(true).append(true).open(&f).unwrap().write_all(t.as_bytes()).unwrap();
        add("[    0.146] DEBUG [comp_main_create_system_compositor] Doing init 00000281D01FD540\n[    0.146] ERROR [comp_window_direct_mswin_init] The PS VR2 is connected, but NVIDIA's driver keeps its disp");
        w.look();
        add("lay from Windows, so this service can't take it.\n[    0.146] ERROR [compositor_init_window_pre_vulkan] No picture in the PS VR2 itself. Possible without it: XRT_COMPOSITOR_NULL=true\n[    0.146] ERROR [comp_main_create_system_compositor] Failed to init compositor 00000281D01FD540\n");
        w.look();
        assert_eq!(w.trouble, None);
        add("[    1.308] ERROR [ipc_server_init_system_if_available_locked] xrt_instance_create_system failed: XRT_ERROR_VULKAN [ipc_server_process.c:872]\n[    1.308] ERROR [ipc_server_main_common] ipc_server_init_system_if_available_locked failed: XRT_ERROR_VULKAN [ipc_server_process.c:1210]\n");
        w.look();
        let said = w.trouble.clone().unwrap();
        assert!(said.contains("NVIDIA's driver keeps the headset's display") && said.contains("Stop Monado OpenXR") && !said.contains("XRT_"), "{said}");
        // An app connects, and it fails again, for another reason or for none.
        add("[   20.100]  INFO [client_connected] Client 1 connected\n[   20.200] ERROR [psvr2_usb_start] Couldn't open the headset\n[   20.300] ERROR [ipc_server_init_system_if_available_locked] xrt_instance_create_system failed: XRT_ERROR_DEVICE_CREATION_FAILED\n[   20.300] ERROR [ipc_handle_instance_is_system_available] ipc_server_init_system_if_available_locked failed: XRT_ERROR_DEVICE_CREATION_FAILED\n");
        w.look();
        let said = w.trouble.clone().unwrap();
        assert!(said.ends_with("Couldn't open the headset.") && !said.contains("picture"), "{said}");
        add("[   30.100]  INFO [client_connected] Client 2 connected\n[   30.300] ERROR [x] xrt_instance_create_system failed: XRT_ERROR_VULKAN\n");
        w.look();
        assert!(w.trouble.clone().unwrap().contains("XRT_ERROR_VULKAN"));
        // One that fails near its end isn't one that worked.
        add("[   40.100]  INFO [comp_vulkan_formats_log] Supported formats:\n[   40.100] \tVK_FORMAT_R16G16B16A16_UNORM: true\n");
        w.look();
        add("[   40.200] ERROR [x] xrt_instance_create_system failed: XRT_ERROR_VULKAN\n");
        thread::sleep(AT_ONCE);
        w.look();
        assert!(w.trouble.is_some() && !w.works);
        // The headset was switched on: this one works, and the warning goes.
        add("[   50.100]  INFO [client_connected] Client 4 connected\n[   52.100]  INFO [comp_vulkan_formats_log] Supported formats:\n");
        w.look();
        assert!(w.trouble.is_some(), "not sure yet");
        thread::sleep(AT_ONCE);
        w.look();
        assert!(w.trouble.is_none() && w.works);
        // Another reason is said as it is, and without one the line itself.
        fs::write(&f, "[1] ERROR [psvr2_usb_start] Couldn't open the headset\n[1] ERROR [x] xrt_instance_create_system failed: XRT_ERROR_DEVICE_CREATION_FAILED\n").unwrap();
        let mut w = Watch::new(&f);
        w.look();
        assert!(w.trouble.unwrap().ends_with("Couldn't open the headset."));
        fs::write(&f, "[1] ERROR [x] xrt_instance_create_system failed: XRT_ERROR_VULKAN\n").unwrap();
        let mut w = Watch::new(&f);
        w.look();
        assert!(w.trouble.unwrap().contains("XRT_ERROR_VULKAN"));
        let _ = fs::remove_dir_all(&d);
    }

    /// The service listens before it knows whether it can use the headset: the first Launch app waits for that, and says it.
    /// Pressed again, it goes through, as only an app makes the service try again.
    #[test]
    fn the_first_app_waits_for_the_headset() {
        let d = folder("first app");
        let write = |name: &str, text: &'static str| {
            let f = d.join(name);
            fs::write(&f, "[    0.100]  INFO [ipc_server_main_common] starting up...\n").unwrap();
            let f2 = f.clone();
            let t = thread::spawn(move || {
                thread::sleep(Duration::from_millis(300));
                fs::OpenOptions::new().append(true).open(f2).unwrap().write_all(text.as_bytes()).unwrap();
            });
            (Mutex::new(Watch::new(&f)), t)
        };
        let long = Duration::from_secs(20);
        let (bad, t) = write("bad.log", "[1] ERROR [a] Couldn't open the headset\n[1] ERROR [b] xrt_instance_create_system failed: XRT_ERROR_VULKAN\n");
        let said = first_try(&bad, &|| true, long).unwrap_err();
        assert!(said.starts_with("The app wasn't started.") && said.contains("Couldn't open the headset") && said.contains("pressed again"), "{said}");
        t.join().unwrap();
        assert_eq!(bad.lock().unwrap().instead(), None, "pressed again");
        assert!(bad.lock().unwrap().instead().is_some(), "and once more, if that failed too");
        let (good, t) = write("good.log", "[2]  INFO [comp_vulkan_formats_log] Supported formats:\n");
        assert_eq!(first_try(&good, &|| true, long), Ok(()));
        assert!(good.lock().unwrap().works && good.lock().unwrap().instead().is_none());
        t.join().unwrap();
        // It ended, or never says anything.
        let (silent, t) = write("silent.log", "");
        assert!(first_try(&silent, &|| false, long).unwrap_err().contains("ended"));
        assert_eq!(first_try(&silent, &|| true, Duration::from_millis(200)), Ok(()));
        t.join().unwrap();
        let _ = fs::remove_dir_all(&d);
    }

    /// Launch app itself waits for that: with a service that listens and hasn't said yet how its first try went, nothing is
    /// started, and nothing after it has failed.
    #[test]
    fn launch_app_waits_for_the_first_try() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("launch");
        let d = folder("launch app");
        let (log, app, started) = (d.join("monado.log"), d.join("app.cmd"), d.join("started.txt"));
        fs::write(&log, "[    0.100]  INFO [ipc_server_main_common] starting up...\n").unwrap();
        fs::write(&app, "@echo off\r\necho yes>started.txt\r\n").unwrap();
        let mut l = Launcher::new(background::Wake::default());
        (l.cfg.monado_build, l.app_path) = (d.display().to_string(), app.display().to_string());
        // Any program that goes on for a while, in the service's place.
        let program = l.cfg.service_program();
        fs::create_dir_all(program.parent().unwrap()).unwrap();
        fs::copy(PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join(r"System32\ping.exe"), &program).unwrap();
        let mut c = quiet(Command::new(&program).args(["-n", "60", "127.0.0.1"])).stdin(Stdio::null()).stdout(Stdio::null()).spawn().unwrap();
        let line = Lifeline::of(&mut c);
        l.service = Some((c, line));
        l.win.watch = Some(Arc::new(Mutex::new(Watch::new(&log))));
        LISTENS.store(true, Ordering::SeqCst);
        let press = |l: &mut Launcher| {
            l.status.lock().unwrap().steamvr = false; // the user's may run
            l.launch_app();
            assert!(l.app_launching(), "{}", l.message);
        };
        let done = |l: &mut Launcher| {
            let t0 = Instant::now();
            while l.app_launching() {
                assert!(t0.elapsed() < Duration::from_secs(40));
                thread::sleep(Duration::from_millis(50));
            }
            l.app_launched();
        };
        press(&mut l);
        thread::sleep(Duration::from_secs(1));
        assert!(l.app_launching() && !started.exists(), "it didn't wait");
        let failed = "[1] ERROR [a] Couldn't open the headset\n[1] ERROR [b] xrt_instance_create_system failed: XRT_ERROR_VULKAN\n";
        fs::OpenOptions::new().append(true).open(&log).unwrap().write_all(failed.as_bytes()).unwrap();
        done(&mut l);
        assert!(l.app.is_none() && !started.exists() && l.message.starts_with("The app wasn't started."), "{}", l.message);
        press(&mut l);
        done(&mut l);
        l.app.take().unwrap_or_else(|| panic!("{}", l.message)).wait().unwrap();
        assert!(started.exists());
        LISTENS.store(false, Ordering::SeqCst);
        let (c, _) = l.service.as_mut().unwrap();
        c.kill().unwrap();
        c.wait().unwrap();
        drop(l);
        let _ = fs::remove_dir_all(&d);
    }

    /// A real headset can be plugged in: with this, the prober asks the builder of the simulated one before ours, and takes it
    /// (target_lists.c, p_create_system), so ours never opens anything. No window either.
    fn simulated() {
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
            assert!(!l.win.task.see(|w| w.running), "nothing is downloaded");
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
        // The copy has this profile too: it gets this one's environment.
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("never alone");
        assert!(!service_listens(), "someone's service runs");
        let program = Path::new(&build).join(r"bin\monado-service.exe");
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
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("real service");
        assert!(!service_listens(), "someone's service runs");
        let d = folder("service");
        let mut l = Launcher::new(crate::background::Wake::default());
        (l.cfg.monado_build, l.cfg.test_kit) = (build, d.display().to_string());
        assert!(Path::new(&l.cfg.install_dir).starts_with(&h.1), "{}", l.cfg.install_dir);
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
