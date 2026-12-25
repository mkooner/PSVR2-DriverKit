// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! How SteamVR was before DriverKit changed it, for Uninstall: the drivers Register took off SteamVR's list, and SteamVR's
//! settings from before each change of ours. Kept beside our settings, also over updates, until Uninstall has put it all back.
//! Only what is still as we left it is put back: what the user or SteamVR changed since stays. (What the kit's scripts change
//! for the time of a session, they put back themselves: openvr_paths.ps1.)

use super::{replace_file, same_path, steamvr};
use crate::{config_dir, external_drivers, openvrpaths_file, setting_value, write_external_drivers, PSVR2_STEAMVR_SETTINGS, REFRESH_RATES};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Default, Serialize, Deserialize)]
struct Before {
    #[serde(default)]
    drivers: Vec<Driver>,
    /// SteamVR's settings file that these are from.
    #[serde(default)]
    file: Option<PathBuf>,
    #[serde(default)]
    settings: Vec<Setting>,
    /// Our driver was registered already when this was begun, by a DriverKit that kept no note.
    #[serde(default)]
    unknown: bool,
}

/// One that Register took off SteamVR's list, and its place there (without ours).
#[derive(Serialize, Deserialize)]
struct Driver {
    path: String,
    place: usize,
}

/// None: it wasn't there.
#[derive(Serialize, Deserialize)]
struct Setting {
    section: String,
    key: String,
    before: Option<Value>,
    ours: Option<Value>,
}

fn note() -> PathBuf {
    config_dir().join("steamvr-before-driverkit.json")
}

fn load() -> Result<Before, String> {
    match fs::read_to_string(note()) {
        Ok(t) => serde_json::from_str(&t).map_err(|e| format!("DriverKit's note of how SteamVR was before it is damaged ({}: {e})", note().display())),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Before::default()),
        Err(e) => Err(format!("{}: {e}", note().display())),
    }
}

fn save(b: &Before) -> Result<(), String> {
    fs::create_dir_all(config_dir()).map_err(|e| e.to_string())?;
    let text = serde_json::to_string_pretty(b).map_err(|e| e.to_string())?;
    replace_file(&note(), &text).map_err(|e| format!("{}: {e}", note().display()))
}

/// SteamVR keeps its numbers less exactly than we write them.
fn same(a: Option<&Value>, b: Option<&Value>) -> bool {
    match (a.and_then(Value::as_f64), b.and_then(Value::as_f64)) {
        (Some(a), Some(b)) => (a - b).abs() < 0.001,
        _ => a == b,
    }
}

const RATE: (&str, &str) = ("steamvr", "preferredRefreshRate");

impl Setting {
    /// Whether SteamVR has what we left there. SteamVR leaves out what is at its default. Our driver sets the refresh rate too,
    /// to the headset's own.
    fn is_ours(&self, now: Option<&Value>) -> bool {
        let rate = |v: &Value| REFRESH_RATES.iter().any(|(hz, _)| same(Some(v), hz.parse::<f64>().ok().map(Value::from).as_ref()));
        now.is_none_or(|v| same(Some(v), self.ours.as_ref()) || (self.section.as_str(), self.key.as_str()) == RATE && rate(v))
    }

    fn name(&self) -> String {
        match (self.section.as_str(), self.key.as_str()) {
            RATE => "refresh rate".into(),
            ("steamvr", "supersampleManualOverride" | "supersampleScale") => "render resolution".into(),
            ("camera", _) => "camera and Room View".into(),
            (s, k) => format!("{s}/{k}"),
        }
    }
}

impl Before {
    fn at(&mut self, section: &str, key: &str) -> Option<&mut Setting> {
        self.settings.iter_mut().find(|s| s.section == section && s.key == key)
    }

    /// The setting has @p before now, and will have @p ours (None: only noted, our driver may change it).
    fn remember(&mut self, section: &str, key: &str, before: Option<&Value>, ours: Option<&Value>) {
        match self.at(section, key) {
            Some(s) => {
                if !s.is_ours(before) {
                    s.before = before.cloned();
                }
                s.ours = ours.cloned();
            }
            None => self.settings.push(Setting { section: section.into(), key: key.into(), before: before.cloned(), ours: ours.cloned() }),
        }
    }
}

