// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The ready-made driver on Windows: a package (windows/package.ps1) with package.json, which names every file with its
//! SHA-256. Installing copies it into place, or uses it where it is; everything is checked before it's used. Nothing here
//! needs an administrator.

use super::{files, launcher::Task, shell, local_app_data, quiet, replace_file, SERVICE};
use crate::{config_dir, driver_env, openvrpaths_file, version_key, CheckResult, Config};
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

/// The package this program itself came in.
pub fn own() -> Option<PathBuf> {
    let dir = std::env::current_exe().ok()?.parent()?.to_path_buf();
    Package::read(&dir).ok().map(|_| dir)
}

/// SHA-256 of a file, in hexadecimal.
pub fn hash_of(file: &Path) -> std::io::Result<String> {
    let mut f = fs::File::open(file)?;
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

/// The driver used now: what the last install recorded, if it's still there.
pub fn use_installed(cfg: &mut Config) {
    let env = driver_env();
    let get = |k: &str| env.iter().find(|(key, _)| key == k).map(|(_, v)| v.clone());
    if let Some(b) = get("MONADO_BUILD").filter(|b| Path::new(b).join(r"bin\monado-service.exe").is_file()) {
        cfg.monado_build = b;
        if let Some(kit) = get("PSVR2_KIT") {
            cfg.test_kit = kit;
        }
    }
}

/// A folder of the driver before any install was recorded: of the package this program is in, else of the usual place.
pub fn default_folder(sub: &str) -> String {
    let root = own().unwrap_or_else(|| PathBuf::from(crate::default_install_dir()));
    if sub.is_empty() { root } else { root.join(sub) }.display().to_string()
}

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
    // An uninstalled one leaves its logs there: ours still.
    if !dir.join(r"kit\logs").is_dir() && fs::read_dir(dir).is_ok_and(|mut d| d.next().is_some()) {
        return Err(format!("{} has other files in it: pick an empty or new folder.", dir.display()));
    }
    Ok(())
}

