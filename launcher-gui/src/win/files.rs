// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! Changing the files of an install folder all at once or not at all. New files are made ready in a work folder inside it
//! first; then files only change places (also ones that are in use: Windows lets them be renamed, not replaced), with a
//! list of it on the disk, so that what was begun is taken back, now or after a crash at the next start.
//!
//! The rule for the user's own files, which may be in that folder too: nothing is deleted, moved or replaced that isn't
//! named by the caller, a folder only goes when it's empty, and links to other folders aren't followed.

use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};

const WORK: &str = ".psvr2-driverkit-work-";
const JOURNAL: &str = "journal.json";

/// One file, by its path in the folder.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Change {
    pub path: String,
    /// A new one takes its place (else it only goes).
    pub new: bool,
    /// There was one.
    pub old: bool,
}

#[derive(Serialize, Deserialize)]
struct Journal {
    /// All changes are made: only the old files are left to delete.
    done: bool,
    changes: Vec<Change>,
    /// Folders that weren't there before, the outer ones first.
    dirs: Vec<String>,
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
        let mut dirs = folders(changes.iter().filter(|c| c.new).map(|c| c.path.as_str()));
        dirs.reverse();
        dirs.retain(|d| !dir.join(d).exists());
        fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        // Ours alone: made now, under a name that wasn't there.
        let work = (0..1000).map(|n| dir.join(format!("{WORK}{n}"))).find(|w| fs::create_dir(w).is_ok()).ok_or(format!("Nothing can be written in {}.", dir.display()))?;
        let w = Work { dir: dir.into(), work, journal: Journal { done: false, changes, dirs } };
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
        let file = self.work.join("new").join(path);
        file.parent().map_or(Ok(()), fs::create_dir_all).map_err(|e| format!("{}: {e}", file.display()))?;
        Ok(file)
    }

    /// Whether @p path is one of the changes, with a new file.
    pub fn changes(&self, path: &str) -> bool {
        self.journal.changes.iter().any(|c| c.new && c.path == path)
    }

    /// Not to be done after all: what was made ready goes again.
    pub fn give_up(self) {
        self.tidy();
    }

    /// Makes the changes. Err: none is made.
    pub fn swap(mut self) -> Result<(), String> {
        let made = self.make_all();
        #[cfg(test)]
        if made.as_ref().is_err_and(|e| e == tests::CRASH) {
            return Err(tests::CRASH.into());
        }
        if let Err(e) = made.and_then(|_| {
            self.journal.done = true;
            self.write_journal()
        }) {
            self.journal.done = false;
            return Err(match self.undo() {
                Ok(()) => {
                    self.tidy();
                    format!("{e}. Nothing was changed.")
                }
                Err(u) => format!("{e}. It couldn't be taken back yet ({u}): close DriverKit and start it again."),
            });
        }
        self.tidy();
        Ok(())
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
            let file = self.dir.join(&c.path);
            if c.old {
                let old = self.work.join("old").join(&c.path);
                let r = old.parent().map_or(Ok(()), fs::create_dir_all).and_then(|_| fs::rename(&file, &old));
                r.map_err(|e| format!("Couldn't move {}: {e}", c.path))?;
            }
            if c.new {
                // Something that wasn't there a moment ago isn't ours.
                if fs::symlink_metadata(&file).is_ok() {
                    return Err(format!("{} is in the way", c.path));
                }
                fs::rename(self.work.join("new").join(&c.path), &file).map_err(|e| format!("Couldn't write {}: {e}", c.path))?;
            }
        }
        Ok(())
    }

    /// Everything back where it was; can be done again if it was interrupted.
    fn undo(&self) -> Result<(), String> {
        for c in self.journal.changes.iter().rev() {
            let (file, new, old) = (self.dir.join(&c.path), self.work.join("new").join(&c.path), self.work.join("old").join(&c.path));
            let there = |p: &Path| fs::symlink_metadata(p).is_ok();
            let moved = !c.old || there(&old);
            if c.new && moved && !there(&new) && there(&file) {
                fs::rename(&file, &new).map_err(|e| format!("{}: {e}", c.path))?;
            }
            if there(&old) {
                fs::rename(&old, &file).map_err(|e| format!("{}: {e}", c.path))?;
            }
        }
        for d in self.journal.dirs.iter().rev() {
            remove_if_empty(&self.dir.join(d));
        }
        Ok(())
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

/// The work folders in @p dir, with a list we can read.
fn begun(dir: &Path) -> Vec<Work> {
    if is_link(dir) {
        return vec![];
    }
    let entries = fs::read_dir(dir).into_iter().flatten().flatten();
    let works = entries.filter(|e| e.file_name().to_string_lossy().starts_with(WORK)).map(|e| e.path()).filter(|w| !is_link(w));
    works
        .filter_map(|work| {
            let journal: Journal = serde_json::from_str(&fs::read_to_string(work.join(JOURNAL)).ok()?).ok()?;
            let safe = journal.changes.iter().map(|c| &c.path).chain(&journal.dirs).all(|p| super::package::inside(p) && no_links(dir, p).is_ok());
            safe.then(|| Work { dir: dir.into(), work, journal })
        })
        .collect()
}

/// Ends what a crash left: takes back changes that weren't all made, deletes old files that were still in use. Some: what to
/// tell the user.
pub fn recover(dir: &Path) -> Option<String> {
    let mut said = None;
    for w in begun(dir) {
        if !w.journal.done {
            said = Some(match w.undo() {
                Ok(()) => "The last installation was interrupted: the driver is back as it was before it.".to_string(),
                Err(e) => {
                    return Some(format!("The last installation was interrupted, and can't be taken back now ({e}). Close what uses the driver and start DriverKit again."));
                }
            });
        }
        w.tidy();
    }
    said
}

/// What is left in @p dir of changes that are made (files, then folders): programs that still run, such as this one.
pub fn left(dir: &Path) -> (Vec<PathBuf>, Vec<PathBuf>) {
    let mut all = (vec![], vec![]);
    for w in begun(dir).into_iter().filter(|w| w.journal.done) {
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

    fn begin(d: &Path) -> Work {
        write(d, &[("a.txt", "a1"), ("sub/b.txt", "b1"), ("gone/c.txt", "c1"), ("sub/mine.txt", "mine"), ("photo.jpg", "mine")]);
        let c = |path: &str, new, old| Change { path: path.into(), new, old };
        let w = Work::new(d, vec![c("sub/b.txt", true, true), c("more/deep/d.txt", true, false), c("gone/c.txt", false, true), c("a.txt", true, true)]).unwrap();
        for (p, t) in [("sub/b.txt", "b2"), ("more/deep/d.txt", "d2"), ("a.txt", "a2")] {
            fs::write(w.place(p).unwrap(), t).unwrap();
        }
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
        let before: Vec<_> = all(&d).into_iter().filter(|(p, _)| !p.starts_with(WORK)).collect();
        let held = fs::OpenOptions::new().read(true).share_mode(0).open(d.join("a.txt")).unwrap();
        let e = w.swap().unwrap_err();
        assert!(e.contains("a.txt") && e.contains("Nothing was changed"), "{e}");
        drop(held);
        assert_eq!(all(&d), before);
    }

    /// A crash at every point: the next start has the old files again, also when the first try at that is cut off too.
    #[test]
    fn a_crash_is_taken_back() {
        for at in 0..4 {
            let d = folder(&format!("crash{at}"));
            let w = begin(&d);
            let before: Vec<_> = all(&d).into_iter().filter(|(p, _)| !p.starts_with(WORK)).collect();
            CRASH_AT.set(Some(at));
            assert_eq!(w.swap().unwrap_err(), CRASH);
            CRASH_AT.set(None);
            assert!(recover(&d).unwrap().contains("back as it was"));
            assert_eq!(all(&d), before, "stopped before change {at}");
            assert_eq!(recover(&d), None);
        }
    }

    #[test]
    fn links_are_not_followed() {
        let (d, other) = (folder("links"), folder("elsewhere"));
        write(&other, &[("b.txt", "not ours")]);
        assert!(std::process::Command::new("cmd").args(["/d", "/c", "mklink", "/J"]).arg(d.join("sub")).arg(&other).stdout(std::process::Stdio::null()).status().unwrap().success());
        assert!(is_link(&d.join("sub")));
        assert!(Work::new(&d, vec![Change { path: "sub/b.txt".into(), new: false, old: true }]).is_err());
        remove_empty(&d, ["sub/b.txt"].into_iter());
        assert!(d.join("sub").exists() && other.join("b.txt").exists());
        let _ = fs::remove_dir(d.join("sub"));
    }

    /// Someone else's folder with our name for work folders, or a list that names files outside, does nothing.
    #[test]
    fn only_our_own_list_counts() {
        let d = folder("list");
        write(&d, &[("a.txt", "a"), (&format!("{WORK}0/notes.txt"), "mine"), (&format!("{WORK}1/{JOURNAL}"), r#"{"done":true,"changes":[{"path":"../../a.txt","new":false,"old":true}],"dirs":[]}"#)]);
        let before = all(&d);
        assert_eq!(recover(&d), None);
        assert_eq!(all(&d), before);
    }
}
