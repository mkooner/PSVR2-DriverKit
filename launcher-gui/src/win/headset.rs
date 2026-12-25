// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The PS VR2's display for monado-service on an NVIDIA card. NVIDIA's driver keeps it from Windows, and monado-service can only
//! take a display that Windows knows. bin\headset-visibility.exe shows it to Windows for as long as we hold its stdin open, and
//! hides it again once monado-service has ended; what it says is at the top of its source, headset_visibility.c. Its watcher
//! hides it when that program can't any more. With an AMD or Intel card alone, or with the headset on one that lets Windows see
//! it, none of this happens. On a PC with two cards only NVIDIA's driver can say that the headset isn't on its card.

use super::{quiet, texts};
use std::fs;
use std::io::{BufRead, BufReader};
use std::os::windows::io::{AsHandle, AsRawHandle, OwnedHandle};
use std::path::{Path, PathBuf};
use std::process::{ChildStdin, Command, Stdio};
use std::sync::{
    atomic::{AtomicBool, Ordering},
    Arc, Mutex,
};
use std::thread;
use std::time::{Duration, Instant};
use windows::Devices::Display::Core::{DisplayManager, DisplayManagerOptions};
use windows::Devices::Display::DisplayMonitorDescriptorKind;
use windows_sys::Win32::Foundation::WAIT_OBJECT_0;
use windows_sys::Win32::Graphics::Gdi::{EnumDisplayDevicesW, DISPLAY_DEVICEW};
use windows_sys::Win32::System::Threading::WaitForSingleObject;

/// In the driver's folder.
pub const PROGRAM: &str = r"bin\headset-visibility.exe";

/// How long the program may take to show the headset. It gives NVIDIA's driver 15 s for an answer itself.
const SHOWN_WITHIN: Duration = Duration::from_secs(60);
/// How long Windows may take to list the headset's display after that.
const LISTED_WITHIN: Duration = Duration::from_secs(if cfg!(test) { 2 } else { 15 });
/// How long the program may take to hide it: up to 30 s for monado-service to end, then the driver.
const HIDDEN_WITHIN: Duration = Duration::from_secs(50);

/// A stdin that ends its program when it's closed.
pub type Line = Arc<Mutex<Option<ChildStdin>>>;

/// What the program has said so far.
#[derive(Default)]
struct Said {
    shown: bool,
    /// The first line that says why it isn't shown.
    why: Option<String>,
    /// Why it hides the headset again.
    closing: Option<String>,
    /// Some: it said at its end whether it's hidden.
    hidden: Option<bool>,
    /// Hidden, but NVIDIA's driver doesn't give the display to SteamVR: why.
    taken: Option<String>,
    /// Hidden, but that couldn't be tried: why.
    unchecked: Option<String>,
    /// It said its last word, or is gone.
    over: bool,
}

/// The program, while it runs.
struct Hold {
    line: Line,
    process: OwnedHandle,
    said: Mutex<Said>,
    /// monado-service's: that has to end before the headset is hidden, however that came.
    service: Mutex<Option<Line>>,
}

