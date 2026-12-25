// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! SteamVR's files, which the kit's scripts change too (windows/app-scripts.md). For the time of a session launch-steamvr.ps1
//! has Sony's driver switched off, and a record beside openvrpaths.vrpath of how it was. When the PC went off in the middle,
//! the record is still there and Sony's driver still off: the app then has the script put it all back. What the app changes
//! in those files itself waits for that, and takes the scripts' own locks.

use super::{before, container_problems, launcher::powershell, process_running, same_path};
use crate::{external_drivers, openvrpaths_file, runtime_problem, write_external_drivers};
use std::ffi::OsString;
use std::fs;
use std::os::windows::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};
use windows_sys::Win32::Storage::FileSystem::FILE_FLAG_DELETE_ON_CLOSE;

const RECORD: &str = ".psvr2-driverkit-session";
const COPY: &str = ".psvr2-driverkit-session.copy";
/// Held by a start of SteamVR as long as it runs, and by a putting back.
const RUNNING: &str = ".psvr2-driverkit-session.running";
/// Held while the files are changed.
const LOCK: &str = ".psvr2-driverkit-session.lock";

pub const BACK: &str = "The last SteamVR session with our driver was cut off: SteamVR's setup is now back as it was before, with Sony's driver.";

/// How long until it's tried again, while SteamVR or another start runs.
const AGAIN: Duration = Duration::from_secs(30);

fn beside(end: &str) -> PathBuf {
    let mut name = OsString::from(openvrpaths_file());
    name.push(end);
    name.into()
}

fn record_there() -> bool {
    [RECORD, COPY].iter().any(|r| beside(r).exists())
}

/// Whether SteamVR runs, as the scripts look at it. (Tests give their own answer: the user's SteamVR may run.)
pub fn runs() -> bool {
    !cfg!(test) && (process_running("vrserver") || process_running("vrmonitor"))
}

/// What came of putting SteamVR's setup back.
#[derive(Debug, PartialEq)]
pub enum Put {
    /// It was as it should be.
    Nothing,
    Back,
    /// Not while SteamVR, or another start of it, runs.
    Later(String),
    Failed(String),
    /// The record was damaged, and is set aside now: what the user has to do.
    ByHand(String),
}

/// One at a time in this app; the scripts' locks are for the others.
static AT_IT: Mutex<()> = Mutex::new(());

/// Has @p script put SteamVR's setup back, if there is a record and SteamVR is closed.
pub fn put_back(script: &Path, steamvr_runs: &dyn Fn() -> bool) -> Put {
    let _turn = AT_IT.lock().unwrap_or_else(|e| e.into_inner());
    if !record_there() {
        return Put::Nothing;
    }
    if steamvr_runs() {
        return Put::Later("Close SteamVR first.".into());
    }
    if !script.is_file() {
        return Put::Failed(format!("{} is missing: unpack the whole package together.", script.display()));
    }
    let out = match powershell(script).arg("-Restore").output() {
        Ok(out) => out,
        Err(e) => return Put::Failed(format!("Couldn't start {}: {e}.", script.display())),
    };
    let why = || reason(&(String::from_utf8_lossy(&out.stderr) + "\n" + &*String::from_utf8_lossy(&out.stdout)));
    match out.status.code() {
        Some(0) if !record_there() => Put::Back,
        Some(0) => Put::Failed("launch-steamvr.ps1 -Restore ended, but its record of the setup is still there.".into()),
        Some(3) => Put::Later(why()),
        _ => match by_hand(&set_aside()).filter(|_| !record_there()) {
            Some(steps) => Put::ByHand(steps),
            None => Put::Failed(why()),
        },
    }
}

/// Records that the scripts couldn't read and gave another name (openvr_paths.ps1, Read-Record), until a later session has
/// dealt with them and they get another one again: what they said is lost, and Sony's driver may still be off.
pub fn set_aside() -> Vec<PathBuf> {
    let vrpath = openvrpaths_file();
    let ours = format!("{}{RECORD}", vrpath.file_name().unwrap_or_default().to_string_lossy()).to_lowercase();
    let digits = |t: &str, n: usize| t.len() == n && t.bytes().all(|b| b.is_ascii_digit());
    let is_one = |name: &str| {
        let date = name.strip_prefix(ours.as_str()).and_then(|n| n.rsplit_once(".unreadable-")).and_then(|(_, d)| d.split_once('-'));
        date.is_some_and(|(day, time)| digits(day, 8) && digits(time, 6))
    };
    let entries = vrpath.parent().and_then(|d| fs::read_dir(d).ok()).into_iter().flatten().flatten();
    let mut all: Vec<PathBuf> = entries.filter(|e| is_one(&e.file_name().to_string_lossy().to_lowercase())).map(|e| e.path()).collect();
    all.sort();
    all
}

