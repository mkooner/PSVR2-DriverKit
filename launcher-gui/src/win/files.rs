// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! Changing the files of an install folder all at once or not at all. New files are made ready in a work folder inside it
//! first; then files only change places (also ones that are in use: Windows lets them be renamed, not replaced), with a
//! list of it on the disk, so that what was begun is taken back, now or after a crash at the next start.
//!
//! The rule for the user's own files, which may be in that folder too: nothing is deleted, moved or replaced that isn't
//! named by the caller, a folder only goes when it's empty, and links to other folders aren't followed. The list has the
//! SHA-256 of every old and new file: one that is another by then (somebody unpacked a package there by hand) stays.

use super::package::{hash_of, some, Package};
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};

const WORK: &str = ".psvr2-driverkit-work-";
const JOURNAL: &str = "journal.json";

/// Before each thing that is done to a file. Tests stop here, as a crash would.
#[cfg(not(test))]
pub fn step() -> Result<(), String> {
    Ok(())
}
#[cfg(test)]
pub use tests::step;

/// One file, by its path in the folder.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Change {
    pub path: String,
    /// The SHA-256 of the new one that takes its place (none: it only goes).
    pub new: Option<String>,
    /// Of the one that is there (none: there is none).
    pub old: Option<String>,
}

/// How far it got.
#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
enum Step {
    /// New files are being made ready: nothing outside the work folder was touched.
    Copying,
    /// Files change places.
    Swapping,
    /// All changes are made: only the old files are left to delete.
    Done,
    /// All of it was taken back: only the new files are left to delete.
    Undone,
}

#[derive(Serialize, Deserialize)]
struct Journal {
    step: Step,
    changes: Vec<Change>,
    /// Folders that weren't there before, the outer ones first.
    dirs: Vec<String>,
}

fn there(p: &Path) -> bool {
    fs::symlink_metadata(p).is_ok()
}

/// Whether the file at @p p is the one with this SHA-256. Err: it can't be read now.
fn is(p: &Path, sha256: &Option<String>) -> Result<bool, String> {
    let Some(sha256) = sha256 else { return Ok(false) };
    if p.is_dir() {
        return Ok(false);
    }
    match hash_of(p) {
        Ok(h) => Ok(h.eq_ignore_ascii_case(sha256)),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(false),
        Err(e) => Err(format!("{}: {e}", p.display())),
    }
}

/// Renames, into a folder that may be gone.
fn move_to(from: &Path, to: &Path) -> std::io::Result<()> {
    to.parent().map_or(Ok(()), fs::create_dir_all)?;
    fs::rename(from, to)
}

pub fn is_link(p: &Path) -> bool {
    fs::symlink_metadata(p).is_ok_and(|m| m.file_type().is_symlink()) // junctions too
}

/// Err: @p dir, or a folder on the way from it to file @p path, is a link to somewhere else.
pub fn no_links(dir: &Path, path: &str) -> Result<(), String> {
    let mut at = dir.to_path_buf();
    let mut parts: Vec<&str> = path.split('/').collect();
    parts.pop();
    for part in std::iter::once("").chain(parts) {
        if !part.is_empty() {
            at.push(part);
        }
        if is_link(&at) {
            return Err(format!("{} is a link to another folder: nothing is changed there.", at.display()));
        }
    }
    Ok(())
}

/// The folders of these files, the deepest first, without @p dir itself.
fn folders<'a>(paths: impl Iterator<Item = &'a str>) -> Vec<String> {
    let mut all: Vec<String> = paths.flat_map(|p| p.match_indices('/').map(|(i, _)| p[..i].to_string()).collect::<Vec<_>>()).collect();
    all.sort_by_key(|d| (std::cmp::Reverse(d.matches('/').count()), d.clone()));
    all.dedup();
    all
}

/// Removes the folders of these files that are empty now, and @p dir itself if it is.
pub fn remove_empty<'a>(dir: &Path, paths: impl Iterator<Item = &'a str>) {
    for d in folders(paths) {
        remove_if_empty(&dir.join(d));
    }
    remove_if_empty(dir);
}

