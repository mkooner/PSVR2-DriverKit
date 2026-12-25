// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! The installed app where Windows looks for apps: its Start menu entry (build-driver.sh makes the one on Linux) and its line
//! in Settings > Apps > Installed apps, both with the app's icon. All of it for this user only, and only entries of our own
//! are ever changed or removed.

use super::package::{Package, APP};
use super::{same_path, text, wide};
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use windows::core::{Interface, HSTRING, PWSTR};
use windows::Win32::Storage::EnhancedStorage::PKEY_AppUserModel_ID;
use windows::Win32::System::Com::StructuredStorage::{PropVariantToStringAlloc, PROPVARIANT};
use windows::Win32::System::Com::{CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, IPersistFile, CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED, STGM_READ};
use windows::Win32::UI::Shell::PropertiesSystem::IPropertyStore;
use windows::Win32::UI::Shell::{IShellLinkW, ShellLink};
use windows_sys::Win32::Foundation::{ERROR_SUCCESS};
use windows_sys::Win32::System::Registry::*;

/// Who we are for the taskbar: with the same name on the Start menu entry, a pinned entry and the window are one button.
pub const APP_ID: &str = "mkooner.PSVR2-DriverKit";
/// How Installed apps starts us (win::start).
pub const UNINSTALL: &str = "--uninstall";

const NAME: &str = "PSVR2-DriverKit";
const APPS: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall";

/// This program, for the taskbar. Before its first window.
pub fn say_who_we_are() {
    // SAFETY: a valid text.
    unsafe { windows_sys::Win32::UI::Shell::SetCurrentProcessExplicitAppUserModelID(wide(APP_ID).as_ptr()) };
}

/// Both entries for the package in @p dir. What couldn't be done: the driver works without them.
pub fn add(dir: &Path, p: &Package) -> Vec<String> {
    let link = start_menu().ok_or("Windows doesn't say where the Start menu is".to_string()).and_then(|m| add_link(&m, dir));
    let entry = apps().and_then(|a| add_app(&a, dir, p));
    [link.map_err(|e| format!("No Start menu entry: {e}")), entry.map_err(|e| format!("No line in Installed apps: {e}"))].into_iter().filter_map(Result::err).collect()
}

/// The folder of the installed one, as Installed apps has it.
pub fn installed_in() -> Option<String> {
    apps().ok()?.read("InstallLocation")
}

/// Takes them away again, if they're those of the driver in @p dir.
pub fn remove(dir: &Path) {
    if let Some(link) = start_menu().map(|m| link_file(&m)) {
        if link_of(&link).is_some_and(|(id, target)| id == APP_ID && same_path(target, dir.join(APP))) {
            let _ = std::fs::remove_file(link);
        }
    }
    if let Ok(a) = apps() {
        if a.read("InstallLocation").is_some_and(|d| same_path(d, dir)) {
            a.remove();
        }
    }
}

/// A folder with a Start menu and a registry file of its own, for tests: never the user's. DRIVERKIT_TEST_PROFILE names one for a
/// built app.
fn test_profile() -> Option<PathBuf> {
    if cfg!(test) { Some(super::local_app_data()) } else { std::env::var_os("DRIVERKIT_TEST_PROFILE").filter(|v| !v.is_empty()).map(PathBuf::from) }
}

/*
 * The Start menu.
 */

fn start_menu() -> Option<PathBuf> {
    if let Some(d) = test_profile() {
        return Some(d.join("Start Menu"));
    }
    use windows::core::PCWSTR;
    use windows_sys::Win32::UI::Shell::{FOLDERID_Programs, SHGetKnownFolderPath};
    let mut p = null_mut();
    // SAFETY: Windows gives a text that ends with a NUL, or null; it's freed either way.
    unsafe {
        let ok = SHGetKnownFolderPath(&FOLDERID_Programs, 0, null_mut(), &mut p) >= 0 && !p.is_null();
        let dir = ok.then(|| PathBuf::from(PCWSTR(p).to_string().unwrap_or_default())).filter(|d| d.is_absolute());
        CoTaskMemFree(Some(p as *const _));
        dir
    }
}

fn link_file(menu: &Path) -> PathBuf {
    menu.join(format!("{NAME}.lnk"))
}

