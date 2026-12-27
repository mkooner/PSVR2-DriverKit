// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The scripts in macos/app/ do the work; this finds them, runs them, and reads what they say.

use std::io::{BufRead, BufReader};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::mpsc::Sender;
use std::{env, thread};

/// The folder that has macos/app/ in it: Contents/Resources of an app bundle, else the project this program was built in.
/// DRIVERKIT_ROOT goes before both.
pub fn find_root() -> Option<PathBuf> {
    if let Some(d) = env::var_os("DRIVERKIT_ROOT") {
        return Some(PathBuf::from(d));
    }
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
    fn command(&self) -> Command {
        // Both outputs in one, in the order they were written. A group of its own, so that it can be ended with what it started.
        let mut c = Command::new("/bin/bash");
        c.args(["-c", r#"exec /bin/bash "$@" 2>&1"#, "driverkit"]).arg(self.root.join("macos/app").join(self.script)).args(&self.args);
        c.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).process_group(0);
        if !self.build_dir.trim().is_empty() {
            c.env("DRIVERKIT_BUILD_DIR", crate::store::path_of(&self.build_dir));
        }
        if let Some(n) = self.size {
            c.env(crate::store::RENDER_SCALE, n.to_string());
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

    /// Runs it in the background: `line` gets each line, `end` its code. The number is for end_group().
    pub fn follow<T: Send + 'static>(&self, to: Sender<T>, line: impl Fn(String) -> T + Send + 'static, end: impl Fn(i32) -> T + Send + 'static) -> Result<u32, String> {
        let mut child = self.command().spawn().map_err(|e| format!("{} couldn't be started: {e}", self.script))?;
        let id = child.id();
        thread::spawn(move || {
            let mut out = BufReader::new(child.stdout.take().expect("piped"));
            let mut bytes = Vec::new();
            while out.read_until(b'\n', &mut bytes).is_ok_and(|n| n > 0) {
                let _ = to.send(line(String::from_utf8_lossy(&bytes).trim_end().to_string()));
                bytes.clear();
            }
            let code = child.wait().ok().and_then(|s| s.code()).unwrap_or(-1);
            let _ = to.send(end(code));
        });
        Ok(id)
    }
}

/// Asks a script from follow(), and all it started, to end. Only while it hasn't reported its end: the number is its own then.
pub fn end_group(id: u32) {
    let _ = Command::new("/bin/kill").args(["-TERM", "--", &format!("-{id}")]).stderr(Stdio::null()).status();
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
    pub connected: bool,
}

pub fn read_status(code: i32, text: &str) -> Status {
    let mut s = Status { running: code == 0, ..Default::default() };
    let mut in_headset = false;
    for line in text.lines() {
        in_headset &= !["Program: ", "Headset in use: ", "Log: ", "Driver: "].iter().any(|k| line.starts_with(k));
        if let Some(t) = line.strip_prefix("Program: ") {
            s.program = t.into();
        } else if let Some(t) = line.strip_prefix("Headset in use: ") {
            s.in_use = t.into();
        } else if let Some(t) = line.strip_prefix("Log: ") {
            s.log = t.into();
        } else if let Some(t) = line.strip_prefix("Driver: ") {
            s.driver = t.into();
            if let Some(b) = t.strip_prefix("built, in ") {
                (s.built, s.build) = (true, b.into());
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

/// The external screens in what `displays list` says: number, and the rest of the line.
pub fn read_screens(text: &str) -> Vec<(u32, String)> {
    text.lines()
        .filter_map(|l| {
            let (number, rest) = l.strip_prefix("Display ")?.split_once(" (external)")?;
            (!rest.ends_with(", main screen")).then_some(())?;
            Some((number.parse().ok()?, rest.trim_start_matches(", ").to_string()))
        })
        .collect()
}

/// How the window calls a screen, from the rest of its line. Sony's number is on the headset, and also on Sony's monitors and TVs.
pub fn screen_name(number: u32, about: &str) -> String {
    let size = about.split(", ").find(|p| p.contains(" cm x ")).map(|p| format!(", {p}")).unwrap_or_default();
    format!("Screen {number}: {}{size}", if is_sony(about) { "looks like the PS VR2" } else { "another monitor" })
}

pub fn is_sony(about: &str) -> bool {
    about.starts_with("vendor 0x4DD9,")
}

/// The external screens that aren't the Mac's main one. None: the tool that lists them isn't built.
pub fn screens(root: &Path) -> Option<Vec<(u32, String)>> {
    let tool = env::var_os("DRIVERKIT_DISPLAYS_TOOL").map_or_else(|| root.join("macos/tools/displays/build/displays"), PathBuf::from);
    Command::new(tool).arg("list").output().ok().map(|o| read_screens(&String::from_utf8_lossy(&o.stdout)))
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
    out.join("\n").trim().into()
}

/// How far ninja is, from a line like "[12/345] Building C object ...".
pub fn progress(line: &str) -> Option<(u32, u32)> {
    let (done, all) = line.strip_prefix('[')?.split_once(']')?.0.split_once('/')?;
    let (done, all) = (done.trim().parse().ok()?, all.trim().parse().ok()?);
    (all > 0 && done <= all).then_some((done, all))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::store::tests::folder;
    use std::fs;
    use std::sync::mpsc::channel;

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
        assert_eq!(root_from(&d.join("macos/driverkit-app/target/release/x")), Some(d.clone()));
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
    fn a_long_script_is_followed_and_ended_with_what_it_started() {
        let d = folder("follow");
        let (to, from) = channel();
        let c = script(&d, "build.sh", "echo '[1/2] x'; sleep 61.5 & echo $!; wait");
        let id = c.follow(to, Ok, Err).unwrap();
        assert_eq!(progress(&from.recv().unwrap().unwrap()), Some((1, 2)));
        let child = from.recv().unwrap().unwrap();
        end_group(id);
        assert_eq!(from.recv().unwrap(), Err(-1));
        let alive = || Command::new("/bin/kill").args(["-0", &child]).stderr(Stdio::null()).status().unwrap().success();
        for _ in 0..50 {
            if !alive() {
                break;
            }
            thread::sleep(std::time::Duration::from_millis(20));
        }
        assert!(!alive());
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
            ("The driver isn't built yet in /b.\nThere is no source to build here. Give the folder with --build-dir or DRIVERKIT_BUILD_DIR.", "The driver isn't built yet in /b.\nThere is no source to build here."),
            ("Stopping /x...\nStopped.", "Stopped."),
            ("macos/app/x", ""),
        ] {
            assert_eq!(for_window(said), shown);
        }
    }

    /// The words above are the scripts' own.
    #[test]
    fn the_scripts_say_these_words() {
        let status = include_str!("../../app/status.sh");
        for w in ["\"Program: ", "\"Headset in use: ", "\"Log: ", "\"Driver: built, in "] {
            assert!(status.contains(w), "{w}");
        }
        assert!(include_str!("../../app/headset.sh").contains("\"Headset: connected and on"));
        assert!(include_str!("../../tools/displays/Sources/main.swift").contains("external"));
    }

    #[test]
    fn screens_and_progress() {
        let text = "Display 1 (built-in), vendor 0x0610\n  current: 1x1\nDisplay 3 (external), vendor 0x4DD9, model 1\nDisplay 4 (external), vendor 0x10AC, model 1, main screen\n";
        assert_eq!(read_screens(text), [(3, "vendor 0x4DD9, model 1".to_string())]);
        assert_eq!(screen_name(3, "vendor 0x4DD9, model 1, 10.0 cm x 9.0 cm"), "Screen 3: looks like the PS VR2, 10.0 cm x 9.0 cm");
        assert_eq!(screen_name(4, "vendor 0x10AC, model 1"), "Screen 4: another monitor");
        assert_eq!(progress("[12/345] Building"), Some((12, 345)));
        for l in ["12/345", "[a/b] x", "[5/0] x", "[9/3] x", "-- [x"] {
            assert_eq!(progress(l), None, "{l}");
        }
    }
}