fn get<'a>(v: &'a Value, section: &str, key: &str) -> Option<&'a Value> {
    v.get(section)?.get(key)
}

/// Changes SteamVR's settings @p file with @p change (which gets a copy of it), noted first.
pub fn changing<T>(file: &Path, change: impl FnOnce(&Path) -> Result<T, String>) -> Result<T, String> {
    let text = fs::read_to_string(file).map_err(|e| format!("{}: {e}", file.display()))?;
    fs::create_dir_all(config_dir()).map_err(|e| e.to_string())?;
    let copy = config_dir().join(format!("steamvr.vrsettings.{}.new", std::process::id()));
    fs::write(&copy, &text).map_err(|e| format!("{}: {e}", copy.display()))?;
    let done = change(&copy).and_then(|r| Ok((r, fs::read_to_string(&copy).map_err(|e| e.to_string())?)));
    let _ = fs::remove_file(&copy);
    let (r, new) = done?;
    if new != text {
        will_be(file, &text, &new)?;
        replace_file(file, &new).map_err(|e| format!("{}: {e}", file.display()))?;
    }
    Ok(r)
}

/// Notes what is different in SteamVR's settings with @p new in the place of @p old.
pub fn will_be(file: &Path, old: &str, new: &str) -> Result<(), String> {
    let read = |t: &str| serde_json::from_str::<Value>(t).map_err(|e| format!("{}: {e}", file.display()));
    let (old, new) = (read(old)?, read(new)?);
    let mut b = load()?;
    b.file = Some(file.into());
    let keys = |v: &Value| -> Vec<(String, String)> {
        let sections = v.as_object().into_iter().flatten().filter_map(|(s, v)| Some((s, v.as_object()?)));
        sections.flat_map(|(s, v)| v.keys().map(|k| (s.clone(), k.clone()))).collect()
    };
    let mut all = [keys(&old), keys(&new)].concat();
    all.sort();
    all.dedup();
    for (s, k) in all {
        let (was, is) = (get(&old, &s, &k), get(&new, &s, &k));
        if !same(was, is) {
            b.remember(&s, &k, was, is);
        }
    }
    save(&b)
}

/// SteamVR's settings file as its own list of folders names it. Nothing else is looked at: without that, SteamVR was never here.
fn settings_file() -> Option<PathBuf> {
    let (v, _) = external_drivers().ok()?;
    Some(Path::new(v["config"].get(0)?.as_str()?).join("steamvr.vrsettings"))
}

/// Register is about to take @p off off SteamVR's @p list and to put ours on it.
pub fn at_register(list: &[String], off: &[String]) -> Result<(), String> {
    let (ours, theirs): (Vec<&String>, Vec<&String>) = list.iter().partition(|p| steamvr::is_a_copy_of_ours(p));
    let mut b = load()?;
    if ours.is_empty() {
        b.drivers.clear(); // what was before is what is there now
        if let Some(file) = settings_file() {
            let v: Value = fs::read_to_string(&file).ok().and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_default();
            let (s, k) = RATE;
            let left = b.at(s, k).and_then(|s| s.ours.clone());
            b.remember(s, k, get(&v, s, k), left.as_ref());
            b.file = Some(file);
        }
    } else if !note().exists() {
        b.unknown = true;
    }
    for (place, path) in theirs.iter().enumerate().filter(|(_, p)| off.contains(p)) {
        b.drivers.retain(|d| !same_path(&d.path, path));
        b.drivers.push(Driver { path: path.to_string(), place });
    }
    save(&b)
}

/// The settings of an older DriverKit's, which only noted the drivers.
fn replaced_drivers() -> Vec<String> {
    let v: Value = fs::read_to_string(crate::config_path()).ok().and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_default();
    v["replaced_drivers"].as_array().into_iter().flatten().filter_map(|p| p.as_str().map(String::from)).collect()
}

/// The whole file from before "Turn on PS VR2 features".
fn features_backup() -> PathBuf {
    config_dir().join("steamvr.vrsettings.before-psvr2")
}

