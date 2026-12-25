// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! One file for a tester to send: the last log of monado-service, and of the headset switch's if there was one, without what
//! says who and whose headset it is. Written beside the logs once monado-service has ended; nothing is sent.

use super::{checks, launcher, package};
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::thread;

/// More than a log has, unless something went very wrong: then its start and its end.
const MOST: usize = 8 << 20;

pub struct Report {
    /// The logs may have something new. True at the start: DriverKit can have ended before monado-service last time.
    due: bool,
    made: Arc<Mutex<Option<PathBuf>>>,
}

impl Default for Report {
    fn default() -> Report {
        Report { due: true, made: Default::default() }
    }
}

impl Report {
    /// Often. @p running: monado-service, or the program that switches the headset.
    pub fn look(&mut self, logs: &Path, running: bool) {
        if !self.is_due(running, launcher::service_runs) {
            return;
        }
        let (made, logs) = (self.made.clone(), logs.to_path_buf());
        thread::spawn(move || {
            if let Some(file) = make(&logs) {
                *made.lock().unwrap() = Some(file);
            }
        });
    }

    /// Once after each time that something ran. @p elsewhere: whether one runs that isn't ours; only asked if it matters.
    fn is_due(&mut self, running: bool, elsewhere: impl Fn() -> bool) -> bool {
        self.due |= running;
        if running || !self.due || elsewhere() {
            return false;
        }
        self.due = false;
        true
    }

    pub fn file(&self) -> Option<PathBuf> {
        self.made.lock().unwrap().clone()
    }

    pub fn show(&self) {
        if let Some(dir) = self.file().as_deref().and_then(Path::parent) {
            checks::open(&dir.display().to_string());
        }
    }
}

/// The newest logs in @p logs as one report. Some: where it is, also if it was there already.
fn make(logs: &Path) -> Option<PathBuf> {
    let names: Vec<String> = fs::read_dir(logs).ok()?.flatten().map(|e| e.file_name().to_string_lossy().to_string()).collect();
    let (stamp, take) = newest(&names)?;
    let file = logs.join(format!("report-{stamp}.txt"));
    if file.is_file() {
        return Some(file);
    }
    let own = package::own().and_then(|d| package::Package::read(&d).ok());
    let version = own.map_or("not from a package".into(), |p| format!("{} {}", p.version, p.commit));
    let mut text = format!(
        "PSVR2-DriverKit for Windows, version {version}: what Monado OpenXR did, for whoever finds out why it works or doesn't.\r\n\
         Taken out: Windows' user and computer name, the headset's serial number, Bluetooth addresses, other long numbers.\r\n"
    );
    let (user, pc) = (std::env::var("USERNAME").unwrap_or_default(), std::env::var("COMPUTERNAME").unwrap_or_default());
    for name in take {
        let log = middle_out(String::from_utf8_lossy(&fs::read(logs.join(&name)).ok()?).into_owned());
        text += &format!("\r\n===== {name}\r\n{}", clean(&log, &[(&user, "<user>"), (&pc, "<computer>")]));
    }
    // Only ever whole: it's sent to somebody.
    let part = file.with_extension("part");
    fs::write(&part, text).and_then(|_| fs::rename(&part, &file)).ok()?;
    Some(file)
}

/// The time in the newest log's name, and which logs belong to that start of Monado OpenXR, the switch's first.
fn newest(names: &[String]) -> Option<(String, Vec<String>)> {
    let of = |kind: &str| {
        let mut all: Vec<&str> = names.iter().filter_map(|n| n.strip_prefix(kind)?.strip_suffix(".log")).collect();
        all.sort();
        all
    };
    let (service, switch) = (of("monado-"), of("headset-"));
    let last = service.last().max(switch.last())?.to_string();
    // The switch is before its service. One without a service after it is a start that ended there.
    let is_last = |s: &&str| **s == last;
    let service_now = service.last().copied().filter(is_last);
    let before = service.iter().rev().nth(usize::from(service_now.is_some())).copied().unwrap_or_default();
    let switch_now = switch.last().copied().filter(|s| *s > before);
    let take = switch_now.map(|s| format!("headset-{s}.log")).into_iter().chain(service_now.map(|s| format!("monado-{s}.log"))).collect();
    Some((last, take))
}

fn middle_out(text: String) -> String {
    if text.len() <= MOST {
        return text;
    }
    let at = |i: usize| (i..text.len()).find(|i| text.is_char_boundary(*i)).unwrap_or(text.len());
    format!("{}\r\n[... left out ...]\r\n{}", &text[..at(MOST / 2)], &text[at(text.len() - MOST / 2)..])
}