impl Hold {
    fn start(program: &Path, log: &Path) -> std::io::Result<Arc<Hold>> {
        let mut cmd = Command::new(program);
        cmd.arg("hold").arg("--log").arg(log).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null());
        if let Some(dir) = program.parent() {
            cmd.current_dir(dir);
        }
        let mut c = quiet(&mut cmd).spawn()?;
        let hold = Arc::new(Hold { line: Arc::new(Mutex::new(c.stdin.take())), process: c.as_handle().try_clone_to_owned()?, said: Default::default(), service: Default::default() });
        let (out, me) = (c.stdout.take(), hold.clone());
        thread::spawn(move || {
            for line in BufReader::new(out.unwrap()).lines().map_while(Result::ok) {
                me.hear(line.trim());
            }
            me.said.lock().unwrap().over = true;
            me.end_service();
        });
        Ok(hold)
    }

    fn hear(&self, line: &str) {
        let mut said = self.said.lock().unwrap();
        match line.split_once(' ').unwrap_or((line, "")) {
            ("shown", _) => said.shown = true,
            ("closing", why) => said.closing = Some(why.into()),
            ("trying", _) => (said.hidden, said.unchecked) = (Some(true), Some("the check ended before its answer".into())),
            ("hidden", _) => (said.hidden, said.unchecked) = (Some(true), None),
            ("taken", why) => (said.hidden, said.taken) = (Some(true), Some(why.into())),
            ("unchecked", why) => (said.hidden, said.unchecked) = (Some(true), Some(why.into())),
            ("visible", _) => said.hidden = Some(false),
            _ if !said.shown && said.why.is_none() => said.why = Some(line.into()),
            _ => {}
        }
        let closing = said.closing.is_some();
        drop(said);
        if closing {
            self.end_service();
        }
    }

    fn end_service(&self) {
        if let Some(line) = self.service.lock().unwrap().as_ref() {
            line.lock().unwrap().take();
        }
    }

    fn see<R>(&self, f: impl FnOnce(&Said) -> R) -> R {
        f(&self.said.lock().unwrap())
    }

    fn cut(&self) {
        self.line.lock().unwrap().take();
    }

    fn wait_for_end(&self, time: Duration) -> bool {
        // SAFETY: an open handle.
        unsafe { WaitForSingleObject(self.process.as_raw_handle(), time.as_millis() as u32) == WAIT_OBJECT_0 }
    }

    /// After its end: what the user should know, if anything.
    fn at_the_end(&self) -> Option<String> {
        self.see(|s| match (s.hidden, s.closing.as_deref()) {
            (Some(false), _) => Some(texts::STILL_SHOWN.into()),
            _ if !s.shown => None,
            (Some(true), Some("steamvr")) => Some(texts::HIDDEN_FOR_STEAMVR.into()),
            _ if s.taken.is_some() => s.taken.as_deref().map(texts::still_taken),
            _ if s.unchecked.is_some() => s.unchecked.as_deref().map(texts::unchecked),
            (Some(true), Some("asked")) => Some(texts::HIDDEN_AGAIN.into()),
            (Some(true), _) => Some(texts::SERVICE_AND_HIDDEN.into()),
            (None, _) => Some(texts::WATCHER_HIDES.into()),
        })
    }
}

/// One Start Monado OpenXR, from the switch to its end.
#[derive(Default)]
struct Start {
    cancelled: AtomicBool,
    hold: Mutex<Option<Arc<Hold>>>,
    /// Ok: monado-service can be started now.
    result: Mutex<Option<Result<(), String>>>,
}

impl Start {
    fn end(&self) {
        self.cancelled.store(true, Ordering::SeqCst);
        if let Some(h) = self.hold.lock().unwrap().as_ref() {
            h.cut();
        }
    }

    fn cancelled(&self) -> bool {
        self.cancelled.load(Ordering::SeqCst)
    }