/// What the user can do about these (set_aside), as windows/app-scripts.md has it. None: there are none.
pub fn by_hand(files: &[PathBuf]) -> Option<String> {
    let names = files.iter().map(|f| f.display().to_string()).collect::<Vec<_>>().join(", ");
    (!files.is_empty()).then(|| {
        format!(
            "DriverKit's record of SteamVR's setup from before a session was damaged, so Sony's driver may still be switched off, and DriverKit can't tell. By hand: \
             start SteamVR from Steam. In its Settings (Advanced Settings: Show), Startup / Shutdown, Manage Add-Ons, switch playstation_vr2 on, and every other add-on that you use and that is off; switch monado_psvr2 off. \
             Under Video, set Refresh Rate and Render Resolution as you had them. Close SteamVR, and delete: {names}."
        )
    })
}

/// A script's last line that says what went wrong.
fn reason(said: &str) -> String {
    let lines = || said.lines().map(str::trim).filter(|l| !l.is_empty());
    let line = lines().rfind(|l| l.starts_with("[!!]") || l.starts_with("ERROR")).or_else(|| lines().next_back());
    let line = line.unwrap_or("the script didn't say why");
    format!("{}.", line.trim_start_matches("[!!]").trim_start_matches("ERROR:").trim().trim_end_matches('.'))
}

/// After the app's start: puts it back on a thread, later if SteamVR runs.
#[derive(Clone, Default)]
pub struct AtStart(Arc<Mutex<(bool, Option<String>)>>);

impl AtStart {
    pub fn begin(&self, script: PathBuf) {
        if !record_there() {
            // At every start, until the files are gone or dealt with.
            self.0.lock().unwrap().1 = by_hand(&set_aside());
            return;
        }
        let me = self.clone();
        me.0.lock().unwrap().0 = true;
        thread::spawn(move || loop {
            let put = put_back(&script, &runs);
            let later = matches!(put, Put::Later(_));
            *me.0.lock().unwrap() = match put {
                // A session that goes on puts it back itself when it ends.
                Put::Nothing | Put::Later(_) => (false, None),
                Put::Back => (false, Some(BACK.into())),
                Put::ByHand(steps) => (false, Some(steps)),
                Put::Failed(why) => (false, Some(format!("The last SteamVR session with our driver was cut off, and Sony's driver is still switched off: SteamVR's setup from before couldn't be put back. {why}"))),
            };
            if !later {
                return;
            }
            thread::sleep(AGAIN);
            me.0.lock().unwrap().0 = true;
        });
    }

    /// It's being done now.
    pub fn busy(&self) -> bool {
        self.0.lock().unwrap().0
    }

    /// What came of it, once.
    pub fn said(&self) -> Option<String> {
        self.0.lock().unwrap().1.take()
    }
}

/// The app's turn to change SteamVR's files, until it's dropped: the scripts wait for it.
pub struct Turn(#[allow(dead_code)] Vec<fs::File>);

/// None: not now. SteamVR or a script is at them, or the setup from before our driver has to be put back first.
pub fn turn(steamvr_runs: &dyn Fn() -> bool) -> Option<Turn> {
    if !openvrpaths_file().parent().is_some_and(Path::is_dir) {
        return Some(Turn(vec![])); // no SteamVR yet, and no place for locks: the scripts do without them too
    }
    let free = || !record_there() && !steamvr_runs();
    if !free() {
        return None;
    }
    let held: Option<Vec<fs::File>> = [RUNNING, LOCK].iter().map(|l| lock(&beside(l))).collect();
    // Looked at again: now nobody else can begin.
    held.filter(|_| free()).map(Turn)
}

pub const NOT_NOW: &str = "SteamVR's setup is being put back, try again in a moment.";
const RUNS: &str = "Nothing was changed: SteamVR runs now. Close it, then try again.";

/// Why [`turn`] gave none.
pub fn not_now(steamvr_runs: &dyn Fn() -> bool) -> &'static str {
    if steamvr_runs() { RUNS } else { NOT_NOW }
}

/// What @p f, which changes SteamVR's files, has to say; it's done in the app's turn, or not at all now.
pub fn in_turn(steamvr_runs: &dyn Fn() -> bool, f: impl FnOnce() -> String) -> String {
    match turn(steamvr_runs) {
        Some(_turn) => f(),
        None => not_now(steamvr_runs).into(),
    }
}

/*
 * Stop SteamVR.
 */

/// tools\stop-steamvr.ps1 at work, which can take 5 minutes: what it says meanwhile, and what came of it. Its output goes to a
/// file, not to this app: it goes on when DriverKit quits.
#[derive(Clone, Default)]
pub struct Stop(Arc<Mutex<Stopping>>);

#[derive(Default)]
struct Stopping {
    since: Option<Instant>,
    log: PathBuf,
    /// How it ended, to be said once.
    said: Option<String>,
    /// Why SteamVR isn't closed.
    trouble: Option<String>,
}