pub fn remove_if_empty(dir: &Path) {
    if !is_link(dir) {
        let _ = fs::remove_dir(dir); // only does it to an empty one
    }
}

/// A set of changes being made ready.
pub struct Work {
    dir: PathBuf,
    work: PathBuf,
    journal: Journal,
}

impl Work {
    /// @p changes in the order they're made. The folder is made if it isn't there.
    pub fn new(dir: &Path, changes: Vec<Change>) -> Result<Work, String> {
        for c in &changes {
            no_links(dir, &c.path)?;
        }
        let mut dirs = folders(changes.iter().filter(|c| c.new.is_some()).map(|c| c.path.as_str()));
        dirs.reverse();
        dirs.retain(|d| !dir.join(d).exists());
        fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        // Ours alone: made now, under a name that wasn't there.
        let work = (0..1000).map(|n| dir.join(format!("{WORK}{n}"))).find(|w| fs::create_dir(w).is_ok()).ok_or(format!("Nothing can be written in {}.", dir.display()))?;
        let w = Work { dir: dir.into(), work, journal: Journal { step: Step::Copying, changes, dirs } };
        w.write_journal()?;
        Ok(w)
    }

    fn write_journal(&self) -> Result<(), String> {
        let file = self.work.join(JOURNAL);
        let text = serde_json::to_string(&self.journal).map_err(|e| e.to_string())?;
        super::replace_file(&file, &text).map_err(|e| format!("{}: {e}", file.display()))
    }

    /// Where the new file for @p path is to be put.
    pub fn place(&self, path: &str) -> Result<PathBuf, String> {
        step()?;
        let file = self.work.join("new").join(path);
        file.parent().map_or(Ok(()), fs::create_dir_all).map_err(|e| format!("{}: {e}", file.display()))?;
        Ok(file)
    }

    /// Whether @p path is one of the changes, with a new file.
    pub fn changes(&self, path: &str) -> bool {
        self.journal.changes.iter().any(|c| c.new.is_some() && c.path == path)
    }

    /// Not to be done after all: what was made ready goes again.
    pub fn give_up(self) {
        #[cfg(test)]
        if tests::crashed() {
            return;
        }
        self.tidy();
    }

    /// Makes the changes. Err: none is made.
    pub fn swap(mut self) -> Result<(), String> {
        // On the disk before the first file moves: until then, what is in the folder is nobody's business here.
        self.journal.step = Step::Swapping;
        if let Err(e) = self.write_journal() {
            self.tidy();
            return Err(format!("{e}. Nothing was changed."));
        }
        let made = self.make_all().and_then(|_| {
            self.journal.step = Step::Done;
            self.write_journal()
        });
        let Err(e) = made else {
            self.tidy();
            return Ok(());
        };
        #[cfg(test)]
        if e == tests::CRASH {
            return Err(e);
        }
        self.journal.step = Step::Swapping;
        Err(match self.take_back(false) {
            Ok(others) if others.is_empty() => format!("{e}. Nothing was changed."),
            Ok(others) => format!("{e}. The rest is as it was; something else changed these: {}.", some(&others)),
            Err(u) => format!("{e}. It couldn't be taken back yet ({u}): close DriverKit and start it again."),
        })
    }

    /// Where @p c's file is, and where its new and old ones are kept.
    fn places(&self, c: &Change) -> (PathBuf, PathBuf, PathBuf) {
        (self.dir.join(&c.path), self.work.join("new").join(&c.path), self.work.join("old").join(&c.path))
    }

