// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! What is kept between starts: the driver's settings (macos.conf, which macos/app/settings.sh and launch.sh read), and
//! what was typed into the window (macos-app.json).

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::{env, fs, io};

pub fn home() -> PathBuf {
    PathBuf::from(env::var_os("HOME").unwrap_or_default())
}

pub fn config_dir() -> PathBuf {
    env::var_os("XDG_CONFIG_HOME").filter(|d| !d.is_empty()).map_or_else(|| home().join(".config"), PathBuf::from).join("PSVR2-DriverKit")
}

pub fn state_dir() -> PathBuf {
    home().join("Library/Application Support/PSVR2-DriverKit")
}

pub fn log_dir() -> PathBuf {
    home().join("Library/Logs/PSVR2-DriverKit")
}

/// All of the new text or the old file, never half of it.
fn replace(file: &Path, text: &str) -> io::Result<()> {
    // Through a link, so that the link stays.
    let file = fs::canonicalize(file).unwrap_or_else(|_| file.into());
    fs::create_dir_all(file.parent().unwrap_or(Path::new("/")))?;
    let new = file.with_extension(format!("new-{}", std::process::id()));
    fs::write(&new, text).and_then(|_| fs::rename(&new, &file)).inspect_err(|_| {
        let _ = fs::remove_file(&new);
    })
}

/// A setting that the Mac's driver reads. The same keys and values as in macos/app/settings-list.sh (there is a test).
pub struct Setting {
    pub key: &'static str,
    pub label: &'static str,
    pub help: &'static str,
    /// Value and what the window calls it; the first is the normal one. None for the render size, a number.
    pub choices: &'static [(&'static str, &'static str)],
}

pub const RENDER_SCALE: &str = "XRT_COMPOSITOR_SCALE_PERCENTAGE";
pub const RENDER_SCALES: std::ops::RangeInclusive<u32> = 50..=200;
/// The driver's own, when nothing is set.
pub const NORMAL_SCALE: u32 = 140;

const LEVELS: &[(&str, &str)] = &[("info", "Normal"), ("error", "Errors only"), ("warn", "Warnings"), ("debug", "More"), ("trace", "Everything")];

pub const SETTINGS: [Setting; 5] = [
    Setting {
        key: RENDER_SCALE,
        label: "Render size",
        help: "How large the picture is that programs draw, in percent of the screen. Less is faster and less sharp. On this kind of Mac, try 70 to 100 first.",
        choices: &[],
    },
    Setting {
        key: "PSVR2_REFRESH_HZ",
        label: "Refresh rate",
        help: "Pictures per second that the driver plans for with the real headset. It doesn't switch the screen itself, and does nothing with the simulated headset.",
        choices: &[("89.91", "90 Hz"), ("119.88", "120 Hz")],
    },
    Setting {
        key: "XRT_MACOS_FLAT",
        label: "Lens correction",
        help: "Only with the real headset. Off is for the headset as a flat 1080p screen, the first thing to try.",
        choices: &[("1", "Off (flat screen)"), ("0", "On")],
    },
    Setting { key: "XRT_LOG", label: "Driver's log", help: "How much the driver writes into the log.", choices: LEVELS },
    Setting { key: "PSVR2_LOG", label: "Headset's log", help: "The same for the headset's part of the driver. Only with the real headset.", choices: LEVELS },
];

impl Setting {
    pub fn allows(&self, value: &str) -> bool {
        if self.choices.is_empty() {
            return value.parse().is_ok_and(|n: u32| RENDER_SCALES.contains(&n) && n.to_string() == value);
        }
        self.choices.iter().any(|(v, _)| *v == value)
    }
}

/// The key, if this line sets one of ours to a value that counts.
fn setting_in(line: &str) -> Option<(&'static str, &str)> {
    let (key, value) = line.trim_end_matches('\r').split_once('=')?;
    let s = SETTINGS.iter().find(|s| s.key == key)?;
    s.allows(value).then_some((s.key, value))
}

pub fn conf_file() -> PathBuf {
    config_dir().join("macos.conf")
}