/// @p text without what says who and whose it is. @p names: words, and what goes in their place.
pub fn clean(text: &str, names: &[(&str, &str)]) -> String {
    let mut out = String::with_capacity(text.len());
    for line in text.split_inclusive('\n') {
        let mut line = line.to_string();
        // A home folder's name, which can be another than the user's, and can have spaces.
        for folder in ["\\users\\", "/users/", "\\\\users\\\\"] {
            line = between(&line, folder, &['\\', '/', '"', '\r', '\n'], "<user>");
        }
        // The driver's own words and files (psvr2.c, the head's tracking).
        line = between(&line, "ps vr2 hmd (", &[')', '\r', '\n'], "<serial>");
        line = between(&line, "psvr2-calibration-", &['.', '\r', '\n'], "<serial>");
        line = between(&line, "constellation_head_rig_", &['.', '\r', '\n'], "<number>");
        out += &numbers(&line, names);
    }
    out
}

/// What is after each @p start (in small letters), up to one of @p ends, replaced by @p by.
fn between(line: &str, start: &str, ends: &[char], by: &str) -> String {
    // Same length as the line: only ASCII letters change.
    let small = line.to_ascii_lowercase();
    let (mut out, mut at) = (String::new(), 0);
    while let Some(i) = small[at..].find(start) {
        let from = at + i + start.len();
        let to = line[from..].find(ends).map_or(line.len(), |n| from + n);
        out += &line[at..from];
        if to > from {
            out += by;
        }
        at = to;
    }
    out + &line[at..]
}

/// Bluetooth addresses, numbers of 12 or more digits, also hexadecimal ones, and the words in @p names.
fn numbers(line: &str, names: &[(&str, &str)]) -> String {
    let (b, mut out, mut at) = (line.as_bytes(), String::new(), 0);
    let word = |c: u8| c.is_ascii_alphanumeric() || c >= 0x80;
    while at < b.len() {
        let starts = at == 0 || !word(b[at - 1]);
        if starts && is_address(&b[at..]) {
            out += "<address>";
            at += 17;
            continue;
        }
        // (Names first: one can have a dash or a space in it.)
        let name = names.iter().find(|(n, _)| {
            let end = at + n.len();
            starts && n.len() > 1 && line.is_char_boundary(at) && line.get(at..end).is_some_and(|s| s.eq_ignore_ascii_case(n)) && b.get(end).is_none_or(|c| !word(*c))
        });
        if let Some((n, by)) = name {
            out += by;
            at += n.len();
            continue;
        }
        let end = if word(b[at]) { (at..b.len()).find(|i| !word(b[*i])).unwrap_or(b.len()) } else { at + 1 };
        let long = end - at >= 12 && b[at..end].iter().all(u8::is_ascii_hexdigit);
        out += if long { "<number>" } else { &line[at..end] };
        at = end;
    }
    out
}