    fn make_all(&self) -> Result<(), String> {
        for d in &self.journal.dirs {
            fs::create_dir_all(self.dir.join(d)).map_err(|e| format!("Couldn't make {d}: {e}"))?;
        }
        for (_i, c) in self.journal.changes.iter().enumerate() {
            #[cfg(test)]
            if tests::CRASH_AT.get() == Some(_i) {
                return Err(tests::CRASH.into());
            }
            let (file, new, old) = self.places(c);
            if c.old.is_some() {
                if !is(&file, &c.old)? {
                    return Err(format!("{} was changed by something else just now", c.path));
                }
                step()?;
                move_to(&file, &old).map_err(|e| format!("Couldn't move {}: {e}", c.path))?;
            }
            if c.new.is_some() {
                // Something that wasn't there a moment ago isn't ours.
                if there(&file) {
                    return Err(format!("{} is in the way", c.path));
                }
                step()?;
                fs::rename(&new, &file).map_err(|e| format!("Couldn't write {}: {e}", c.path))?;
            }
        }
        step()?;
        Ok(())
    }

    /// Whether every change was made after all: only that wasn't written down any more.
    fn all_made(&self) -> Result<bool, String> {
        for c in &self.journal.changes {
            let (file, new, _) = self.places(c);
            let made = if c.new.is_some() { !there(&new) && is(&file, &c.new)? } else { !there(&file) };
            if !made {
                return Ok(false);
            }
        }
        Ok(true)
    }

    /// Takes the changes back and writes that down: from then on, there is nothing more to take back, whatever is installed
    /// here next. The files that aren't as they were, because something else is there now: that stays.
    fn take_back(&mut self, crashed: bool) -> Result<Vec<String>, String> {
        let others = self.undo(crashed)?;
        self.journal.step = Step::Undone;
        self.write_journal()?;
        self.tidy();
        Ok(others)
    }

    /// Everything back where it was; can be done again if it was interrupted. @p crashed: that was a while ago, and somebody
    /// may have put a package there since.
    fn undo(&self, crashed: bool) -> Result<Vec<String>, String> {
        // A file that is right for the package's list there now stays: it's theirs, or as good. The list itself is the last
        // change, so it's back already where it was ours.
        let right = |c: &Change| crashed && Package::read(&self.dir).is_ok_and(|p| p.files.iter().any(|f| f.path == c.path && c.new.as_ref().is_some_and(|n| n.eq_ignore_ascii_case(&f.sha256))));
        // One that only the version before had, and the package there now doesn't: nobody's, if it came back. The change
        // itself would have deleted it; tidy() does.
        let gone = |c: &Change| crashed && c.new.is_none() && Package::read(&self.dir).is_ok_and(|p| !p.files.iter().any(|f| f.path.eq_ignore_ascii_case(&c.path)));
        let mut others = vec![];
        for c in self.journal.changes.iter().rev() {
            let (file, new, old) = self.places(c);
            // Put there by us: it's gone from the work folder, and the one from before is in it.
            let moved = c.new.is_some() && !there(&new) && (c.old.is_none() || there(&old));
            if moved && !right(c) && is(&file, &c.new)? {
                step()?;
                move_to(&file, &new).map_err(|e| format!("{}: {e}", c.path))?;
            }
            if there(&file) {
                // One that can't be read now is in use, and was never moved.
                if is(&file, &c.old) == Ok(false) {
                    others.push(c.path.clone());
                }
            } else if there(&old) && !gone(c) {
                step()?;
                move_to(&old, &file).map_err(|e| format!("{}: {e}", c.path))?;
            }
        }
        for d in self.journal.dirs.iter().rev() {
            remove_if_empty(&self.dir.join(d));
        }
        step()?;
        Ok(others)
    }

    /// Whether files only go: an uninstall.
    fn uninstalls(&self) -> bool {
        self.journal.changes.iter().all(|c| c.new.is_none())
    }

    /// Deletes what the work folder has by name. One that is in use stays, and with it the list: next time, then.
    fn tidy(&self) -> bool {
        let mut left = false;
        for sub in ["new", "old"] {
            let at = self.work.join(sub);
            for c in &self.journal.changes {
                left |= fs::remove_file(at.join(&c.path)).is_err_and(|e| e.kind() != std::io::ErrorKind::NotFound && e.kind() != std::io::ErrorKind::NotADirectory);
            }
            remove_empty(&at, self.journal.changes.iter().map(|c| c.path.as_str()));
        }
        if !left {
            let _ = fs::remove_file(self.work.join(JOURNAL));
            remove_if_empty(&self.work);
            if self.journal.step == Step::Done && self.uninstalls() {
                remove_empty(&self.dir, self.journal.changes.iter().map(|c| c.path.as_str()));
            }
        }
        !left
    }