fn last_line(said: &str) -> &str {
    said.lines().map(str::trim).rfind(|l| !l.is_empty()).unwrap_or("").trim_start_matches("[??]").trim()
}

/// What came of it, by the script's exit code and all it said. It only looks at this user's programs, so SteamVR can still run.
fn stopped(code: Option<i32>, said: &str, still_runs: bool) -> Result<String, String> {
    match code {
        Some(0) if still_runs => Err("SteamVR still runs on this PC, but it isn't yours to stop: another user who is signed in has it open, and has to close it or sign out. (Or it was started again just now.)".into()),
        Some(0) if last_line(said).contains("by force") => Ok("SteamVR didn't close by itself, and was ended by force.".into()),
        Some(0) => Ok("SteamVR is closed.".into()),
        _ => Err(format!("SteamVR isn't closed. {}", reason(said))),
    }
}

impl Stop {
    /// Nothing, if it's at it already.
    pub fn begin(&self, script: &Path, log: PathBuf, steamvr_runs: fn() -> bool) {
        let mut s = self.0.lock().unwrap();
        if s.since.is_some() {
            return;
        }
        *s = Stopping { since: Some(Instant::now()), log: log.clone(), ..Default::default() };
        let (me, mut cmd) = (self.clone(), powershell(script));
        // Without a log it's stopped all the same.
        let file = fs::File::create(&log).ok();
        cmd.stderr(file.as_ref().and_then(|f| f.try_clone().ok()).map_or_else(Stdio::null, Stdio::from));
        cmd.stdout(file.map_or_else(Stdio::null, Stdio::from));
        thread::spawn(move || {
            let end = cmd.status();
            let said = String::from_utf8_lossy(&fs::read(&log).unwrap_or_default()).to_string();
            let end = end.map_err(|e| format!("SteamVR isn't closed. Couldn't start the script that stops it: {e}.")).and_then(|e| stopped(e.code(), &said, steamvr_runs()));
            let mut s = me.0.lock().unwrap();
            (s.since, s.trouble) = (None, end.as_ref().err().cloned());
            s.said = Some(end.unwrap_or_else(|e| e));
        });
    }

    /// What the tab says while it's at it.
    pub fn waits(&self) -> Option<String> {
        let s = self.0.lock().unwrap();
        let said = String::from_utf8_lossy(&fs::read(&s.log).unwrap_or_default()).to_string();
        s.since.map(|t| format!("Still waiting for SteamVR to close, for {} s now. It can take up to 5 minutes. {}", t.elapsed().as_secs(), last_line(&said)))
    }

    /// How it ended, once.
    pub fn said(&self) -> Option<String> {
        self.0.lock().unwrap().said.take()
    }

    /// Why SteamVR isn't closed, after the last time.
    pub fn trouble(&self) -> Option<String> {
        self.0.lock().unwrap().trouble.clone()
    }
}

/*
 * Register.
 */

const OURS: &str = "another copy of our driver";
const SONYS: &str = "Sony's PS VR2 driver (with PSVR2 Toolkit, if you installed that)";

/// What the driver in this folder, as SteamVR's list has it, is; None: nothing for the PS VR2. Windows takes no notice of
/// letter case, nor of / for \ or one at the end. A copy in a folder with another name is known by the name SteamVR has for it.
fn what_is(folder: &str) -> Option<&'static str> {
    let dir = Path::new(folder);
    let manifest = if dir.is_absolute() { fs::read_to_string(dir.join("driver.vrdrivermanifest")).unwrap_or_default() } else { String::new() };
    let manifest: serde_json::Value = serde_json::from_str(manifest.trim_start_matches('\u{feff}')).unwrap_or_default();
    let named = |name: &str| manifest["name"].as_str().is_some_and(|n| n.eq_ignore_ascii_case(name));
    if dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("steamvr-monado-psvr2")) || named("monado_psvr2") {
        Some(OURS)
    } else if folder.to_lowercase().contains("playstation vr2 app") || named("playstation_vr2") {
        Some(SONYS)
    } else {
        None
    }
}

/// The PS VR2 drivers on SteamVR's @p list that aren't @p plugin.
pub fn others(list: &[String], plugin: &Path) -> Vec<String> {
    list.iter().filter(|p| !same_path(p, plugin) && what_is(p).is_some()).cloned().collect()
}

pub fn is_a_copy_of_ours(folder: &str) -> bool {
    what_is(folder) == Some(OURS)
}

/// On the button that says yes to [`question`].
pub const YES: &str = "Unregister it and register ours";

