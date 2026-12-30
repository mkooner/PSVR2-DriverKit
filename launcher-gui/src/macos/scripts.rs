// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The scripts in macos/app/ do the work; this finds them, runs them, and reads what they say.

use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::env;

/// The folder that has macos/app/ in it: Contents/Resources of an app bundle, else the project this program was built in.
pub fn find_root() -> Option<PathBuf> {
    root_from(&env::current_exe().ok()?.canonicalize().ok()?)
}

fn root_from(program: &Path) -> Option<PathBuf> {
    let has_scripts = |d: &PathBuf| d.join("macos/app/launch.sh").is_file();
    let resources = program.parent()?.parent()?.join("Resources");
    if has_scripts(&resources) {
        return Some(resources);
    }
    program.ancestors().skip(1).map(Path::to_path_buf).find(has_scripts)
}

/// The driver's OpenXR runtime file, in its folder.
pub const MANIFEST: &str = "openxr_monado-dev.json";

/// macos/service.sh, the monado-service of WP-26: it lives beside macos/app/, not in it.
pub const SERVICE_SCRIPT: &str = "../service.sh";

/// The service's build folder, as macos/service.sh looks for it by default.
pub fn service_build(root: &Path) -> PathBuf {
    root.join("build-macos-service")
}

/// Whether the service's build is there to start and to launch apps through: its program and its runtime file.
pub fn service_built(root: &Path) -> bool {
    let build = service_build(root);
    use std::os::unix::fs::PermissionsExt;
    build.join("src/xrt/targets/service/monado-service").metadata().is_ok_and(|m| m.permissions().mode() & 0o111 != 0) && build.join(MANIFEST).is_file()
}

/// What macos/service.sh says of the service: `status` exits 0 only when it runs.
#[derive(Clone, Default, Debug, PartialEq)]
pub struct ServiceStatus {
    pub running: bool,
    /// Which headset it was started for, while it runs.
    pub simulated: Option<bool>,
    /// Its own words: "running, pid 5, with the PS VR2", "not started", "not running; it starts when an app needs it".
    pub says: String,
}

pub fn read_service_status(code: i32, text: &str) -> ServiceStatus {
    let first = text.lines().next().unwrap_or("").trim().to_string();
    let running = code == 0 && first.starts_with("running");
    let simulated = if first.ends_with("with the simulated headset") { Some(true) } else { first.ends_with("with the PS VR2").then_some(false) };
    ServiceStatus { running, simulated: simulated.filter(|_| running), says: first }
}

/// A call to macos/service.sh: start, stop, status or log. Its arguments go as they are; nothing is put in a shell string.
pub fn service_call(root: PathBuf, args: &[&str]) -> Call {
    Call { root, script: SERVICE_SCRIPT, args: args.iter().map(|a| a.to_string()).collect(), build_dir: String::new(), folder: None, size: None }
}

/// The driver this program came with, in Contents/Resources of its bundle. Empty: none; the scripts then take
/// DRIVERKIT_BUILD_DIR or the project's build folder.
pub fn own_driver() -> String {
    env::current_exe().ok().and_then(|p| driver_beside(&p.canonicalize().ok()?)).unwrap_or_default()
}

fn driver_beside(program: &Path) -> Option<String> {
    let resources = program.parent()?.parent()?.join("Resources");
    resources.join(MANIFEST).is_file().then(|| resources.display().to_string())
}

/// What to run: a script of macos/app/ and what it gets.
#[derive(Clone)]
pub struct Call {
    pub root: PathBuf,
    pub script: &'static str,
    pub args: Vec<String>,
    /// Empty: the scripts' own.
    pub build_dir: String,
    pub folder: Option<PathBuf>,
    /// Render size of this program only.
    pub size: Option<u32>,
}