/// 01:23:45:67:89:ab, also with dashes.
fn is_address(b: &[u8]) -> bool {
    b.len() >= 17 && b.get(17).is_none_or(|c| !c.is_ascii_alphanumeric()) && (0..17).all(|i| if i % 3 == 2 { b[i] == b[2] && matches!(b[i], b':' | b'-') } else { b[i].is_ascii_hexdigit() })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::win::files;

    /// Lines as the driver writes them, with made-up numbers and names.
    #[test]
    fn nothing_personal_is_left() {
        let log = "[    0.210]  INFO [calibration_cache_load] Lens calibration from C:\\Users\\Jo Doe\\AppData\\Local/monado/psvr2-calibration-12345678901234.bin\r\n\
                   [    0.211]  INFO [x] c:/users/jodoe/AppData/Local/monado/constellation_head_rig_0123456789abcdef.txt\r\n\
                   [    0.300]  INFO [y] 0: PS VR2 HMD (E1-23456-AB)\r\n\
                   [    0.400]  WARN [z] Sense controller A1:B2:C3:D4:E5:F6 not disconnected, a1-b2-c3-d4-e5-f6 neither, BTHENUM\\DEV_A1B2C3D4E5F6\r\n\
                   [    0.500]  INFO [w] JoDoe on JO-PC and jodoe's, serial 12345678901234\n";
        let said = clean(log, &[("jodoe", "<user>"), ("JO-PC", "<computer>")]);
        for not in ["jo doe", "jodoe", "jo-pc", "1234567890", "0123456789", "23456", "a1", "b2:", "d4e5"] {
            assert!(!said.to_lowercase().contains(not), "{not}: {said}");
        }
        for still in ["C:\\Users\\<user>\\AppData\\Local/monado/psvr2-calibration-<serial>.bin", "c:/users/<user>/AppData", "PS VR2 HMD (<serial>)", "controller <address> not", "<user> on <computer> and <user>'s", "[    0.500]  INFO [w] "] {
            assert!(said.contains(still), "{still}: {said}");
        }
        assert_eq!(said.lines().count(), log.lines().count());
    }

    /// What the report is for stays.
    #[test]
    fn what_matters_is_left() {
        let log = "[    0.100]  INFO [log_system] This PC, as Windows describes it:\r\n\
                   Windows 25H2, build 26200.1234, Professional\r\n\
                   Graphics card 00000000:0001376e: AMD Radeon RX 9070 XT (1002:7550), driver 32.0.21025.1024\r\n\
                   Display: GSM 7707, output 45313 of graphics card 00000000:00010516, for Windows it's a monitor, by itself an ordinary monitor (mark 0)\r\n\
                   ERROR [log_why] The PS VR2's display can't be used through Windows (setting the display mode, 0x80070005).\n\
                   Took the PS VR2's display through Windows: 4000x2040@119.88, VK_FORMAT_A2B10G10R10_UNORM_PACK32\n\
                   R16G16B16A16 caf\u{e9} \u{1f600}";
        assert_eq!(clean(log, &[("", "<user>"), ("x", "<computer>")]), log);
    }

    #[test]
    fn the_logs_of_one_start() {
        let of = |names: &[&str]| newest(&names.iter().map(|n| n.to_string()).collect::<Vec<_>>());
        let is = |stamp: &str, take: &[&str]| Some((stamp.to_string(), take.iter().map(|t| t.to_string()).collect::<Vec<_>>()));
        assert_eq!(of(&["report-3.txt", "launcher-steamvr-9.log"]), None);
        assert_eq!(of(&["monado-1.log", "monado-3.log"]), is("3", &["monado-3.log"]));
        assert_eq!(of(&["monado-3.log", "headset-2.log", "monado-1.log"]), is("3", &["headset-2.log", "monado-3.log"]));
        // An older start's switch isn't this one's.
        assert_eq!(of(&["headset-1.log", "monado-2.log", "monado-3.log"]), is("3", &["monado-3.log"]));
        // It ended with the switch.
        assert_eq!(of(&["monado-2.log", "headset-3.log"]), is("3", &["headset-3.log"]));
        assert_eq!(of(&["headset-3.log", "monado-3.log"]), is("3", &["headset-3.log", "monado-3.log"]));
    }

    #[test]
    fn a_report_after_each_run() {
        let mut r = Report::default();
        let no = || false;
        assert!(!r.is_due(true, no));
        assert!(!r.is_due(false, || true), "another DriverKit's still writes");
        assert!(r.is_due(false, no));
        assert!(!r.is_due(false, || panic!("asked for nothing")));
        assert!(!r.is_due(true, no) && !r.is_due(true, no));
        assert!(r.is_due(false, no));

        let d = files::tests::folder("report");
        assert_eq!(make(&d), None);
        // Nothing ran yet: no folder is made, which would make a user's own folder look like DriverKit's.
        assert_eq!(make(&d.join(r"kit\logs")), None);
        assert!(!d.join("kit").exists());
        fs::write(d.join("monado-20260101-120000.log"), "PS VR2 HMD (123)\r\n").unwrap();
        let file = make(&d).unwrap();
        assert_eq!(file, d.join("report-20260101-120000.txt"));
        let text = fs::read_to_string(&file).unwrap();
        assert!(text.contains("===== monado-20260101-120000.log\r\nPS VR2 HMD (<serial>)\r\n"), "{text}");
        assert_eq!(make(&d), Some(file));
        assert_eq!(fs::read_dir(&d).unwrap().count(), 2);
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_log_without_an_end() {
        let long = middle_out(format!("start{}end", "\u{e9}".repeat(MOST)));
        assert!(long.len() < MOST + 100 && long.starts_with("start") && long.ends_with("end") && long.contains("left out"));
    }

    /// The logs of a real run, if there are any: only looks (DRIVERKIT_TEST_LOGS: their folder), and prints nothing of them.
    #[test]
    #[ignore = "needs a folder with logs"]
    fn real_logs() {
        let dir = PathBuf::from(std::env::var_os("DRIVERKIT_TEST_LOGS").unwrap());
        let user = std::env::var("USERNAME").unwrap();
        for e in fs::read_dir(dir).unwrap().flatten().filter(|e| e.file_name().to_string_lossy().starts_with("monado-")) {
            let log = String::from_utf8_lossy(&fs::read(e.path()).unwrap()).into_owned();
            let said = clean(&log, &[(&user, "<user>")]);
            assert!(!said.to_lowercase().contains(&user.to_lowercase()));
            // The serial number and the addresses are nowhere else either.
            for (start, end) in [("PS VR2 HMD (", ")"), ("Sense controller ", " ")] {
                for found in log.split(start).skip(1).filter_map(|r| r.split(end).next()).filter(|f| f.len() >= 8 && f.bytes().any(|b| b.is_ascii_digit())) {
                    assert!(!said.contains(found), "something after {start:?} is left in {:?}", e.file_name());
                }
            }
            println!("{:?}: {} lines, {} changed", e.file_name(), log.lines().count(), log.lines().zip(said.lines()).filter(|(a, b)| a != b).count());
        }
    }
}