/// What Register asks when these are on SteamVR's list.
pub fn question(others: &[String]) -> String {
    let all = others.iter().map(|p| format!("{}, in {p}", what_is(p).unwrap_or("a PS VR2 driver"))).collect::<Vec<_>>().join("; ");
    let (are, them, their) = if others.len() == 1 { ("Another PS VR2 driver is", "it", "its") } else { ("Other PS VR2 drivers are", "them", "their") };
    format!("{are} on SteamVR's list: {all}. Two PS VR2 drivers can't both run the headset. \"{YES}\" takes {them} off SteamVR's list and registers our driver. None of {their} files are deleted.")
}

#[derive(Debug, PartialEq)]
pub enum Registered {
    /// What to say, and the drivers it took off the list.
    Done(String, Vec<String>),
    /// Nothing was changed: these are on the list, and the user hasn't been asked about all of them.
    Ask(Vec<String>),
    /// Nothing was changed, and why.
    No(String),
}

/// Registers @p plugin with SteamVR, in the app's turn, instead of the other PS VR2 drivers on its list. @p shown: those the
/// user has seen and said yes to.
pub fn register(plugin: &Path, shown: &[String], steamvr_runs: &dyn Fn() -> bool) -> Registered {
    let Some(_turn) = turn(steamvr_runs) else {
        return Registered::No(not_now(steamvr_runs).into());
    };
    if let Err(e) = container_problems(plugin) {
        return Registered::No(format!("Not registered: {e}."));
    }
    // openvr_paths.ps1 (Repair-Lost) takes our driver off the list again when the copy from before that session hasn't got it.
    if let Some(steps) = by_hand(&set_aside()) {
        return Registered::No(format!("Nothing was changed: DriverKit's next start of SteamVR could take our driver off SteamVR's list again. Start and close SteamVR once on the Launcher tab, which puts right what it can, then register. Or do it yourself. {steps}"));
    }
    let failed = |e: String| Registered::No(format!("Couldn't register: {e}"));
    let (v, list) = match external_drivers() {
        Ok(read) => read,
        Err(e) => return failed(e),
    };
    let off = others(&list, plugin);
    if off.iter().any(|o| !shown.iter().any(|s| same_path(s, o))) {
        return Registered::Ask(off);
    }
    if let Err(e) = before::at_register(&list, &off) {
        return failed(e);
    }
    let mut new: Vec<String> = list.into_iter().filter(|p| !same_path(p, plugin) && !off.contains(p)).collect();
    new.push(plugin.display().to_string());
    let runtime = runtime_problem(&v);
    if let Err(e) = write_external_drivers(v, &new) {
        return failed(e);
    }
    let mut said = format!("Registered {} with SteamVR", plugin.display());
    if !off.is_empty() {
        said += &format!("; taken off SteamVR's list: {}", off.join(", "));
    }
    said += ".";
    if let Some(problem) = runtime {
        said += &format!(" {problem}");
    }
    Registered::Done(said, off)
}

/*
 * Unregister.
 */

/// Takes our driver off SteamVR's list, in the app's turn: every copy of it, however the list spells it. What it has to say.
pub fn unregister() -> String {
    take_off(&write_external_drivers)
}

fn take_off(write: &dyn Fn(serde_json::Value, &[String]) -> Result<(), String>) -> String {
    let done = || -> Result<String, String> {
        let (v, list) = external_drivers()?;
        let (ours, others): (Vec<String>, Vec<String>) = list.into_iter().partition(|p| is_a_copy_of_ours(p));
        if ours.is_empty() {
            return Ok("Nothing was changed: our driver isn't on SteamVR's list.".into());
        }
        write(v, &others)?;
        // Read again: what counts is what SteamVR finds there.
        let still: Vec<String> = external_drivers()?.1.into_iter().filter(|p| is_a_copy_of_ours(p)).collect();
        if !still.is_empty() {
            return Err(format!("our driver is still on SteamVR's list: {}. Another program may have written the list just now. Close SteamVR, then press Unregister again", still.join(", ")));
        }
        Ok("Our driver unregistered from SteamVR (the other drivers on the list are left as they are).".into())
    };
    done().unwrap_or_else(|e| format!("Couldn't unregister: {e}."))
}

/// As Enter-Lock in driverkit-common.ps1: the file is there, and nobody else's, as long as it's open.
fn lock(file: &Path) -> Option<fs::File> {
    fs::OpenOptions::new().read(true).write(true).create(true).truncate(false).share_mode(0).custom_flags(FILE_FLAG_DELETE_ON_CLOSE).open(file).ok()
}

/// What the plugin's document (windows/steamvr-plugin.md) tells users to write into settings.conf by hand. DriverKit has no
/// setting for it.
const BY_HAND: [&str; 1] = ["STEAMVR_INTERNAL="];