impl Call {
    pub fn command(&self) -> Command {
        // Both outputs in one, in the order they were written. A group of its own, so that it can be ended with what it started.
        let mut c = Command::new("/bin/bash");
        c.args(["-c", r#"exec /bin/bash "$@" 2>&1"#, "driverkit"]).arg(self.root.join("macos/app").join(self.script)).args(&self.args);
        c.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).process_group(0);
        if !self.build_dir.trim().is_empty() {
            c.env("DRIVERKIT_BUILD_DIR", &self.build_dir);
        }
        if let Some(n) = self.size {
            c.env("XRT_COMPOSITOR_SCALE_PERCENTAGE", n.to_string());
        }
        if let Some(f) = self.folder.as_ref().filter(|f| f.is_dir()) {
            c.current_dir(f);
        }
        c
    }

    /// Runs it to its end. -1: it couldn't be started, or was ended by a signal.
    pub fn run(&self) -> (i32, String) {
        match self.command().output() {
            Ok(o) => (o.status.code().unwrap_or(-1), String::from_utf8_lossy(&o.stdout).trim_end().to_string()),
            Err(e) => (-1, format!("{} couldn't be started: {e}", self.script)),
        }
    }
}

/// What status.sh says.
#[derive(Clone, Default, Debug, PartialEq)]
pub struct Status {
    pub running: bool,
    /// The state of the program, as a sentence.
    pub program: String,
    pub in_use: String,
    pub log: String,
    pub driver: String,
    pub built: bool,
    pub build: String,
    pub headset: String,
    /// Only when the headset's screen couldn't be put back to its earlier mode.
    pub screen: String,
    pub connected: bool,
}

pub fn read_status(code: i32, text: &str) -> Status {
    let mut s = Status { running: code == 0, ..Default::default() };
    let mut in_headset = false;
    for line in text.lines() {
        in_headset &= !["Program: ", "Headset in use: ", "Log: ", "Driver: ", "Screen: "].iter().any(|k| line.starts_with(k));
        if let Some(t) = line.strip_prefix("Program: ") {
            s.program = t.into();
        } else if let Some(t) = line.strip_prefix("Headset in use: ") {
            s.in_use = t.into();
        } else if let Some(t) = line.strip_prefix("Log: ") {
            s.log = t.into();
        } else if let Some(t) = line.strip_prefix("Screen: ") {
            s.screen = t.into();
        } else if let Some(t) = line.strip_prefix("Driver: ") {
            s.driver = for_users(t);
            if let Some(b) = t.strip_prefix("built, in ") {
                (s.built, s.build, s.driver) = (true, b.into(), format!("complete, in {b}"));
            }
        } else if let Some(t) = line.strip_prefix("Headset: ") {
            s.headset = t.into();
            s.connected = t.starts_with("connected and on");
            in_headset = true;
        } else if in_headset {
            s.headset.push(' ');
            s.headset.push_str(line);
        }
    }
    if s.program.is_empty() {
        s.program = format!("The state can't be read: {}", text.lines().next().unwrap_or("no answer"));
    }
    s
}

/// A mode of a screen.
#[derive(Clone, PartialEq, Debug)]
pub struct Mode {
    /// Such as 4000x2040.
    pub size: String,
    pub hz: String,
}

impl Mode {
    /// The start of a line that `displays list` has: "4000x2040 @ 89.91 Hz".
    fn read(text: &str) -> Option<Mode> {
        let (size, rest) = text.trim_start_matches(['*', ' ']).split_once(" @ ")?;
        let hz = rest.split_once(" Hz")?.0;
        (size.starts_with(|c: char| c.is_ascii_digit()) && hz.parse::<f32>().is_ok()).then(|| Mode { size: size.into(), hz: hz.into() })
    }

    /// As the tool that sets it takes it.
    pub fn spec(&self) -> String {
        format!("{}@{}", self.size, self.hz)
    }

    /// Whether launch.sh takes it for this size and rate: a display can call 89.91 Hz 90.
    pub fn is(&self, size: &str, hz: &str) -> bool {
        self.size == size && self.hz.parse::<f32>().ok().zip(hz.parse::<f32>().ok()).is_some_and(|(a, b)| (a - b).abs() <= 0.5)
    }
}

impl std::fmt::Display for Mode {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "{} at {} Hz", self.size, self.hz)
    }
}

/// An external screen: what `displays list` says of it.
#[derive(Clone, PartialEq, Debug)]
pub struct Screen {
    pub number: u32,
    pub about: String,
    pub now: Option<Mode>,
    pub modes: Vec<Mode>,
}

impl Screen {
    /// How the window calls it. Sony's number is on the headset, and also on Sony's monitors and TVs.
    pub fn name(&self) -> String {
        let size = self.about.split(", ").find(|p| p.contains(" cm x ")).map(|p| format!(", {p}")).unwrap_or_default();
        format!("Screen {}: {}{size}", self.number, if self.is_sony() { "looks like the PS VR2" } else { "another monitor" })
    }

    pub fn is_sony(&self) -> bool {
        self.about.starts_with("vendor 0x4DD9,")
    }

    pub fn offers(&self, size: &str, hz: &str) -> bool {
        self.modes.iter().any(|m| m.is(size, hz))
    }
}

/// The external screens in what `displays list` says, without the Mac's main one.
pub fn read_screens(text: &str) -> Vec<Screen> {
    let mut all = vec![];
    let mut ours = false;
    for l in text.lines() {
        if let Some(head) = l.strip_prefix("Display ") {
            let screen = head.split_once(" (external)").filter(|(_, rest)| !rest.ends_with(", main screen")).and_then(|(number, rest)| {
                Some(Screen { number: number.parse().ok()?, about: rest.trim_start_matches(", ").into(), now: None, modes: vec![] })
            });
            ours = screen.is_some();
            all.extend(screen);
        } else if let Some(s) = all.last_mut().filter(|_| ours) {
            match l.strip_prefix("  current: ") {
                Some(now) => s.now = Mode::read(now),
                None => s.modes.extend(Mode::read(l)),
            }
        }
    }
    all
}