/// Takes our driver off SteamVR's list and puts back what was there before it, and SteamVR's settings. What was done, a line
/// each, and what couldn't be. Err: nothing was changed. It can be done again.
pub fn put_back(steamvr_runs: &dyn Fn() -> bool) -> Result<Vec<String>, String> {
    let _turn = steamvr::turn(steamvr_runs).ok_or_else(|| steamvr::not_now(steamvr_runs).to_string())?;
    let mut said = vec![];
    let mut b = load().unwrap_or_else(|e| {
        said.push(format!("{e}: SteamVR's settings and the driver from before weren't put back."));
        Before::default()
    });
    for path in replaced_drivers() {
        if !steamvr::is_a_copy_of_ours(&path) && !b.drivers.iter().any(|d| same_path(&d.path, &path)) {
            b.drivers.push(Driver { path, place: usize::MAX });
        }
    }
    drivers(&b, &mut said)?;
    settings(&mut b, &mut said)?;
    if b.unknown {
        said.push("The refresh rate and render resolution from before the first DriverKit aren't known: set them in SteamVR's Video settings if you want others.".into());
    }
    Ok(said)
}

fn drivers(b: &Before, said: &mut Vec<String>) -> Result<(), String> {
    let file = openvrpaths_file();
    let text = match fs::read_to_string(&file) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(format!("SteamVR's list of drivers can't be read, so it isn't known whether our driver is on it. {}: {e}. Close SteamVR and try again. If that doesn't help, repair the file in a text editor, or save it there as UTF-8.", file.display())),
    };
    let (v, list) = match external_drivers() {
        Ok(read) => read,
        Err(e) if text.to_lowercase().contains("steamvr-monado-psvr2") => {
            return Err(format!("SteamVR's list of drivers is damaged, and our driver is still named in it. Close SteamVR and repair {} in a text editor, without our driver's line (steamvr-monado-psvr2), then try again. What is wrong with it: {e}", file.display()));
        }
        Err(_) => return Ok(()),
    };
    let mut new: Vec<String> = list.iter().filter(|p| !steamvr::is_a_copy_of_ours(p)).cloned().collect();
    let was_there = new.len() != list.len();
    // With another one for the PS VR2 there already, the user has chosen since.
    let chosen = !steamvr::others(&new, Path::new("")).is_empty();
    for d in b.drivers.iter().filter(|_| !chosen) {
        if Path::new(&d.path).is_dir() {
            new.insert(d.place.min(new.len()), d.path.clone());
            said.push(format!("Sony's PS VR2 driver is on in SteamVR again ({}).", d.path));
        } else {
            said.push(format!("Sony's PS VR2 driver wasn't put back: its folder, {}, is gone. Install the PlayStation VR2 App in Steam again if you want it.", d.path));
        }
    }
    if new == list {
        return Ok(());
    }
    write_external_drivers(v, &new)?;
    // Read again: what counts is what SteamVR finds there.
    if external_drivers()?.1.iter().any(|p| steamvr::is_a_copy_of_ours(p)) {
        return Err("our driver is still on SteamVR's list: another program may have written it just now. Close SteamVR, then try again".into());
    }
    if was_there {
        said.insert(0, "Our driver is off SteamVR's list.".into());
    }
    Ok(())
}

/// SteamVR's section for our driver, with the driver's own notes.
const OWN: &str = "driver_monado_psvr2";

fn set(v: &mut Value, section: &str, key: &str, to: Option<Value>) {
    match to {
        Some(to) => {
            if !v[section].is_object() {
                v[section] = serde_json::json!({});
            }
            v[section][key] = to;
        }
        None => {
            if let Some(s) = v[section].as_object_mut() {
                s.remove(key);
            }
            if v[section].as_object().is_none_or(|s| s.is_empty()) {
                v.as_object_mut().map(|v| v.remove(section));
            }
        }
    }
}

