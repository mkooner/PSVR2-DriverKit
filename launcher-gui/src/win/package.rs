// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The ready-made driver on Windows: a package (windows/package.ps1) with package.json, which names every file with its
//! SHA-256. Installing copies it into place, or uses it where it is; everything is checked before it's used. Nothing here
//! needs an administrator.

use super::{before, files, launcher::Task, local_app_data, quiet, replace_file, same_path, shell, steamvr, SERVICE};
use crate::{config_dir, driver_env, version_key, CheckResult, Config};
use serde::{Deserialize, Serialize};
use std::fs;
use std::io::Read;
use std::path::{Component, Path, PathBuf};
use std::process::{Command, Stdio};
use std::ptr::null_mut;
use std::thread;
use std::time::Duration;
use windows_sys::Win32::Security::Cryptography::*;

pub const MANIFEST: &str = "package.json";
pub const APP: &str = "PSVR2-DriverKit.exe";
/// Where new versions come from: RELEASE there says which one is the latest. Nothing has been published for Windows yet.
const UPDATES: &str = "https://github.com/mkooner/PSVR2-DriverKit/releases/latest/download";
const RELEASE: &str = "windows-release.json";

/*
 * What a package says about itself.
 */

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct File {
    /// From the package's folder, with /.
    pub path: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Package {
    pub format: u32,
    pub name: String,
    pub version: String,
    #[serde(default)]
    pub commit: String,
    #[serde(default)]
    pub date: String,
    pub files: Vec<File>,
}

/// The latest version, as windows-release.json says it beside the package.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Release {
    pub version: String,
    pub file: String,
    pub size: u64,
    pub sha256: String,
}

/// A path that stays in the folder it's put in: names only, none that Windows reads as something else.
pub fn inside(path: &str) -> bool {
    let plain = |c: Component| matches!(c, Component::Normal(n) if !n.to_string_lossy().ends_with(['.', ' ']));
    !path.is_empty() && !path.contains([':', '\\', '*', '?', '"', '<', '>', '|', '\0']) && Path::new(path).components().all(plain)
}

impl Package {
    pub fn read(dir: &Path) -> Result<Package, String> {
        let file = dir.join(MANIFEST);
        let text = fs::read_to_string(&file).map_err(|e| format!("{}: {e}", file.display()))?;
        let p: Package = serde_json::from_str(text.trim_start_matches('\u{feff}')).map_err(|e| format!("{}: {e}", file.display()))?;
        if p.format != 1 || p.name != "PSVR2-DriverKit" {
            return Err(format!("{} isn't one of a PSVR2-DriverKit package this version knows.", file.display()));
        }
        if let Some(f) = p.files.iter().find(|f| !inside(&f.path) || f.path.eq_ignore_ascii_case(MANIFEST)) {
            return Err(format!("{}: {:?} isn't a path a package may have.", file.display(), f.path));
        }
        Ok(p)
    }

    /// The files that are missing or not as they were packed.
    pub fn problems(&self, dir: &Path, step: &dyn Fn(usize, usize)) -> Vec<String> {
        let mut bad = vec![];
        for (i, f) in self.files.iter().enumerate() {
            match hash_of(&dir.join(&f.path)) {
                Ok(h) if h.eq_ignore_ascii_case(&f.sha256) => {}
                Ok(_) => bad.push(format!("{} was changed", f.path)),
                Err(_) => bad.push(format!("{} is missing", f.path)),
            }
            step(i + 1, self.files.len());
        }
        bad
    }

    pub fn title(&self) -> String {
        let commit = &self.commit[..self.commit.len().min(7)];
        if commit.is_empty() { self.version.clone() } else { format!("{} ({commit})", self.version) }
    }
}

/// The folder this program is in. The driver it uses is the one beside it, as package.ps1 lays it out, and no other: not one
/// an install wrote down, nor one from the settings (the user's decision, 2026-12-24).
fn app_dir() -> Option<PathBuf> {
    Some(std::env::current_exe().ok()?.parent()?.to_path_buf())
}

/// The package this program itself came in.
pub fn own() -> Option<PathBuf> {
    app_dir().filter(|dir| Package::read(dir).is_ok())
}

/// @p sub in this program's folder; "": that folder.
pub fn own_folder(sub: &str) -> String {
    app_dir().map(|d| if sub.is_empty() { d } else { d.join(sub) }.display().to_string()).unwrap_or_default()
}

/// Whatever folders the settings name (from before, or another copy's).
pub fn use_own_folder(cfg: &mut Config) {
    (cfg.monado_build, cfg.test_kit) = (own_folder(""), own_folder("kit"));
}

/// What has to be beside this program for OpenXR apps, and for SteamVR.
pub const OPENXR_PARTS: [&str; 3] = [r"bin\monado-service.exe", "openxr_monado.json", super::headset::PROGRAM];
pub const STEAMVR_PARTS: [&str; 4] =
    [r"steamvr-monado-psvr2\driver.vrdrivermanifest", r"steamvr-monado-psvr2\bin\win64\driver_monado_psvr2.dll", r"kit\launch-steamvr.ps1", r"kit\tools\stop-steamvr.ps1"];

/// Which of @p parts aren't in @p dir, and what to do about it. None: all are there.
pub fn missing(dir: &Path, parts: &[&str]) -> Option<String> {
    let gone: Vec<&str> = parts.iter().copied().filter(|p| !dir.join(p).is_file()).collect();
    (!gone.is_empty()).then(|| format!("DriverKit's folder, {}, has no {}: unpack the whole package together, and start DriverKit from there.", dir.display(), gone.join(", ")))
}

/// Scripts started in a terminal use the driver the last install wrote down. Some: that isn't the one in @p mine.
pub fn for_a_terminal(mine: &Path) -> Option<String> {
    let (_, theirs) = driver_env().into_iter().find(|(k, _)| k == "MONADO_BUILD")?;
    (!same_path(&theirs, mine)).then(|| format!("Scripts started from a terminal use the installed driver, in {theirs}; this DriverKit uses the one in its own folder, {}.", mine.display()))
}

/// SHA-256 of a file, in hexadecimal.
pub fn hash_of(file: &Path) -> std::io::Result<String> {
    hash(fs::File::open(file)?)
}

pub fn hash(mut f: impl Read) -> std::io::Result<String> {
    let mut buf = vec![0u8; 1 << 20];
    let mut sum = [0u8; 32];
    let failed = || std::io::Error::other("Windows couldn't calculate a SHA-256");
    // SAFETY: Windows makes and frees the state; the buffers have the lengths that are passed.
    unsafe {
        let mut h = null_mut();
        if BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &mut h, null_mut(), 0, null_mut(), 0, 0) != 0 {
            return Err(failed());
        }
        let r = loop {
            match f.read(&mut buf) {
                Ok(0) => break if BCryptFinishHash(h, sum.as_mut_ptr(), 32, 0) == 0 { Ok(()) } else { Err(failed()) },
                Ok(n) if BCryptHashData(h, buf.as_ptr(), n as u32, 0) != 0 => break Err(failed()),
                Ok(_) => {}
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                Err(e) => break Err(e),
            }
        };
        BCryptDestroyHash(h);
        r?;
    }
    Ok(sum.iter().map(|b| format!("{b:02x}")).collect())
}

/*
 * Installing.
 */

/// A folder to install into: ours, new or empty.
fn may_install(dir: &Path) -> Result<(), String> {
    if !dir.is_absolute() {
        return Err("Pick an install location first: a folder with its drive.".into());
    }
    if files::is_link(dir) {
        return Err(format!("{} is a link to another folder: pick the folder itself.", dir.display()));
    }
    if dir.join(MANIFEST).is_file() {
        return Package::read(dir).map(|_| ());
    }
    // An uninstalled one leaves its logs there, and itself in a work folder as long as it runs: ours still.
    if !dir.join(r"kit\logs").is_dir() && !files::only_work(dir) && fs::read_dir(dir).is_ok_and(|mut d| d.next().is_some()) {
        return Err(format!("{} has other files in it: pick an empty or new folder.", dir.display()));
    }
    Ok(())
}

/// may_install, after taking back what a crash left there: files of ours that no list names yet would look like someone's.
fn make_ready(dir: &Path, task: &Task) -> Result<(), String> {
    if dir.is_absolute() {
        if let Some(said) = files::recover(dir)? {
            task.say(&said);
        }
    }
    may_install(dir)
}

/// A new file of our own beside @p file: nobody else's can be written over.
pub fn beside(file: &Path) -> std::io::Result<PathBuf> {
    if let Some(d) = file.parent() {
        fs::create_dir_all(d)?;
    }
    let mut n = 0;
    loop {
        let p = PathBuf::from(format!("{}.{}-{n}.part", file.display(), std::process::id()));
        match fs::OpenOptions::new().write(true).create_new(true).open(&p) {
            Ok(_) => return Ok(p),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists && n < 1000 => n += 1,
            Err(e) => return Err(e),
        }
    }
}

/// Another file that has the name of a model of ours: kept beside it under this name, and put back by Uninstall.
const KEPT: &str = "before-driverkit";

fn kept(file: &Path) -> PathBuf {
    PathBuf::from(format!("{}.{KEPT}", file.display()))
}

/// The models this app put where the driver looks, a name a line: the folder is the driver's, whoever installed it. One that was
/// there already, the same as ours or not, isn't ours to delete.
fn put_by_us() -> Vec<String> {
    fs::read_to_string(put_list()).unwrap_or_default().lines().map(|l| l.trim().to_string()).filter(|l| !l.is_empty()).collect()
}

fn put_list() -> PathBuf {
    config_dir().join("models-put-by-driverkit.txt")
}

fn remember_put(name: &str) -> std::io::Result<()> {
    let mut names = put_by_us();
    if !names.iter().any(|n| n == name) {
        names.push(name.into());
        fs::create_dir_all(config_dir())?;
        replace_file(&put_list(), &(names.join("\n") + "\n"))?;
    }
    Ok(())
}

/// A model where the driver looks for it, from @p src (which goes, if @p take). Another file of that name is kept, unless it's
/// one we put there before (@p ours: its hash then). Err: what was there is there again, and nothing else of ours.
fn put_model(src: &Path, take: bool, file: &Path, sha256: &str, ours: Option<&str>) -> Result<(), String> {
    let put = |tmp: &Path| -> std::io::Result<()> {
        if !take {
            fs::copy(src, tmp)?;
        }
        if !hash_of(tmp)?.eq_ignore_ascii_case(sha256) {
            return Err(std::io::Error::other("it didn't arrive as it was"));
        }
        let another = file.exists() && !hash_of(file).is_ok_and(|h| ours.is_some_and(|o| h.eq_ignore_ascii_case(o)));
        if another && kept(file).exists() {
            return Err(std::io::Error::other("another file has its name, and one is kept beside it already: move them away"));
        }
        if another {
            fs::rename(file, kept(file))?;
        }
        // Remembered first: cut off here, its hash says it isn't there yet.
        let done = remember_put(&file.file_name().unwrap_or_default().to_string_lossy()).and_then(|_| fs::rename(tmp, file));
        if done.is_err() && another && !file.exists() {
            let _ = fs::rename(kept(file), file);
        }
        done
    };
    let tmp = if take { Ok(src.to_path_buf()) } else { beside(file) };
    let done = tmp.and_then(|tmp| {
        put(&tmp).inspect_err(|_| {
            let _ = fs::remove_file(&tmp);
        })
    });
    done.map_err(|e| format!("{}: {e}", file.display()))
}