/// The external screens that aren't the Mac's main one. None: the tool that lists them isn't built.
pub fn screens(root: &Path) -> Option<Vec<Screen>> {
    let tool = env::var_os("DRIVERKIT_DISPLAYS_TOOL").map_or_else(|| root.join("macos/tools/displays/build/displays"), PathBuf::from);
    Command::new(tool).arg("list").output().ok().map(|o| read_screens(&String::from_utf8_lossy(&o.stdout)))
}

/// The scripts speak of building, as their users do. Here the driver comes ready-made.
fn for_users(text: &str) -> String {
    [("The driver isn't built yet in", "There is no driver in"), ("The build in", "The driver in"), ("There is no source to build here.", "")]
        .iter()
        .fold(text.into(), |t, (theirs, ours)| t.replace(theirs, ours))
}

/// What a script said, without its hints for a terminal: here there are buttons. A sentence with one goes, the rest stays.
pub fn for_window(text: &str) -> String {
    let mut out: Vec<&str> = vec![];
    for line in text.lines().filter(|l| !l.starts_with("Stopping ")) {
        let hint = ["macos/app/", "macos/tools/", "--build-dir", "DRIVERKIT_"].iter().filter_map(|h| line.find(h)).min();
        match hint {
            None => out.push(line),
            Some(at) => out.extend(line[..at].rfind(". ").map(|end| &line[..=end])),
        }
    }
    for_users(&out.join("\n")).trim().into()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::macos::store::tests::folder;
    use std::fs;

    fn script(root: &Path, name: &'static str, text: &str) -> Call {
        fs::create_dir_all(root.join("macos/app")).unwrap();
        fs::write(root.join("macos/app").join(name), text).unwrap();
        Call { root: root.into(), script: name, args: vec![], build_dir: String::new(), folder: None, size: None }
    }

    #[test]
    fn the_scripts_are_found_in_a_bundle_and_in_the_project() {
        let d = folder("root").canonicalize().unwrap();
        let bundle = d.join("My App.app/Contents");
        script(&d, "launch.sh", "");
        let program = bundle.join("MacOS/PSVR2-DriverKit");
        assert_eq!(root_from(&program), Some(d.clone()));
        script(&bundle.join("Resources"), "launch.sh", "");
        assert_eq!(root_from(&program), Some(bundle.join("Resources")));
        // The driver in it, once it is there
        assert_eq!(driver_beside(&program), None);
        fs::write(bundle.join("Resources").join(MANIFEST), "{}").unwrap();
        assert_eq!(driver_beside(&program), Some(bundle.join("Resources").display().to_string()));
        assert_eq!(root_from(&d.join("launcher-gui/target/release/x")), Some(d.clone()));
        assert_eq!(root_from(Path::new("/usr/bin/x")), None);
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn a_script_gets_its_arguments_and_tells_everything() {
        let d = folder("run");
        let mut c = script(&d, "launch.sh", "echo out; echo err >&2; printf '[%s]' \"$@\" \"$DRIVERKIT_BUILD_DIR\"; echo; pwd -P; exit 7");
        c.args = vec!["a b".into(), "".into(), "$x".into()];
        c.build_dir = "/some where".into();
        c.folder = Some("/usr/lib".into());
        assert_eq!(c.run(), (7, "out\nerr\n[a b][][$x][/some where]\n/usr/lib".into()));
        c.root = "/nowhere".into();
        assert_eq!(c.run().0, 127);
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn status_text() {
        let s = read_status(0, "Program: /a/b is running (process 5).\nHeadset in use: the made-up one (simulated)\nLog: /l\nDriver: built, in /x y\nHeadset: plugged in, but it has no power.\nPlugged straight in.");
        assert!(s.running && s.built && !s.connected);
        assert_eq!((s.build.as_str(), s.log.as_str()), ("/x y", "/l"));
        assert_eq!(s.headset, "plugged in, but it has no power. Plugged straight in.");
        assert!(read_status(1, "Program: nothing is running.\nDriver: The driver isn't built yet in /x.\nHeadset: connected and on (macOS sees it as a USB device).").connected);
        assert!(!read_status(1, "Headset: not connected.").connected);
        assert!(read_status(127, "bash: no such file").program.contains("no such file"));
    }

    #[test]
    fn hints_for_a_terminal_go_and_the_rest_stays() {
        for (said, shown) in [
            ("/a b/x is already running. Stop it first: macos/app/stop.sh", "/a b/x is already running."),
            ("Started /x (process 5).\nLog: /l\nStop it with: macos/app/stop.sh", "Started /x (process 5).\nLog: /l"),
            ("The driver isn't built yet in /b.\nThere is no source to build here. Give the folder with --build-dir or DRIVERKIT_BUILD_DIR.", "There is no driver in /b."),
            ("Stopping /x...\nStopped.", "Stopped."),
            ("macos/app/x", ""),
        ] {
            assert_eq!(for_window(said), shown);
        }
    }

    /// The words above are the scripts' own.
    #[test]
    fn the_scripts_say_these_words() {
        let status = include_str!("../../../macos/app/status.sh");
        for w in ["\"Program: ", "\"Headset in use: ", "\"Log: ", "\"Screen: ", "\"Driver: built, in "] {
            assert!(status.contains(w), "{w}");
        }
        assert!(include_str!("../../../macos/app/headset.sh").contains("\"Headset: connected and on"));
        assert!(include_str!("../../../macos/tools/displays/Sources/main.swift").contains("external"));
    }

    /// The words the window reads from macos/service.sh are its own, and so is the build command it shows.
    #[test]
    fn the_service_script_says_these_words() {
        let service = include_str!("../../../macos/service.sh");
        for w in ["running, pid ", ", with the simulated headset\"", ", with the PS VR2\"", "not started", "not running; it starts when an app needs it", "started, pid ", "stopped", "SIMULATED_ENABLE=",
            "-DXRT_MODULE_IPC=ON -DXRT_FEATURE_SERVICE=ON", "-DXRT_MACOS_METAL_HANDLES=ON"] {
            assert!(service.contains(w), "{w}");
        }
        // KI-25: without SIMULATED_ENABLE the service waits for a real headset instead of keeping a simulated one.
        assert!(service.contains("settings+=(SIMULATED_ENABLE=0)"));
    }

    #[test]
    fn the_service_status_is_read() {
        assert_eq!(read_service_status(0, "running, pid 5\n"), ServiceStatus { running: true, simulated: None, says: "running, pid 5".into() });
        assert_eq!(read_service_status(0, "running, pid 5, with the simulated headset\n").simulated, Some(true));
        assert_eq!(read_service_status(0, "running, pid 5, with the PS VR2\n").simulated, Some(false));
        assert_eq!(read_service_status(1, "not started\n"), ServiceStatus { running: false, simulated: None, says: "not started".into() });
        let idle = read_service_status(1, "not running; it starts when an app needs it");
        assert!(!idle.running && idle.says == "not running; it starts when an app needs it");
        assert!(!read_service_status(127, "bash: no such file").running);
    }

    #[test]
    fn the_service_build_is_seen() {
        let d = folder("svcbuild");
        assert!(!service_built(&d));
        let program = d.join("build-macos-service/src/xrt/targets/service/monado-service");
        fs::create_dir_all(program.parent().unwrap()).unwrap();
        fs::write(&program, "").unwrap();
        assert!(!service_built(&d), "no runtime file yet");
        fs::write(d.join("build-macos-service").join(MANIFEST), "{}").unwrap();
        assert!(!service_built(&d), "not a program yet");
        fs::set_permissions(&program, std::os::unix::fs::PermissionsExt::from_mode(0o755)).unwrap();
        assert!(service_built(&d));
        assert_eq!(service_build(&d), d.join("build-macos-service"));
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn screens_in_the_list() {
        let text = "Display 1 (built-in), vendor 0x0610\n  current: 1x1 @ 60 Hz\n   * 1x1 @ 60 Hz\nDisplay 3 (external), vendor 0x4DD9, model 1, 10.0 cm x 9.0 cm\n  current: 4000x2040 @ 90 Hz\n  2 modes offered (pixel sizes):\n   * 4000x2040 @ 90 Hz\n     1920x1080 @ 59.94 Hz (scaled, looks like 9x9)\nDisplay 4 (external), vendor 0x10AC, model 1, main screen\n  current: 2x2 @ 60 Hz\nDisplay 5 (external), vendor 0x10AC, model 1\n  current: unknown\n";
        let all = read_screens(text);
        let mode = |size: &str, hz: &str| Mode { size: size.into(), hz: hz.into() };
        assert_eq!(all.iter().map(|s| s.number).collect::<Vec<_>>(), [3, 5]);
        assert_eq!((all[0].now.clone(), all[0].modes.clone()), (Some(mode("4000x2040", "90")), vec![mode("4000x2040", "90"), mode("1920x1080", "59.94")]));
        assert_eq!((all[1].now.clone(), all[1].modes.len()), (None, 0));
        assert!(all[0].offers("4000x2040", "89.91") && !all[0].offers("4000x2040", "119.88") && !all[0].offers("3200x1632", "89.91"));
        assert_eq!((all[0].name().as_str(), all[1].name().as_str()), ("Screen 3: looks like the PS VR2, 10.0 cm x 9.0 cm", "Screen 5: another monitor"));
    }
}
