// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The window without a screen, clicked and typed into, with stand-ins for the scripts.

use super::grey::{self, CONTROLS, SETTINGS};
use super::launcher::{status_call, Job, News};
use super::store::{self, tests::folder};
use super::{checks, scripts};
use crate::{app_settings, load_config, Launcher, Tab};
use eframe::egui::{self, Event, Modifiers, PointerButton, Pos2, Rect};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::time::Duration;
use std::{fs, thread};

struct Try {
    ctx: egui::Context,
    l: Launcher,
    texts: Vec<(String, Rect)>,
}

impl Try {
    fn new(root: &Path, home: &Path) -> Self {
        store::TEST_FOLDER.set(Some(home.into()));
        let ctx = egui::Context::default();
        crate::theme::install(&ctx);
        let mut l = Launcher::new(crate::background::Wake::default());
        l.mac.root = Some(root.into());
        l.first_look(&ctx);
        let mut t = Try { ctx, l, texts: vec![] };
        t.frames(vec![]);
        t
    }

    fn input(&mut self, input: egui::RawInput) {
        let input = egui::RawInput { screen_rect: Some(Rect::from_min_size(Pos2::ZERO, egui::vec2(980.0, 5000.0))), focused: true, ..input };
        let l = &mut self.l;
        let out = self.ctx.run_ui(input, |ui| {
            l.draw(ui);
            l.app_settings_ui(&ui.ctx().clone());
            l.real_prompt(&ui.ctx().clone());
        });
        self.texts.clear();
        for s in out.shapes {
            if let egui::Shape::Text(t) = s.shape {
                self.texts.push((t.galley.text().into(), t.visual_bounding_rect()));
            }
        }
    }

    fn frame(&mut self, events: Vec<Event>) {
        self.input(egui::RawInput { events, ..Default::default() });
    }

    /// Until everything has found its place: a table needs a few pictures for that.
    fn frames(&mut self, events: Vec<Event>) {
        self.frame(events);
        self.frame(vec![]);
        for _ in 0..12 {
            let before = self.texts.clone();
            self.frame(vec![]);
            if self.texts == before {
                return;
            }
        }
    }

    fn drop_file(&mut self, path: PathBuf) {
        self.l.dropped.push(path);
        self.frames(vec![]);
    }

    fn sees(&self, text: &str) -> bool {
        self.texts.iter().any(|t| t.0.contains(text))
    }

    fn click_at(&mut self, pos: Pos2) {
        let button = |pressed| Event::PointerButton { pos, button: PointerButton::Primary, pressed, modifiers: Modifiers::NONE };
        self.frame(vec![Event::PointerMoved(pos)]);
        self.frame(vec![button(true)]);
        self.frames(vec![button(false)]);
    }

    /// Clicks on the last text that is exactly this one.
    fn click(&mut self, text: &str) {
        let pos = self.texts.iter().rev().find(|t| t.0 == text).unwrap_or_else(|| panic!("no {text:?} in {:?}", self.texts)).1.center();
        self.click_at(pos);
    }

    fn write(&mut self, field: &str, text: &str) {
        self.click(field);
        self.frames(vec![Event::Text(text.into())]);
    }

    fn status(&mut self) {
        let (code, text) = status_call(self.l.mac.root.clone().unwrap(), &self.l.cfg).run();
        self.l.mac.to.send(News::Status(scripts::read_status(code, &text))).unwrap();
        self.frames(vec![]);
    }

    fn finish(&mut self) {
        for _ in 0..600 {
            self.frame(vec![]);
            if self.l.mac.job.is_none() {
                self.frames(vec![]);
                return self.status();
            }
            thread::sleep(Duration::from_millis(50));
        }
        panic!("still busy: {}", self.l.message);
    }

    fn conf(&self) -> String {
        fs::read_to_string(store::conf_file()).unwrap_or_default()
    }
}