/// The first line of a key counts, as for launch.sh.
pub fn read_conf(file: &Path) -> BTreeMap<String, String> {
    let mut all = BTreeMap::new();
    // Bytes that aren't text can be in a line that doesn't count: launch.sh reads the others too.
    let text = fs::read(file).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
    for (key, value) in text.lines().filter_map(setting_in) {
        all.entry(key.into()).or_insert_with(|| value.into());
    }
    all
}

/// Sets `key`, or takes it out (None: the normal value). Every other line stays as it is.
pub fn write_conf(file: &Path, key: &str, value: Option<&str>) -> io::Result<()> {
    let old = match fs::read_to_string(file) {
        Ok(t) => t,
        Err(e) if e.kind() == io::ErrorKind::NotFound => String::new(),
        Err(e) => return Err(e),
    };
    let ours = |line: &&str| line.split_once('=').is_some_and(|(k, _)| k == key);
    let mut lines: Vec<String> = old.lines().filter(|l| !ours(l)).map(str::to_string).collect();
    if let Some(v) = value {
        lines.push(format!("{key}={v}"));
    }
    replace(file, &lines.iter().map(|l| format!("{l}\n")).collect::<String>())
}

/// What was typed into the window.
#[derive(Clone, Default, PartialEq, Serialize, Deserialize, Debug)]
#[serde(default)]
pub struct Typed {
    pub program: String,
    /// The driver's build folder; empty: the normal one.
    pub build_dir: String,
    /// Arguments, for each program they were typed for.
    pub arguments: BTreeMap<String, String>,
    /// Render size, for the programs that have one of their own.
    pub sizes: BTreeMap<String, u32>,
}

pub fn typed_file() -> PathBuf {
    config_dir().join("macos-app.json")
}

pub fn read_typed(file: &Path) -> Typed {
    fs::read_to_string(file).ok().and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_default()
}

pub fn write_typed(file: &Path, typed: &Typed) -> io::Result<()> {
    replace(file, &(serde_json::to_string_pretty(typed)? + "\n"))
}

/// "~/x" as typed, with the home folder in it.
pub fn path_of(text: &str) -> PathBuf {
    let text = text.trim();
    match text.strip_prefix("~/") {
        Some(rest) => home().join(rest),
        None => PathBuf::from(text),
    }
}

/// Arguments as a terminal splits them: spaces, quotes and backslashes; nothing else is special. Err: a quote is open.
pub fn split_args(text: &str) -> Result<Vec<String>, String> {
    let (mut out, mut word, mut quote) = (Vec::new(), None::<String>, None);
    let mut chars = text.chars().peekable();
    while let Some(c) = chars.next() {
        match (quote, c) {
            (Some(q), c) if c == q => quote = None,
            (None, '"' | '\'') => {
                quote = Some(c);
                word.get_or_insert_default();
            }
            (None, c) if c.is_whitespace() => out.extend(word.take()),
            (None | Some('"'), '\\') => {
                let w = word.get_or_insert_default();
                match chars.peek() {
                    Some(n) if quote.is_none() || matches!(n, '"' | '\\' | '$' | '`') => w.extend(chars.next()),
                    _ => w.push('\\'),
                }
            }
            (_, c) => word.get_or_insert_default().push(c),
        }
    }
    if quote.is_some() {
        return Err("A quotation mark in the arguments isn't closed.".into());
    }
    out.extend(word);
    Ok(out)
}

/// `text` for a line that is pasted into a terminal.
pub fn quoted(text: &str) -> String {
    if !text.is_empty() && text.chars().all(|c| c.is_ascii_alphanumeric() || "/._-+=:,".contains(c)) {
        return text.into();
    }
    format!("'{}'", text.replace('\'', r"'\''"))
}

#[cfg(test)]
pub mod tests {
    use super::*;