/// Copies package @p from to @p to (nothing, if that's the same folder), writes down for scripts that it's there, and puts the
/// models where the driver looks. Files that are right already stay, so this is a repair too. The install folder gets all of it or nothing:
/// see files.rs. What comes after that is finished as far as it goes. What it says at the end, also what is missing.
pub fn install(from: &Path, to: &Path, task: &Task) -> Result<String, String> {
    let new = Package::read(from)?;
    task.say(&format!("Checking the package: {}", new.title()));
    let bad = new.problems(from, &|n, of| task.count(n, of));
    if !bad.is_empty() {
        return Err(format!("The package is damaged ({}). Get it again.", some(&bad)));
    }
    let same = |a: &Path, b: &Path| fs::canonicalize(a).is_ok_and(|a| fs::canonicalize(b).is_ok_and(|b| a == b));
    let in_place = same(from, to);
    if !in_place {
        make_ready(to, task)?;
    }
    let old = Package::read(to).ok();
    if !in_place {
        replace(&new, old.as_ref(), from, to, task)?;
    }
    let mut missing = models_from(&new, old.as_ref(), to, &models_folder(), task);
    missing.extend(record(&config_dir().join("driver.env"), to, &new).err().map(|e| format!("where the driver is couldn't be written down ({e})")));
    missing.extend(shell::add(to, &new));
    let done = format!("PSVR2-DriverKit {} is installed in {}", new.title(), to.display());
    if missing.is_empty() {
        return Ok(done + ".");
    }
    missing.iter().for_each(|m| task.say(&format!("Missing: {m}")));
    Ok(format!("{done}, but this is missing: {}. Put that right, then press Repair or Check files.", missing.join("; ")))
}

/// The files of @p new in the place of @p old's. Only files one of the two names.
fn replace(new: &Package, old: Option<&Package>, from: &Path, to: &Path, task: &Task) -> Result<(), String> {
    let was = |path: &str| old.is_some_and(|o| o.files.iter().any(|f| f.path.eq_ignore_ascii_case(path)));
    let cant_read = |path: &str, e: std::io::Error| format!("{path} can't be read ({e}). Nothing was changed.");
    let (mut changes, mut foreign) = (vec![], vec![]);
    task.say(&format!("Comparing with {}", to.display()));
    for (i, f) in new.files.iter().enumerate() {
        let file = to.join(&f.path);
        let there = fs::symlink_metadata(&file).is_ok();
        let now = if there { Some(hash_of(&file)) } else { None };
        if !matches!(&now, Some(Ok(h)) if h.eq_ignore_ascii_case(&f.sha256)) {
            if there && !was(&f.path) {
                foreign.push(f.path.clone());
            } else {
                let old = now.transpose().map_err(|e| cant_read(&f.path, e))?;
                changes.push(files::Change { path: f.path.clone(), new: Some(f.sha256.clone()), old });
            }
        }
        task.count(i + 1, new.files.len());
    }
    if !foreign.is_empty() {
        return Err(format!("Files of yours have the names of ours in {}: {}. Move them away, or pick another folder. Nothing was changed.", to.display(), some(&foreign)));
    }
    // Of the version before, and not in this one.
    let gone = old.iter().flat_map(|o| &o.files).map(|f| f.path.as_str()).filter(|f| !new.files.iter().any(|n| n.path.eq_ignore_ascii_case(f)));
    let gone = going(to, gone)?;
    let names: Vec<String> = gone.iter().map(|c| c.path.clone()).collect();
    let written = changes.len();
    changes.extend(gone);
    // This app next to last and the list last: until then, what's said to be there is what was there.
    changes.sort_by_key(|c| c.path.eq_ignore_ascii_case(APP));
    let list = hash_of(&from.join(MANIFEST)).map_err(|e| cant_read(MANIFEST, e))?;
    let old_list = if to.join(MANIFEST).exists() { Some(hash_of(&to.join(MANIFEST)).map_err(|e| cant_read(MANIFEST, e))?) } else { None };
    changes.push(files::Change { path: MANIFEST.into(), new: Some(list.clone()), old: old_list });
    let work = files::Work::new(to, changes)?;
    task.say(&format!("Copying {written} of {} files, the others are right already", new.files.len()));
    let staged = || -> Result<(), String> {
        let copy = |path: &str, sha256: &str| -> Result<(), String> {
            let place = work.place(path)?;
            let copied = fs::copy(from.join(path), &place).and_then(|_| hash_of(&place));
            if !copied.map_err(|e| format!("Couldn't write {path}: {e}"))?.eq_ignore_ascii_case(sha256) {
                return Err(format!("{path} didn't arrive as it was"));
            }
            Ok(())
        };
        let mut n = 0;
        for f in new.files.iter().filter(|f| work.changes(&f.path)) {
            copy(&f.path, &f.sha256)?;
            task.say(&f.path);
            n += 1;
            task.count(n, written);
        }
        copy(MANIFEST, &list)
    };
    if let Err(e) = staged() {
        work.give_up();
        return Err(format!("{e}. Nothing was changed."));
    }
    work.swap()?;
    for n in &names {
        task.say(&format!("Removed {n}"));
    }
    files::remove_empty(to, names.iter().map(String::as_str));
    Ok(())
}

/// Those of these files that are there, to be taken away.
fn going<'a>(dir: &Path, paths: impl Iterator<Item = &'a str>) -> Result<Vec<files::Change>, String> {
    paths
        .filter(|p| fs::symlink_metadata(dir.join(p)).is_ok_and(|m| m.is_file()))
        .map(|p| {
            let old = hash_of(&dir.join(p)).map_err(|e| format!("{p} can't be read ({e}). Nothing was changed."))?;
            Ok(files::Change { path: p.into(), new: None, old: Some(old) })
        })
        .collect()
}

pub fn some(all: &[String]) -> String {
    let more = if all.len() > 3 { format!(" and {} more", all.len() - 3) } else { String::new() };
    all.iter().take(3).cloned().collect::<Vec<_>>().join(", ") + &more
}

/// driver.env, with the names build-driver.sh writes on Linux (windows/driverkit-app.md).
fn record(file: &Path, dir: &Path, p: &Package) -> Result<(), String> {
    let d = |p: &Path| p.display().to_string();
    let mut v = vec![("PSVR2_DRIVERKIT_HOME", d(dir)), ("MONADO_BUILD", d(dir))];
    let plugin = dir.join("steamvr-monado-psvr2");
    if plugin.is_dir() {
        v.push(("PSVR2_PLUGIN", d(&plugin)));
    }
    v.extend([
        ("PSVR2_KIT", d(&dir.join("kit"))),
        ("SOURCE_COMMIT", p.commit.clone()),
        ("SOURCE_DATE", p.date.clone()),
        ("SOURCE_REF", format!("v{}", p.version)),
        ("HAND_TRACKING_BUILT", "1".into()),
        ("RECOLOR_BUILT", "0".into()),
        ("DRIVERKIT_VERSION", p.version.clone()),
    ]);
    let text: String = v.iter().map(|(k, v)| format!("{k}=\"{v}\"\n")).collect();
    if let Some(dir) = file.parent() {
        fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    replace_file(file, &format!("# Written by PSVR2-DriverKit's Driver tab: where the PS VR2 driver is.\n{text}")).map_err(|e| format!("{}: {e}", file.display()))
}

/// The links to Sony's pictures and models that launch-steamvr.ps1 makes in our plugin.
const LINKS: [&str; 3] = ["rendermodels/playstation_vr2_sense_left", "rendermodels/playstation_vr2_sense_right", "icons/playstation_vr2"];

/// Takes the installed driver away again, and puts SteamVR back as it was before it (before.rs). Of the files only those its list
/// names (what others put there stays), folders that are empty then, the models this app put there, and driver.env. The settings
/// and logs stay if @p keep. This app and the list go last: cut off anywhere before that, it can be done again. @p told: the
/// damaged records (steamvr::set_aside) whose steps by hand the user has seen. What was done, a line each.
pub fn uninstall(dir: &Path, told: &[PathBuf], keep: bool, task: &Task) -> Result<String, String> {
    if let Some(said) = files::recover(dir)? {
        task.say(&said);
    }
    let p = Package::read(dir)?;
    // With the scripts that go too: nothing else here could do it later.
    match steamvr::put_back(&dir.join("kit").join("launch-steamvr.ps1"), &steamvr::runs) {
        steamvr::Put::Nothing | steamvr::Put::ByHand(_) => {}
        steamvr::Put::Back => task.say(steamvr::BACK),
        steamvr::Put::Later(why) | steamvr::Put::Failed(why) => {
            return Err(format!("Nothing was removed: SteamVR's setup from before our driver has to be put back first, with Sony's driver, and that can't be done now. {why}"));
        }
    }
    let new: Vec<PathBuf> = steamvr::set_aside().into_iter().filter(|f| !told.contains(f)).collect();
    if let Some(steps) = steamvr::by_hand(&new) {
        return Err(format!("Nothing was removed yet. {steps} Then press Uninstall again."));
    }
    let mut said = before::put_back(&steamvr::runs).map_err(|e| format!("Nothing was removed: {e}"))?;
    said.iter().for_each(|l| task.say(l));
    files::step()?;
    task.say(&format!("Removing PSVR2-DriverKit {} from {}", p.title(), dir.display()));
    let last = |f: &&str| [MANIFEST, APP].iter().any(|l| f.eq_ignore_ascii_case(l));
    let links = LINKS.map(|l| format!("steamvr-monado-psvr2/resources/{l}"));
    for l in links.iter().filter(|l| files::no_links(dir, l).is_ok() && files::is_link(&dir.join(l))) {
        let _ = fs::remove_dir(dir.join(l)); // only the link
    }
    let paths = || p.files.iter().map(|f| f.path.as_str()).chain(links.iter().map(String::as_str));
    let first = going(dir, paths().filter(|f| !last(f)))?;
    if !first.is_empty() {
        files::Work::new(dir, first)?.swap()?;
    }
    files::remove_empty(dir, paths());
    let mut stays = vec![];
    let mut gone = |r: std::io::Result<()>, what: &Path| {
        if let Some(e) = r.err().filter(|e| e.kind() != std::io::ErrorKind::NotFound) {
            stays.push(format!("{} ({e})", what.display()));
        }
    };
    let (models, put) = (models_folder(), put_by_us());
    if !files::is_link(&models) {
        let ours = p.files.iter().filter(|f| is_model(&f.path)).map(|f| (name_of(&f.path), f.sha256.as_str())).chain(MERCURY.iter().map(|(n, _, h)| (*n, *h)));
        for (name, sha256) in ours {
            files::step()?;
            let file = models.join(name);
            if put.iter().any(|n| n == name) && hash_of(&file).is_ok_and(|h| h.eq_ignore_ascii_case(sha256)) {
                gone(fs::remove_file(&file), &file);
            }
            if !file.exists() && kept(&file).exists() {
                gone(fs::rename(kept(&file), &file), &kept(&file));
            }
        }
        files::remove_if_empty(&models);
    }
    let env = config_dir().join("driver.env");
    if driver_env().iter().any(|(k, v)| k == "PSVR2_DRIVERKIT_HOME" && same_path(v, dir)) {
        gone(fs::remove_file(&env), &env);
    }
    if !stays.is_empty() {
        return Err(format!("The driver's files are gone, but not yet: {}. Close what uses that, then press Uninstall again for the rest.", some(&stays)));
    }
    files::step()?;
    if !files::is_link(&models) {
        let _ = fs::remove_file(put_list());
    }
    before::forget();
    if !keep {
        forget_settings(dir);
    }
    shell::remove(dir);
    files::step()?;
    // The list before this app: while the app is there, its next start puts the list back.
    files::Work::new(dir, going(dir, [MANIFEST, APP].into_iter())?)?.swap().map_err(|e| format!("{e} The rest is gone: press Uninstall again."))?;
    files::remove_empty(dir, paths());
    let kept = if keep { format!(" Your settings are kept in {}.", config_dir().display()) } else { String::new() };
    let rest = if files::left(dir).0.is_empty() { "" } else { " This app goes when you close it." };
    said.insert(0, format!("PSVR2-DriverKit {} was removed.{kept}{rest}", p.title()));
    Ok(said.join("\n"))
}

/// Our settings and logs, and what the driver has measured and noted. Only files with our names.
fn forget_settings(dir: &Path) {
    let clear = |dir: &Path, ours: &dyn Fn(&str) -> bool| {
        if files::is_link(dir) {
            return;
        }
        for e in fs::read_dir(dir).into_iter().flatten().flatten().filter(|e| ours(&e.file_name().to_string_lossy())) {
            let _ = fs::remove_file(e.path());
        }
        files::remove_if_empty(dir);
    };
    let begins = |name: &str, with: &[&str]| with.iter().any(|w| name.starts_with(w));
    clear(&config_dir(), &|n| begins(n, &["settings.damaged-"]) || ["settings.json", "settings.conf", "driver-settings.env", "hand-view.conf", "install.log"].contains(&n));
    clear(&local_app_data().join("monado"), &|n| begins(n, &["psvr2-calibration-", "psvr2-camera-views-", "psvr2-eye-calibration", "constellation_head_rig_", "ovrd_room"]) || ["app_render_sizes.json", "apps_seen.json"].contains(&n));
    let logs = dir.join("kit").join("logs");
    if files::no_links(dir, "kit/logs/x").is_ok() {
        let _ = fs::remove_dir_all(&logs);
        files::remove_if_empty(&dir.join("kit"));
    }
}

/// What a running program can't do for itself: deletes the files that were in use, and their folders if they're empty, once
/// this program has ended. Only these; by a hidden PowerShell that waits for it.
pub fn clean_after_us(dir: &Path) {
    clean_after(dir, std::process::id());
}

fn clean_after(dir: &Path, pid: u32) {
    let (gone, dirs) = files::left(dir);
    if gone.is_empty() {
        return;
    }
    let list = |p: &[PathBuf]| p.iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join("|"); // no path has one
    let script = "Wait-Process -Id $env:DK_AFTER -Timeout 60 -ErrorAction SilentlyContinue; \
        foreach ($f in $env:DK_FILES.Split('|')) { for ($i = 0; $i -lt 20; $i++) { try { [IO.File]::Delete($f); break } catch { Start-Sleep -Milliseconds 250 } } }; \
        foreach ($d in $env:DK_DIRS.Split('|')) { try { [IO.Directory]::Delete($d, $false) } catch { } }";
    let mut cmd = Command::new("powershell.exe");
    cmd.args(["-NoProfile", "-NonInteractive", "-Command", script]).env("DK_AFTER", pid.to_string()).env("DK_FILES", list(&gone)).env("DK_DIRS", list(&dirs));
    let _ = quiet(&mut cmd).current_dir(std::env::temp_dir()).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).spawn();
}