/// Scripts that note how they were called, and answer like the real ones.
fn stand_ins(root: &Path) -> impl Fn() -> String + use<> {
    let app = root.join("macos/app");
    fs::create_dir_all(&app).unwrap();
    let note = "cd \"$(dirname \"$0\")\"; [ \"${0##*/}\" = status.sh ] || { printf '%s' \"${0##*/}\"; printf ' [%s]' \"$@\"; echo \" ${DRIVERKIT_BUILD_DIR:-}\"; } >>calls\n";
    for (name, text) in [
        ("status.sh", "if [ -e run ]; then r=0; echo 'Program: /x is running (process 5).'; echo 'Headset in use: the made-up one'; else r=1; echo 'Program: nothing is running.'; fi; echo \"Driver: built, in ${DRIVERKIT_BUILD_DIR:-/b d}\"; echo \"Headset: $(cat headset 2>/dev/null || echo 'not connected.')\"; exit $r"),
        ("launch.sh", "touch run; echo 'Started /x (process 5).'; echo 'Stop it with: macos/app/stop.sh'"),
        ("stop.sh", "echo 'Stopping /x...'; [ $# -gt 0 ] || { echo 'It is still running. End it by force: macos/app/stop.sh --force' >&2; exit 1; }; rm run; echo Stopped"),
        ("collect-logs.sh", "echo 'Made /r.txt'"),
    ] {
        fs::write(app.join(name), format!("{note}{text}\n")).unwrap();
    }
    move || fs::read_to_string(app.join("calls")).unwrap_or_default()
}

const APP: &str = "Path to an OpenXR app, or drop one here";
const ARGUMENTS: &str = "Kept for each app";

#[test]
fn every_button_does_its_work() {
    let d = folder("buttons");
    let calls = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    t.status();
    assert!(t.sees("PlayStation VR2 on macOS") && t.sees("Not connected") && t.sees("Stopped") && t.sees("Nothing is running."));
    // Without an app there is nothing to launch
    t.click("Launch app");
    assert_eq!(calls(), "");
    t.write(APP, "/a b/x");
    t.write(ARGUMENTS, "-g 'V 2");
    t.click("Launch app");
    assert!(calls().is_empty() && t.l.message.contains("inside a quotation mark"));
    t.click("-g 'V 2");
    t.frames(vec![Event::Key { key: egui::Key::End, physical_key: None, pressed: true, repeat: false, modifiers: Modifiers::NONE }, Event::Text("'".into())]);
    t.click("Launch app");
    t.finish();
    assert_eq!(calls(), "launch.sh [--simulated] [/a b/x] [-g] [V 2] \n");
    assert!(t.sees("Running") && t.sees("Started /x (process 5).") && !t.sees("macos/app/stop.sh"));
    assert_eq!(load_config().mac.args["/a b/x"], "-g 'V 2'");
    assert!(t.sees("XR_RUNTIME_JSON='/b d/openxr_monado-dev.json' SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1"));
    t.click("Launch app"); // off while it runs
    assert!(!t.sees("End by force"));
    t.click("Stop app");
    t.finish();
    assert!(t.sees("It is still running."));
    t.click("End by force");
    t.finish();
    assert!(t.sees("Stopped") && !t.sees("End by force"));
    assert_eq!(calls().lines().skip(1).collect::<Vec<_>>(), ["stop.sh [] ", "stop.sh [--force] [--wait] [2] "]);

    // The settings: each one, and back
    t.click("90 Hz");
    t.click("120 Hz");
    assert_eq!(t.conf(), "PSVR2_REFRESH_HZ=119.88\n");
    t.click("Settings");
    t.click("Flat screen");
    assert!(t.conf().contains("XRT_MACOS_FLAT=0") && t.sees("XRT_MACOS_FLAT=0"));
    t.click("Normal"); // the last one: the headset's log
    t.click("Warnings");
    assert_eq!(t.conf(), "PSVR2_REFRESH_HZ=119.88\nXRT_MACOS_FLAT=0\nPSVR2_LOG=warn\n");
    t.click("Restore defaults");
    assert_eq!(t.conf(), "");
    t.click("Collect logs for a report");
    t.finish();
    assert!(t.sees("Made /r.txt"));

    t.click("Driver"); // the tab
    assert!(t.l.tab == Tab::Compile && t.sees("The driver is complete") && t.sees("In use: /b d"));
    t.write("Empty: the one that came with DriverKit", "/my driver");
    t.click("What macOS needs"); // out of the field
    t.status();
    assert!(t.sees("In use: /my driver") && load_config().install_dir == "/my driver");
    t.click("Launcher");
    t.click("Launch app");
    t.finish();
    assert!(calls().lines().last().unwrap().ends_with(" /my driver"));
    t.click("Driver");
    t.click("Default");
    t.status();
    assert!(t.sees("In use: /b d") && load_config().install_dir.is_empty());
    fs::remove_dir_all(d).unwrap();
}