    /// What there is to delete once the programs in it have ended: files, then folders.
    fn leftovers(&self) -> (Vec<PathBuf>, Vec<PathBuf>) {
        let old = self.work.join("old");
        let mut files: Vec<PathBuf> = self.journal.changes.iter().map(|c| old.join(&c.path)).filter(|p| p.exists()).collect();
        let mut dirs: Vec<PathBuf> = folders(self.journal.changes.iter().map(|c| c.path.as_str())).iter().map(|d| old.join(d)).collect();
        files.push(self.work.join(JOURNAL));
        dirs.extend([old, self.work.clone(), self.dir.clone()]);
        (files, dirs)
    }
}

fn work_folders(dir: &Path) -> Vec<PathBuf> {
    if is_link(dir) {
        return vec![];
    }
    let entries = fs::read_dir(dir).into_iter().flatten().flatten();
    entries.filter(|e| e.file_name().to_string_lossy().starts_with(WORK)).map(|e| e.path()).filter(|w| !is_link(w)).collect()
}

/// Those in @p dir with a list we can read.
fn begun(dir: &Path) -> Vec<Work> {
    work_folders(dir)
        .into_iter()
        .filter_map(|work| {
            let journal: Journal = serde_json::from_str(&fs::read_to_string(work.join(JOURNAL)).ok()?).ok()?;
            let safe = journal.changes.iter().map(|c| &c.path).chain(&journal.dirs).all(|p| super::package::inside(p) && no_links(dir, p).is_ok());
            safe.then(|| Work { dir: dir.into(), work, journal })
        })
        .collect()
}

/// Ends what a crash left: takes back changes that weren't all made, deletes files that were still in use. Some: what to tell
/// the user. Err: it can't be taken back now, and nothing may be changed here until it is.
pub fn recover(dir: &Path) -> Result<Option<String>, String> {
    let mut said = None;
    for mut w in begun(dir) {
        let uninstalls = w.uninstalls();
        let what = if uninstalls { "Uninstalling" } else { "The last installation" };
        let later = |e: String| format!("{what} was interrupted, and can't be taken back now ({e}). Close what uses the driver and start DriverKit again.");
        match w.journal.step {
            Step::Copying => {
                w.tidy();
                said = Some(format!("{what} was interrupted before it changed anything: do it again."));
            }
            Step::Swapping if w.all_made().map_err(later)? => {
                w.journal.step = Step::Done;
                w.write_journal().map_err(later)?;
                w.tidy();
                let rest = if uninstalls { "If the driver is still shown as installed, uninstall it again." } else { "The driver's files are all there: press Repair or Check files (Driver tab) for the rest." };
                said = Some(format!("{what} was interrupted at the end. {rest}"));
            }
            Step::Swapping => {
                let others = w.take_back(true).map_err(later)?;
                said = Some(if others.is_empty() {
                    format!("{what} was interrupted: the driver is back as it was before it.")
                } else {
                    format!("{what} was interrupted. These files are left as they are now, which isn't as before it: {}. Install or repair the driver to be sure it's whole.", some(&others))
                });
            }
            Step::Done | Step::Undone => {
                w.tidy();
            }
        }
    }
    sweep(dir);
    Ok(said)
}

/// Whether there is nothing in @p dir but our work folders: Uninstall leaves one while a program from there, such as this one,
/// still runs.
pub fn only_work(dir: &Path) -> bool {
    let ours: Vec<PathBuf> = begun(dir).into_iter().map(|w| w.work).collect();
    fs::read_dir(dir).is_ok_and(|mut d| d.all(|e| e.is_ok_and(|e| ours.contains(&e.path()))))
}