/*
 * The hand tracking models.
 */

/// Where the driver looks for them (u_file.c).
pub fn models_folder() -> PathBuf {
    local_app_data().join("monado").join("hand-tracking-models")
}

fn is_model(path: &str) -> bool {
    path.starts_with("models/") && path.ends_with(".onnx")
}

fn name_of(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

/// UmeTrack's and MediaPipe's, from the installed package. Those that couldn't be put there, and why.
fn models_from(new: &Package, old: Option<&Package>, dir: &Path, to: &Path, task: &Task) -> Vec<String> {
    let mut missing = vec![];
    for f in new.files.iter().filter(|f| is_model(&f.path)) {
        let dst = to.join(name_of(&f.path));
        if !hash_of(&dst).is_ok_and(|h| h.eq_ignore_ascii_case(&f.sha256)) {
            let put = put_by_us().iter().any(|n| n == name_of(&f.path));
            let ours = old.filter(|_| put).and_then(|o| o.files.iter().find(|o| o.path == f.path)).map(|o| o.sha256.as_str());
            match put_model(&dir.join(&f.path), false, &dst, &f.sha256, ours) {
                Ok(()) => task.say(&format!("Hand tracking model {}", name_of(&f.path))),
                Err(e) => missing.push(format!("hand tracking model {e}")),
            }
        }
    }
    missing
}

/// Mercury's two: name, size, SHA-256. No licence is stated for them, so no package has them; the same addresses and hashes as
/// in build-driver.sh.
pub const MERCURY: [(&str, u64, &str); 2] = [
    ("grayscale_detection_160x160.onnx", 7_299_956, "1f1a039a266e13dc186bb884430ebd9c8216bdda680ab08a533d4c671f27ed36"),
    ("grayscale_keypoint_jan18.onnx", 3_966_382, "40c0daa598cedb993b54fff17685231b7465d6db342656c401b01c2029efd1d5"),
];
const MERCURY_FROM: [&str; 2] = [
    "https://gitlab.freedesktop.org/monado/utilities/hand-tracking-models/-/raw/master",
    "https://github.com/moshimeow/mercury_steamvr_driver/raw/e3948ace94a9f2cbd949adf50ffcc082002337cc/src/steamvr_driver/mercury/resources/internal/hand-tracking-models",
];

/// Which of Mercury's aren't there (by size: quick enough for every frame's question).
pub fn mercury_missing() -> bool {
    MERCURY.iter().any(|(name, size, _)| fs::metadata(models_folder().join(name)).map_or(true, |m| m.len() != *size))
}

pub fn get_mercury(task: &Task) -> Result<String, String> {
    get_models(&MERCURY, &MERCURY_FROM, &models_folder(), task)?;
    Ok("The hand tracking models are there. monado-service uses them from its next start.".into())
}

fn get_models(models: &[(&str, u64, &str)], from: &[&str], to: &Path, task: &Task) -> Result<(), String> {
    fs::create_dir_all(to).map_err(|e| format!("{}: {e}", to.display()))?;
    for (name, size, sha256) in models {
        let file = to.join(name);
        if hash_of(&file).is_ok_and(|h| h.eq_ignore_ascii_case(sha256)) {
            continue;
        }
        let mut why = vec![];
        // Whoever answers: the hash says whether it's the right one.
        let one = |base: &&str| fetch(base, name, &file, *size, sha256, task).and_then(|tmp| put_model(&tmp, true, &file, sha256, None));
        if !from.iter().any(|base| one(base).map_err(|e| why.push(e)).is_ok()) {
            return Err(format!("Couldn't get the hand tracking model {name}: {}", why.join("; ")));
        }
    }
    Ok(())
}

/*
 * Downloads and updates.
 */

/// Where updates come from; DRIVERKIT_UPDATES names another place for a test: a folder, or a server on this PC.
fn updates_from() -> String {
    std::env::var("DRIVERKIT_UPDATES").ok().filter(|v| !v.is_empty()).unwrap_or_else(|| UPDATES.into())
}

fn on_this_pc(base: &str) -> bool {
    ["http://127.0.0.1:", "http://localhost:"].iter().any(|l| base.starts_with(l))
}

/// File @p name from @p base, checked, beside where it is to go (@p to): where it is now.
fn fetch(base: &str, name: &str, to: &Path, size: u64, sha256: &str, task: &Task) -> Result<PathBuf, String> {
    let tmp = beside(to).map_err(|e| format!("{}: {e}", to.display()))?;
    task.say(&format!("Getting {name} ({:.1} MB) from {base}", size as f64 / 1e6));
    let r = get(base, name, &tmp, size, &|n| task.count(n as usize, size as usize)).and_then(|_| match hash_of(&tmp) {
        Ok(h) if h.eq_ignore_ascii_case(sha256) => Ok(()),
        Ok(_) => Err(format!("what came from {base} isn't the right file")),
        Err(e) => Err(e.to_string()),
    });
    if let Err(e) = r {
        let _ = fs::remove_file(&tmp);
        return Err(e);
    }
    Ok(tmp)
}

/// The bytes only, at most @p limit of them: from a folder, or with Windows' own curl, over https alone.
fn get(base: &str, name: &str, to: &Path, limit: u64, step: &dyn Fn(u64)) -> Result<(), String> {
    if !base.contains("://") {
        return fs::copy(Path::new(base).join(name), to).map(|_| ()).map_err(|e| format!("{base}: {e}"));
    }
    let protocol = if on_this_pc(base) { "=http" } else { "=https" };
    let curl = PathBuf::from(std::env::var_os("SystemRoot").unwrap_or_else(|| r"C:\Windows".into())).join(r"System32\curl.exe");
    let mut cmd = Command::new(curl);
    // -q, first: not the user's own .curlrc.
    cmd.args(["-q", "--fail", "--location", "--silent", "--show-error", "--connect-timeout", "15", "--speed-time", "60", "--speed-limit", "1000", "--retry", "2"]);
    cmd.args(["--proto", protocol, "--proto-redir", protocol, "--max-filesize", &limit.to_string(), "--output"]).arg(to).arg("--url").arg(format!("{base}/{name}"));
    let mut c = quiet(&mut cmd).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::piped()).spawn().map_err(|e| format!("couldn't run Windows' curl: {e}"))?;
    let end = loop {
        match c.try_wait().map_err(|e| e.to_string())? {
            Some(s) => break s,
            None => {
                step(fs::metadata(to).map_or(0, |m| m.len()));
                thread::sleep(Duration::from_millis(100));
            }
        }
    };
    let mut said = String::new();
    let _ = c.stderr.take().map(|mut e| e.read_to_string(&mut said));
    if end.success() {
        return Ok(());
    }
    Err(match end.code() {
        Some(22) => "it isn't there".into(),
        _ => said.lines().last().unwrap_or("curl failed").trim().to_string(),
    })
}

/// The latest version there is.
pub fn latest() -> Result<Release, String> {
    let base = updates_from();
    let tmp = beside(&std::env::temp_dir().join(RELEASE)).map_err(|e| e.to_string())?;
    let r = get(&base, RELEASE, &tmp, 64 * 1024, &|_| {}).and_then(|_| fs::read_to_string(&tmp).map_err(|e| e.to_string()));
    let _ = fs::remove_file(&tmp);
    let text = r.map_err(|e| if base == UPDATES && e == "it isn't there" { "no version for Windows has been published yet".into() } else { e })?;
    let r: Release = serde_json::from_str(text.trim_start_matches('\u{feff}')).map_err(|e| format!("{RELEASE}: {e}"))?;
    if !inside(&r.file) || r.file.contains('/') || !r.file.ends_with(".zip") || version_key(&r.version).is_empty() || r.sha256.len() != 64 {
        return Err(format!("{RELEASE} isn't as it should be"));
    }
    Ok(r)
}

pub fn is_newer(than: &Package, r: &Release) -> bool {
    version_key(&r.version) > version_key(&than.version)
}

/// main's --check, and the tab's.
pub fn check_build(dest: &Path) -> CheckResult {
    match (Package::read(dest), latest()) {
        (Err(_), Ok(r)) => CheckResult::NotInstalled(format!("Not installed in {}. The latest version is {}.", dest.display(), r.version)),
        (Err(_), Err(e)) => CheckResult::NotInstalled(format!("Not installed in {}. ({e})", dest.display())),
        (Ok(_), Err(e)) => CheckResult::Failed(format!("Couldn't check for a new version: {e}.")),
        (Ok(p), Ok(r)) if is_newer(&p, &r) => CheckResult::NewBuild(format!("Version {} is there; installed is {}. Press Update.", r.version, p.title())),
        (Ok(p), Ok(_)) => CheckResult::UpToDate(format!("Up to date: {} is the latest version.", p.title())),
    }
}