    /// Shows the headset to Windows, if it isn't, and waits until Windows has its display. Err: why monado-service shouldn't start.
    /// @p elsewhere: the headset is on, and there is another maker's card.
    fn work(&self, program: &Path, log: &Path, before: Option<Arc<Start>>, elsewhere: bool) -> Result<(), String> {
        // The last one may still wait for monado-service to end.
        if let Some(h) = before.and_then(|b| b.hold.lock().unwrap().clone()) {
            h.cut();
            if !h.wait_for_end(HIDDEN_WITHIN) {
                return Err(texts::not_switched("busy"));
            }
        }
        if self.cancelled() {
            return Err(String::new());
        }
        if listed() {
            return Ok(());
        }
        let hold = Hold::start(program, log).map_err(|e| texts::not_switched(&format!("failed {} can't be started: {e}", program.display())))?;
        *self.hold.lock().unwrap() = Some(hold.clone());
        if self.cancelled() {
            hold.cut();
        }
        let until = |within: Duration, done: &dyn Fn() -> bool| {
            let t0 = Instant::now();
            while !done() {
                if t0.elapsed() > within || self.cancelled() || hold.see(|s| s.over || s.closing.is_some()) {
                    return false;
                }
                thread::sleep(Duration::from_millis(50));
            }
            true
        };
        let shown = until(SHOWN_WITHIN, &|| hold.see(|s| s.shown));
        if !shown && !self.cancelled() && hold.see(|s| on_the_other_card(s.why.as_deref(), elsewhere)) {
            // Nothing was switched, so there is nothing to switch back. monado-service says what's wrong with the other card.
            hold.wait_for_end(HIDDEN_WITHIN);
            *self.hold.lock().unwrap() = None;
            return Ok(());
        }
        let why = if !shown {
            hold.see(|s| texts::not_switched(s.why.as_deref().unwrap_or("failed")))
        } else if !until(LISTED_WITHIN, &listed) {
            texts::NOT_LISTED.into()
        } else {
            return Ok(());
        };
        // Hidden again before it's said: then the user can press Start again.
        hold.cut();
        hold.wait_for_end(HIDDEN_WITHIN);
        // (The reader can be a moment behind its end.)
        let t0 = Instant::now();
        while !hold.see(|s| s.over) && t0.elapsed() < Duration::from_secs(1) {
            thread::sleep(Duration::from_millis(10));
        }
        Err(match hold.at_the_end() {
            Some(end) if !self.cancelled() || hold.see(|s| s.hidden == Some(false) || s.taken.is_some()) => format!("{why} {end}"),
            _ => why,
        })
    }
}

/// The switch, as the app sees it.
#[derive(Default)]
pub struct Headset {
    start: Option<Arc<Start>>,
    /// monado-service isn't started yet.
    switching: bool,
}

/// The one that runs, for the end of the session.
static RUNS: Mutex<Option<Arc<Start>>> = Mutex::new(None);

impl Headset {
    /// Starts switching the headset over, on a thread. @p program is there, @p log is a new file for it. @p elsewhere: see
    /// [`Start::work`].
    pub fn begin(&mut self, program: PathBuf, log: PathBuf, elsewhere: bool) {
        let (start, before) = (Arc::new(Start::default()), self.start.take());
        (self.start, self.switching) = (Some(start.clone()), true);
        *RUNS.lock().unwrap() = Some(start.clone());
        thread::spawn(move || {
            let r = start.work(&program, &log, before, elsewhere);
            *start.result.lock().unwrap() = Some(r);
        });
    }

    pub fn switching(&self) -> bool {
        self.switching
    }

    /// Once: whether monado-service can be started now.
    pub fn ready(&mut self) -> Option<Result<(), String>> {
        let r = self.start.as_ref().filter(|_| self.switching)?.result.lock().unwrap().take()?;
        self.switching = false;
        if r.is_err() {
            self.start = None; // it's over, and said all
        }
        Some(r)
    }

    /// monado-service runs, and ends when @p line is cut.
    pub fn service_runs(&self, line: Line) {
        if let Some(h) = self.hold() {
            *h.service.lock().unwrap() = Some(line);
            // It ended just before.
            if h.see(|s| s.over || s.closing.is_some()) {
                h.end_service();
            }
        }
    }

    /// Hides the headset again as soon as monado-service has ended: the program waits for that itself.
    pub fn end(&mut self) {
        self.switching = false;
        if let Some(s) = &self.start {
            s.end();
        }
    }

    /// Once, after its end: what to tell the user.
    pub fn ended(&mut self) -> Option<String> {
        let h = self.hold().filter(|h| !self.switching && h.see(|s| s.over))?;
        self.start = None;
        h.at_the_end()
    }

    fn hold(&self) -> Option<Arc<Hold>> {
        self.start.as_ref()?.hold.lock().unwrap().clone()
    }
}

/// Whether the headset is shown to Windows by us, or about to be.
pub fn runs() -> bool {
    RUNS.lock().unwrap().as_ref().and_then(|s| s.hold.lock().unwrap().clone()).is_some_and(|h| !h.wait_for_end(Duration::ZERO))
}