/// settings.conf as DriverKit writes it (@p text), with those lines of the @p file that is there.
pub fn keep_by_hand(text: String, file: &Path) -> String {
    let now = fs::read_to_string(file).unwrap_or_default();
    now.lines().filter(|l| BY_HAND.iter().any(|k| l.trim_start().starts_with(k))).fold(text, |t, l| t + l.trim() + "\n")
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::win::{package::tests::Home, tests::PROFILE};
    use crate::{background, Launcher, Target};

    /// Stand-ins for launch-steamvr.ps1.
    pub const RESTORES: &str = "param ([switch] $Restore)\r\nif (-not $Restore) { exit 1 }\r\n$f = \"$env:LOCALAPPDATA\\openvr\\openvrpaths.vrpath.psvr2-driverkit-session\"\r\nRemove-Item -LiteralPath $f\r\n'  Restored SteamVR''s settings'\r\nexit 0\r\n";
    pub const REFUSES: &str = "'  [!!] There is no room on the disk'\r\n'Nothing else to say'\r\nexit 2\r\n";
    /// As openvr_paths.ps1 does with a record that is damaged. (It may name the file or not.)
    pub const DAMAGED: &str = "$f = \"$env:LOCALAPPDATA\\openvr\\openvrpaths.vrpath.psvr2-driverkit-session\"\r\nMove-Item -LiteralPath $f \"$f.unreadable-20261224-120000\"\r\n'  [!!] the record can''t be used'\r\nexit 2\r\n";
    const WAITS: &str = "'  [!!] Another start is running.'\r\nexit 3\r\n";
    const FORGETS: &str = "'  Restored'\r\nexit 0\r\n";

    /// As a session that was cut off leaves one, in the test's own profile.
    pub fn leave_a_record() -> PathBuf {
        fs::create_dir_all(openvrpaths_file().parent().unwrap()).unwrap();
        fs::write(beside(RECORD), "{}").unwrap();
        beside(RECORD)
    }

    /// The Stop script's words and exit code reach the player: while it waits, and when SteamVR isn't closed.
    #[test]
    fn stop_says_how_it_went() {
        use crate::win::driver_tab::tests::{draw, screen};
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("stop");
        let (ctx, mut l) = (screen(), Launcher::new(background::Wake::default()));
        l.cfg.test_kit = h.1.display().to_string();
        fs::create_dir_all(h.1.join("tools")).unwrap();
        let script = |text: &str| fs::write(h.1.join(r"tools\stop-steamvr.ps1"), text).unwrap();
        let tab = |l: &mut Launcher| {
            let mut part = |ui: &mut eframe::egui::Ui| l.stop_line(ui, true);
            draw(&ctx, vec![], &mut part);
            draw(&ctx, vec![], &mut part).into_iter().map(|(t, _)| t).collect::<Vec<_>>().join("\n")
        };
        let until = |l: &mut Launcher, what: &str, done: &dyn Fn(&mut Launcher) -> bool| {
            let t0 = Instant::now();
            while !done(l) {
                assert!(t0.elapsed() < Duration::from_secs(40), "{what}: {}", l.message);
                thread::sleep(Duration::from_millis(50));
                l.look_after();
            }
        };
        script("Add-Content \"$PSScriptRoot\\started\" 1\r\n'  [??] it is closed as soon as it is up'\r\n$end = (Get-Date).AddSeconds(30)\r\nwhile (-not (Test-Path \"$PSScriptRoot\\go on\") -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 50 }\r\n'  [!!] SteamVR is still closing: vrserver (12). Sony''s may be saving its room map'\r\nexit 1\r\n");
        l.stop_steamvr();
        until(&mut l, "it waits", &|l| tab(l).contains("it is closed as soon as it is up"));
        assert!(tab(&mut l).contains("Still waiting for SteamVR to close") && tab(&mut l).contains("up to 5 minutes"));
        l.stop_steamvr();
        fs::write(h.1.join(r"tools\go on"), "").unwrap();
        until(&mut l, "it ends", &|l| l.win.stop.waits().is_none() && l.message.contains("isn't closed"));
        assert!(l.message.contains("Sony's may be saving its room map"), "{}", l.message);
        assert!(tab(&mut l).contains("Sony's may be saving its room map") && !tab(&mut l).contains("Still waiting"));
        assert_eq!(fs::read_to_string(h.1.join(r"tools\started")).unwrap().lines().count(), 1, "one at a time");

        script("'  closing SteamVR: vrserver (12)'\r\nexit 0\r\n");
        l.stop_steamvr();
        until(&mut l, "it closes", &|l| l.message == "SteamVR is closed.");
        assert_eq!(tab(&mut l), "");
        // The script doesn't look at another user's.
        assert!(stopped(Some(0), "", true).unwrap_err().contains("another user"));
        assert!(stopped(Some(0), "  [??] SteamVR didn't close within 20 s: ending it\r\n  SteamVR was ended by force\r\n", false).unwrap().contains("by force"));
        assert!(stopped(None, "", false).unwrap_err().contains("didn't say why"));
    }

    /// A stand-in for our plugin.
    pub fn a_plugin(dir: &Path) -> PathBuf {
        let plugin = dir.join("steamvr-monado-psvr2");
        fs::create_dir_all(plugin.join(r"bin\win64")).unwrap();
        fs::write(plugin.join(r"bin\win64\driver_monado_psvr2.dll"), "").unwrap();
        fs::write(plugin.join("driver.vrdrivermanifest"), r#"{"name": "monado_psvr2"}"#).unwrap();
        plugin
    }

    /// SteamVR's list in the test's own profile, and the file with it.
    pub fn listed(drivers: &[&str]) -> PathBuf {
        let file = openvrpaths_file();
        fs::create_dir_all(file.parent().unwrap()).unwrap();
        fs::write(&file, serde_json::json!({ "external_drivers": drivers, "log": ["kept"] }).to_string()).unwrap();
        file
    }

    /// However SteamVR's list spells them; other add-ons aren't.
    #[test]
    fn which_drivers_are_for_the_ps_vr2() {
        let h = std::env::temp_dir().join(format!("dk which {}", std::process::id()));
        let named = |dir: &str, name: &str| {
            fs::create_dir_all(h.join(dir)).unwrap();
            fs::write(h.join(dir).join("driver.vrdrivermanifest"), format!("{{\"name\": \"{name}\"}}")).unwrap();
            h.join(dir).display().to_string()
        };
        for p in [r"D:\Steam\steamapps\common\PlayStation VR2 App\SteamVR_Plug-In", r"d:\steam\STEAMAPPS\common\playstation vr2 app\steamvr_plug-in\", "D:/Steam/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In/", &named("moved", "PlayStation_VR2")] {
            assert_eq!(what_is(p), Some(SONYS), "{p}");
        }
        for p in [r"C:\old\steamvr-monado-psvr2", r"C:\old\SteamVR-Monado-PSVR2\", "C:/old/steamvr-monado-psvr2/", &named("my copy", "monado_psvr2")] {
            assert_eq!(what_is(p), Some(OURS), "{p}");
        }
        for p in [r"C:\other\driver", r"C:\steamvr-monado-psvr2\other", "", &named("lighthouse", "lighthouse")] {
            assert_eq!(what_is(p), None, "{p}");
        }
        let list = [r"c:/DK/steamvr-monado-psvr2/".to_string(), r"C:\old\steamvr-monado-psvr2".into()];
        assert_eq!(others(&list, Path::new(r"C:\dk\steamvr-monado-psvr2")), [r"C:\old\steamvr-monado-psvr2"], "itself isn't another one");
        let _ = fs::remove_dir_all(&h);
    }

    /// Nothing is written before the user has seen every other PS VR2 driver on the list, nor while SteamVR runs, nor while a
    /// start of it could undo it.
    #[test]
    fn register_only_after_a_yes() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("register");
        let plugin = a_plugin(&h.1);
        let ours = plugin.display().to_string();
        let sony = h.1.join(r"PLAYSTATION VR2 APP\SteamVR_Plug-In\").display().to_string();
        fs::create_dir_all(&sony).unwrap();
        fs::write(Path::new(&sony).join("driver.dll"), "theirs").unwrap();
        let (other, old) = (r"C:\other\driver", r"C:\old\steamvr-monado-psvr2\");
        let (free, runs) = (|| false, || true);
        // None of them there: at once, and an entry of our own in another spelling isn't there twice.
        let file = listed(&[other, &ours.to_uppercase()]);
        assert!(matches!(register(&plugin, &[], &free), Registered::Done(_, off) if off.is_empty()));
        assert_eq!(external_drivers().unwrap().1, [other, ours.as_str()]);

        listed(&[&sony, other, old]);
        let before = fs::read_to_string(&file).unwrap();
        let both = vec![sony.clone(), old.to_string()];
        assert_eq!(register(&plugin, &[], &free), Registered::Ask(both.clone()));
        assert_eq!(register(&plugin, &[sony.clone()], &free), Registered::Ask(both.clone()), "one the user hasn't seen");
        assert_eq!(register(&plugin, &both, &runs), Registered::No(RUNS.into()));
        let record = leave_a_record();
        assert_eq!(register(&plugin, &both, &free), Registered::No(NOT_NOW.into()));
        let aside = format!("{}.unreadable-20261224-120000", record.display());
        fs::rename(&record, &aside).unwrap();
        // (By its name: Windows takes / and \ in a path, and openvrpaths_file has both.)
        let Registered::No(why) = register(&plugin, &both, &free) else { panic!("a start of SteamVR could undo it") };
        assert!(why.contains("openvrpaths.vrpath.psvr2-driverkit-session.unreadable-20261224-120000"), "{why}");
        assert_eq!(fs::read_to_string(&file).unwrap(), before);
        fs::remove_file(&aside).unwrap();

        let Registered::Done(said, off) = register(&plugin, &both, &free) else { panic!("not registered") };
        assert!(off == both && said.contains(&sony) && said.contains(old) && !said.contains(other), "{said}");
        let (v, list) = external_drivers().unwrap();
        assert_eq!(list, [other, ours.as_str()]);
        assert_eq!(v["log"][0], "kept");
        assert_eq!(fs::read_to_string(Path::new(&sony).join("driver.dll")).unwrap(), "theirs");
    }

    /// However the list spells ours; and it isn't said to be done when it isn't.
    #[test]
    fn unregister_however_its_spelled() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("unregister");
        let by_name = h.1.join("my copy");
        fs::create_dir_all(&by_name).unwrap();
        fs::write(by_name.join("driver.vrdrivermanifest"), r#"{"name": "monado_psvr2"}"#).unwrap();
        let by_name = by_name.display().to_string();
        let (sony, other) = (r"D:\Steam\steamapps\common\PlayStation VR2 App\SteamVR_Plug-In", r"C:\steamvr-monado-psvr2\other");
        for ours in [r"C:\dk\steamvr-monado-psvr2", r"C:\dk\steamvr-monado-psvr2\", r"c:\DK\SteamVR-Monado-PSVR2", "C:/dk/steamvr-monado-psvr2/", by_name.as_str()] {
            listed(&[sony, ours, other]);
            let said = unregister();
            assert_eq!(external_drivers().unwrap().1, [sony, other], "{ours}");
            assert!(said.starts_with("Our driver unregistered"), "{said}");
            listed(&[sony, ours]);
            let said = take_off(&|_, _| Ok(()));
            assert!(said.contains("still on SteamVR's list") && said.contains(ours) && !said.contains(sony), "{said}");
        }
        listed(&[sony, other]);
        assert!(unregister().contains("isn't on SteamVR's list"));
        assert_eq!(external_drivers().unwrap().1, [sony, other]);
    }

    /// Whoever wants to change SteamVR's files is told what to wait for: SteamVR, or the putting back.
    #[test]
    fn it_says_why_not_now() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("why not");
        listed(&[]);
        let says = |runs: bool| in_turn(&|| runs, || "done".into());
        assert_eq!((says(false).as_str(), says(true).as_str()), ("done", RUNS));
        let record = leave_a_record();
        assert_eq!((says(false).as_str(), says(true).as_str()), (NOT_NOW, RUNS));
        fs::remove_file(record).unwrap();
        assert_eq!(says(false), "done");
    }

    pub fn pretend(a: &AtStart, busy: bool) {
        a.0.lock().unwrap().0 = busy;
    }

    #[test]
    fn put_back_only_when_it_can_be() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("put back");
        let script = |text: &str| {
            let f = h.1.join("my kit").join("launch-steamvr.ps1");
            fs::create_dir_all(f.parent().unwrap()).unwrap();
            fs::write(&f, text).unwrap();
            f
        };
        assert_eq!(put_back(&script(REFUSES), &|| false), Put::Nothing, "no record");
        let record = leave_a_record();
        assert_eq!(put_back(&script(RESTORES), &|| true), Put::Later("Close SteamVR first.".into()));
        assert!(matches!(put_back(&h.1.join("none.ps1"), &|| false), Put::Failed(why) if why.contains("is missing")));
        assert_eq!(put_back(&script(REFUSES), &|| false), Put::Failed("There is no room on the disk.".into()));
        assert_eq!(put_back(&script(WAITS), &|| false), Put::Later("Another start is running.".into()));
        assert!(matches!(put_back(&script(FORGETS), &|| false), Put::Failed(why) if why.contains("still there")));
        assert!(record.exists());
        assert_eq!(put_back(&script(RESTORES), &|| false), Put::Back);
        assert!(!record.exists());
    }

    /// A damaged record gets another name and is no record any more: the steps by hand are said, then and at every start,
    /// until a later session has dealt with it.
    #[test]
    fn a_damaged_record_isnt_forgotten() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("damaged");
        let script = h.1.join("launch-steamvr.ps1");
        fs::write(&script, DAMAGED).unwrap();
        let record = leave_a_record();
        let named = |end: &str| PathBuf::from(format!("{}{end}", record.display()));
        for other in [".unreadable-2026", ".dealt-with-20261224-110000", ".unreadable-20261224-110000.txt"] {
            fs::write(named(other), "").unwrap();
        }
        fs::write(record.with_file_name("notes.unreadable-20261224-110000"), "").unwrap();
        assert_eq!((set_aside(), by_hand(&[])), (vec![], None));
        let Put::ByHand(steps) = put_back(&script, &|| false) else { panic!("not said") };
        assert!(steps.contains("playstation_vr2") && steps.contains(".unreadable-20261224-120000"), "{steps}");
        assert!(!record.exists());
        fs::write(named(".COPY.unreadable-20261224-120001"), "").unwrap();
        assert_eq!(set_aside().len(), 2);
        let start = || {
            let mut l = Launcher::new(background::Wake::default());
            l.cfg.test_kit = h.1.display().to_string();
            l.look_after();
            l.message.clone()
        };
        assert!(start().contains("playstation_vr2"));
        for f in set_aside() {
            fs::rename(&f, f.display().to_string().replace(".unreadable-", ".dealt-with-")).unwrap();
        }
        assert!(!start().contains("playstation_vr2"));
    }

    /// The app's start does it by itself, and says so.
    #[test]
    fn done_at_the_apps_start() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        for (script, says) in [(RESTORES, BACK), (REFUSES, "no room on the disk")] {
            let h = Home::new("start");
            let record = leave_a_record();
            fs::write(h.1.join("launch-steamvr.ps1"), script).unwrap();
            let mut l = Launcher::new(background::Wake::default());
            l.cfg.test_kit = h.1.display().to_string();
            l.look_after();
            let t0 = Instant::now();
            while !l.message.contains(says) {
                assert!(t0.elapsed() < Duration::from_secs(40), "{}", l.message);
                thread::sleep(Duration::from_millis(50));
                l.look_after();
            }
            assert!(!l.win.steamvr_back.busy());
            assert_eq!(record.exists(), script == REFUSES);
        }
    }

    #[test]
    fn the_scripts_and_the_app_take_turns() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("turns");
        let mine = || turn(&|| false);
        assert!(mine().is_some(), "SteamVR was never there");
        let record = leave_a_record();
        assert!(mine().is_none());
        fs::remove_file(record).unwrap();
        assert!(turn(&|| true).is_none());
        for l in [RUNNING, LOCK] {
            let script = lock(&beside(l)).unwrap();
            assert!(mine().is_none(), "{l}");
            drop(script);
            assert!(!beside(l).exists());
        }
        let t = mine().unwrap();
        assert!(mine().is_none() && lock(&beside(RUNNING)).is_none() && lock(&beside(LOCK)).is_none());
        drop(t);
        assert!(mine().is_some() && !beside(RUNNING).exists() && !beside(LOCK).exists());
    }

    /// Newly picked modes wait for the putting back and for the scripts, and are written then.
    #[test]
    fn the_modes_wait_for_their_turn() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("modes");
        let record = leave_a_record();
        let settings = h.1.join("config").join("steamvr.vrsettings");
        fs::create_dir_all(settings.parent().unwrap()).unwrap();
        fs::write(&settings, "{}").unwrap();
        fs::write(openvrpaths_file(), serde_json::json!({ "config": [h.1.join("config")] }).to_string()).unwrap();
        let mut l = Launcher::new(background::Wake::default());
        l.modes_to_steamvr = true;
        l.modes_into_steamvr(false);
        assert!(l.modes_to_steamvr && fs::read_to_string(&settings).unwrap() == "{}", "Sony's setup isn't back");
        fs::remove_file(record).unwrap();
        let script = lock(&beside(RUNNING)).unwrap();
        l.modes_into_steamvr(false);
        assert!(l.modes_to_steamvr && fs::read_to_string(&settings).unwrap() == "{}", "a script runs");
        drop(script);
        l.modes_into_steamvr(false);
        assert!(!l.modes_to_steamvr && fs::read_to_string(&settings).unwrap().contains("preferredRefreshRate"), "{}", l.message);
    }

    /// Saving keeps the line the plugin's document has users write, and changes nothing else about the file.
    #[test]
    fn a_line_written_by_hand_stays() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let _h = Home::new("by hand");
        let file = crate::config_dir().join("settings.conf");
        let mut cfg = crate::Config::default();
        crate::write_driver_settings(&cfg).unwrap();
        let ours = fs::read_to_string(&file).unwrap();
        fs::write(&file, format!("{ours}STEAMVR_INTERNAL=0\r\nSOMETHING_OLD=1\r\n")).unwrap();
        crate::write_driver_settings(&cfg).unwrap();
        assert_eq!(fs::read_to_string(&file).unwrap(), format!("{ours}STEAMVR_INTERNAL=0\n"));
        cfg.settings.iter_mut().filter(|s| s.key == "PSVR2_HAND_TRACKING" && s.target == Target::SteamVR).for_each(|s| s.enabled = !s.enabled);
        crate::write_driver_settings(&cfg).unwrap();
        let now = fs::read_to_string(&file).unwrap();
        assert!(!now.starts_with(&ours) && now.ends_with("\nSTEAMVR_INTERNAL=0\n") && now.matches("STEAMVR_INTERNAL").count() == 1, "{now}");
    }
}