fn settings(b: &mut Before, said: &mut Vec<String>) -> Result<(), String> {
    let Some(file) = b.file.clone().or_else(settings_file) else { return Ok(()) };
    let text = match fs::read_to_string(&file) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(format!("SteamVR's settings can't be read. {}: {e}. Close SteamVR and try again.", file.display())),
    };
    let mut v: Value = match serde_json::from_str(&text) {
        Ok(v @ Value::Object(_)) => v,
        _ => {
            said.push(format!("SteamVR's settings weren't put back: {} is damaged.", file.display()));
            return Ok(());
        }
    };
    let old = v.clone();
    // An older DriverKit's features.
    let backup: Option<Value> = fs::read_to_string(features_backup()).ok().and_then(|t| serde_json::from_str(&t).ok());
    if let Some(was) = &backup {
        for (s, k, ours) in PSVR2_STEAMVR_SETTINGS {
            if b.at(s, k).is_none() {
                b.settings.push(Setting { section: s.into(), key: k.into(), before: get(was, s, k).cloned(), ours: Some(setting_value(k, ours)) });
            }
        }
    }
    // What the driver changes for a session, noted here until its end: one that was cut off (ovrn_provider.cpp, ovrn_direct_room.hpp).
    let noted = |key: &str| get(&old, OWN, key) == Some(&Value::from(true));
    if noted("facetRendererTurnedOffByDriver") {
        set(&mut v, "steamvr", "useFacetRenderer", Some(true.into()));
    }
    if noted("roomBackgroundSet") {
        for key in ["background", "environmentMode", "showFloor"] {
            let was = get(&old, OWN, &format!("room_{key}")).filter(|_| noted(&format!("room_{key}_there")));
            set(&mut v, "steamvr", key, was.cloned());
        }
    }
    if old.get(OWN).is_some() {
        v.as_object_mut().map(|v| v.remove(OWN));
    }
    let (mut back, mut left) = (vec![], vec![]);
    for s in &b.settings {
        let now = get(&v, &s.section, &s.key).cloned();
        if same(now.as_ref(), s.before.as_ref()) {
            continue;
        }
        let names = if s.is_ours(now.as_ref()) { &mut back } else { &mut left };
        if !names.contains(&s.name()) {
            names.push(s.name());
        }
        if s.is_ours(now.as_ref()) {
            set(&mut v, &s.section, &s.key, s.before.clone());
        }
    }
    if v != old {
        let new = serde_json::to_string_pretty(&v).map_err(|e| e.to_string())?;
        replace_file(&file, &new).map_err(|e| format!("SteamVR's settings can't be written. {}: {e}. Close SteamVR and try again.", file.display()))?;
    }
    if !back.is_empty() {
        said.push(format!("SteamVR's settings are as they were before: {}.", back.join(", ")));
    }
    if !left.is_empty() {
        said.push(format!("Changed since DriverKit set them, so left as they are now: SteamVR's {}.", left.join(", ")));
    }
    Ok(())
}