/// The end of the session, after monado-service's.
pub fn end_with_windows() {
    if let Some(s) = RUNS.lock().unwrap().take() {
        s.end();
        if let Some(h) = s.hold.lock().unwrap().clone() {
            h.wait_for_end(HIDDEN_WITHIN);
        }
    }
}

/// Whether this PC has an NVIDIA card, from Windows' list.
pub fn nvidia_card() -> bool {
    #[cfg(test)]
    return tests::NVIDIA.load(Ordering::SeqCst);
    #[cfg(not(test))]
    has_card("PCI\\VEN_10DE")
}

/// Whether it has one of AMD's or Intel's.
pub fn other_card() -> bool {
    #[cfg(test)]
    return tests::OTHER.load(Ordering::SeqCst);
    #[cfg(not(test))]
    ["PCI\\VEN_1002", "PCI\\VEN_8086"].iter().any(|id| has_card(id))
}

/// NVIDIA's driver knows no PS VR2 (@p said, the switch's word), but it's on, and there is a card it can be on instead.
fn on_the_other_card(said: Option<&str>, elsewhere: bool) -> bool {
    elsewhere && said == Some("no-headset")
}

#[cfg_attr(test, allow(dead_code))]
fn has_card(id: &str) -> bool {
    (0..).map_while(display_device).any(|d| d.to_ascii_uppercase().starts_with(id))
}

/// The hardware ID of Windows' graphics card number @p n, one for each of its outputs.
fn display_device(n: u32) -> Option<String> {
    // SAFETY: a structure with its size, filled in by the call.
    unsafe {
        let mut d: DISPLAY_DEVICEW = std::mem::zeroed();
        d.cb = size_of::<DISPLAY_DEVICEW>() as u32;
        (EnumDisplayDevicesW(std::ptr::null(), n, &mut d, 0) != 0).then(|| super::text(&d.DeviceID))
    }
}

/// EDID bytes 8 to 11, as in the driver (comp_mswin_headset.cpp): the PS VR2, also under the maker of headset-display.ps1.
const PS_VR2: [[u8; 4]; 2] = [[0x4d, 0xd9, 0x07, 0xc2], [0x62, 0x54, 0x07, 0xc2]];

/// Whether Windows lists the headset's display, so that monado-service can take it. Only asks Windows.
fn listed() -> bool {
    #[cfg(test)]
    return tests::listed();
    #[cfg(not(test))]
    windows_lists(&PS_VR2).unwrap_or(false)
}