/// A new file of our own beside @p file: nobody else's can be written over.
fn beside(file: &Path) -> std::io::Result<PathBuf> {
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
/// one we put there before (@p ours: its hash then).
fn put_model(src: &Path, take: bool, file: &Path, sha256: &str, ours: Option<&str>) -> Result<(), String> {
    let put = || -> std::io::Result<()> {
        let tmp = if take { src.to_path_buf() } else { beside(file)? };
        if !take {
            fs::copy(src, &tmp)?;
        }
        if !hash_of(&tmp)?.eq_ignore_ascii_case(sha256) {
            let _ = fs::remove_file(&tmp);
            return Err(std::io::Error::other("it didn't arrive as it was"));
        }
        if file.exists() && !hash_of(file).is_ok_and(|h| ours.is_some_and(|o| h.eq_ignore_ascii_case(o))) && !kept(file).exists() {
            fs::rename(file, kept(file))?;
        } else if file.exists() && kept(file).exists() && !hash_of(file).is_ok_and(|h| ours.is_some_and(|o| h.eq_ignore_ascii_case(o))) {
            let _ = fs::remove_file(&tmp);
            return Err(std::io::Error::other("another file has its name, and one is kept beside it already: move them away"));
        }
        remember_put(&file.file_name().unwrap_or_default().to_string_lossy())?; // first: cut off here, its hash says it isn't there yet
        fs::rename(&tmp, file)
    };
    put().map_err(|e| format!("Couldn't write {}: {e}", file.display()))
}

/// Copies package @p from to @p to (nothing, if that's the same folder), makes it the driver in use, and puts the models where
/// the driver looks. Files that are right already stay, so this is a repair too. All of it or nothing: see files.rs. What it
/// says at the end.
pub fn install(from: &Path, to: &Path, task: &Task) -> Result<String, String> {
    let new = Package::read(from)?;
    task.say(&format!("Checking the package: {}", new.title()));
    let bad = new.problems(from, &|n, of| task.count(n, of));
    if !bad.is_empty() {
        return Err(format!("The package is damaged ({}). Get it again.", some(&bad)));
    }
    let same = |a: &Path, b: &Path| fs::canonicalize(a).is_ok_and(|a| fs::canonicalize(b).is_ok_and(|b| a == b));
    let old = Package::read(to).ok();
    if !same(from, to) {
        may_install(to)?;
        if let Some(said) = files::recover(to) {
            task.say(&said);
        }
        replace(&new, old.as_ref(), from, to, task)?;
    }
    models_from(&new, old.as_ref(), to, &models_folder(), task)?;
    record(&config_dir().join("driver.env"), to, &new)?;
    shell::add(to, &new).iter().for_each(|n| task.say(n));
    Ok(format!("PSVR2-DriverKit {} is installed in {}.", new.title(), to.display()))
}

/// The files of @p new in the place of @p old's. Only files one of the two names.
fn replace(new: &Package, old: Option<&Package>, from: &Path, to: &Path, task: &Task) -> Result<(), String> {
    let was = |path: &str| old.is_some_and(|o| o.files.iter().any(|f| f.path.eq_ignore_ascii_case(path)));
    let (mut changes, mut foreign) = (vec![], vec![]);
    task.say(&format!("Comparing with {}", to.display()));
    for (i, f) in new.files.iter().enumerate() {
        let file = to.join(&f.path);
        let there = fs::symlink_metadata(&file).is_ok();
        if !there || !hash_of(&file).is_ok_and(|h| h.eq_ignore_ascii_case(&f.sha256)) {
            if there && !was(&f.path) {
                foreign.push(f.path.clone());
            }
            changes.push(files::Change { path: f.path.clone(), new: true, old: there });
        }
        task.count(i + 1, new.files.len());
    }
    if !foreign.is_empty() {
        return Err(format!("Files of yours have the names of ours in {}: {}. Move them away, or pick another folder. Nothing was changed.", to.display(), some(&foreign)));
    }
    // Of the version before, and not in this one.
    let gone = old.iter().flat_map(|o| &o.files).filter(|f| !new.files.iter().any(|n| n.path.eq_ignore_ascii_case(&f.path)) && fs::symlink_metadata(to.join(&f.path)).is_ok());
    let gone: Vec<_> = gone.map(|f| files::Change { path: f.path.clone(), new: false, old: true }).collect();
    let names: Vec<String> = gone.iter().map(|c| c.path.clone()).collect();
    let written = changes.len();
    changes.extend(gone);
    // This app next to last and the list last: until then, what's said to be there is what was there.
    changes.sort_by_key(|c| c.path.eq_ignore_ascii_case(APP));
    changes.push(files::Change { path: MANIFEST.into(), new: true, old: to.join(MANIFEST).exists() });
    let work = files::Work::new(to, changes)?;
    task.say(&format!("Copying {written} of {} files, the others are right already", new.files.len()));
    let staged = || -> Result<(), String> {
        let mut n = 0;
        for f in &new.files {
            if !work.changes(&f.path) {
                continue;
            }
            let place = work.place(&f.path)?;
            let copied = fs::copy(from.join(&f.path), &place).and_then(|_| hash_of(&place));
            if !copied.map_err(|e| format!("Couldn't write {}: {e}", f.path))?.eq_ignore_ascii_case(&f.sha256) {
                return Err(format!("{} didn't arrive as it was", f.path));
            }
            task.say(&f.path);
            n += 1;
            task.count(n, written);
        }
        fs::copy(from.join(MANIFEST), work.place(MANIFEST)?).map(|_| ()).map_err(|e| format!("Couldn't write {MANIFEST}: {e}"))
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

fn some(all: &[String]) -> String {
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

/// Takes the installed driver away again: only files its list names (its logs, and what others put there, stay), folders that
/// are empty then, the models this app put there, and driver.env. The settings stay.
pub fn uninstall(dir: &Path, task: &Task) -> Result<String, String> {
    if let Some(said) = files::recover(dir) {
        task.say(&said);
    }
    let p = Package::read(dir)?;
    if fs::read_to_string(openvrpaths_file()).is_ok_and(|t| t.contains("steamvr-monado-psvr2")) {
        return Err("Our driver is still registered with SteamVR: press Unregister first (below).".into());
    }
    task.say(&format!("Removing PSVR2-DriverKit {} from {}", p.title(), dir.display()));
    let there = |f: &&str| fs::symlink_metadata(dir.join(f)).is_ok();
    let names: Vec<&str> = p.files.iter().map(|f| f.path.as_str()).chain([MANIFEST]).filter(there).collect();
    let changes = names.iter().map(|n| files::Change { path: n.to_string(), new: false, old: true }).collect();
    files::Work::new(dir, changes)?.swap()?;
    files::remove_empty(dir, p.files.iter().map(|f| f.path.as_str()));
    let (models, put) = (models_folder(), put_by_us());
    if !files::is_link(&models) {
        let ours = p.files.iter().filter(|f| is_model(&f.path)).map(|f| (name_of(&f.path), f.sha256.as_str())).chain(MERCURY.iter().map(|(n, _, h)| (*n, *h)));
        for (name, sha256) in ours {
            let file = models.join(name);
            if put.iter().any(|n| n == name) && hash_of(&file).is_ok_and(|h| h.eq_ignore_ascii_case(sha256)) {
                let _ = fs::remove_file(&file);
            }
            if !file.exists() && kept(&file).exists() {
                let _ = fs::rename(kept(&file), &file);
            }
        }
        files::remove_if_empty(&models);
        let _ = fs::remove_file(put_list());
    }
    if driver_env().iter().any(|(k, v)| k == "PSVR2_DRIVERKIT_HOME" && Path::new(v) == dir) {
        let _ = fs::remove_file(config_dir().join("driver.env"));
    }
    shell::remove(dir);
    let rest = if files::left(dir).0.is_empty() { "" } else { " This app goes when you close it." };
    Ok(format!("PSVR2-DriverKit {} was removed. Your settings are kept in {}.{rest}", p.title(), config_dir().display()))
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

/// UmeTrack's and MediaPipe's, from the installed package.
fn models_from(new: &Package, old: Option<&Package>, dir: &Path, to: &Path, task: &Task) -> Result<(), String> {
    for f in new.files.iter().filter(|f| is_model(&f.path)) {
        let dst = to.join(name_of(&f.path));
        if !hash_of(&dst).is_ok_and(|h| h.eq_ignore_ascii_case(&f.sha256)) {
            let put = put_by_us().iter().any(|n| n == name_of(&f.path));
            let ours = old.filter(|_| put).and_then(|o| o.files.iter().find(|o| o.path == f.path)).map(|o| o.sha256.as_str());
            put_model(&dir.join(&f.path), false, &dst, &f.sha256, ours)?;
            task.say(&format!("Hand tracking model {}", name_of(&f.path)));
        }
    }
    Ok(())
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
    may_install(to)?;
    let names = names_in(zip)?;
    // A new folder of ours, beside the settings.
    let ours = local_app_data().join("PSVR2-DriverKit");
    fs::create_dir_all(&ours).map_err(|e| format!("{}: {e}", ours.display()))?;
    let into = (0..1000).map(|n| ours.join(format!("unpacked-{n}"))).find(|d| fs::create_dir(d).is_ok()).ok_or(format!("Nothing can be written in {}.", ours.display()))?;
    let r = unpack(zip, &names, &into, task).and_then(|p| match (Package::read(&p)?.version, version) {
        (has, Some(want)) if has != want => Err(format!("The package is version {has}, not {want} as it should be. Nothing was changed.")),
        _ => install(&p, to, task),
    });
    throw_away(&names, &into);
    r
}

/// Gets version @p r and installs it.
pub fn update(r: &Release, to: &Path, task: &Task) -> Result<String, String> {
    may_install(to)?;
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
    } else if super::process_running("vrserver") {
        Some("Close SteamVR first: it can have the driver loaded.")
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::win::tests::PROFILE;

    struct Home(Option<String>, PathBuf);

    impl Home {
        /// A profile of its own, given back at the end. (Under PROFILE.)
        fn new(name: &str) -> Home {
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

    fn make(dir: &Path, version: &str, files: &[(&str, &str)]) -> Package {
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

    const ONE: [(&str, &str); 5] =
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
            assert!(files::recover(&to).is_some());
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
        // The app uses it from now on.
        let mut cfg = Config::default();
        use_installed(&mut cfg);
        assert_eq!((cfg.monado_build, cfg.test_kit), (to.display().to_string(), to.join("kit").display().to_string()));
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
        // Not while SteamVR would still look for it.
        fs::create_dir_all(openvrpaths_file().parent().unwrap()).unwrap();
        fs::write(openvrpaths_file(), r#"{"external_drivers":["C:\\x\\steamvr-monado-psvr2"]}"#).unwrap();
        assert!(uninstall(&to, &task).unwrap_err().contains("Unregister"));
        fs::write(openvrpaths_file(), "{}").unwrap();
        fs::write(models_folder().join("mine.onnx"), "mine").unwrap();
        uninstall(&to, &task).unwrap();
        assert!(!to.join("bin").exists() && !to.join(MANIFEST).exists() && driver_env().is_empty());
        assert_eq!(shell::tests::entries(), (None, None));
        assert!(to.join("kit/logs/monado.log").exists() && models_folder().join("mine.onnx").exists());
        assert!(!models_folder().join("backbone.onnx").exists());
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
            let ping = fs::read(PathBuf::from(std::env::var_os("SystemRoot").unwrap()).join(r"System32\ping.exe")).unwrap();
            for (d, v, tail) in [(&one, "0.5", "1"), (&two, "0.6", "2")] {
                make(d, v, &ONE);
                fs::write(d.join(APP), [&ping[..], tail.as_bytes()].concat()).unwrap(); // still a program
                let mut p = Package::read(d).unwrap();
                p.files.iter_mut().filter(|f| f.path == APP).for_each(|f| f.sha256 = hash_of(&d.join(APP)).unwrap());
                fs::write(d.join(MANIFEST), serde_json::to_string(&p).unwrap()).unwrap();
            }
            install(&one, &to, &task).unwrap();
            let run = || quiet(Command::new(to.join(APP)).args(["-n", "60", "127.0.0.1"])).stdout(Stdio::null()).spawn().unwrap();
            let work = || fs::read_dir(&to).map_or(0, |d| d.flatten().filter(|e| e.file_name().to_string_lossy().contains("work")).count());
            let mut c = run();
            install(&two, &to, &task).unwrap();
            assert_eq!(hash_of(&to.join(APP)).unwrap(), hash_of(&two.join(APP)).unwrap());
            assert_eq!((files::recover(&to), work()), (None, 1), "it still runs");
            c.kill().unwrap();
            c.wait().unwrap();
            assert_eq!((files::recover(&to), work()), (None, 0));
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
        let (to, task) = (h.1.join("Programs/PSVR2-DriverKit"), Task::default());
        std::env::set_var("DRIVERKIT_UPDATES", format!("http://127.0.0.1:{}", serve(from)));
        let r = latest().unwrap();
        let t0 = std::time::Instant::now();
        println!("{} in {:.1} s", update(&r, &to, &task).unwrap(), t0.elapsed().as_secs_f32());
        let p = Package::read(&to).unwrap();
        assert!(p.problems(&to, &|_, _| {}).is_empty() && p.version == r.version);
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