/// What isn't on a Mac is there, greyed out with its reason, and does nothing.
#[test]
fn greyed_out_does_nothing() {
    let d = folder("grey");
    let calls = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    // Something saved for them, also a value that no list has: it stays.
    for s in &mut t.l.cfg.settings {
        match (&mut s.kind, s.key.as_str()) {
            (crate::Kind::Value { value }, "PSVR2_HAND_RATE" | "PSVR2_SKYBOX") => *value = "mine".into(),
            (_, "WAYVR" | "ASYNC") => s.enabled = true,
            _ => {}
        }
    }
    crate::save_config(&t.l.cfg).unwrap();
    t.l.cfg = load_config();
    t.status();
    let kept = |t: &Try| (serde_json::to_string(&t.l.cfg).unwrap(), fs::read_to_string(store::config_path()).unwrap(), t.conf(), t.l.message.clone());
    let before = kept(&t);
    assert!(before.1.matches("mine").count() == 3 && before.1 == serde_json::to_string_pretty(&t.l.cfg).unwrap());

    let labels: Vec<String> = t.l.cfg.settings.iter().filter(|s| grey::setting(&s.key).is_some()).map(|s| s.label.clone()).collect();
    let names: Vec<&str> = CONTROLS.iter().map(|c| c.2).chain(labels.iter().map(String::as_str)).chain(["2", "Still lake", "60 fps tracking", "4 cameras", "Left controller", "Right controller"]).collect();
    let mut found = vec![];
    for tab in [Tab::Launcher, Tab::Settings, Tab::Compile] {
        t.l.tab = tab;
        t.frames(vec![]);
        let page = t.texts.clone();
        for (text, at) in page.iter().filter(|(text, _)| names.contains(&text.as_str())) {
            found.push(text.clone());
            // On it, and on the box before it or the field after it
            for x in [at.center().x, at.left() - 12.0, at.right() + 20.0] {
                if page.iter().any(|(other, r)| other != text && r.contains(egui::pos2(x, at.center().y))) {
                    continue;
                }
                t.click_at(egui::pos2(x, at.center().y));
                t.frames(vec![Event::Text("typed".into())]);
                assert!(t.l.tab == tab && kept(&t) == before, "{text}");
                assert_eq!(t.texts.iter().map(|x| &x.0).collect::<Vec<_>>(), page.iter().map(|x| &x.0).collect::<Vec<_>>(), "{text}: nothing opened");
            }
        }
    }
    let missing: Vec<_> = names.iter().filter(|n| !found.iter().any(|f| f == *n) && !["Hand tracking rate", "Hand tracking cameras"].contains(n)).collect();
    assert!(missing.is_empty(), "{missing:?}");
    assert_eq!(calls(), "");
    assert!(t.l.mac.job.is_none() && t.l.steamvr.is_none() && t.l.service.is_none() && t.l.app.is_none());
    fs::remove_dir_all(d).unwrap();
}