/// Windows' own shortcut object, on a thread that has COM for the time of @p f.
fn with_link<R>(f: impl FnOnce(&IShellLinkW) -> windows::core::Result<R>) -> windows::core::Result<R> {
    // SAFETY: CoUninitialize only after a CoInitializeEx that worked (also "was already"), and after the object is gone.
    unsafe {
        let com = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
        let r = CoCreateInstance::<_, IShellLinkW>(&ShellLink, None, CLSCTX_INPROC_SERVER).and_then(|l| f(&l));
        if com.is_ok() {
            CoUninitialize();
        }
        r
    }
}

fn add_link(menu: &Path, dir: &Path) -> Result<(), String> {
    let file = link_file(menu);
    if file.exists() && link_of(&file).is_none_or(|(id, _)| id != APP_ID) {
        return Err(format!("{} is there already, and isn't ours", file.display()));
    }
    std::fs::create_dir_all(menu).map_err(|e| e.to_string())?;
    let app = dir.join(APP);
    // SAFETY: valid texts for the time of each call.
    with_link(|l| unsafe {
        l.SetPath(&HSTRING::from(app.as_path()))?;
        l.SetWorkingDirectory(&HSTRING::from(dir))?;
        l.SetIconLocation(&HSTRING::from(app.as_path()), 0)?;
        l.SetDescription(&HSTRING::from("PS VR2 driver: SteamVR, OpenXR apps, settings"))?;
        let s: IPropertyStore = l.cast()?;
        s.SetValue(&PKEY_AppUserModel_ID, &PROPVARIANT::from(APP_ID))?;
        s.Commit()?;
        l.cast::<IPersistFile>()?.Save(&HSTRING::from(file.as_path()), true)
    })
    .map_err(|e| e.message().to_string())
}

/// A shortcut's app ID and program.
fn link_of(file: &Path) -> Option<(String, PathBuf)> {
    // SAFETY: valid texts, a buffer of its length; the text Windows gives is freed.
    with_link(|l| unsafe {
        l.cast::<IPersistFile>()?.Load(&HSTRING::from(file), STGM_READ)?;
        let id: PWSTR = PropVariantToStringAlloc(&l.cast::<IPropertyStore>()?.GetValue(&PKEY_AppUserModel_ID)?)?;
        let name = id.to_string().unwrap_or_default();
        CoTaskMemFree(Some(id.0 as *const _));
        let mut path = [0u16; 1024];
        l.GetPath(&mut path, null_mut(), 0)?;
        Ok((name, PathBuf::from(text(&path))))
    })
    .ok()
}

/*
 * Installed apps.
 */

/// Our line there, in @p root: not opened yet, it may not be there.
struct Apps(HKEY);

impl Drop for Apps {
    fn drop(&mut self) {
        // SAFETY: our own key, or a root one, which ignores it.
        unsafe { RegCloseKey(self.0) };
    }
}

fn apps() -> Result<Apps, String> {
    let Some(d) = test_profile() else { return open(HKEY_CURRENT_USER, APPS).map(Apps) };
    let file = d.join("registry");
    let _ = std::fs::create_dir_all(d);
    let mut key = null_mut();
    // SAFETY: a valid text; the key is closed by Apps.
    match unsafe { RegLoadAppKeyW(wide(file).as_ptr(), &mut key, KEY_ALL_ACCESS, 0, 0) } {
        ERROR_SUCCESS => Ok(Apps(key)),
        e => Err(said(e)),
    }
}

fn said(e: u32) -> String {
    std::io::Error::from_raw_os_error(e as i32).to_string()
}

fn open(root: HKEY, name: &str) -> Result<HKEY, String> {
    let mut key = null_mut();
    // SAFETY: a valid text; the key is closed by who asked for it.
    match unsafe { RegCreateKeyExW(root, wide(name).as_ptr(), 0, null(), REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, null(), &mut key, null_mut()) } {
        ERROR_SUCCESS => Ok(key),
        e => Err(said(e)),
    }
}

impl Apps {
    fn read(&self, value: &str) -> Option<String> {
        super::registry_text(self.0, NAME, value)
    }

    fn remove(&self) {
        // SAFETY: a valid text. Only our own key, and what's in it.
        unsafe { RegDeleteTreeW(self.0, wide(NAME).as_ptr()) };
    }
}