/// Work folders that a crash left without a list: before it was there, or when all else was deleted already.
fn sweep(dir: &Path) {
    for work in work_folders(dir).into_iter().filter(|w| !w.join(JOURNAL).exists()) {
        for e in fs::read_dir(&work).into_iter().flatten().flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if name.starts_with(".psvr2-") && name.ends_with(JOURNAL) {
                let _ = fs::remove_file(e.path()); // a list half written (replace_file)
            }
        }
        remove_if_empty(&work);
    }
}

/// What is left in @p dir of changes that are made (files, then folders): programs that still run, such as this one.
pub fn left(dir: &Path) -> (Vec<PathBuf>, Vec<PathBuf>) {
    let mut all = (vec![], vec![]);
    for w in begun(dir).into_iter().filter(|w| w.journal.step == Step::Done) {
        let (files, dirs) = w.leftovers();
        all.0.extend(files);
        all.1.extend(dirs);
    }
    all
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use std::cell::Cell;
    use std::os::windows::fs::OpenOptionsExt;

    pub const CRASH: &str = "crashed here";
    thread_local! {
        /// Stops before this change as a crash would: nothing is taken back.
        pub static CRASH_AT: Cell<Option<usize>> = const { Cell::new(None) };
        /// The same after so many steps: files copied, moved, or moved back.
        pub static STEPS: Cell<Option<usize>> = const { Cell::new(None) };
    }

    pub fn step() -> Result<(), String> {
        match STEPS.get() {
            Some(0) => return Err(CRASH.into()),
            Some(n) => STEPS.set(Some(n - 1)),
            None => {}
        }
        Ok(())
    }

    pub fn crashed() -> bool {
        STEPS.get() == Some(0)
    }

    /// What @p f gives when it crashes after @p n steps.
    pub fn stopped<R>(n: usize, f: impl FnOnce() -> R) -> R {
        STEPS.set(Some(n));
        let r = f();
        STEPS.set(None);
        r
    }

    /// All but our work folders.
    pub fn users(dir: &Path) -> Vec<(String, String)> {
        all(dir).into_iter().filter(|(p, _)| !p.starts_with(WORK)).collect()
    }

    /// SHA-256 of a text.
    fn sum(text: &str) -> Option<String> {
        let f = std::env::temp_dir().join(format!("dk-sum-{}-{:?}", std::process::id(), std::thread::current().id()));
        fs::write(&f, text).unwrap();
        let h = hash_of(&f).unwrap();
        fs::remove_file(&f).unwrap();
        Some(h)
    }

    pub fn folder(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("dk files {name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    /// All files and folders under @p dir, with the files' contents.
    pub fn all(dir: &Path) -> Vec<(String, String)> {
        fn walk(d: &Path, at: &str, out: &mut Vec<(String, String)>) {
            let mut e: Vec<_> = fs::read_dir(d).unwrap().flatten().collect();
            e.sort_by_key(|e| e.file_name());
            for e in e {
                let name = format!("{at}{}", e.file_name().to_string_lossy());
                if e.path().is_dir() && !is_link(&e.path()) {
                    out.push((format!("{name}/"), String::new()));
                    walk(&e.path(), &format!("{name}/"), out);
                } else {
                    out.push((name, fs::read_to_string(e.path()).unwrap_or_default()));
                }
            }
        }
        let mut out = vec![];
        walk(dir, "", &mut out);
        out
    }

    fn write(dir: &Path, files: &[(&str, &str)]) {
        for (p, t) in files {
            fs::create_dir_all(dir.join(p).parent().unwrap()).unwrap();
            fs::write(dir.join(p), t).unwrap();
        }
    }

    /// Files, some of them the user's, and changes to the others. Nothing is copied yet.
    fn begin_empty(d: &Path) -> Work {
        write(d, &[("a.txt", "a1"), ("sub/b.txt", "b1"), ("gone/c.txt", "c1"), ("sub/mine.txt", "mine"), ("photo.jpg", "mine")]);
        let c = |path: &str, new: &str, old: &str| Change { path: path.into(), new: sum(new).filter(|_| !new.is_empty()), old: sum(old).filter(|_| !old.is_empty()) };
        Work::new(d, vec![c("sub/b.txt", "b2", "b1"), c("more/deep/d.txt", "d2", ""), c("gone/c.txt", "", "c1"), c("a.txt", "a2", "a1")]).unwrap()
    }

    fn copy(w: &Work) -> Result<(), String> {
        for (p, t) in [("sub/b.txt", "b2"), ("more/deep/d.txt", "d2"), ("a.txt", "a2")] {
            fs::write(w.place(p)?, t).unwrap();
        }
        Ok(())
    }

    fn begin(d: &Path) -> Work {
        let w = begin_empty(d);
        copy(&w).unwrap();
        w
    }

    #[test]
    fn all_changes_or_none() {
        let d = folder("swap");
        begin(&d).swap().unwrap();
        let names = |d: &Path| all(d).into_iter().map(|(p, t)| if t.is_empty() { p } else { format!("{p}={t}") }).collect::<Vec<_>>();
        assert_eq!(names(&d), ["a.txt=a2", "gone/", "more/", "more/deep/", "more/deep/d.txt=d2", "photo.jpg=mine", "sub/", "sub/b.txt=b2", "sub/mine.txt=mine"]);
        // One that can't be moved: everything is as it was.
        let d = folder("undo");
        let w = begin(&d);
        let before = users(&d);
        let held = fs::OpenOptions::new().read(true).share_mode(0).open(d.join("a.txt")).unwrap();
        let e = w.swap().unwrap_err();
        assert!(e.contains("a.txt") && e.contains("Nothing was changed"), "{e}");
        drop(held);
        assert_eq!(all(&d), before);
    }

    /// A crash at every point, also while copying: the next start has the old files again, also when it is cut off itself, at
    /// every point too.
    #[test]
    fn a_crash_is_taken_back() {
        for at in 0.. {
            let d = folder("crash");
            let w = begin_empty(&d);
            let before = users(&d);
            if stopped(at, || copy(&w).and_then(|_| w.swap())).is_ok() {
                assert!(at > 8, "only {at} steps");
                break;
            }
            // All was moved: the new files, then.
            let made = !d.join("gone/c.txt").exists() && fs::read_to_string(d.join("a.txt")).is_ok_and(|t| t == "a2");
            for again in 0.. {
                let r = stopped(again, || recover(&d));
                if let Ok(said) = r {
                    assert!(said.is_some(), "stopped after {at} steps, then {again}");
                    break;
                }
            }
            if made {
                assert_eq!(fs::read_to_string(d.join("sub/b.txt")).unwrap(), "b2");
            } else {
                assert_eq!(all(&d), before, "stopped after {at} steps");
            }
            assert!(all(&d).iter().all(|(p, _)| !p.starts_with(WORK)));
            assert_eq!(recover(&d), Ok(None));
        }
    }

    /// What somebody has put in a file's place since the crash is left alone, and said; the other files are taken back.
    #[test]
    fn a_file_put_there_since_stays() {
        let d = folder("since");
        let w = begin(&d);
        CRASH_AT.set(Some(3));
        assert_eq!(w.swap().unwrap_err(), CRASH);
        CRASH_AT.set(None);
        write(&d, &[("sub/b.txt", "new, mine"), ("more/deep/d.txt", "mine too")]);
        let said = recover(&d).unwrap().unwrap();
        assert!(said.contains("sub/b.txt") && said.contains("more/deep/d.txt") && !said.contains("gone"), "{said}");
        let read = |p: &str| fs::read_to_string(d.join(p)).unwrap();
        assert_eq!([read("sub/b.txt"), read("more/deep/d.txt"), read("gone/c.txt"), read("a.txt")], ["new, mine", "mine too", "c1", "a1"]);
        assert!(all(&d).iter().all(|(p, _)| !p.starts_with(WORK)));
        // Changed between comparing and moving: not replaced either.
        let d = folder("just now");
        let w = begin(&d);
        write(&d, &[("a.txt", "mine now")]);
        let e = w.swap().unwrap_err();
        assert!(e.contains("a.txt was changed"), "{e}");
        assert_eq!(fs::read_to_string(d.join("a.txt")).unwrap(), "mine now");
        assert_eq!(fs::read_to_string(d.join("sub/b.txt")).unwrap(), "b1");
    }

    /// A file that is held can't be taken back: that stays open, and is done once it's free. Then it's over for good.
    #[test]
    fn a_held_file_is_taken_back_later() {
        let d = folder("held");
        let w = begin(&d);
        let before = users(&d);
        CRASH_AT.set(Some(3));
        assert_eq!(w.swap().unwrap_err(), CRASH);
        CRASH_AT.set(None);
        let held = fs::OpenOptions::new().read(true).share_mode(1).open(d.join("sub/b.txt")).unwrap();
        assert!(recover(&d).unwrap_err().contains("sub/b.txt"));
        drop(held);
        // This time it's all back, but a new file can't be deleted: the next start only does that.
        let held = fs::OpenOptions::new().read(true).share_mode(1).open(d.join(format!("{WORK}0/new/a.txt"))).unwrap();
        assert!(recover(&d).unwrap().unwrap().contains("back as it was"));
        assert_eq!(users(&d), before);
        write(&d, &[("sub/b.txt", "b2"), ("a.txt", "a2"), ("more/deep/d.txt", "d2")]); // installed since
        drop(held);
        assert_eq!(recover(&d), Ok(None));
        assert_eq!((fs::read_to_string(d.join("sub/b.txt")).unwrap(), fs::read_to_string(d.join("more/deep/d.txt")).unwrap()), ("b2".into(), "d2".into()));
        assert!(all(&d).iter().all(|(p, _)| !p.starts_with(WORK)));
    }

    /// Work folders cut off before their list was written.
    #[test]
    fn a_folder_without_a_list_goes() {
        let d = folder("no list");
        fs::create_dir_all(d.join(format!("{WORK}0"))).unwrap();
        write(&d, &[(&format!("{WORK}1/.psvr2-1234-{JOURNAL}"), "{\"st")]);
        assert_eq!(recover(&d), Ok(None));
        assert!(all(&d).is_empty());
    }

    #[test]
    fn links_are_not_followed() {
        let (d, other) = (folder("links"), folder("elsewhere"));
        write(&other, &[("b.txt", "not ours")]);
        assert!(std::process::Command::new("cmd").args(["/d", "/c", "mklink", "/J"]).arg(d.join("sub")).arg(&other).stdout(std::process::Stdio::null()).status().unwrap().success());
        assert!(is_link(&d.join("sub")));
        assert!(Work::new(&d, vec![Change { path: "sub/b.txt".into(), new: None, old: sum("not ours") }]).is_err());
        remove_empty(&d, ["sub/b.txt"].into_iter());
        assert!(d.join("sub").exists() && other.join("b.txt").exists());
        let _ = fs::remove_dir(d.join("sub"));
    }

    /// Someone else's folder with our name for work folders, or a list that names files outside, does nothing.
    #[test]
    fn only_our_own_list_counts() {
        let d = folder("list");
        write(&d, &[("a.txt", "a"), (&format!("{WORK}0/notes.txt"), "mine"), (&format!("{WORK}1/{JOURNAL}"), r#"{"step":"Done","changes":[{"path":"../../a.txt","new":null,"old":"00"}],"dirs":[]}"#)]);
        let before = all(&d);
        assert_eq!(recover(&d), Ok(None));
        assert_eq!(all(&d), before);
        // The same list with a path that is ours counts.
        let list = d.join(format!("{WORK}1/{JOURNAL}"));
        fs::write(&list, r#"{"step":"Done","changes":[{"path":"b.txt","new":null,"old":"00"}],"dirs":[]}"#).unwrap();
        assert_eq!(recover(&d), Ok(None));
        assert!(!list.exists() && d.join("a.txt").exists());
    }
}