    pub fn folder(name: &str) -> PathBuf {
        let d = env::temp_dir().join(format!("driverkit app test {name} {}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn the_scripts_have_the_same_settings() {
        let list = include_str!("../../app/settings-list.sh");
        let table = list.split("settings_list='").nth(1).unwrap().split("'\n").next().unwrap();
        let theirs: Vec<Vec<&str>> = table.lines().map(|l| l.split('|').collect()).collect();
        assert_eq!(theirs.iter().map(|l| l[0]).collect::<Vec<_>>(), SETTINGS.iter().map(|s| s.key).collect::<Vec<_>>());
        for (line, s) in theirs.iter().zip(&SETTINGS) {
            let normal = line[1].split(' ').next().unwrap();
            assert_eq!(normal, s.choices.first().map_or(NORMAL_SCALE.to_string(), |c| c.0.to_string()), "{}", s.key);
            for (value, _) in s.choices {
                let check = format!(". '{}/../app/settings-list.sh'; allowed {} {value}", env!("CARGO_MANIFEST_DIR"), s.key);
                assert!(std::process::Command::new("/bin/bash").args(["-c", &check]).status().unwrap().success(), "{}={value}", s.key);
            }
        }
    }

    #[test]
    fn conf_keeps_what_isnt_ours() {
        let d = folder("conf");
        let f = d.join("sub/macos.conf");
        assert!(read_conf(&f).is_empty());
        write_conf(&f, "XRT_LOG", Some("debug")).unwrap();
        fs::write(&f, "# mine\nOTHER=1\nXRT_LOG=warn\nXRT_LOG=trace\nPSVR2_REFRESH_HZ=60").unwrap();
        assert_eq!(read_conf(&f), BTreeMap::from([("XRT_LOG".into(), "warn".into())]));
        write_conf(&f, "XRT_LOG", None).unwrap();
        write_conf(&f, RENDER_SCALE, Some("70")).unwrap();
        assert_eq!(fs::read_to_string(&f).unwrap(), "# mine\nOTHER=1\nPSVR2_REFRESH_HZ=60\nXRT_COMPOSITOR_SCALE_PERCENTAGE=70\n");
        // A link to a file somewhere else stays a link
        let link = d.join("link.conf");
        std::os::unix::fs::symlink(&f, &link).unwrap();
        write_conf(&link, "XRT_LOG", Some("error")).unwrap();
        assert!(fs::symlink_metadata(&link).unwrap().is_symlink());
        assert_eq!(read_conf(&f)["XRT_LOG"], "error");
        // One that can't be read isn't overwritten
        fs::write(&f, [0xff, 0xfe]).unwrap();
        assert!(write_conf(&f, "XRT_LOG", None).is_err());
        assert_eq!(fs::read(&f).unwrap(), [0xff, 0xfe]);
        // but the lines that count are shown, as launch.sh uses them
        fs::write(&f, b"# caf\xe9\nXRT_LOG=warn\n").unwrap();
        assert_eq!(read_conf(&f)["XRT_LOG"], "warn");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn values_that_count() {
        for (v, ok) in [("50", true), ("200", true), ("49", false), ("201", false), ("070", false), ("+70", false), ("", false), ("7x", false)] {
            assert_eq!(SETTINGS[0].allows(v), ok, "{v}");
        }
    }

    #[test]
    fn typed_comes_back() {
        let d = folder("typed");
        let f = d.join("a.json");
        let t = Typed { program: "/a b".into(), build_dir: String::new(), arguments: BTreeMap::from([("/a b".into(), "-g \"x y\"".into())]), sizes: BTreeMap::from([("/a b".into(), 70)]) };
        write_typed(&f, &t).unwrap();
        assert_eq!(read_typed(&f), t);
        fs::write(&f, "{broken").unwrap();
        assert_eq!(read_typed(&f), Typed::default());
        fs::write(&f, r#"{"program":"/x","from the future":1}"#).unwrap();
        assert_eq!(read_typed(&f).program, "/x");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn arguments() {
        let s = |t: &str| split_args(t).unwrap();
        assert_eq!(s("  -g  Vulkan2 "), ["-g", "Vulkan2"]);
        assert_eq!(s(r#"a"b c"d '' 'x\y' "p\"q\n" e\ f"#), ["ab cd", "", r"x\y", r#"p"q\n"#, "e f"]);
        assert_eq!(s("$HOME `x` *"), ["$HOME", "`x`", "*"]);
        assert!(s("").is_empty());
        assert!(split_args("it's").is_err());
    }

    #[test]
    fn lines_to_paste() {
        assert_eq!(quoted("/a/b-1.json"), "/a/b-1.json");
        for text in ["a b", "it's", "$(x)", "", "é"] {
            let out = std::process::Command::new("/bin/sh").args(["-c", &format!("printf %s {}", quoted(text))]).output().unwrap();
            assert_eq!(String::from_utf8_lossy(&out.stdout), text);
        }
    }
}