fn tar() -> PathBuf {
    // Windows' own, which reads zips and keeps to the folder it unpacks into.
    PathBuf::from(std::env::var_os("SystemRoot").unwrap_or_else(|| r"C:\Windows".into())).join(r"System32\tar.exe")
}

/// The names in @p zip. Err: not a package of ours.
fn names_in(zip: &Path) -> Result<Vec<String>, String> {
    let out = quiet(Command::new(tar()).arg("-tf").arg(zip)).stdin(Stdio::null()).output().map_err(|e| format!("couldn't run Windows' tar: {e}"))?;
    let names: Vec<String> = String::from_utf8_lossy(&out.stdout).lines().map(|l| l.trim_end().trim_start_matches("./").to_string()).filter(|l| !l.is_empty()).collect();
    if !out.status.success() || !names.iter().any(|n| name_of(n) == MANIFEST && n.matches('/').count() <= 1) {
        return Err(format!("{} isn't a PSVR2-DriverKit package.", zip.display()));
    }
    match names.iter().find(|n| !inside(n.trim_end_matches('/'))) {
        Some(n) => Err(format!("{} has {n:?} in it, which a package may not have.", zip.display())),
        None => Ok(names),
    }
}

/// Unpacks @p zip into the new folder @p into and gives the package's folder in it.
fn unpack(zip: &Path, names: &[String], into: &Path, task: &Task) -> Result<PathBuf, String> {
    task.say(&format!("Unpacking {}", zip.display()));
    let out = quiet(Command::new(tar()).arg("-xf").arg(zip).arg("-C").arg(into)).stdin(Stdio::null()).output().map_err(|e| format!("couldn't run Windows' tar: {e}"))?;
    if !out.status.success() {
        return Err(format!("{} can't be unpacked: {}", zip.display(), String::from_utf8_lossy(&out.stderr).lines().next().unwrap_or_default()));
    }
    let list = names.iter().filter(|n| name_of(n) == MANIFEST).min_by_key(|n| n.len()).ok_or("no list in it")?;
    files::no_links(into, list)?;
    Ok(into.join(list).parent().unwrap_or(into).to_path_buf())
}

/// Deletes what was unpacked, by the names in the zip, and the folders that are empty then.
fn throw_away(names: &[String], into: &Path) {
    let all = || names.iter().map(String::as_str).filter(|n| !n.ends_with('/'));
    for f in all().filter(|f| files::no_links(into, f).is_ok()) {
        let _ = fs::remove_file(into.join(f));
    }
    // Of a folder in the zip too, that has no file in it.
    files::remove_empty(into, all().chain(names.iter().map(String::as_str).filter(|n| n.ends_with('/'))));
}

/// Installs from a package's zip; @p version: only that one.
pub fn install_zip(zip: &Path, to: &Path, version: Option<&str>, task: &Task) -> Result<String, String> {
    make_ready(to, task)?;
    let names = names_in(zip)?;
    // A new folder of ours, beside the settings.
    let ours = local_app_data().join("PSVR2-DriverKit");
    fs::create_dir_all(&ours).map_err(|e| format!("{}: {e}", ours.display()))?;
    let into = (0..1000).map(|n| ours.join(format!("{UNPACKED}{n}"))).find(|d| fs::create_dir(d).is_ok()).ok_or(format!("Nothing can be written in {}.", ours.display()))?;
    // What is in it, for sweep() after a crash.
    let list = PathBuf::from(format!("{}.{}{NAMES}", into.display(), std::process::id()));
    if let Err(e) = fs::write(&list, names.join("\n")) {
        files::remove_if_empty(&into);
        return Err(format!("{}: {e}", list.display()));
    }
    let r = unpack(zip, &names, &into, task).and_then(|p| match (Package::read(&p)?.version, version) {
        (has, Some(want)) if has != want => Err(format!("The package is version {has}, not {want} as it should be. Nothing was changed.")),
        _ => install(&p, to, task),
    });
    throw_away(&names, &into);
    let _ = fs::remove_file(&list);
    r
}

const UNPACKED: &str = "unpacked-";
const NAMES: &str = ".names";

/// Deletes what a DriverKit that was cut off left of downloads and unpacked packages. Only files with the names it gives
/// (beside, install_zip), and only if the one that made them has ended. @p dir: the install folder, for the models' names.
pub fn sweep(dir: &Path) {
    let ours = local_app_data().join("PSVR2-DriverKit");
    let mut models = put_by_us();
    models.extend(MERCURY.iter().map(|(n, _, _)| n.to_string()));
    models.extend(Package::read(dir).iter().flat_map(|p| &p.files).filter(|f| is_model(&f.path)).map(|f| name_of(&f.path).to_string()));
    sweep_parts(&models_folder(), &|name| models.iter().any(|m| m == name));
    sweep_parts(&ours, &|name| name.ends_with(".zip"));
    sweep_parts(&std::env::temp_dir(), &|name| name == RELEASE);
    for e in fs::read_dir(&ours).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().to_string();
        let Some((folder, pid)) = name.strip_suffix(NAMES).and_then(|n| n.rsplit_once('.')) else { continue };
        if !folder.strip_prefix(UNPACKED).is_some_and(is_number) || !has_ended(pid) {
            continue;
        }
        let into = ours.join(folder);
        let names: Vec<String> = fs::read_to_string(e.path()).unwrap_or_default().lines().filter(|n| inside(n.trim_end_matches('/'))).map(String::from).collect();
        throw_away(&names, &into);
        if !into.exists() {
            let _ = fs::remove_file(e.path());
        }
    }
}

fn is_number(text: &str) -> bool {
    text.parse::<u32>().is_ok()
}

fn has_ended(pid: &str) -> bool {
    pid.parse().is_ok_and(|p| !super::runs(p))
}

/// The files beside() made in @p dir for one that @p ours knows.
fn sweep_parts(dir: &Path, ours: &dyn Fn(&str) -> bool) {
    if files::is_link(dir) {
        return;
    }
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().to_string();
        let part = name.strip_suffix(".part").and_then(|n| n.rsplit_once('.')).and_then(|(file, end)| Some((file, end.split_once('-')?)));
        if part.is_some_and(|(file, (pid, n))| ours(file) && is_number(n) && has_ended(pid)) {
            let _ = fs::remove_file(e.path());
        }
    }
}

/// Gets version @p r and installs it.
pub fn update(r: &Release, to: &Path, task: &Task) -> Result<String, String> {
    make_ready(to, task)?;
    let zip = local_app_data().join("PSVR2-DriverKit").join(&r.file);
    let tmp = fetch(&updates_from(), &r.file, &zip, r.size, &r.sha256, task).map_err(|e| format!("Couldn't get version {}: {e}", r.version))?;
    let done = install_zip(&tmp, to, Some(&r.version), task);
    let _ = fs::remove_file(&tmp);
    done
}

/// What to say about damaged settings, once there is a window.
pub static DAMAGED: std::sync::Mutex<Option<String>> = std::sync::Mutex::new(None);

/// settings.json that can't be read is kept under another name before a new one is written: what to say about it.
pub fn keep_damaged(file: &Path) -> Option<String> {
    let text = fs::read(file).ok()?;
    let e = serde_json::from_slice::<Config>(&text).err()?;
    let aside = (0..).map(|n| file.with_file_name(format!("settings.damaged-{}-{n}.json", super::stamp()))).find(|p| !p.exists())?;
    fs::rename(file, &aside).ok()?;
    Some(format!("DriverKit's settings couldn't be read ({e}), so it starts with the defaults. The old file is kept: {}", aside.display()))
}