fn add_app(apps: &Apps, dir: &Path, p: &Package) -> Result<(), String> {
    let app = dir.join(APP).display().to_string();
    let texts = [
        ("DisplayName", NAME.to_string()),
        ("DisplayVersion", p.version.clone()),
        ("DisplayIcon", format!("{app},0")),
        ("Publisher", "Mehrab Kooner".into()),
        ("InstallLocation", dir.display().to_string()),
        ("UninstallString", format!("\"{app}\" {UNINSTALL}")),
        ("URLInfoAbout", "https://github.com/mkooner/PSVR2-DriverKit".into()),
    ];
    let numbers = [("EstimatedSize", (p.files.iter().map(|f| f.size).sum::<u64>() / 1024) as u32), ("NoModify", 1), ("NoRepair", 1)];
    let key = open(apps.0, NAME)?;
    let set = |name: &str, kind: u32, data: &[u8]| {
        // SAFETY: a valid name, and the data with its length.
        match unsafe { RegSetValueExW(key, wide(name).as_ptr(), 0, kind, data.as_ptr(), data.len() as u32) } {
            ERROR_SUCCESS => Ok(()),
            e => Err(said(e)),
        }
    };
    let texts = texts.iter().map(|(n, v)| set(n, REG_SZ, &wide(v).iter().flat_map(|c| c.to_le_bytes()).collect::<Vec<_>>()));
    let r = texts.chain(numbers.iter().map(|(n, v)| set(n, REG_DWORD, &v.to_le_bytes()))).collect::<Result<Vec<_>, _>>();
    // SAFETY: our own key.
    unsafe { RegCloseKey(key) };
    if r.is_err() {
        apps.remove(); // not half a line
    }
    r.map(|_| ())
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::win::package::File;

    /// Both entries, as a test's Windows has them: the shortcut's program, and the folder in Installed apps.
    pub fn entries() -> (Option<PathBuf>, Option<String>) {
        (link_of(&link_file(&start_menu().unwrap())).map(|(_, t)| t), installed_in())
    }

    #[test]
    fn start_menu_and_installed_apps() {
        let _turn = crate::win::tests::PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        let before = std::env::var("LOCALAPPDATA").ok();
        let d = std::env::temp_dir().join(format!("dk-shell-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::env::set_var("LOCALAPPDATA", d.join("local"));
        let (one, two) = (d.join("one ä"), d.join("two"));
        for dir in [&one, &two] {
            std::fs::create_dir_all(dir).unwrap();
            std::fs::write(dir.join(APP), "x").unwrap();
        }
        let files = vec![File { path: APP.into(), size: 5000, sha256: String::new() }];
        let p = Package { format: 1, name: NAME.into(), version: "1.2".into(), commit: String::new(), date: String::new(), files };
        assert_eq!(entries(), (None, None));
        assert!(add(&one, &p).is_empty());
        assert_eq!(entries(), (Some(one.join(APP)), Some(one.display().to_string())));
        {
            let a = apps().unwrap();
            assert_eq!(a.read("DisplayVersion").unwrap(), "1.2");
            assert_eq!(a.read("DisplayIcon").unwrap(), format!("{},0", one.join(APP).display()));
            assert_eq!(a.read("UninstallString").unwrap(), format!("\"{}\" --uninstall", one.join(APP).display()));
        }
        remove(&two); // another folder's: nothing is ours there
        assert!(entries().0.is_some() && entries().1.is_some());
        assert!(add(&two, &p).is_empty()); // the newest install has them
        assert_eq!(entries().0, Some(two.join(APP)));
        remove(&one);
        assert!(entries().0.is_some());
        remove(Path::new(&two.display().to_string().to_uppercase())); // the same folder
        assert_eq!(entries(), (None, None));
        // Someone else's entry of that name stays, and the rest is done.
        let link = link_file(&start_menu().unwrap());
        std::fs::write(&link, "not ours").unwrap();
        let notes = add(&one, &p);
        assert!(notes.len() == 1 && notes[0].contains("isn't ours"), "{notes:?}");
        remove(&one);
        assert_eq!(std::fs::read_to_string(&link).unwrap(), "not ours");
        assert_eq!(apps().unwrap().read("InstallLocation"), None);
        match before {
            Some(v) => std::env::set_var("LOCALAPPDATA", v),
            None => std::env::remove_var("LOCALAPPDATA"),
        }
        let _ = std::fs::remove_dir_all(&d);
    }
}
