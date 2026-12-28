// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! The Headset day tab: macos/headset-day.sh without a terminal. macos/app/run-headset-day.sh runs it; what it says is in a
//! file, its answers go in as lines, and closing that pipe is Stop. So a run also ends in order when this program is gone.

use super::launcher::{status_call, Job, News};
use super::scripts::{self, Call, Mode, Screen};
use super::store;
use crate::{theme, Launcher, Tab};
use eframe::egui;
use std::collections::BTreeSet;
use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{ChildStdin, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

/// Where to start: headset-day.sh's name for it, and ours.
const RUNGS: [(&str, &str); 5] = [
    ("90", "VR at 90 Hz, 4000 x 2040 (the full run)"),
    ("60", "VR at 60 Hz, 4000 x 2040"),
    ("3200", "VR in 3200 x 1632"),
    ("2000", "VR in 2000 x 1020"),
    ("1080", "Flat 1080p, no VR"),
];

const BEFORE: [&str; 5] = [
    "1. The Mac is charged: both of its ports are taken, so it runs on its battery.",
    "2. The picture's cable is in the back port, the one nearest the hinge.",
    "3. The adapter's USB is in the front port.",
    "4. The adapter's own power supply is on.",
    "5. The headset is on your head, in a lit room.",
];

/// headset-day.sh's two questions begin with these words.
const SAW: &str = "QUESTION: did you see the cubes";
const WORDS: &str = "What did you see? One line";

const NOT_HERE: &str = "This copy of DriverKit can't do it: it needs the project's folder, with macos/headset-day.sh in it.";

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Question {
    Saw,
    Words,
}

pub enum Said {
    Lines(String),
    /// It isn't running (any more).
    Ended(End),
}

#[derive(Default)]
pub struct End {
    /// None: it never began, and `why` says why.
    code: Option<i32>,
    why: String,
    /// The run's own folder with its logs.
    folder: Option<PathBuf>,
    /// status.txt in it: a line for each step.
    steps: String,
    /// A screen that is in another mode than before: its number, the mode then, and now.
    changed: Option<(u32, Mode, Mode)>,
}

/// The way to the run. Closed: it is to stop.
enum Pipe {
    NotYet,
    Open(ChildStdin),
    Closed,
}

pub struct Day {
    from: &'static str,
    only: bool,
    metal: bool,
    /// The PS VR2 driver, which sends the headset settings. Off at every start of DriverKit, and asked for at every run.
    driver: bool,
    ask: bool,
    pipe: Option<Arc<Mutex<Pipe>>>,
    stopping: bool,
    /// The window was asked to close: it does when the run has ended.
    close: bool,
    said: String,
    question: Option<Question>,
    /// Something to look at that wasn't there in the last picture.
    news: bool,
    words: String,
    end: Option<End>,
}

impl Default for Day {
    fn default() -> Self {
        Day { from: "90", only: false, metal: false, driver: false, ask: false, pipe: None, stopping: false, close: false, said: String::new(), question: None, news: false, words: String::new(), end: None }
    }
}

impl Day {
    pub fn running(&self) -> bool {
        self.pipe.is_some()
    }

    fn options(&self) -> Vec<String> {
        let mut o: Vec<&str> = vec![];
        if self.only {
            o.extend(["--only", self.from]);
        } else if self.from != "90" {
            o.extend(["--start-at", self.from]);
        }
        if self.metal {
            o.extend(["--graphics", "metal"]);
        }
        if self.driver {
            o.push("--real-driver");
        }
        o.into_iter().map(String::from).collect()
    }

    fn answer(&mut self, text: &str) {
        self.question = None;
        if let Some(p) = &self.pipe {
            if let Pipe::Open(to) = &mut *p.lock().unwrap() {
                let _ = to.write_all(format!("{}\n", text.replace(['\n', '\r'], " ")).as_bytes());
            }
        }
    }

    fn stop(&mut self) {
        if let Some(p) = &self.pipe {
            *p.lock().unwrap() = Pipe::Closed;
            self.stopping = true;
            self.question = None;
        }
    }
}

fn runs(root: &Path) -> BTreeSet<PathBuf> {
    fs::read_dir(root.join(".refs/headset-day")).into_iter().flatten().flatten().map(|e| e.path()).filter(|p| p.is_dir()).collect()
}

/// A screen whose mode changed in between.
fn other_mode(before: &[Screen], after: &[Screen]) -> Option<(u32, Mode, Mode)> {
    before.iter().find_map(|b| {
        let (old, new) = (b.now.clone()?, after.iter().find(|a| a.number == b.number)?.now.clone()?);
        (old != new).then_some((b.number, old, new))
    })
}

/// The run from start to end, in a thread of its own.
fn follow(status: &Call, call: &Call, env: &[(&str, String)], pipe: &Mutex<Pipe>, say: &dyn Fn(Said)) -> End {
    let no = |why: String| End { why, ..Default::default() };
    // Asked now: what the window last saw can be some seconds old.
    let (code, text) = status.run();
    if code == 0 || text.contains("can't be certain") {
        return no("An app may still be running on the driver. Stop it first (Launcher tab).".into());
    }
    let (old, before) = (runs(&call.root), scripts::screens(&call.root).unwrap_or_default());
    let mut command = call.command();
    command.stdin(Stdio::piped()).envs(env.iter().map(|(k, v)| (k, v)));
    let mut child = match command.spawn() {
        Ok(c) => c,
        Err(e) => return no(format!("The run couldn't be started: {e}")),
    };
    if let (Some(input), mut p) = (child.stdin.take(), pipe.lock().unwrap()) {
        if matches!(*p, Pipe::NotYet) {
            *p = Pipe::Open(input);
        } // else Stop was pressed: the input closes here
    }
    let mut out = BufReader::new(child.stdout.take().expect("piped"));
    let mut first = String::new();
    let _ = out.read_line(&mut first);
    let Ok(mut log) = fs::File::open(first.trim_end()) else {
        let _ = out.read_to_string(&mut first);
        let _ = child.wait();
        return no(if first.trim().is_empty() { "The run ended without saying why.".into() } else { first.trim().into() });
    };
    let mut rest: Vec<u8> = vec![];
    let code = loop {
        let ended = child.try_wait();
        let _ = log.read_to_end(&mut rest);
        let whole = if matches!(ended, Ok(None)) { rest.iter().rposition(|b| *b == b'\n').map_or(0, |n| n + 1) } else { rest.len() };
        if whole > 0 {
            say(Said::Lines(String::from_utf8_lossy(&rest.drain(..whole).collect::<Vec<_>>()).into_owned()));
        }
        match ended {
            Ok(None) => thread::sleep(Duration::from_millis(100)),
            Ok(Some(s)) => break s.code().unwrap_or(-1),
            Err(_) => break -1,
        }
    };
    let folder = runs(&call.root).difference(&old).last().cloned();
    let steps = folder.as_ref().and_then(|f| fs::read_to_string(f.join("status.txt")).ok()).unwrap_or_default();
    let changed = other_mode(&before, &scripts::screens(&call.root).unwrap_or_default());
    End { code: Some(code), why: String::new(), folder, steps, changed }
}

/// How it went, in plain words, and whether that is good news. `said`: all that headset-day.sh said.
fn outcome(end: &End, said: &str) -> (bool, String) {
    let Some(code) = end.code else { return (false, end.why.clone()) };
    let name = said.lines().rev().find_map(|l| l.strip_prefix("DONE: ")?.split_once("Report it as '")?.1.split_once('\'').map(|n| n.0));
    let text = match code {
        0 | 18 => {
            let metal = if code == 18 { " Only the step with Metal didn't work; that changes nothing about the rest." } else { "" };
            return match name {
                Some(n) => (true, format!("You saw a picture in the headset: {n}.{metal}")),
                None if said.contains("nobody said whether there was a picture") => (false, format!("VR ran, but nobody said whether there was a picture, so it doesn't count as seen.{metal}")),
                None => (true, format!("Every step ran, in flat 1080p. Whether there was a picture only you know: write down what you saw. This isn't VR.{metal}")),
            };
        }
        11 => "The headset wasn't found. Check its cable in the back port, the adapter's own power and its USB in the front port, then start again.",
        12 => "The headset is there, but it isn't clear which screen is its own: macOS shows none, or more than one. Check the picture's cable, or choose the screen above.",
        13 => "The headset's screen couldn't be set to 1080p.",
        14 => "The check of the desktop picture didn't work.",
        15 => "The headset sent nothing over USB. Another program may be using it, or a plug is loose.",
        16 => "The flat picture with the simulated head didn't run.",
        17 => "The flat picture with the PS VR2 driver didn't run.",
        19 => "The one picture you chose wasn't seen, and no other was tried.",
        130 | 143 => "Stopped, as you asked.",
        1 if said.contains("NO METAL IN") => "Nothing was started: the driver or the test program was made without Metal. Start again without the Metal step.",
        _ => return (false, format!("The run itself went wrong (code {code}). The last lines below say more.")),
    };
    (false, text.into())
}

impl Launcher {
    fn day_possible(&self) -> bool {
        self.mac.root.as_ref().is_some_and(|r| r.join("macos/headset-day.sh").is_file() && r.join(".git").exists())
    }

    fn start_day(&mut self) {
        if !self.free() || self.running() {
            return;
        }
        let Some(root) = self.mac.root.clone() else { return };
        let status = status_call(root, &self.cfg);
        let mut call = Call { script: "run-headset-day.sh", args: self.mac.day.options(), ..status.clone() };
        if let Some(n) = self.mac.screen {
            call.args.extend(["--display-id".into(), n.to_string()]);
        }
        // The driver that the window shows, and for the step with Metal its setting.
        let mut env: Vec<(&str, String)> = store::shown(&self.cfg).into_iter().filter(|s| s.0 == store::METAL_WAIT).map(|s| (store::METAL_WAIT, s.1)).collect();
        if let Some(s) = self.mac.status.as_ref().filter(|s| s.built) {
            env.push(("XR_RUNTIME_JSON", format!("{}/{}", s.build, scripts::MANIFEST)));
        }
        let pipe = Arc::new(Mutex::new(Pipe::NotYet));
        let d = &mut self.mac.day;
        (d.pipe, d.stopping, d.end, d.question) = (Some(pipe.clone()), false, None, None);
        d.said.clear();
        d.words.clear();
        self.message = "The headset day run is going on.".into();
        let (to, ctx) = (self.mac.to.clone(), self.mac.ctx.clone());
        thread::spawn(move || {
            let say = |s| {
                let _ = to.send(News::Day(s));
                ctx.request_repaint();
            };
            let end = follow(&status, &call, &env, &pipe, &say);
            say(Said::Ended(end));
        });
    }

    pub fn day_says(&mut self, said: Said) {
        let d = &mut self.mac.day;
        match said {
            Said::Lines(text) => {
                for line in text.lines().filter(|_| !d.stopping) {
                    let asked = if line.starts_with(SAW) {
                        Question::Saw
                    } else if line.starts_with(WORDS) {
                        Question::Words
                    } else {
                        continue;
                    };
                    (d.question, d.news) = (Some(asked), true);
                    self.tab = Tab::Day;
                    self.mac.ctx.send_viewport_cmd(egui::ViewportCommand::RequestUserAttention(egui::UserAttentionType::Informational));
                }
                d.said += &text;
            }
            Said::Ended(end) => {
                (d.pipe, d.stopping, d.question) = (None, false, None);
                self.message = outcome(&end, &d.said).1;
                (d.end, d.news) = (Some(end), true);
                if d.close {
                    self.mac.ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            }
        }
    }

    /// The window is to close. True: a run has to end first, and then the window closes by itself.
    pub fn day_ends_first(&mut self) -> bool {
        let d = &mut self.mac.day;
        if !d.running() {
            return false;
        }
        d.stop();
        d.close = true;
        self.message = "The headset day run is being stopped. Then this window closes.".into();
        true
    }

    /// Before every run with the PS VR2 driver: it sends the headset settings.
    pub fn day_prompt(&mut self, ctx: &egui::Context) {
        if !self.mac.day.ask {
            return;
        }
        egui::Window::new("Send settings to the headset?").collapsible(false).resizable(false).anchor(egui::Align2::CENTER_CENTER, egui::vec2(0.0, 0.0)).show(ctx, |ui| {
            ui.set_max_width(440.0);
            ui.label("This run uses the PS VR2 driver. It opens the headset over USB and sends it the settings that it sends on Linux:");
            ui.label("full brightness, the light sensors' settings for the controllers, cameras and room pictures on, eye tracking off. If the headset stays silent, its USB connection is restarted. At the end the cameras go off again.");
            ui.label("It hasn't been tried with a headset on a Mac yet.");
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                if ui.add(theme::primary("Send them and start")).clicked() {
                    self.mac.day.ask = false;
                    self.start_day();
                }
                if ui.button("Cancel").clicked() {
                    self.mac.day.ask = false;
                }
            });
        });
    }

    pub fn day_tab(&mut self, ui: &mut egui::Ui) {
        let running = self.mac.day.running();
        // A question and the result come first, and into view wherever the page was scrolled to.
        if std::mem::take(&mut self.mac.day.news) {
            ui.scroll_to_cursor(Some(egui::Align::TOP));
        }
        if let Some(q) = self.mac.day.question {
            theme::section(ui, "A question for you", |ui| self.day_question(ui, q));
        }
        self.day_result(ui);
        if !running {
            theme::section(ui, "Before you start", |ui| {
                BEFORE.iter().for_each(|b| {
                    ui.label(*b);
                });
            });
        }
        theme::section(ui, "Headset day", |ui| {
            theme::note(ui, "Looks for the headset, then tries the best picture first and goes down one step whenever there is none. Each picture stays for a minute; after a VR picture you are asked what you saw.");
            ui.add_enabled_ui(!running, |ui| self.day_choices(ui));
            self.day_buttons(ui, running);
        });
        if !self.mac.day.said.is_empty() {
            theme::section(ui, "What the run says", |ui| {
                let said = store::short(&self.mac.day.said);
                let from = said.rmatch_indices('\n').nth(400).map_or(0, |(i, _)| i + 1);
                egui::ScrollArea::vertical().id_salt("day says").max_height(320.0).auto_shrink([false, true]).stick_to_bottom(true).show(ui, |ui| {
                    ui.add(egui::Label::new(egui::RichText::new(said[from..].trim_end()).monospace().size(12.0).color(theme::SLATE)).wrap());
                });
            });
        }
    }

    fn day_choices(&mut self, ui: &mut egui::Ui) {
        let d = &mut self.mac.day;
        ui.horizontal(|ui| {
            ui.label("Start with");
            let name = RUNGS.iter().find(|r| r.0 == d.from).map_or("", |r| r.1);
            egui::ComboBox::from_id_salt("day from").selected_text(name).width(300.0).show_ui(ui, |ui| {
                for (rung, name) in RUNGS {
                    ui.selectable_value(&mut d.from, rung, name);
                }
            });
        });
        ui.checkbox(&mut d.only, "Only this one: don't go down a step when there is no picture");
        ui.checkbox(&mut d.driver, "With the PS VR2 driver: it sends the headset settings, and you are asked first");
        if !d.driver {
            theme::note(ui, "Without it nothing is sent to the headset, and VR is skipped: only the flat 1080p picture is tried.");
        }
        let no_metal = self.mac.metal == Some(false);
        d.metal &= !no_metal;
        ui.add_enabled(!no_metal, egui::Checkbox::new(&mut d.metal, "At the end, the same picture once more with Metal"));
        if no_metal {
            theme::note(ui, super::checks::NO_METAL);
        }
        // Which one is the headset's is only a question when there are several.
        if self.mac.screens.len() > 1 || self.mac.screen.is_some() {
            self.choose_screen(ui, "Found by itself, if it is the only one");
        }
    }

    fn day_buttons(&mut self, ui: &mut egui::Ui, running: bool) {
        let app = self.running() || self.mac.job.is_some();
        let d = &self.mac.day;
        // --only of a VR picture without the driver would do nothing.
        let nothing = d.only && !d.driver && d.from != "1080";
        let ready = self.day_possible() && self.free() && !app && !nothing;
        ui.add_space(4.0);
        ui.horizontal(|ui| {
            if ui.add_enabled(ready, theme::primary("Start the run")).clicked() {
                if self.mac.day.driver {
                    self.mac.day.ask = true;
                } else {
                    self.start_day();
                }
            }
            if ui.add_enabled(running && !self.mac.day.stopping, egui::Button::new("Stop the run")).on_hover_text("The picture ends, and the screen's earlier mode is put back.").clicked() {
                self.mac.day.stop();
                self.message = "Stopping the run...".into();
            }
            if running {
                ui.spinner();
                ui.label(if self.mac.day.stopping { "Stopping: this can take half a minute" } else { "The run is going on" });
            }
        });
        if !self.day_possible() {
            theme::note(ui, NOT_HERE);
        } else if app && !running {
            theme::note(ui, "An app is running, or something else is being done. Stop it first: the two can't use the headset together.");
        } else if nothing {
            theme::note(ui, "VR alone needs the PS VR2 driver.");
        }
        if !running && self.mac.status.as_ref().is_some_and(|s| !s.built) {
            theme::note(ui, "There is no complete driver (Driver tab): the run can look for the headset, but it can't show a picture.");
        }
    }

    fn day_question(&mut self, ui: &mut egui::Ui, q: Question) {
        let d = &mut self.mac.day;
        match q {
            Question::Saw => {
                ui.label("Did you see the cubes in the headset? A picture with something wrong in it is a yes. Black, grey or nothing is a no.");
                ui.horizontal(|ui| {
                    if ui.add(theme::primary("Yes, I saw them")).clicked() {
                        d.answer("y");
                    }
                    if ui.button("No picture").clicked() {
                        d.answer("n");
                    }
                });
            }
            Question::Words => {
                ui.label("What did you see? In your own words, or leave it empty. One eye only? Bent edges? Did the cubes stay in place? Flicker?");
                ui.horizontal(|ui| {
                    let w = (ui.available_width() - 80.0).max(200.0);
                    let field = ui.add(egui::TextEdit::singleline(&mut d.words).hint_text("What you saw").desired_width(w));
                    let enter = field.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter));
                    if ui.button("Send").clicked() || enter {
                        let words = std::mem::take(&mut d.words);
                        d.answer(words.trim());
                    }
                });
            }
        }
    }

    fn day_result(&mut self, ui: &mut egui::Ui) {
        let Some(end) = &self.mac.day.end else { return };
        let (good, text) = outcome(end, &self.mac.day.said);
        let (steps, folder, changed, ran) = (end.steps.clone(), end.folder.clone(), end.changed.clone(), end.code.is_some());
        theme::section(ui, "How it went", |ui| {
            ui.label(egui::RichText::new(text).font(theme::bold(14.0)).color(if good { theme::LIT } else { theme::GRAPHITE }));
            for l in steps.lines() {
                theme::note(ui, &store::short(&l.split_whitespace().collect::<Vec<_>>().join(" ")));
            }
            match &changed {
                Some((screen, old, new)) => {
                    ui.label(format!("The headset's screen is at {new} now. Before the run it was at {old}."));
                    if ui.add_enabled(self.free(), egui::Button::new("Put the earlier mode back")).clicked() {
                        let c = self.call("run-headset-day.sh", &["--put-back", &screen.to_string(), &old.spec()]);
                        self.run_script(Job::PutBack, c);
                    }
                }
                None if ran => theme::note(ui, "No screen that was there before the run is in another mode now."),
                None => {}
            }
            if let Some(f) = folder {
                if ui.button("Open the run's logs").clicked() {
                    self.open(&f);
                }
                theme::note(ui, &format!("The logs are in {}. The recording of the USB data in it (05-probe-raw.bin) isn't for passing on.", store::short(&f.display().to_string())));
            }
        });
    }

    pub fn mode_is_back(&mut self) {
        if let Some(e) = &mut self.mac.day.end {
            e.changed = None;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The words above are headset-day.sh's own.
    #[test]
    fn the_kit_says_these_words() {
        let kit = include_str!("../../../macos/headset-day.sh");
        let (saw, words) = (format!("echo \"{SAW}"), format!("echo \"{WORDS}"));
        for w in [&saw, &words, "echo \"DONE: a picture in the headset, seen by its wearer. Report it as '", "nobody said whether there was a picture", "echo \"NO METAL IN", "exit $((10 + n))", "metal_rc=18", "exit 19"] {
            assert!(kit.contains(w), "{w}");
        }
        for (rung, _) in RUNGS {
            assert!(kit.contains(&format!("{rung} |")) || kit.contains(&format!("| {rung})")), "{rung}");
        }
    }

    #[test]
    fn options_for_the_kit() {
        let o = |from, only, metal, driver| Day { from, only, metal, driver, ..Default::default() }.options().join(" ");
        assert_eq!(Day::default().options().len(), 0);
        assert_eq!(o("90", false, false, true), "--real-driver");
        assert_eq!(o("3200", false, true, true), "--start-at 3200 --graphics metal --real-driver");
        assert_eq!(o("90", true, false, true), "--only 90 --real-driver");
    }

    #[test]
    fn a_result_in_plain_words() {
        let out = |code, said: &str| outcome(&End { code: Some(code), ..Default::default() }, said);
        let seen = "DONE: a picture in the headset, seen by its wearer. Report it as 'VR at 90 Hz in 3200x1632'.";
        assert_eq!(out(0, seen), (true, "You saw a picture in the headset: VR at 90 Hz in 3200x1632.".into()));
        assert!(out(18, seen).1.contains("Only the step with Metal"));
        assert!(!out(0, "DONE: VR at 90 Hz ran, but nobody said whether there was a picture, so").0);
        assert!(out(0, "DONE: all 6 steps ran.").1.contains("isn't VR"));
        assert!(out(1, "NO METAL IN THE RUNTIME: x").1.contains("without Metal"));
        for code in [1, 2, -1, 137].into_iter().chain(11..18).chain([19, 130, 143]) {
            let (good, text) = out(code, "");
            assert!(!good && text.ends_with('.'), "{code}");
        }
    }

    #[test]
    fn a_mode_that_changed() {
        let s = |now: &str| scripts::read_screens(&format!("Display 3 (external), vendor 1\n  current: {now}\n"));
        assert!(other_mode(&s("1920x1080 @ 60 Hz"), &s("1920x1080 @ 60 Hz")).is_none());
        let (n, old, new) = other_mode(&s("4000x2040 @ 89.91 Hz"), &s("1920x1080 @ 60 Hz")).unwrap();
        assert_eq!((n, old.spec(), new.to_string()), (3, "4000x2040@89.91".into(), "1920x1080 at 60 Hz".into()));
        assert!(other_mode(&s("4000x2040 @ 90 Hz"), &[]).is_none());
    }
}