#[cfg_attr(test, allow(dead_code))]
fn windows_lists(makers: &[[u8; 4]]) -> windows::core::Result<bool> {
    let manager = DisplayManager::Create(DisplayManagerOptions::None)?;
    let mut found = false;
    for target in manager.GetCurrentTargets()? {
        let edid = target.TryGetMonitor().and_then(|m| m.GetDescriptor(DisplayMonitorDescriptorKind::Edid));
        found |= target.IsConnected()? && edid.is_ok_and(|e| makers.iter().any(|m| e.get(8..12) == Some(&m[..])));
    }
    manager.Close()?;
    Ok(found)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::win::{package::tests::Home, processes_of, tests::PROFILE};
    use crate::{background, Launcher};
    use windows_sys::Win32::System::Threading::TerminateProcess;

    /// As if this PC had an NVIDIA card. (Under PROFILE.)
    pub static NVIDIA: AtomicBool = AtomicBool::new(false);
    /// And one of another maker.
    pub static OTHER: AtomicBool = AtomicBool::new(false);

    /// Windows' list, played: by what the stand-in for NVIDIA's library keeps in its file. Not with "unlisted" beside it.
    pub fn listed() -> bool {
        let Some(d) = std::env::var_os("HV_STANDIN_FOLDER").map(PathBuf::from) else { return false };
        fs::read(d.join("state")).is_ok_and(|s| s == b"0") && !d.join("unlisted").exists()
    }

    #[test]
    fn the_programs_words() {
        let all = [("refused -212 NVAPI_INCORRECT_VENDOR", "-212"), ("error -1 NVAPI_ERROR", "-1 NVAPI_ERROR"), ("no-headset", "Turn it on"), ("not-hidden", "off and on"), ("several", "Unplug"), ("running vrserver.exe", "vrserver.exe is running"), ("busy", "in a moment"), ("failed NVIDIA's driver is older than 361.75", "older than 361.75."), ("failed", "unexpectedly")];
        let source = include_str!("../../../monado/src/xrt/targets/headset_visibility/headset_visibility.c");
        for said in ["trying", "hidden", "unchecked", "taken"] {
            assert!(source.contains(&format!("\n *   {said} ")) && source.contains(&format!("tell(\"{said}")), "the program doesn't say {said}");
        }
        for (said, has) in all {
            let text = texts::not_switched(said);
            assert!(text.starts_with("Monado OpenXR wasn't started: ") && text.contains(has) && text.ends_with(['.', '?']) && !text.ends_with(".."), "{said}: {text}");
            assert!(source.contains(&format!("\n *   {}", said.split(' ').next().unwrap())), "the program doesn't say {said} any more");
        }
    }

    #[test]
    fn which_card_the_headset_is_on() {
        assert!(on_the_other_card(Some("no-headset"), true));
        // Off, or there is only the NVIDIA card: as before.
        assert!(!on_the_other_card(Some("no-headset"), false));
        // Anything else is NVIDIA's own trouble with a headset that it has.
        for said in ["not-hidden", "several", "refused -212 NVAPI_INCORRECT_VENDOR", "error -1 NVAPI_ERROR", "busy"] {
            assert!(!on_the_other_card(Some(said), true), "{said}");
        }
        assert!(!on_the_other_card(None, true));
    }

    /// Windows' own answers can be read; which displays there are is the PC's.
    #[test]
    fn windows_answers() {
        assert!(!windows_lists(&[[0; 4]]).unwrap());
        assert!(!has_card("PCI\\VEN_NONE"));
        println!("NVIDIA card: {}, headset listed: {}", has_card("PCI\\VEN_10DE"), windows_lists(&PS_VR2).unwrap());
    }

    /// monado-service's place: ends a second after its stdin was closed, and keeps how the headset was then.
    const SERVICE: &str = r#"using System; using System.IO; using System.Threading; static class P { static void Main() {
        string d = Environment.GetEnvironmentVariable("HV_STANDIN_FOLDER"); File.AppendAllText(d + "\\started", "x");
        Console.In.ReadToEnd(); Thread.Sleep(1000); File.Copy(d + "\\state", d + "\\state-at-the-services-end", true); } }"#;

    struct Try {
        l: Launcher,
        d: PathBuf,
    }

    impl Try {
        fn new(h: &Home, name: &str, play: &str) -> Try {
            let d = h.1.join(name);
            // (There already: another copy of this test started them, and they still run.)
            if !d.exists() {
                fs::create_dir_all(d.join("bin")).unwrap();
                let from = PathBuf::from(std::env::var("DRIVERKIT_TEST_SWITCH").expect("the folder with headset-visibility-test.exe"));
                fs::copy(from.join("headset-visibility-test.exe"), d.join(PROGRAM)).unwrap();
                fs::copy(from.join("headset-stand-in.dll"), d.join(r"bin\headset-stand-in.dll")).unwrap();
                fs::copy(h.1.join("service.exe"), d.join(r"bin\monado-service.exe")).unwrap();
                fs::write(d.join("openxr_monado.json"), "{}").unwrap();
            }
            for (k, v) in [("HV_STANDIN_FOLDER", d.to_str().unwrap()), ("HV_STANDIN_PLAY", play), ("HV_TEST_SERVICE", "monado-service.exe")] {
                std::env::set_var(k, v);
            }
            NVIDIA.store(true, Ordering::SeqCst);
            let mut l = Launcher::new(background::Wake::default());
            (l.cfg.monado_build, l.cfg.test_kit) = (d.display().to_string(), d.display().to_string());
            Try { l, d }
        }

        fn start(&mut self) {
            *self.l.status.lock().unwrap() = Default::default(); // the user's may run
            assert!(self.l.start_service(), "{}", self.l.message);
        }

        fn until(&mut self, what: &str, done: impl Fn(&mut Try) -> bool) {
            let t0 = Instant::now();
            while !done(self) {
                assert!(t0.elapsed() < Duration::from_secs(20), "{what}: {}\n{}", self.l.message, self.log());
                self.l.status.lock().unwrap().steamvr = false;
                self.l.reap();
                thread::sleep(Duration::from_millis(20));
            }
        }

        fn running(&mut self) {
            self.until("the service runs", |t| t.l.service.is_some() && t.d.join("started").exists());
            assert_eq!(self.read("state"), "0", "shown while the service runs");
        }

        fn read(&self, name: &str) -> String {
            fs::read_to_string(self.d.join(name)).unwrap_or_default()
        }

        fn log(&self) -> String {
            let logs = fs::read_dir(self.d.join("logs")).into_iter().flatten().flatten();
            logs.filter(|f| f.file_name().to_string_lossy().starts_with("headset-")).map(|f| fs::read_to_string(f.path()).unwrap()).collect()
        }

        /// Hidden again, after the service had ended, and none of ours is left.
        fn all_as_before(&mut self) {
            self.until("hidden again", |t| t.read("state") == "1" && t.l.service.is_none() && processes_of(&t.d.join(PROGRAM)).is_empty());
            assert_eq!(self.read("state-at-the-services-end"), "0", "the service ended first: {}", self.log());
            assert_eq!(self.read("started"), "x", "one service");
        }
    }

    /// The whole switch, with the driver's program in its build for the tests (DRIVERKIT_TEST_SWITCH: its folder) and stand-ins
    /// for NVIDIA's library and monado-service. Not from a program that keeps what it starts in a group of its own.
    #[test]
    #[ignore = "needs the driver's test build"]
    fn the_headset_is_switched_over_and_back() {
        if std::env::var_os("DRIVERKIT_TEST_CRASH").is_some() {
            // The copy of this test that is DriverKit, and dies.
            let h = PathBuf::from(std::env::var_os("DRIVERKIT_TEST_CRASH").unwrap());
            let h = std::mem::ManuallyDrop::new(Home(None, h));
            let mut t = Try::new(&h, "app dies", "good");
            t.start();
            t.running();
            std::process::abort();
        }
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("headset");
        fs::write(h.1.join("service.cs"), SERVICE).unwrap();
        let csc = PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join(r"Microsoft.NET\Framework64\v4.0.30319\csc.exe");
        assert!(quiet(Command::new(csc).args(["/nologo", "/out:service.exe", "service.cs"]).current_dir(&h.1)).status().unwrap().success());

        let mut t = Try::new(&h, "start and stop", "good");
        t.start();
        assert!(t.l.message.starts_with("Switching") && t.l.openxr_on());
        t.start(); // pressed twice
        t.running();
        t.start();
        t.l.stop_service();
        t.all_as_before();
        t.until("said", |t| t.l.message == texts::HIDDEN_AGAIN);
        assert!(t.read("calls").contains(" give ") && !t.d.join("owned").exists(), "taken and given back: {}", t.read("calls"));
        // And once more.
        fs::remove_file(t.d.join("started")).unwrap();
        thread::sleep(Duration::from_millis(1100)); // another log
        t.start();
        t.running();
        t.l.stop_service();
        t.all_as_before();
        println!("start and stop: ok");

        // After it, the driver is asked for the display as SteamVR asks for it.
        let taken = |why: &str| texts::still_taken(why);
        for (play, says, takes, gives) in [
            ("no-hdcp", texts::HIDDEN_AGAIN.into(), 1, 1),
            ("in-use-twice", texts::HIDDEN_AGAIN.into(), 3, 1),
            ("in-use", taken("-213 NVAPI_DISPLAY_IN_USE"), 5, 0),
            ("no-mode", taken("no 4000x2040"), 0, 0),
            ("give-error", taken("-5 another one"), 1, 1),
            ("hang-take", taken("NVIDIA's driver doesn't answer"), 1, 0),
            ("crash-take", taken("the check crashed"), 1, 0),
            ("no-take", texts::unchecked("NVIDIA's driver doesn't have the function for it"), 0, 0),
            ("old-modes", texts::HIDDEN_AGAIN.into(), 1, 1),
            ("list-fails", texts::unchecked("the driver doesn't list the headset"), 0, 0),
            ("turned-off", texts::unchecked("the headset is off or unplugged"), 0, 0),
            ("die-owning", texts::unchecked("the check ended before its answer"), 1, 0),
            ("shutdown", texts::unchecked("Windows is shutting down"), 0, 0),
        ] {
            let mut t = Try::new(&h, &format!("check {play}"), play);
            t.start();
            t.running();
            t.l.stop_service();
            t.all_as_before();
            t.until("said", |t| t.l.message == says);
            let calls = t.read("calls");
            let after = calls.split(" on maker").nth(1).unwrap();
            let count = |what: &str| after.matches(what).count();
            assert_eq!((calls.matches(" take ").count(), count(" take "), count(" give ")), (takes, takes, gives), "{play}: {calls}");
            println!("check, {play}: ok");
        }

        // By hand, as the undo text says it.
        let t = Try::new(&h, "hide", "good");
        fs::write(t.d.join("state"), "0").unwrap();
        let out = quiet(Command::new(t.d.join(PROGRAM)).arg("hide")).stdin(Stdio::null()).output().unwrap();
        let words = String::from_utf8_lossy(&out.stdout);
        assert!(out.status.success() && words.contains("SteamVR can have the display") && t.read("state") == "1" && !t.d.join("owned").exists(), "{words}");
        println!("hide: ok");

        let steamvr = h.1.join("hv-steamvr.exe");
        fs::copy(PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join(r"System32\ping.exe"), &steamvr).unwrap();
        let start_steamvr = || quiet(Command::new(&steamvr).args(["-n", "30", "127.0.0.1"])).stdout(Stdio::null()).spawn().unwrap();

        let mut t = Try::new(&h, "SteamVR during the check", "in-use");
        t.start();
        t.running();
        t.l.stop_service();
        t.until("the first try", |t| t.read("calls").contains(" take "));
        t.l.start_steamvr_with(&[]);
        assert!(t.l.steamvr.is_none() && t.l.message == texts::SWITCHES_BACK, "{}", t.l.message);
        let mut c = start_steamvr();
        t.all_as_before();
        t.until("said", |t| t.l.message == texts::unchecked("SteamVR was started"));
        c.kill().unwrap();
        c.wait().unwrap();
        println!("SteamVR during the check: ok");

        let mut t = Try::new(&h, "launch app", "good");
        let app = t.d.join("app.cmd");
        fs::write(&app, "@echo off\r\necho yes>app-started\r\n").unwrap();
        t.l.app_path = app.display().to_string();
        t.l.status.lock().unwrap().steamvr = false;
        t.l.launch_app();
        assert!(t.l.app_launching() && t.l.service.is_none(), "{}", t.l.message);
        t.running();
        assert!(t.l.app_launching() && !t.d.join("app-started").exists(), "it waits for the service");
        crate::win::tests::LISTENS.store(true, Ordering::SeqCst);
        let log = fs::read_dir(t.d.join("logs")).unwrap().flatten().map(|f| f.path()).find(|p| p.file_name().unwrap().to_string_lossy().starts_with("monado-")).unwrap();
        fs::write(log, "[2]  INFO [comp_vulkan_formats_log] Supported formats:\n").unwrap();
        t.until("the app started", |t| t.d.join("app-started").exists());
        crate::win::tests::LISTENS.store(false, Ordering::SeqCst);
        t.l.stop_service();
        t.all_as_before();
        println!("launch app: ok");

        for (play, says) in [("off-refused", "refused to hand over the headset (-212"), ("vendor", "refused to hand over the headset (-212"), ("none", "the headset is off")] {
            let mut t = Try::new(&h, play, play);
            t.start();
            t.until("not switched", |t| !t.l.openxr_on());
            assert!(t.l.message.contains(says), "{play}: {}", t.l.message);
            assert!(!t.d.join("started").exists() && t.read("state") != "0");
            assert!(!t.read("calls").contains(" on maker"), "nothing after a refusal: {}", t.read("calls"));
            t.until("no watcher", |t| processes_of(&t.d.join(PROGRAM)).is_empty());
            println!("{play}: ok");
        }

        // Two cards, and the headset on the other one: the switch does nothing, monado-service starts, and Stop ends it.
        let mut t = Try::new(&h, "other card", "none");
        OTHER.store(true, Ordering::SeqCst);
        t.l.status.lock().unwrap().steamvr = false;
        t.l.status.lock().unwrap().headset = true;
        assert!(t.l.start_service(), "{}", t.l.message);
        t.until("the service runs", |t| t.l.service.is_some() && t.d.join("started").exists());
        assert!(!t.read("calls").contains(" on maker") && !t.read("calls").contains(" off maker"), "{}", t.read("calls"));
        thread::sleep(Duration::from_secs(1));
        t.l.reap();
        assert!(t.l.service.is_some(), "it goes on");
        t.l.stop_service();
        t.until("ended", |t| processes_of(&t.d.join(r"bin\monado-service.exe")).is_empty() && !t.l.openxr_on());
        assert!(t.read("state") != "0" && processes_of(&t.d.join(PROGRAM)).is_empty());
        OTHER.store(false, Ordering::SeqCst);
        println!("other card: ok");

        for stop in [false, true] {
            let mut t = Try::new(&h, if stop { "stop while switching" } else { "never listed" }, "good");
            fs::write(t.d.join("unlisted"), "").unwrap();
            t.start();
            t.until("shown", |t| t.read("state") == "0");
            if stop {
                t.l.stop_service();
            }
            t.until("hidden again", |t| t.read("state") == "1" && !t.l.openxr_on() && processes_of(&t.d.join(PROGRAM)).is_empty());
            assert!(!t.d.join("started").exists());
            assert!(stop || t.l.message.starts_with(texts::NOT_LISTED), "{}", t.l.message);
            println!("not listed, stopped {stop}: ok");
        }

        let mut t = Try::new(&h, "service dies", "good");
        t.start();
        t.running();
        fs::write(t.d.join("state-at-the-services-end"), "0").unwrap(); // it can't any more
        t.l.service.as_mut().unwrap().0.kill().unwrap();
        t.all_as_before();
        println!("service dies: ok");

        let mut t = Try::new(&h, "helper dies", "good");
        t.start();
        t.running();
        let hold = t.l.win.headset.hold().unwrap();
        // SAFETY: an open handle.
        assert!(unsafe { TerminateProcess(hold.process.as_raw_handle(), 9) } != 0);
        t.all_as_before();
        assert_eq!(t.l.message, texts::WATCHER_HIDES);
        println!("helper dies: ok");

        let mut t = Try::new(&h, "steamvr", "good");
        t.start();
        t.running();
        let mut c = start_steamvr();
        t.until("hidden for SteamVR", |t| t.read("state") == "1" && t.l.service.is_none() && t.l.message == texts::HIDDEN_FOR_STEAMVR);
        c.kill().unwrap();
        c.wait().unwrap();
        assert!(!t.read("calls").contains(" take "), "SteamVR takes it itself");
        println!("SteamVR: ok");

        let me = std::env::current_exe().unwrap();
        let out = Command::new(me).args(["--exact", "win::headset::tests::the_headset_is_switched_over_and_back", "--ignored"]).env("DRIVERKIT_TEST_CRASH", &h.1).stdin(Stdio::null()).output().unwrap();
        assert!(!out.status.success());
        let mut t = Try::new(&h, "app dies", "good");
        assert!(t.d.join("started").exists(), "{}", String::from_utf8_lossy(&out.stdout));
        t.all_as_before();
        println!("app dies: ok");
        NVIDIA.store(false, Ordering::SeqCst);
    }
}