/// Why the driver's files can't be changed now.
pub fn in_use() -> Option<&'static str> {
    if !super::process_ids(SERVICE).is_empty() {
        Some("Stop Monado OpenXR first: it uses the driver.")
    } else if super::headset::runs() {
        Some("Monado OpenXR is still giving the headset back: try again in a moment.")
    } else if super::process_running("vrserver") {
        Some("Close SteamVR first: it can have the driver loaded.")
    } else {
        None
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::win::tests::PROFILE;

    pub struct Home(pub Option<String>, pub PathBuf);

    impl Home {
        /// A profile of its own, given back at the end. (Under PROFILE.)
        pub fn new(name: &str) -> Home {
            let d = std::env::temp_dir().join(format!("dk package {name}-{}", std::process::id()));
            let _ = fs::remove_dir_all(&d);
            fs::create_dir_all(&d).unwrap();
            let before = std::env::var("LOCALAPPDATA").ok();
            std::env::set_var("LOCALAPPDATA", d.join("local"));
            std::env::remove_var("VR_PATHREG_OVERRIDE");
            Home(before, d)
        }
    }

    impl Drop for Home {
        fn drop(&mut self) {
            match &self.0 {
                Some(v) => std::env::set_var("LOCALAPPDATA", v),
                None => std::env::remove_var("LOCALAPPDATA"),
            }
            std::env::remove_var("DRIVERKIT_UPDATES");
            let _ = fs::remove_dir_all(&self.1);
        }
    }

    /// The user was told nothing.
    fn uninstall(dir: &Path, task: &Task) -> Result<String, String> {
        super::uninstall(dir, &[], true, task)
    }

    pub fn make(dir: &Path, version: &str, files: &[(&str, &str)]) -> Package {
        for (p, text) in files {
            let f = dir.join(p);
            fs::create_dir_all(f.parent().unwrap()).unwrap();
            fs::write(f, text).unwrap();
        }
        let files = files.iter().map(|(p, t)| File { path: p.to_string(), size: t.len() as u64, sha256: hash_of(&dir.join(p)).unwrap() }).collect();
        let p = Package { format: 1, name: "PSVR2-DriverKit".into(), version: version.into(), commit: "0123456789abcdef".into(), date: "2026-12-24T10:00:00Z".into(), files };
        fs::write(dir.join(MANIFEST), serde_json::to_string(&p).unwrap()).unwrap();
        p
    }

    pub const ONE: [(&str, &str); 5] =
        [("PSVR2-DriverKit.exe", "app 1"), ("bin/monado-service.exe", "service 1"), ("bin/old.dll", "old"), ("models/umetrack/backbone.onnx", "model"), ("openxr_monado.json", "{}")];
    const TWO: [(&str, &str); 4] = [("PSVR2-DriverKit.exe", "app 2"), ("bin/monado-service.exe", "service 2"), ("models/umetrack/backbone.onnx", "model"), ("openxr_monado.json", "{}")];

    #[test]
    fn sha256() {
        let f = std::env::temp_dir().join(format!("dk-sha-{}", std::process::id()));
        fs::write(&f, "abc").unwrap();
        assert_eq!(hash_of(&f).unwrap(), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        fs::write(&f, "").unwrap();
        assert_eq!(hash_of(&f).unwrap(), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        fs::remove_file(&f).unwrap();
        assert!(hash_of(&f).is_err());
    }

    #[test]
    fn only_paths_inside_the_folder() {
        for good in ["a", "bin/a.dll", "models/x/y.onnx", "a b/c"] {
            assert!(inside(good), "{good}");
        }
        for bad in ["", "..", "../a", "a/../b", "/a", "C:/a", "C:a", r"a\b", r"\\host\a", "a:stream", "a/", "./a", "a./b", "a /b", "a\0"] {
            // "a/" and "./a" are the same as without: what matters is that none leaves the folder.
            assert!(!inside(bad) || !Path::new(bad).components().any(|c| !matches!(c, Component::Normal(_) | Component::CurDir)), "{bad}");
        }
        assert!(!inside("../a") && !inside("C:/a") && !inside("/a") && !inside("a:stream") && !inside(r"..\a"));
    }

    /// The user's own files in the install folder, with names that could be ours: a folder "download", a file ending as our
    /// work files do, notes among our DLLs, a link to their pictures. And what they are, to look at again.
    fn users_files(to: &Path, pictures: &Path) -> Vec<(PathBuf, String)> {
        fs::create_dir_all(pictures).unwrap();
        fs::write(pictures.join("holiday.jpg"), "a picture").unwrap();
        for (p, t) in [("download/film.mkv", "a film"), ("Download2/deep/er/x.txt", "x"), ("bin/notes.txt", "my notes"), ("bin/old.dll.0.dk-old", "mine too"), ("models/umetrack/mine.onnx", "my model"), ("kit/logs/monado.log", "a log"), ("photo.jpg", "a photo")] {
            fs::create_dir_all(to.join(p).parent().unwrap()).unwrap();
            fs::write(to.join(p), t).unwrap();
        }
        if !to.join("bin/pictures").exists() {
            assert!(Command::new("cmd").args(["/d", "/c", "mklink", "/J"]).arg(to.join("bin").join("pictures")).arg(pictures).stdout(Stdio::null()).status().unwrap().success());
        }
        let ours = |p: &Path| Package::read(to).is_ok_and(|k| k.files.iter().any(|f| to.join(&f.path) == *p)) || p == to.join(MANIFEST);
        files::tests::all(to).into_iter().filter(|(p, _)| !p.ends_with('/')).map(|(p, t)| (to.join(p), t)).filter(|(p, _)| !ours(p)).chain([(pictures.join("holiday.jpg"), "a picture".to_string())]).collect()
    }

    fn still_there(all: &[(PathBuf, String)], when: &str) {
        for (p, t) in all.iter().filter(|(p, _)| !p.ends_with("pictures")) {
            assert_eq!(fs::read_to_string(p).unwrap_or_else(|e| format!("{e}")), *t, "{when}: {}", p.display());
        }
    }

    /// Install (again), repair, update, uninstall: nothing of the user's is touched, and nothing of ours is left.
    #[test]
    fn the_users_files_stay() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("user");
        let (one, two, to, task) = (h.1.join("one"), h.1.join("two"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        install(&one, &to, &task).unwrap();
        let mine = users_files(&to, &h.1.join("Pictures"));
        assert_eq!(mine.len(), 9, "{mine:?}");
        install(&one, &to, &task).unwrap();
        still_there(&mine, "installed again");
        fs::write(to.join("bin/monado-service.exe"), "broken").unwrap();
        install(&one, &to, &task).unwrap();
        still_there(&mine, "repaired");
        install(&two, &to, &task).unwrap();
        still_there(&mine, "updated");
        assert!(!to.join("bin/old.dll").exists());
        // Their settings folder too: a folder "download" there isn't ours either.
        let theirs = config_dir().join("download/a.zip");
        fs::create_dir_all(theirs.parent().unwrap()).unwrap();
        fs::write(&theirs, "theirs").unwrap();
        let from = h.1.join("feed");
        fs::create_dir_all(&from).unwrap();
        let r = zip(&one, "PSVR2-DriverKit-0.5.zip", &from);
        std::env::set_var("DRIVERKIT_UPDATES", &from);
        update(&r, &to, &task).unwrap();
        still_there(&mine, "updated from a zip");
        uninstall(&to, &task).unwrap();
        still_there(&mine, "uninstalled");
        assert_eq!(fs::read_to_string(&theirs).unwrap(), "theirs");
        let left: Vec<_> = files::tests::all(&to).into_iter().map(|(p, _)| to.join(p)).filter(|p| p.is_file()).collect();
        assert!(left.iter().all(|p| mine.iter().any(|(m, _)| m == p)), "{left:?}");
        let _ = fs::remove_dir(to.join("bin/pictures"));
    }

    /// A new version has a file with the name of one the user put there: said, and nothing is changed.
    #[test]
    fn a_file_of_the_users_is_never_replaced() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("clash");
        let (one, three, to, task) = (h.1.join("one"), h.1.join("three"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        make(&three, "0.7", &[("PSVR2-DriverKit.exe", "app 3"), ("bin/monado-service.exe", "service 3"), ("bin/notes.txt", "our notes")]);
        install(&one, &to, &task).unwrap();
        fs::write(to.join("bin/notes.txt"), "my notes").unwrap();
        let before = files::tests::all(&to);
        let e = install(&three, &to, &task).unwrap_err();
        assert!(e.contains("bin/notes.txt") && e.contains("Nothing was changed"), "{e}");
        assert_eq!(files::tests::all(&to), before);
        fs::create_dir_all(to.join("kit/logs")).unwrap();
        // The model folder is the driver's, not only ours: another file is kept, and back after Uninstall.
        uninstall(&to, &task).unwrap();
        let model = models_folder().join("backbone.onnx");
        fs::create_dir_all(models_folder()).unwrap();
        fs::write(&model, "their own").unwrap();
        install(&one, &to, &task).unwrap();
        assert_eq!((fs::read_to_string(&model).unwrap(), fs::read_to_string(kept(&model)).unwrap()), ("model".into(), "their own".into()));
        uninstall(&to, &task).unwrap();
        assert_eq!(files::tests::all(&models_folder()), [("backbone.onnx".to_string(), "their own".to_string())]);
        // Through a link to somewhere else: not at all.
        fs::create_dir_all(h.1.join("elsewhere")).unwrap();
        assert!(Command::new("cmd").args(["/d", "/c", "mklink", "/J"]).arg(h.1.join("link")).arg(h.1.join("elsewhere")).stdout(Stdio::null()).status().unwrap().success());
        assert!(install(&one, &h.1.join("link"), &task).unwrap_err().contains("link"));
        assert_eq!(fs::read_dir(h.1.join("elsewhere")).unwrap().count(), 0);
        let _ = fs::remove_dir(h.1.join("link"));
    }

    /// The same models as ours, there before us (another driver's, or put there by hand): Uninstall leaves them, and an update
    /// with a new model keeps the old one beside it until then.
    #[test]
    fn models_from_before_us_stay() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("models");
        let (one, two, three, to, task) = (h.1.join("one"), h.1.join("two"), h.1.join("three"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        make(&three, "0.7", &[("PSVR2-DriverKit.exe", "app 3"), ("bin/monado-service.exe", "service 3"), ("models/umetrack/backbone.onnx", "model 3")]);
        let model = models_folder().join("backbone.onnx");
        let there = || files::tests::all(&models_folder());
        let before = [("backbone.onnx".to_string(), "model".to_string())];
        fs::create_dir_all(models_folder()).unwrap();
        fs::write(&model, "model").unwrap();
        install(&one, &to, &task).unwrap();
        install(&two, &to, &task).unwrap();
        assert!(there() == before && put_by_us().is_empty());
        uninstall(&to, &task).unwrap();
        assert_eq!(there(), before);
        install(&one, &to, &task).unwrap();
        install(&three, &to, &task).unwrap();
        assert_eq!((fs::read_to_string(&model).unwrap(), fs::read_to_string(kept(&model)).unwrap()), ("model 3".into(), "model".into()));
        assert_eq!(put_by_us(), ["backbone.onnx"]);
        uninstall(&to, &task).unwrap();
        assert_eq!(there(), before);
        // One we put there goes, also after an update, and so does the list.
        fs::remove_file(&model).unwrap();
        install(&two, &to, &task).unwrap();
        install(&three, &to, &task).unwrap();
        assert!(!kept(&model).exists());
        uninstall(&to, &task).unwrap();
        assert!(!models_folder().exists() && !put_list().exists());
    }

    /// Cut off anywhere in an update: afterwards it's the old version, whole, and the update can be done.
    #[test]
    fn an_update_is_whole_or_not_at_all() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("cut off");
        let (one, two, to, task) = (h.1.join("one"), h.1.join("two"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        install(&one, &to, &task).unwrap();
        let before = files::tests::all(&to);
        for at in 0..4 {
            files::tests::CRASH_AT.set(Some(at));
            assert_eq!(install(&two, &to, &task).unwrap_err(), files::tests::CRASH);
            files::tests::CRASH_AT.set(None);
            assert_ne!(files::tests::all(&to), before);
            assert!(files::recover(&to).unwrap().is_some());
            assert_eq!(files::tests::all(&to), before, "{at}");
        }
        // A file someone holds: taken back at once.
        use std::os::windows::fs::OpenOptionsExt;
        let held = fs::OpenOptions::new().read(true).share_mode(1).open(to.join("bin/monado-service.exe")).unwrap();
        let e = install(&two, &to, &task).unwrap_err();
        assert!(e.contains("Nothing was changed"), "{e}");
        drop(held);
        assert_eq!(files::tests::all(&to), before);
        install(&two, &to, &task).unwrap();
        assert!(Package::read(&to).unwrap().problems(&to, &|_, _| {}).is_empty());
        assert!(files::tests::all(&to).iter().all(|(p, _)| !p.contains("work")));
    }

    /// As the user unpacks a zip: over whatever is there.
    fn unpacked_by_hand(from: &Path, to: &Path) {
        for f in Package::read(from).unwrap().files.iter().map(|f| f.path.as_str()).chain([MANIFEST]) {
            fs::create_dir_all(to.join(f).parent().unwrap()).unwrap();
            fs::copy(from.join(f), to.join(f)).unwrap();
        }
    }

    /// Cut off anywhere, and then the user unpacks a package there by hand: the next start leaves that alone.
    #[test]
    fn a_package_put_there_since_stays() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("by hand");
        let (one, two, task) = (h.1.join("one"), h.1.join("two"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        let whole = |to: &Path, v: &str, when: &str| {
            let p = Package::read(to).unwrap_or_else(|e| panic!("{when}: {e}"));
            assert_eq!((p.version.as_str(), p.problems(to, &|_, _| {})), (v, vec![]), "{when}");
        };
        // First installed there, updated, or repaired; then unpacked: the same version, or another.
        for (n, (first, then, hand, version)) in [(None, &one, &one, "0.5"), (None, &one, &two, "0.6"), (Some(&one), &two, &one, "0.5"), (Some(&one), &two, &two, "0.6"), (Some(&one), &one, &one, "0.5")].into_iter().enumerate() {
            for at in 0.. {
                let (to, when) = (h.1.join(format!("to {n}-{at}")), format!("{n}, {at}"));
                if let Some(first) = first {
                    install(first, &to, &task).unwrap();
                    fs::write(to.join("bin/monado-service.exe"), "broken").unwrap();
                    fs::write(to.join("openxr_monado.json"), "broken").unwrap();
                }
                if files::tests::stopped(at, || install(then, &to, &task)).is_ok() {
                    assert!(at > 5);
                    break;
                }
                unpacked_by_hand(hand, &to);
                let old = to.join("bin/old.dll");
                let there = old.exists();
                files::recover(&to).unwrap();
                whole(&to, version, &when);
                // 0.6's list doesn't name it: put back, nothing would ever take it away.
                assert!(version == "0.5" || there || !old.exists(), "{when}");
                assert_eq!(files::recover(&to), Ok(None));
                assert!(files::tests::users(&to) == files::tests::all(&to), "{when}: a work folder is left");
            }
        }
    }

    /// A model that can't be written: the driver is installed all the same, and what is missing is said. Repairing puts it right.
    #[test]
    fn a_missing_model_is_said() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("no model");
        let (one, two, to, task) = (h.1.join("one"), h.1.join("two"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        install(&one, &to, &task).unwrap();
        let model = models_folder().join("backbone.onnx");
        fs::write(&model, "damaged").unwrap();
        use std::os::windows::fs::OpenOptionsExt;
        let held = fs::OpenOptions::new().read(true).share_mode(1).open(&model).unwrap();
        let said = install(&two, &to, &task).unwrap();
        assert!(said.contains("0.6") && said.contains("missing") && said.contains("backbone.onnx"), "{said}");
        assert!(Package::read(&to).unwrap().problems(&to, &|_, _| {}).is_empty());
        assert!(driver_env().contains(&("SOURCE_REF".into(), "v0.6".into())));
        assert_eq!(files::tests::all(&models_folder()), [("backbone.onnx".to_string(), "damaged".to_string())]);
        drop(held);
        // Moved aside already when it fails: back in its place.
        let list = fs::read_to_string(put_list()).unwrap();
        fs::write(&model, "their own").unwrap();
        fs::remove_file(put_list()).unwrap();
        fs::create_dir_all(put_list().join("in the way")).unwrap();
        assert!(install(&to, &to, &task).unwrap().contains("missing"));
        assert_eq!(files::tests::all(&models_folder()), [("backbone.onnx".to_string(), "their own".to_string())]);
        fs::remove_dir_all(put_list()).unwrap();
        fs::write(put_list(), list).unwrap();
        let said = install(&to, &to, &task).unwrap();
        assert!(!said.contains("missing") && fs::read_to_string(&model).unwrap() == "model", "{said}");
    }

    /// Cut off anywhere: this app and its list are still there or come back, so it can be done again, until nothing is left.
    #[test]
    fn an_uninstall_can_be_done_again() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("again");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        for at in 0.. {
            install(&one, &to, &task).unwrap();
            let done = files::tests::stopped(at, || uninstall(&to, &task)).is_ok();
            // The next start. Cut off when all was gone, there is nothing to do again.
            files::recover(&to).unwrap();
            if to.exists() {
                assert!(!done && to.join(APP).exists(), "stopped after {at} steps");
                uninstall(&to, &task).unwrap_or_else(|e| panic!("stopped after {at} steps: {e}"));
            }
            assert!(!to.exists() && !models_folder().exists() && !put_list().exists() && driver_env().is_empty(), "stopped after {at} steps");
            assert_eq!(shell::tests::entries(), (None, None));
            if done {
                assert!(at > 10, "only {at} steps");
                break;
            }
        }
        // A model that can't be deleted: said, and the rest is done the next time.
        install(&one, &to, &task).unwrap();
        use std::os::windows::fs::OpenOptionsExt;
        let held = fs::OpenOptions::new().read(true).share_mode(1).open(models_folder().join("backbone.onnx")).unwrap();
        assert!(uninstall(&to, &task).unwrap_err().contains("backbone.onnx"));
        assert!(to.join(APP).exists() && Package::read(&to).is_ok());
        drop(held);
        uninstall(&to, &task).unwrap();
        assert!(!to.exists() && !models_folder().exists());
    }

    /// SteamVR's setup from before our driver has to be back first: else nothing goes, and it's said why.
    #[test]
    fn no_uninstall_before_steamvr_is_as_before() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("steamvr");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        make(&one, "0.5", &[&ONE[..], &[("kit/launch-steamvr.ps1", steamvr::tests::REFUSES)]].concat());
        install(&one, &to, &task).unwrap();
        let before = files::tests::all(&to);
        let record = steamvr::tests::leave_a_record();
        let e = uninstall(&to, &task).unwrap_err();
        assert!(e.contains("Nothing was removed") && e.contains("no room on the disk"), "{e}");
        assert!(files::tests::all(&to) == before && record.exists());
        make(&one, "0.5", &[&ONE[..], &[("kit/launch-steamvr.ps1", steamvr::tests::RESTORES)]].concat());
        install(&one, &to, &task).unwrap();
        uninstall(&to, &task).unwrap();
        assert!(!to.exists() && !record.exists());
    }

    /// With a damaged record there is nothing to put back any more, but Sony's driver may be off: the scripts stay until the
    /// user has been told what to do.
    #[test]
    fn no_uninstall_before_the_steps_by_hand_are_said() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("by hand first");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        make(&one, "0.5", &[&ONE[..], &[("kit/launch-steamvr.ps1", steamvr::tests::DAMAGED)]].concat());
        install(&one, &to, &task).unwrap();
        let before = files::tests::all(&to);
        let record = steamvr::tests::leave_a_record();
        for when in ["it's set aside now", "it was before"] {
            let e = uninstall(&to, &task).unwrap_err();
            assert!(e.contains("Nothing was removed") && e.contains("playstation_vr2") && e.contains(".unreadable-20261224-120000"), "{when}: {e}");
            assert!(files::tests::all(&to) == before && !record.exists(), "{when}");
        }
        super::uninstall(&to, &steamvr::set_aside(), true, &task).unwrap();
        assert!(!to.exists() && steamvr::set_aside().len() == 1);
    }

    /// The first installation there was cut off: its files are ours, and a zip or an update can be installed over them.
    #[test]
    fn a_first_install_cut_off_isnt_in_the_way() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("first");
        let (one, from, task) = (h.1.join("one"), h.1.join("feed"), Task::default());
        make(&one, "0.5", &ONE);
        fs::create_dir_all(&from).unwrap();
        let r = zip(&one, "PSVR2-DriverKit-0.5.zip", &from);
        std::env::set_var("DRIVERKIT_UPDATES", &from);
        let file = from.join(&r.file);
        // Cut off while copying, and while the files change places.
        for at in [3, 9] {
            let ways: [(&str, &dyn Fn(&Path) -> Result<String, String>); 2] = [("zip", &|to| install_zip(&file, to, None, &task)), ("update", &|to| update(&r, to, &task))];
            for (way, again) in ways {
                let to = h.1.join(format!("{way} {at}"));
                assert!(files::tests::stopped(at, || install(&one, &to, &task)).is_err());
                assert!(!to.join(MANIFEST).exists() && files::tests::all(&to).len() > 1, "{way} {at}");
                again(&to).unwrap_or_else(|e| panic!("{way} {at}: {e}"));
                assert!(Package::read(&to).unwrap().problems(&to, &|_, _| {}).is_empty());
                assert!(files::tests::users(&to) == files::tests::all(&to), "{way} {at}: a work folder is left");
            }
        }
        // The user's own file there is still in the way.
        let to = h.1.join("theirs");
        assert!(files::tests::stopped(9, || install(&one, &to, &task)).is_err());
        fs::write(to.join("photo.jpg"), "a photo").unwrap();
        assert!(install_zip(&file, &to, None, &task).unwrap_err().contains("other files"));
        assert_eq!(files::tests::all(&to), [("photo.jpg".to_string(), "a photo".to_string())]);
    }

    /// What a crash left is for the one DriverKit that runs: another may be at it. Neither one that only makes a picture of
    /// itself touches it, nor a second one.
    #[test]
    fn only_the_one_takes_back_what_a_crash_left() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("only one");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        assert!(files::tests::stopped(9, || install(&one, &to, &task)).is_err());
        let before = files::tests::all(&to);
        let start = |picture: bool, second: bool| {
            let mut l = crate::Launcher::new(crate::background::Wake::default());
            l.cfg.install_dir = to.display().to_string();
            l.screenshot = picture.then(|| (h.1.join("picture.png"), std::time::Instant::now(), false));
            super::super::tray::tests::second(second);
            l.look_after();
            super::super::tray::tests::second(false);
        };
        start(true, false);
        assert_eq!(files::tests::all(&to), before, "a picture");
        start(false, true);
        assert_eq!(files::tests::all(&to), before, "a second one");
        start(false, false);
        assert!(files::tests::all(&to).is_empty());
    }

    /// Written another way in the settings, it's the same folder: nothing of it stays.
    #[test]
    fn letter_case_doesnt_matter() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("case");
        let (one, to, task) = (h.1.join("one"), h.1.join("Programs"), Task::default());
        make(&one, "0.5", &ONE);
        install(&one, &to, &task).unwrap();
        uninstall(&h.1.join("PROGRAMS"), &task).unwrap();
        assert!(!to.exists() && driver_env().is_empty());
        assert_eq!(shell::tests::entries(), (None, None));
    }

    /// What a crash left of downloads and unpacked packages goes; what isn't ours, or still being made, stays.
    #[test]
    fn leftovers_go() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("leftovers");
        let mut c = quiet(Command::new("cmd").args(["/d", "/c", "exit"])).spawn().unwrap();
        c.wait().unwrap();
        let (gone, me) = (c.id(), std::process::id());
        let put = |dir: &Path, name: &str| {
            fs::create_dir_all(dir.join(name).parent().unwrap()).unwrap();
            fs::write(dir.join(name), "x").unwrap();
        };
        let (models, ours) = (models_folder(), config_dir());
        let stay = [format!("grayscale_keypoint_jan18.onnx.{me}-0.part"), format!("mine.onnx.{gone}-0.part"), "notes.part".into(), "a.1-b.part".into()];
        put(&models, &format!("grayscale_keypoint_jan18.onnx.{gone}-0.part"));
        stay.iter().for_each(|f| put(&models, f));
        put(&ours, &format!("PSVR2-DriverKit-0.6.zip.{gone}-0.part"));
        for f in ["unpacked-0/p/bin/a.dll", "unpacked-0/p/package.json", "unpacked-1/p/a.dll", "unpacked-1/p/notes.txt", "unpacked-2/p/a.dll", "unpacked-3/a.dll"] {
            put(&ours, f);
        }
        let names = |n: u32, pid: u32, text: &str| fs::write(ours.join(format!("unpacked-{n}.{pid}.names")), text).unwrap();
        names(0, gone, "p/\np/bin/a.dll\np/package.json");
        names(1, gone, "p/a.dll\n../unpacked-3/a.dll");
        names(2, me, "p/a.dll");
        sweep(&h.1.join("to"));
        let mut left: Vec<_> = files::tests::all(&models).into_iter().map(|(p, _)| p).collect();
        left.sort();
        let mut want = stay.to_vec();
        want.sort();
        assert_eq!(left, want);
        let left: Vec<_> = files::tests::all(&ours).into_iter().map(|(p, _)| p).filter(|p| !p.ends_with('/')).collect();
        assert_eq!(left, ["unpacked-1/p/notes.txt".to_string(), format!("unpacked-1.{gone}.names"), "unpacked-2/p/a.dll".into(), format!("unpacked-2.{me}.names"), "unpacked-3/a.dll".into()]);
    }

    /// The driver beside this app is used, whatever the settings or an install name, also after an install from here. Nothing
    /// there: it's said, and nothing is started from elsewhere.
    #[test]
    fn the_driver_beside_this_app() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("own folder");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        let parts: Vec<String> = STEAMVR_PARTS.iter().chain([&OPENXR_PARTS[2]]).map(|p| p.replace('\\', "/")).collect();
        let whole: Vec<(&str, &str)> = ONE.into_iter().chain(parts.iter().map(|p| (p.as_str(), "{}"))).collect();
        make(&one, "0.5", &whole);
        install(&one, &to, &task).unwrap();
        let mut old = Config::default();
        (old.monado_build, old.test_kit) = (one.display().to_string(), one.join("kit").display().to_string());
        (old.steam_root, old.keep_running) = (r"C:\my steam".into(), false);
        crate::save_config(&old).unwrap();
        assert!(fs::read_to_string(crate::config_path()).unwrap().contains("own folder"));
        let me = std::env::current_exe().unwrap().parent().unwrap().to_path_buf();
        let own = (me.display().to_string(), me.join("kit").display().to_string());
        let folders = |cfg: &Config| (cfg.monado_build.clone(), cfg.test_kit.clone());
        let cfg = crate::load_config();
        assert_eq!(folders(&cfg), own);
        assert!(cfg.steam_root == r"C:\my steam" && !cfg.keep_running, "the other settings stay");

        let mut l = crate::Launcher::new(crate::background::Wake::default());
        let (from, at) = (one.clone(), to.clone());
        l.win.task.start("Installing the driver", true, move |t| install(&from, &at, t));
        let t0 = std::time::Instant::now();
        while l.win.task.see(|w| w.running) {
            assert!(t0.elapsed() < Duration::from_secs(40));
            thread::sleep(Duration::from_millis(20));
        }
        l.look_after();
        assert!(l.message.contains("is installed in"), "{}", l.message);
        assert_eq!(folders(&l.cfg), own);
        assert!(l.registrable_plugin().is_none(), "Register takes another folder's plugin");
        l.status.lock().unwrap().steamvr = false; // the user's may run
        assert!(!l.start_service());
        for says in [own.0.as_str(), OPENXR_PARTS[0], OPENXR_PARTS[1], "unpack the whole package together"] {
            assert!(l.message.contains(says), "{says}: {}", l.message);
        }

        let all = [&OPENXR_PARTS[..], &STEAMVR_PARTS[..]].concat();
        assert_eq!(missing(&to, &all), None);
        fs::remove_file(to.join(STEAMVR_PARTS[1])).unwrap();
        let said = missing(&to, &all).unwrap();
        assert!(said.contains(STEAMVR_PARTS[1]) && !said.contains(STEAMVR_PARTS[0]) && !said.contains(OPENXR_PARTS[0]), "{said}");
    }

    #[test]
    fn damaged_settings_are_kept() {
        let d = files::tests::folder("settings");
        let f = d.join("settings.json");
        assert_eq!(keep_damaged(&f), None);
        fs::write(&f, serde_json::to_string(&Config::default()).unwrap()).unwrap();
        assert_eq!(keep_damaged(&f), None);
        fs::write(&f, "{\"test_kit\": \"C:").unwrap();
        assert!(keep_damaged(&f).unwrap().contains("settings.damaged-"));
        let now = files::tests::all(&d);
        assert!(now.len() == 1 && now[0].0.starts_with("settings.damaged-") && now[0].1.contains("C:"), "{now:?}");
    }

    /// Install, repair, update to a version with fewer files, uninstall.
    #[test]
    fn a_driver_comes_and_goes() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("life");
        let (one, two, to, task) = (h.1.join("one"), h.1.join("two"), h.1.join("Programs/DK"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        let said = install(&one, &to, &task).unwrap();
        assert!(said.contains("0.5 (0123456)"), "{said}");
        let p = Package::read(&to).unwrap();
        assert!(p.problems(&to, &|_, _| {}).is_empty());
        assert_eq!(fs::read_to_string(models_folder().join("backbone.onnx")).unwrap(), "model");
        assert_eq!(shell::tests::entries(), (Some(to.join(APP)), Some(to.display().to_string())));
        // Scripts in a terminal use it from now on.
        assert!(driver_env().contains(&("MONADO_BUILD".into(), to.display().to_string())));
        assert!(driver_env().contains(&("SOURCE_REF".into(), "v0.5".into())));
        // Damaged: found, and put right by installing again.
        fs::write(to.join("bin/monado-service.exe"), "broken").unwrap();
        fs::remove_file(to.join("openxr_monado.json")).unwrap();
        assert_eq!(p.problems(&to, &|_, _| {}), ["bin/monado-service.exe was changed", "openxr_monado.json is missing"]);
        install(&one, &to, &task).unwrap();
        assert!(p.problems(&to, &|_, _| {}).is_empty());
        // A new version, with a program of the old one in use (open without leave to delete, as Windows does for a running one).
        fs::create_dir_all(to.join("kit/logs")).unwrap();
        fs::write(to.join("kit/logs/monado.log"), "mine").unwrap();
        install(&two, &to, &task).unwrap();
        assert!(!to.join("bin/old.dll").exists() && fs::read_to_string(to.join("bin/monado-service.exe")).unwrap() == "service 2");
        // A damaged package changes nothing.
        fs::write(one.join("bin/old.dll"), "changed").unwrap();
        assert!(install(&one, &to, &task).unwrap_err().contains("damaged"));
        assert_eq!(Package::read(&to).unwrap().version, "0.6");
        fs::write(models_folder().join("mine.onnx"), "mine").unwrap();
        uninstall(&to, &task).unwrap();
        assert!(!to.join("bin").exists() && !to.join(MANIFEST).exists() && driver_env().is_empty());
        assert_eq!(shell::tests::entries(), (None, None));
        assert!(to.join("kit/logs/monado.log").exists() && models_folder().join("mine.onnx").exists());
        assert!(!models_folder().join("backbone.onnx").exists());
    }

    /// Uninstall takes our driver off SteamVR's list, in whatever spelling, and nothing goes if it can't.
    #[test]
    fn uninstall_takes_our_driver_off_the_list() {
        use crate::{external_drivers, openvrpaths_file};
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("registered");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        make(&one, "0.5", &ONE);
        let by_name = h.1.join("my copy");
        fs::create_dir_all(&by_name).unwrap();
        fs::write(by_name.join("driver.vrdrivermanifest"), r#"{"name": "monado_psvr2"}"#).unwrap();
        let by_name = by_name.display().to_string();
        for ours in [r"C:\DK\STEAMVR-MONADO-PSVR2", r"C:\dk\SteamVR-Monado-PSVR2\", "C:/dk/steamvr-monado-psvr2/", by_name.as_str()] {
            install(&one, &to, &task).unwrap();
            steamvr::tests::listed(&[r"C:\other\driver", ours]);
            uninstall(&to, &task).unwrap();
            assert_eq!(external_drivers().unwrap().1, [r"C:\other\driver"], "{ours}");
        }
        install(&one, &to, &task).unwrap();
        // One that can't be read, or is damaged: said as that, with the file, as Unregister can't help there.
        let file = openvrpaths_file();
        let refused = |why: &str| {
            let said = uninstall(&to, &task).unwrap_err();
            assert!(said.contains(why) && said.contains(&file.display().to_string()) && said.starts_with("Nothing was removed"), "{why}: {said}");
            assert!(Package::read(&to).unwrap().problems(&to, &|_, _| {}).is_empty(), "{why}: something is gone");
        };
        fs::write(&file, r#"{"external_drivers":["C:\\DK\\SteamVR-Monado-PSVR2""#).unwrap();
        refused("is damaged");
        fs::write(&file, [0xff, 0xfe, b'{', 0, b'}', 0]).unwrap(); // not UTF-8
        refused("save it there as UTF-8");
        steamvr::tests::listed(&[]);
        let in_use = std::os::windows::fs::OpenOptionsExt::share_mode(fs::OpenOptions::new().read(true), 0).open(&file).unwrap();
        refused("Close SteamVR and try again");
        drop(in_use);
        steamvr::tests::listed(&[r"C:\other\driver", r"D:\Steam\steamapps\common\PlayStation VR2 App\SteamVR_Plug-In"]);
        uninstall(&to, &task).unwrap();
        assert!(!to.join(MANIFEST).exists());
    }

    /// A package whose app is Windows' ping, with @p tail at its end.
    fn with_a_program(d: &Path, version: &str, tail: &str) {
        let ping = fs::read(PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join(r"System32\ping.exe")).unwrap();
        make(d, version, &ONE);
        fs::write(d.join(APP), [&ping[..], tail.as_bytes()].concat()).unwrap(); // still a program
        let mut p = Package::read(d).unwrap();
        p.files.iter_mut().filter(|f| f.path == APP).for_each(|f| f.sha256 = hash_of(&d.join(APP)).unwrap());
        fs::write(d.join(MANIFEST), serde_json::to_string(&p).unwrap()).unwrap();
    }

    /// Uninstalled, then installed again while the app still runs from there: what is left of it is ours, and not in the way.
    /// When it ends, only that goes.
    #[test]
    fn installed_again_while_the_app_runs() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("again");
        let (one, to, task) = (h.1.join("one"), h.1.join("to"), Task::default());
        with_a_program(&one, "0.5", "1");
        install(&one, &to, &task).unwrap();
        let mut c = quiet(Command::new(to.join(APP)).args(["-n", "60", "127.0.0.1"])).stdout(Stdio::null()).spawn().unwrap();
        let gone = uninstall(&to, &task);
        let left = fs::read_dir(&to).unwrap().count();
        // With a file of the user's it isn't only ours.
        fs::write(to.join("photo.jpg"), "a photo").unwrap();
        let theirs = install(&one, &to, &task);
        fs::remove_file(to.join("photo.jpg")).unwrap();
        let again = install(&one, &to, &task);
        clean_after(&to, c.id());
        c.kill().unwrap();
        c.wait().unwrap();
        assert!(gone.is_ok() && left == 1, "{gone:?}");
        assert!(theirs.unwrap_err().contains("other files"));
        again.unwrap();
        let t0 = std::time::Instant::now();
        while files::tests::users(&to).len() != files::tests::all(&to).len() {
            assert!(t0.elapsed() < Duration::from_secs(30), "its work folder is still there");
            thread::sleep(Duration::from_millis(100));
        }
        assert!(Package::read(&to).unwrap().problems(&to, &|_, _| {}).is_empty());
    }

    /// package.ps1, on made-up folders: it names every part that isn't there, among them all that this app looks for beside
    /// itself, and makes nothing.
    #[test]
    fn no_package_without_all_its_parts() {
        let h = std::env::temp_dir().join(format!("dk whole package {}", std::process::id()));
        let _ = fs::remove_dir_all(&h);
        let (repo, driver, out, app) = (h.join("repo"), h.join("driver"), h.join("out"), h.join(APP));
        for d in [repo.join("windows"), driver.clone(), h.join("vcpkg"), h.join("ort")] {
            fs::create_dir_all(d).unwrap();
        }
        let script = repo.join("windows").join("package.ps1");
        fs::copy(Path::new(env!("CARGO_MANIFEST_DIR")).join(r"..\windows\package.ps1"), &script).unwrap();
        // Whether it was content, what it named as missing with where that comes from, and all it said.
        let run = |check: bool| {
            let mut cmd = Command::new("powershell.exe");
            cmd.args(["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File"]).arg(&script).args(["-Version", "0.6", "-Commit", "0123456"]);
            for (name, dir) in [("-InstallDir", &driver), ("-VcpkgInstalled", &h.join("vcpkg")), ("-OrtDir", &h.join("ort")), ("-OutDir", &out), ("-App", &app)] {
                cmd.arg(name).arg(dir);
            }
            if check {
                cmd.arg("-Check");
            }
            let o = quiet(&mut cmd).stdin(Stdio::null()).output().unwrap();
            let said = format!("{}{}", String::from_utf8_lossy(&o.stdout), String::from_utf8_lossy(&o.stderr));
            let named = said.lines().filter_map(|l| l.trim().strip_prefix("missing: ")?.strip_suffix(")")?.split_once(" (from "));
            let named: Vec<(String, PathBuf)> = named.map(|(part, from)| (part.to_string(), PathBuf::from(from))).collect();
            (o.status.success(), named, said)
        };
        let (ok, all, said) = run(true);
        assert!(!ok, "{said}");
        let eyes = crate::eye_calibration::program("").display().to_string();
        let asked_for = |part: &str| assert!(all.iter().any(|(p, _)| p == part), "{part}: {said}");
        OPENXR_PARTS.iter().chain(&STEAMVR_PARTS).for_each(|p| asked_for(p));
        [eyes.as_str(), APP, r"bin\monado-ctl.exe"].iter().for_each(|p| asked_for(p));
        super::super::launcher::tests::OPENVR_TOOLS.iter().for_each(|t| asked_for(&format!(r"kit\tools\{t}.exe")));
        assert_eq!(all.iter().filter(|(p, _)| p.starts_with(r"models\") && p.ends_with(".onnx")).count(), 11, "{said}");
        let text = fs::read_to_string(&script).unwrap();
        assert!(super::super::checks::LIBRARIES.iter().all(|l| text.contains(&format!("'{l}'"))));

        let put = |file: &Path| {
            fs::create_dir_all(file.parent().unwrap()).unwrap();
            fs::write(file, "").unwrap();
        };
        all.iter().for_each(|(_, from)| put(from));
        let (ok, left, said) = run(true);
        assert!(ok && left.is_empty(), "{said}");
        for gone in [STEAMVR_PARTS[1], r"bin\monado-ctl.exe", r"kit\launch-steamvr.ps1", r"kit\tools\send-console.ps1", r"kit\tools\vrlaunch.exe", r"models\umetrack\backbone.onnx", APP] {
            let from = &all.iter().find(|(p, _)| p == gone).unwrap_or_else(|| panic!("{gone} isn't asked for")).1;
            fs::remove_file(from).unwrap();
            let (ok, left, said) = run(false);
            assert!(!ok && left.len() == 1 && left[0].0 == gone, "{gone}: {said}");
            assert!(!out.exists(), "{gone}: a package was begun");
            put(from);
        }
        let _ = fs::remove_dir_all(&h);
    }

    /// A running program is replaced, and removed: it goes once it has ended, also from another drive than TEMP's.
    #[test]
    fn a_running_program_is_replaced() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("running");
        // cargo's folder: on this PC on another drive.
        let near = std::env::current_exe().unwrap().with_file_name(format!("dk running-{}", std::process::id()));
        for to in [h.1.join("to"), near.join("to")] {
            let (one, two, task) = (h.1.join("one"), h.1.join("two"), Task::default());
            for (d, v, tail) in [(&one, "0.5", "1"), (&two, "0.6", "2")] {
                with_a_program(d, v, tail);
            }
            install(&one, &to, &task).unwrap();
            let run = || quiet(Command::new(to.join(APP)).args(["-n", "60", "127.0.0.1"])).stdout(Stdio::null()).spawn().unwrap();
            let work = || fs::read_dir(&to).map_or(0, |d| d.flatten().filter(|e| e.file_name().to_string_lossy().contains("work")).count());
            let mut c = run();
            install(&two, &to, &task).unwrap();
            assert_eq!(hash_of(&to.join(APP)).unwrap(), hash_of(&two.join(APP)).unwrap());
            assert_eq!((files::recover(&to), work()), (Ok(None), 1), "it still runs");
            c.kill().unwrap();
            c.wait().unwrap();
            assert_eq!((files::recover(&to), work()), (Ok(None), 0));
            // Uninstalled while it runs: nothing of it is left once it has ended.
            let mut c = run();
            fs::write(to.join("mine.txt"), "mine").unwrap();
            assert!(uninstall(&to, &task).unwrap().contains("goes when you close it"));
            assert!(!to.join(APP).exists() && !to.join(MANIFEST).exists() && work() == 1);
            clean_after(&to, c.id());
            thread::sleep(Duration::from_millis(1500));
            assert_eq!(work(), 1);
            c.kill().unwrap();
            c.wait().unwrap();
            let t0 = std::time::Instant::now();
            while work() > 0 {
                assert!(t0.elapsed() < Duration::from_secs(30));
                thread::sleep(Duration::from_millis(100));
            }
            assert_eq!(files::tests::all(&to), [("mine.txt".to_string(), "mine".to_string())]);
        }
        let _ = fs::remove_dir_all(&near);
    }

    #[test]
    fn where_it_may_go() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("where");
        assert!(may_install(Path::new("")).is_err() && may_install(Path::new("folder")).is_err());
        assert!(may_install(&h.1.join("new")).is_ok());
        fs::create_dir_all(h.1.join("photos")).unwrap();
        assert!(may_install(&h.1.join("photos")).is_ok(), "empty");
        fs::write(h.1.join("photos/a.jpg"), "").unwrap();
        assert!(may_install(&h.1.join("photos")).unwrap_err().contains("other files"));
        make(&h.1.join("evil"), "1", &[("a", "x")]);
        let text = fs::read_to_string(h.1.join("evil").join(MANIFEST)).unwrap().replace("\"a\"", "\"../a\"");
        fs::write(h.1.join("evil").join(MANIFEST), text).unwrap();
        assert!(Package::read(&h.1.join("evil")).unwrap_err().contains("isn't a path"));
    }

    fn zip(dir: &Path, name: &str, to: &Path) -> Release {
        let tar = PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join(r"System32\tar.exe");
        assert!(quiet(Command::new(tar).args(["-a", "-cf"]).arg(to.join(name)).arg("-C").arg(dir.parent().unwrap()).arg(dir.file_name().unwrap())).status().unwrap().success());
        let zip = to.join(name);
        let r = Release { version: Package::read(dir).unwrap().version, file: name.into(), size: fs::metadata(&zip).unwrap().len(), sha256: hash_of(&zip).unwrap() };
        fs::write(to.join(RELEASE), serde_json::to_string(&r).unwrap()).unwrap();
        r
    }

    /// Check and Update against a folder, then a server on this PC.
    #[test]
    fn updates() {
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("update");
        let (one, two, to, from, task) = (h.1.join("one"), h.1.join("PSVR2-DriverKit-0.6"), h.1.join("to"), h.1.join("feed"), Task::default());
        make(&one, "0.5", &ONE);
        make(&two, "0.6", &TWO);
        fs::create_dir_all(&from).unwrap();
        std::env::set_var("DRIVERKIT_UPDATES", &from);
        assert!(matches!(check_build(&to), CheckResult::NotInstalled(_)));
        install(&one, &to, &task).unwrap();
        assert!(matches!(check_build(&to), CheckResult::Failed(_)), "nothing published");
        let r = zip(&two, "PSVR2-DriverKit-0.6.zip", &from);
        assert!(matches!(check_build(&to), CheckResult::NewBuild(_)));
        // Not the file it says: nothing changes.
        assert!(update(&Release { sha256: "0".repeat(64), ..r.clone() }, &to, &task).unwrap_err().contains("isn't the right file"));
        assert!(update(&Release { version: "0.7".into(), ..r.clone() }, &to, &task).unwrap_err().contains("is version 0.6, not 0.7"));
        assert_eq!(Package::read(&to).unwrap().version, "0.5");
        update(&latest().unwrap(), &to, &task).unwrap();
        assert_eq!(fs::read_to_string(to.join(APP)).unwrap(), "app 2");
        assert!(matches!(check_build(&to), CheckResult::UpToDate(_)));
        assert!(fs::read_dir(&h.1).unwrap().flatten().all(|e| !e.file_name().to_string_lossy().contains("unpacked")));
        // Over http, from a server that has the files and nothing else.
        let port = serve(from.clone());
        std::env::set_var("DRIVERKIT_UPDATES", format!("http://127.0.0.1:{port}"));
        install(&one, &to, &task).unwrap();
        assert!(matches!(check_build(&to), CheckResult::NewBuild(_)));
        update(&latest().unwrap(), &to, &task).unwrap();
        assert_eq!(Package::read(&to).unwrap().version, "0.6");
        fs::remove_file(from.join(RELEASE)).unwrap();
        assert_eq!(latest(), Err("it isn't there".into()));
        // A name that would leave the folder isn't followed.
        fs::write(from.join(RELEASE), serde_json::to_string(&Release { file: "../x.zip".into(), ..r }).unwrap()).unwrap();
        assert!(latest().is_err());
        // The models: the first server hasn't them, the second has.
        let sum = hash_of(&one.join("bin/monado-service.exe")).unwrap();
        fs::copy(one.join("bin/monado-service.exe"), from.join("m.onnx")).unwrap();
        let (bad, good, models) = (format!("http://127.0.0.1:{port}/none"), format!("http://127.0.0.1:{port}"), h.1.join("models"));
        get_models(&[("m.onnx", 9, &sum)], &[&bad, &good], &models, &task).unwrap();
        assert_eq!(fs::read_to_string(models.join("m.onnx")).unwrap(), "service 1");
        assert!(get_models(&[("n.onnx", 9, &sum)], &[&bad, &good], &models, &task).is_err());
        assert_eq!(fs::read_dir(&models).unwrap().count(), 1);
    }

    /// The real thing: package.ps1's zip (DRIVERKIT_TEST_PACKAGES: its folder) over http into a new folder, damaged, repaired
    /// and removed.
    #[test]
    #[ignore = "needs a package"]
    fn a_real_package() {
        let from = PathBuf::from(std::env::var("DRIVERKIT_TEST_PACKAGES").unwrap());
        let _turn = PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let h = Home::new("real");
        let (to, task) = (h.1.join(r"Programs\PSVR2-DriverKit"), Task::default());
        std::env::set_var("DRIVERKIT_UPDATES", format!("http://127.0.0.1:{}", serve(from)));
        let r = latest().unwrap();
        let t0 = std::time::Instant::now();
        println!("{} in {:.1} s", update(&r, &to, &task).unwrap(), t0.elapsed().as_secs_f32());
        let p = Package::read(&to).unwrap();
        assert!(p.problems(&to, &|_, _| {}).is_empty() && p.version == r.version);
        // All that this app looks for beside itself, and Microsoft's libraries beside the programs and the plugin.
        assert_eq!((missing(&to, &OPENXR_PARTS), missing(&to, &STEAMVR_PARTS)), (None, None));
        assert!(crate::eye_calibration::program(&to.display().to_string()).is_file());
        for dir in ["bin", r"steamvr-monado-psvr2\bin\win64"] {
            assert!(super::super::checks::LIBRARIES.iter().all(|l| to.join(dir).join(l).is_file()), "{dir}");
        }
        assert!(matches!(check_build(&to), CheckResult::UpToDate(_)));
        println!("{} files; models: {:?}", p.files.len(), fs::read_dir(models_folder()).unwrap().flatten().map(|e| e.file_name()).collect::<Vec<_>>());
        assert!(mercury_missing());
        for c in super::super::checks::all(&to) {
            println!("{}: {:?} {}", c.name, c.ok, c.says);
        }
        // The installed app starts by itself, without a Visual C++ runtime of its own, and knows the driver beside it.
        let out = Command::new(to.join(APP)).arg("--status").output().unwrap();
        let said = String::from_utf8_lossy(&out.stdout).to_string();
        assert!(said.contains(&format!("XR_RUNTIME_JSON={}", to.join("openxr_monado.json").display())), "{said}");
        fs::write(to.join("bin/ceres.dll"), "x").unwrap();
        fs::remove_file(to.join("bin/onnxruntime.dll")).unwrap();
        assert_eq!(p.problems(&to, &|_, _| {}).len(), 2);
        update(&r, &to, &task).unwrap();
        assert!(p.problems(&to, &|_, _| {}).is_empty());
        println!("{}", uninstall(&to, &task).unwrap());
        assert!(!to.exists() && !models_folder().exists());
    }

    fn serve(dir: PathBuf) -> u16 {
        use std::io::{BufRead, Write};
        let l = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = l.local_addr().unwrap().port();
        thread::spawn(move || {
            for mut c in l.incoming().flatten() {
                let mut lines = std::io::BufReader::new(c.try_clone().unwrap()).lines().map_while(Result::ok);
                let path = lines.next().unwrap_or_default().split(' ').nth(1).unwrap_or("/").trim_start_matches('/').to_string();
                while lines.next().is_some_and(|l| !l.is_empty()) {}
                let _ = match fs::read(dir.join(path)) {
                    Ok(b) => write!(c, "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", b.len()).and_then(|_| c.write_all(&b)),
                    Err(_) => write!(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"),
                };
            }
        });
        port
    }
}