/// All is put back: the notes go, so that a later install begins with new ones.
pub fn forget() {
    let _ = fs::remove_file(note());
    let _ = fs::remove_file(features_backup());
    let settings = fs::read_to_string(crate::config_path()).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok());
    if let Some(mut v) = settings.filter(|v| v["replaced_drivers"].as_array().is_some_and(|d| !d.is_empty())) {
        v["replaced_drivers"] = serde_json::json!([]);
        let _ = serde_json::to_string_pretty(&v).map(|t| replace_file(&crate::config_path(), &t));
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::win::launcher::Task;
    use crate::win::package::{self, tests::{make, Home, ONE}};
    use crate::win::{files, tests::PROFILE};

    /// Those noted.
    pub fn drivers() -> Vec<String> {
        load().unwrap().drivers.into_iter().map(|d| d.path).collect()
    }

    /// A PC with Sony's driver, another one, and settings of the user's own; and our driver installed there.
    struct Pc {
        h: Home,
        vrpath: PathBuf,
        settings: PathBuf,
        to: PathBuf,
        task: Task,
    }

    impl Pc {
        fn new(name: &str, sony: bool) -> Pc {
            let h = Home::new(name);
            let theirs = h.1.join(r"Steam\PlayStation VR2 App\SteamVR_Plug-In");
            fs::create_dir_all(&theirs).unwrap();
            let settings = h.1.join("config").join("steamvr.vrsettings");
            fs::create_dir_all(settings.parent().unwrap()).unwrap();
            let own = serde_json::json!({
                "steamvr": { "preferredRefreshRate": 119.87999725341797, "supersampleScale": 1.4, "mirrorViewGeometry": "0 0 800 600" },
                "camera": { "roomView": 2, "enableCamera": false },
                "driver_playstation_vr2": { "blocked_by_safe_mode": false }
            });
            fs::write(&settings, own.to_string()).unwrap();
            let vrpath = openvrpaths_file();
            fs::create_dir_all(vrpath.parent().unwrap()).unwrap();
            let list: Vec<String> = sony.then(|| theirs.display().to_string()).into_iter().chain([r"C:\other\driver".to_string()]).collect();
            fs::write(&vrpath, serde_json::json!({ "config": [h.1.join("config")], "external_drivers": list, "version": 1 }).to_string()).unwrap();
            let pc = Pc { to: h.1.join("to"), h, vrpath, settings, task: Task::default() };
            pc.install("0.5");
            pc
        }

        /// As the setup does.
        fn install(&self, version: &str) {
            let from = self.h.1.join(version);
            make(&from, version, &[&ONE[..], &[("steamvr-monado-psvr2/driver.vrdrivermanifest", "{}"), ("steamvr-monado-psvr2/bin/win64/driver_monado_psvr2.dll", version)]].concat());
            package::install(&from, &self.to, &self.task).unwrap();
            let shown = external_drivers().unwrap().1;
            let r = steamvr::register(&self.to.join("steamvr-monado-psvr2"), &shown, &|| false);
            assert!(matches!(r, steamvr::Registered::Done(..)), "{r:?}");
        }

        /// The app's modes and features, and a SteamVR that ran with our driver.
        fn use_it(&self) {
            changing(&self.settings, |f| crate::set_steamvr_modes(f, "89.91")).unwrap();
            changing(&self.settings, crate::apply_psvr2_settings).unwrap();
            self.edit(|v| {
                v["steamvr"].as_object_mut().unwrap().remove("supersampleScale"); // at its default
                v["steamvr"]["preferredRefreshRate"] = 119.87999725341797.into(); // our driver's, at a start from Steam
                v[OWN] = serde_json::json!({ "blocked_by_safe_mode": false, "facetRendererTurnedOffByDriver": true });
                v["steamvr"]["useFacetRenderer"] = false.into();
            });
            // The video settings again, now over our own.
            changing(&self.settings, |f| crate::set_steamvr_modes(f, "89.91")).unwrap();
        }

        fn edit(&self, f: impl FnOnce(&mut Value)) {
            let mut v = self.now().1;
            f(&mut v);
            fs::write(&self.settings, v.to_string()).unwrap();
        }

        fn now(&self) -> (Value, Value) {
            let read = |f: &Path| serde_json::from_str(&fs::read_to_string(f).unwrap()).unwrap();
            let (list, mut settings): (Value, Value) = (read(&self.vrpath), read(&self.settings));
            // As exactly as SteamVR has it.
            if let Some(hz) = settings["steamvr"]["preferredRefreshRate"].as_f64() {
                settings["steamvr"]["preferredRefreshRate"] = f64::from(hz as f32).into();
            }
            (list, settings)
        }

        fn uninstall(&self) -> Result<String, String> {
            package::uninstall(&self.to, &[], true, &self.task)
        }
    }

    /// The list and the settings on a PC before our driver: Pc::new without its install.
    fn before(pc: &Pc, sony: bool) -> (Value, Value) {
        let theirs = pc.h.1.join(r"Steam\PlayStation VR2 App\SteamVR_Plug-In").display().to_string();
        let list: Vec<String> = sony.then_some(theirs).into_iter().chain([r"C:\other\driver".to_string()]).collect();
        let settings = serde_json::json!({
            "steamvr": { "preferredRefreshRate": 119.87999725341797, "supersampleScale": 1.4, "mirrorViewGeometry": "0 0 800 600", "useFacetRenderer": true },
            "camera": { "roomView": 2, "enableCamera": false },
            "driver_playstation_vr2": { "blocked_by_safe_mode": false }
        });
        (serde_json::json!({ "config": [pc.h.1.join("config")], "external_drivers": list, "version": 1 }), settings)
    }

    /// Installed over a PC with Sony's driver and settings of its own, used, updated, used, uninstalled: SteamVR's files are as
    /// they were. Without another driver before, too.
    #[test]
    fn uninstall_leaves_steamvr_as_it_was() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        for sony in [true, false] {
            let pc = Pc::new("as it was", sony);
            let was = before(&pc, sony);
            pc.use_it();
            assert_ne!(pc.now(), was);
            pc.install("0.6");
            pc.use_it();
            let said = pc.uninstall().unwrap();
            assert_eq!(pc.now(), was, "{said}");
            assert_eq!(said.contains("Sony's PS VR2 driver is on in SteamVR again"), sony, "{said}");
            assert!(said.contains("as they were before: ") && said.contains("render resolution") && said.contains("camera and Room View"), "{said}");
            assert!(!pc.to.exists() && !note().exists() && !features_backup().exists());
        }
    }

    /// What the user changed since stays, and it's said; and so is a driver whose folder is gone.
    #[test]
    fn what_isnt_ours_any_more_stays() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let pc = Pc::new("changed", true);
        pc.use_it();
        pc.edit(|v| {
            v["steamvr"]["supersampleScale"] = 1.7.into();
            v["camera"]["roomViewStyle"] = 2.into();
        });
        fs::remove_dir_all(pc.h.1.join("Steam")).unwrap();
        let said = pc.uninstall().unwrap();
        let (list, now) = pc.now();
        assert_eq!(list["external_drivers"], serde_json::json!([r"C:\other\driver"]));
        assert_eq!((&now["steamvr"]["supersampleScale"], &now["camera"]["roomViewStyle"]), (&1.7.into(), &2.into()));
        assert_eq!((&now["camera"]["roomView"], &now["camera"]["enableCamera"]), (&2.into(), &false.into()), "the others are back");
        assert!(said.contains("left as they are now") && said.contains("is gone"), "{said}");
        // Sony's put on the list again since, by its own app: once.
        let pc = Pc::new("again there", true);
        let was = before(&pc, true).0;
        fs::write(&pc.vrpath, was.to_string()).unwrap();
        pc.uninstall().unwrap();
        assert_eq!(pc.now().0, was);
    }

    /// Cut off anywhere, it's done again.
    #[test]
    fn cut_off_and_done_again() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        for at in 0.. {
            let pc = Pc::new("cut off", true);
            let was = before(&pc, true);
            pc.use_it();
            let done = files::tests::stopped(at, || pc.uninstall()).is_ok();
            files::recover(&pc.to).unwrap();
            if pc.to.exists() {
                pc.uninstall().unwrap_or_else(|e| panic!("stopped after {at} steps: {e}"));
            }
            assert_eq!(pc.now(), was, "stopped after {at} steps");
            assert!(!pc.to.exists());
            if done {
                assert!(at > 5, "only {at} steps");
                break;
            }
        }
    }

    /// Installed by a DriverKit that only noted the drivers in its settings, and kept a copy of SteamVR's.
    #[test]
    fn over_an_older_driverkit() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let pc = Pc::new("older", true);
        let was = before(&pc, true);
        let sony = drivers();
        crate::apply_psvr2_settings(&pc.settings).unwrap();
        fs::remove_file(note()).unwrap();
        let cfg = crate::Config { replaced_drivers: sony.clone(), ..Default::default() };
        crate::save_config(&cfg).unwrap();
        pc.install("0.6");
        let said = pc.uninstall().unwrap();
        assert_eq!(pc.now().1["camera"], was.1["camera"], "{said}");
        assert_eq!(external_drivers().unwrap().1, [r"C:\other\driver", sony[0].as_str()]);
        assert!(said.contains("aren't known") && replaced_drivers().is_empty(), "{said}");
    }

    /// Unticked, our settings and the driver's own go too; other files there stay.
    #[test]
    fn settings_go_if_asked() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let pc = Pc::new("settings", true);
        crate::save_config(&crate::Config::default()).unwrap();
        let monado = crate::win::local_app_data().join("monado");
        for f in ["ovrd_room.json", "psvr2-eye-calibration.txt", "theirs.json"] {
            fs::write(monado.join(f), "x").unwrap();
        }
        fs::create_dir_all(pc.to.join("kit/logs")).unwrap();
        fs::write(pc.to.join("kit/logs/monado.log"), "x").unwrap();
        package::uninstall(&pc.to, &[], false, &pc.task).unwrap();
        assert!(!config_dir().exists() && !pc.to.exists());
        assert_eq!(files::tests::all(&monado), [("theirs.json".to_string(), "x".to_string())]);
    }
}