/// Every reason is said on its page, none pretends to have looked, and nothing sends anyone to compile.
#[test]
fn reasons_are_said() {
    let d = folder("reasons");
    let _ = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    t.status();
    let mut all = String::new();
    for tab in [Tab::Launcher, Tab::Settings, Tab::Compile] {
        t.l.tab = tab;
        t.frames(vec![]);
        t.texts.iter().for_each(|x| all += &format!("{}\n", x.0.replace('\n', " ")));
    }
    for why in CONTROLS.iter().map(|c| c.3).chain(SETTINGS.iter().map(|s| s.1)) {
        assert!(all.contains(why.text()), "{why:?}");
    }
    for never in ["ompile", "Not paired", "SteamVR: not", "is registered", "Linux on macOS"] {
        assert!(!all.contains(never), "{never}");
    }
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn the_real_headset_only_when_it_is_there_and_after_a_question() {
    let d = folder("real");
    let calls = stand_ins(&d);
    let mut t = Try::new(&d, &d);
    t.l.app_path = "/x".into();
    t.status();
    t.click("PS VR2");
    assert!(t.sees("Nothing can be launched on it until it is connected"));
    t.click("Launch app");
    assert!(!t.l.mac.ask_real);
    fs::write(d.join("macos/app/headset"), "connected and on (macOS sees it as a USB device).").unwrap();
    t.l.mac.to.send(News::Screens(Some(vec![(3, "vendor 0x4DD9, model 1".into()), (4, "vendor 0x10AC, model 1".into())]))).unwrap();
    t.status();
    assert!(t.sees("Connected"));
    t.click("Launch app"); // no screen chosen
    assert!(!t.l.mac.ask_real);
    t.click("Choose...");
    t.click("Screen 3: looks like the PS VR2");
    t.click("Launch app");
    assert!(t.l.mac.ask_real);
    t.click("Cancel");
    assert_eq!(calls(), "");
    t.click("Launch app");
    t.click("Launch"); // the question's
    t.finish();
    assert_eq!(calls(), "launch.sh [--headset] [--display-id] [3] [/x] \n");
    // Another monitor: said in the question
    fs::remove_file(d.join("macos/app/run")).unwrap();
    t.status();
    t.l.mac.screen = Some(4);
    t.click("Launch app");
    assert!(t.sees("This doesn't look like the headset."));
    // The screen went away: so does the question, and nothing starts
    t.l.mac.to.send(News::Screens(Some(vec![]))).unwrap();
    t.frames(vec![]);
    assert!(t.l.mac.screen.is_none() && !t.l.mac.ask_real && t.sees("no screen besides its main one"));
    t.l.launch_app();
    assert_eq!(calls().lines().count(), 1);
    t.l.mac.to.send(News::Screens(None)).unwrap();
    t.frames(vec![]);
    assert!(t.sees("lacks the tool that lists the screens"));
    // The next DriverKit begins with the simulated one
    assert!(!Try::new(&d, &d).l.mac.real);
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
        (Job::Launch, 3, "The driver isn't built yet in /b.\nBuild it with: macos/app/build.sh", "There is no driver in /b. Choose a complete driver in the Driver tab."),
        (Job::Launch, 3, "The driver isn't built yet in /b.\nThere is no source to build here.", "There is no driver in /b. Choose a complete driver in the Driver tab."),
        (Job::Launch, 6, "The program ended at once.", "The program ended at once."),
        (Job::Stop, -1, "", "It ended without saying why (code -1)."),
    ] {
        t.l.mac.to.send(News::Done(job, code, text.into())).unwrap();
        t.frames(vec![]);
        assert_eq!(t.l.message, seen);
    }
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn nothing_typed_is_lost_and_an_app_can_have_its_own_size() {
    let d = folder("kept");
    let _ = stand_ins(&d);
    let (a, b) = (d.join("a"), d.join("b"));
    for p in [&a, &b] {
        fs::copy("/usr/bin/true", p).unwrap();
    }
    let text = |p: &Path| p.display().to_string();
    let mut t = Try::new(&d, &d);
    t.status();
    t.drop_file(a.clone());
    // Typed and not left, then another app is dropped
    t.write(ARGUMENTS, "one two");
    t.drop_file(b.clone());
    assert_eq!((t.l.app_path.clone(), t.l.app_args.as_str()), (text(&b), ""));
    assert_eq!(load_config().mac.args[&text(&a)], "one two");
    // What can't be an app says so, and the field stays
    t.drop_file(d.clone());
    assert!(t.l.app_path == text(&b) && t.l.message.contains("is a folder"));
    // App Settings: arguments that were typed go in with the app, a size only counts for it
    t.click("App Settings");
    t.drop_file(a.clone());
    let dialog = t.l.app_settings.as_mut().unwrap();
    assert_eq!(dialog.apps[0].args, "one two");
    dialog.apps[0].percent = 70;
    dialog.apps[0].args = "three".into();
    // Cmd+Q with it open: asked once, then it closes
    assert!(!t.l.closing(false) && t.l.app_settings.as_ref().unwrap().note.is_some());
    t.frames(vec![]);
    t.click("Save");
    t.l.app_settings = None;
    fs::write(d.join("macos/app/launch.sh"), "echo \"size ${XRT_COMPOSITOR_SCALE_PERCENTAGE:-none} $*\"").unwrap();
    t.click("Launch app");
    t.finish();
    assert_eq!(t.l.message, format!("size none --simulated {}", text(&b)));
    t.drop_file(a.clone());
    assert_eq!(t.l.app_args, "three");
    t.click("Launch app");
    t.finish();
    assert_eq!(t.l.message, format!("size 70 --simulated {} three", text(&a)));
    // The same app with "~" for the home folder: its settings are found
    t.l.cfg.apps[0].path = store::full("~/an app");
    t.l.app_path = "~/an app".into();
    t.frames(vec![]);
    assert_eq!(t.l.app_args, "three");
    t.click("Launch app");
    t.finish();
    assert!(t.l.message.starts_with("size 70") && t.l.message.ends_with("~/an app three"), "{}", t.l.message);
    t.l.cfg.apps[0].path = text(&a);
    t.l.app_path = text(&a);
    t.frames(vec![]);
    // Cmd+Q in the middle of typing
    t.write("three", " four");
    assert!(t.l.closing(false) && t.l.quit);
    let again = Try::new(&d, &d);
    assert_eq!((again.l.app_path.clone(), app_settings::find(&again.l.cfg.apps, &text(&a)).unwrap().args.contains("four")), (text(&a), true));
    assert!(again.l.app_args.contains("four"));
    // macos.conf changed in an editor: shown, and only looking at it changes nothing in it
    fs::write(store::conf_file(), "# mine\nXRT_COMPOSITOR_SCALE_PERCENTAGE=73\n").unwrap();
    t.status();
    assert_eq!(t.l.cfg.render_scale, 75);
    t.click("Settings");
    t.click("Flat screen");
    assert_eq!(t.conf(), "# mine\nXRT_COMPOSITOR_SCALE_PERCENTAGE=73\nXRT_MACOS_FLAT=0\n");
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn arguments_belong_to_their_app() {
    let d = folder("arguments");
    let mut t = Try::new(&d, &d);
    let mut pick = |app: &str, args: Option<&str>| {
        t.l.app_path = app.into();
        t.frames(vec![]);
        if let Some(a) = args {
            t.l.app_args = a.into();
            t.frames(vec![]);
        }
        t.l.app_args.clone()
    };
    pick("", Some("first"));
    assert_eq!(pick("/a", None), "first");
    assert_eq!(pick("/b", Some("b")), "b");
    assert_eq!(pick("/a", None), "first");
    assert_eq!(pick("/c", None), "");
    assert_eq!(pick("/b", Some("")), "");
    assert_eq!(load_config().mac.args, BTreeMap::from([("/a".into(), "first".into())]));
    fs::remove_dir_all(d).unwrap();
}

/// A library that macOS takes, and ones it doesn't; the helper is this program, which only a real build has.
#[test]
fn checks_say_what_is_wrong() {
    let d = folder("checks");
    assert!(!checks::loading(Path::new("/usr/bin/true"), &d).ok, "no runtime file");
    fs::write(d.join(scripts::MANIFEST), r#"{"runtime":{"library_path":"lib/x.dylib"}}"#).unwrap();
    assert!(checks::loading(Path::new("/usr/bin/true"), &d).ok);
    let c = checks::loading(Path::new("/usr/bin/false"), &d);
    assert!(!c.ok && c.says.contains("can't load"));
    assert!(!checks::screens(false, 2).ok && !checks::screens(true, 0).ok && checks::screens(true, 1).ok);
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn what_can_be_an_app() {
    let d = folder("apps");
    fs::create_dir_all(d.join("Game.app")).unwrap();
    fs::write(d.join("notes.txt"), "").unwrap();
    fs::copy("/usr/bin/true", d.join("game.exe")).unwrap();
    assert!(super::check_app(Path::new("/usr/bin/true")).is_ok() && super::check_app(&d.join("Game.app")).is_ok());
    for no in ["notes.txt", "game.exe", "nothing", "."] {
        assert!(super::check_app(&d.join(no)).is_err(), "{no}");
    }
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn options() {
    let run = |a: &[&str]| super::start(&[&["x"], a].concat().iter().map(|a| a.to_string()).collect::<Vec<_>>());
    assert_eq!((run(&[]), run(&["-psn_0_1"]), run(&["--help"]), run(&["--check"])), (None, None, Some(0), Some(1)));
    for no in [&["--background"][..], &["--status", "x"], &["--screenshot"], &["--screenshot", "f", "compile"], &["x"]] {
        assert_eq!(run(no), Some(64), "{no:?}");
    }
}

/// With the real scripts, driver and app: DRIVERKIT_TEST_PROGRAM=/path/to/hello_xr cargo test real_run -- --ignored
/// A window with the simulated headset's picture shows for a few seconds. Uses the real state folder, so nothing may be running.
#[test]
#[ignore]
fn real_run() {
    let d = folder("real run");
    let app = std::env::var("DRIVERKIT_TEST_PROGRAM").expect("DRIVERKIT_TEST_PROGRAM");
    let mut t = Try::new(&Path::new(env!("CARGO_MANIFEST_DIR")).join(".."), &d);
    t.status();
    assert!(t.sees("Stopped") && t.l.mac.status.as_ref().unwrap().built);
    t.write(APP, &app);
    t.write(ARGUMENTS, "-g Vulkan2");
    t.click("Launch app");
    t.finish();
    println!("{}", t.l.message);
    thread::sleep(Duration::from_secs(4));
    t.status();
    println!("{:?}", t.l.mac.status);
    assert!(t.sees("Running") && t.l.mac.status.as_ref().unwrap().in_use.contains("simulated"));
    t.click("Stop app");
    t.finish();
    println!("{}", t.l.message);
    assert!(t.sees("Stopped"));
    fs::remove_dir_all(d).unwrap();
}
