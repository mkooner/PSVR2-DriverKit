// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! What DriverKit asks of Windows, where the rest of the app asks Linux (pgrep, /sys, bluetoothctl, kill, date, fc-match).
//! Nothing here opens the headset, and only shell.rs writes to the registry: our own line in Installed apps.

pub mod checks;
pub mod driver_tab;
pub mod drops;
pub mod files;
pub mod headset;
pub mod hid;
pub mod icon;
pub mod launcher;
pub mod package;
pub mod report;
pub mod shell;
pub mod steamvr;
pub mod tabs;
pub mod texts;
pub mod tray;

use std::ffi::{c_void, OsStr};
use std::fs;
use std::os::windows::ffi::OsStrExt;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::ptr::{null, null_mut};
use std::sync::atomic::Ordering;
use windows_sys::Win32::Devices::Bluetooth::*;
use windows_sys::Win32::Devices::DeviceAndDriverInstallation::*;
use windows_sys::Win32::Foundation::*;
use windows_sys::Win32::Storage::FileSystem::{CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING};
use windows_sys::Win32::System::Console::*;
use windows_sys::Win32::System::Diagnostics::ToolHelp::*;
use windows_sys::Win32::System::Registry::*;
use windows_sys::Win32::System::SystemInformation::GetLocalTime;
use windows_sys::Win32::System::Threading::{OpenProcess, SetProcessShutdownParameters, QueryFullProcessImageNameW, WaitForSingleObject, CREATE_NEW_PROCESS_GROUP, CREATE_NO_WINDOW, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE};
use windows_sys::Win32::System::Time::{FileTimeToSystemTime, SystemTimeToTzSpecificLocalTime};
use windows_sys::Win32::UI::HiDpi::{SetProcessDpiAwarenessContext, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2};
use windows_sys::Win32::UI::WindowsAndMessaging::*;

pub const SERVICE: &str = "monado-service";
/// In SteamVR's folder: what starts it.
pub const VR_STARTUP: &str = r"bin\win64\vrstartup.exe";

/// main's first step. Some: this was only a helper, end with that code.
pub fn start(args: &[String]) -> Option<i32> {
    if let Some(code) = helper(args) {
        return Some(code);
    }
    use_callers_console();
    shell::say_who_we_are();
    tray::ASKED_TO_UNINSTALL.store(args.iter().any(|a| a == shell::UNINSTALL), Ordering::SeqCst);
    // The window library says this too, but only with its first window: the tray's icon would have the wrong size.
    // SAFETY: a constant.
    unsafe { SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) };
    // DriverKit is told of the end of the session before programs of the usual level (0x280), so before its monado-service.
    // SAFETY: numbers.
    unsafe { SetProcessShutdownParameters(0x300, 0) };
    launcher::after_the_other(args);
    None
}

pub fn wide(s: impl AsRef<OsStr>) -> Vec<u16> {
    s.as_ref().encode_wide().chain([0]).collect()
}

/// The text in @p buf, up to its first NUL.
pub fn text(buf: &[u16]) -> String {
    String::from_utf16_lossy(&buf[..buf.iter().position(|c| *c == 0).unwrap_or(buf.len())])
}

/// The texts in @p buf, each with a NUL after it.
fn texts(buf: &[u16]) -> Vec<String> {
    buf.split(|c| *c == 0).filter(|s| !s.is_empty()).map(String::from_utf16_lossy).collect()
}

/// Where Windows keeps what is under ~/.config and ~/.local/share on Linux: %LOCALAPPDATA%, where the driver looks too
/// (u_file.cpp).
pub fn local_app_data() -> PathBuf {
    let set = |k: &str| std::env::var_os(k).filter(|v| !v.is_empty()).map(PathBuf::from);
    set("LOCALAPPDATA").or_else(|| set("USERPROFILE").map(|h| h.join("AppData").join("Local"))).unwrap_or_default()
}

/*
 * Programs.
 */

/// A program without a console window of its own popping up, in a group of its own (for [`ask_to_end`]).
pub fn quiet(cmd: &mut Command) -> &mut Command {
    cmd.creation_flags(CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP)
}

/// The running programs with this name (without .exe).
pub fn process_ids(name: &str) -> Vec<u32> {
    let want = format!("{name}.exe");
    let mut found = vec![];
    // SAFETY: the entry has its size, the snapshot is closed.
    unsafe {
        let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snapshot == INVALID_HANDLE_VALUE {
            return found;
        }
        let mut e: PROCESSENTRY32W = std::mem::zeroed();
        e.dwSize = size_of::<PROCESSENTRY32W>() as u32;
        let mut more = Process32FirstW(snapshot, &mut e);
        while more != 0 {
            if text(&e.szExeFile).eq_ignore_ascii_case(&want) {
                found.push(e.th32ProcessID);
            }
            more = Process32NextW(snapshot, &mut e);
        }
        CloseHandle(snapshot);
    }
    found
}

/// The programs that run from exactly this file. Others of the same name can be someone else's.
pub fn processes_of(program: &Path) -> Vec<u32> {
    let name = program.file_stem().unwrap_or_default().to_string_lossy();
    let same = |p: &Path| fs::canonicalize(p).ok().filter(|p| fs::canonicalize(program).is_ok_and(|q| q == *p)).is_some();
    process_ids(&name).into_iter().filter(|pid| program_of(*pid).is_some_and(|p| same(&p))).collect()
}

fn program_of(pid: u32) -> Option<PathBuf> {
    let (mut buf, mut len) = ([0u16; 1024], 1024);
    // SAFETY: a buffer of the length that is passed; the handle is checked and closed.
    let ok = unsafe {
        let p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if p.is_null() {
            return None;
        }
        let ok = QueryFullProcessImageNameW(p, 0, buf.as_mut_ptr(), &mut len) != 0;
        CloseHandle(p);
        ok
    };
    ok.then(|| PathBuf::from(text(&buf)))
}

pub fn process_running(name: &str) -> bool {
    !process_ids(name).is_empty()
}

/// Whether program @p pid still runs: ours or not.
pub fn runs(pid: u32) -> bool {
    // SAFETY: the handle is checked and closed.
    unsafe {
        let p = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
        if p.is_null() {
            return GetLastError() == ERROR_ACCESS_DENIED;
        }
        let ended = WaitForSingleObject(p, 0) == WAIT_OBJECT_0;
        CloseHandle(p);
        !ended
    }
}

/// Whether both name the same place: Windows takes no notice of letter case, nor of / for \ or one at the end.
pub fn same_path(a: impl AsRef<Path>, b: impl AsRef<Path>) -> bool {
    let parts = |p: &Path| p.components().map(|c| c.as_os_str().to_string_lossy().to_lowercase()).collect::<Vec<_>>();
    parts(a.as_ref()) == parts(b.as_ref())
}

/// Asks it to end, whatever the signal's name: Windows has none.
pub fn signal(child: &Child, _: &str) {
    let pid = child.id();
    std::thread::spawn(move || ask_to_end(pid));
}

/// What a second copy of this program does in another program's console. A program can only be in one console at a time, so
/// DriverKit itself doesn't go there.
const HELPER: &str = "--in-console";
const KEY: &str = "key";
const BREAK: &str = "break";

/// main: this is that second copy. Its exit code, 0 for done.
pub fn helper(args: &[String]) -> Option<i32> {
    let at = args.iter().position(|a| a == HELPER)?;
    let pid = args.get(at + 2)?.parse().ok()?;
    Some(match args[at + 1].as_str() {
        KEY => press_enter(pid),
        BREAK => ctrl_break(pid),
        _ => 87, // ERROR_INVALID_PARAMETER
    } as i32)
}

fn run_helper(what: &str, pid: u32) -> bool {
    let Ok(me) = std::env::current_exe() else { return false };
    let mut cmd = Command::new(me);
    #[cfg(not(test))]
    cmd.args([HELPER, what, &pid.to_string()]);
    #[cfg(test)]
    cmd.args(["--exact", "win::tests::the_helper"]).env("DRIVERKIT_TEST_HELPER", format!("{HELPER} {what} {pid}"));
    quiet(&mut cmd).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).status().is_ok_and(|s| s.success())
}

/// Enter in the console of program @p pid; monado-service ends properly on a key (ipc_server_mainloop_windows.cpp), as it
/// does on Linux. False: it couldn't be pressed.
pub fn press_key(pid: u32) -> bool {
    run_helper(KEY, pid)
}

/// Leaves this program's console, if any, for that of program @p pid. 0 or Windows' error code.
fn enter_console(pid: u32) -> u32 {
    // SAFETY: no pointers.
    unsafe {
        FreeConsole();
        if AttachConsole(pid) == 0 {
            GetLastError().max(1)
        } else {
            0
        }
    }
}

fn press_enter(pid: u32) -> u32 {
    let e = enter_console(pid);
    if e != 0 {
        return e;
    }
    let key = |down: i32| {
        let k = KEY_EVENT_RECORD { bKeyDown: down, wRepeatCount: 1, wVirtualKeyCode: 0x0D, wVirtualScanCode: 0x1C, uChar: KEY_EVENT_RECORD_0 { UnicodeChar: 13 }, dwControlKeyState: 0 };
        INPUT_RECORD { EventType: KEY_EVENT as u16, Event: INPUT_RECORD_0 { KeyEvent: k } }
    };
    let (keys, mut written) = ([key(1), key(0)], 0);
    // SAFETY: two valid records, and a handle that is checked and closed.
    unsafe {
        let input = CreateFileW(wide("CONIN$").as_ptr(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, null(), OPEN_EXISTING, 0, null_mut());
        if input == INVALID_HANDLE_VALUE {
            return GetLastError().max(1);
        }
        let ok = WriteConsoleInputW(input, keys.as_ptr(), 2, &mut written) != 0 && written == 2;
        let e = GetLastError().max(1);
        CloseHandle(input);
        if ok { 0 } else { e }
    }
}

fn ctrl_break(pid: u32) -> u32 {
    let e = enter_console(pid);
    if e != 0 {
        return e;
    }
    // SAFETY: no pointers. Only the group of @p pid gets it.
    unsafe { if GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid) != 0 { 0 } else { GetLastError().max(1) } }
}

/// How long a program may take to end after its window was closed.
const CLOSES_WITHIN: u32 = 5000;

/// Asks program @p pid to end, as SIGTERM does: closes its windows; if it has none, or goes on without them (hello_xr does),
/// Ctrl+Break in its console. (That only for a program started in a group of its own.) Waits in between: not for the
/// window's thread.
pub fn ask_to_end(pid: u32) {
    struct Search {
        pid: u32,
        closed: bool,
    }
    unsafe extern "system" fn each(window: HWND, search: LPARAM) -> i32 {
        // SAFETY: @p search is the Search below, for as long as EnumWindows runs.
        unsafe {
            let s = &mut *(search as *mut Search);
            let mut pid = 0;
            GetWindowThreadProcessId(window, &mut pid);
            if pid == s.pid && IsWindowVisible(window) != 0 {
                s.closed |= PostMessageW(window, WM_CLOSE, 0, 0) != 0;
            }
        }
        1
    }
    let mut s = Search { pid, closed: false };
    // SAFETY: @p s outlives the call. While the handle is open, no other program gets this number.
    unsafe {
        let program = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
        if program.is_null() {
            return;
        }
        EnumWindows(Some(each), &mut s as *mut Search as LPARAM);
        if WaitForSingleObject(program, if s.closed { CLOSES_WITHIN } else { 0 }) != WAIT_OBJECT_0 {
            run_helper(BREAK, pid);
        }
        CloseHandle(program);
    }
}

/// Whether monado-service listens: its named pipe is there. Looks at the list of pipes, without connecting.
pub fn service_listens() -> bool {
    #[cfg(test)]
    if tests::LISTENS.load(std::sync::atomic::Ordering::SeqCst) {
        return true;
    }
    pipes_named("monado_comp_ipc")
}

fn pipes_named(part: &str) -> bool {
    fs::read_dir(r"\\.\pipe\").is_ok_and(|d| d.flatten().any(|e| e.file_name().to_string_lossy().contains(part)))
}

/// The console DriverKit was started from, for what --status and --check print: a program with a window has none by itself.
pub fn use_callers_console() {
    // SAFETY: no pointers. Redirected output already has its handle, which stays.
    unsafe {
        let out = GetStdHandle(STD_OUTPUT_HANDLE);
        if out.is_null() || out == INVALID_HANDLE_VALUE {
            AttachConsole(ATTACH_PARENT_PROCESS);
        }
    }
}

/*
 * Devices: from Windows' own lists, without opening any. The app's tests see none: what's plugged in is the user's.
 */

pub fn usb_present(vid: &str, pid: &str) -> bool {
    !cfg!(test) && present_devices(&format!("USB\\VID_{vid}&PID_{pid}")) > 0
}

/// How many devices with this hardware ID are connected now.
fn present_devices(id: &str) -> usize {
    let filter = wide(id.to_ascii_uppercase());
    let flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    let mut len = 0;
    // SAFETY: the buffer has the length that is passed.
    unsafe {
        if CM_Get_Device_ID_List_SizeW(&mut len, filter.as_ptr(), flags) != CR_SUCCESS || len == 0 {
            return 0;
        }
        let mut buf = vec![0u16; len as usize];
        if CM_Get_Device_ID_ListW(filter.as_ptr(), buf.as_mut_ptr(), len, flags) != CR_SUCCESS {
            return 0;
        }
        texts(&buf).len()
    }
}

/// The Sense controllers Windows knows, left and right: None: not paired, or no Bluetooth; else whether it's connected.
pub fn bt_controllers() -> (Option<bool>, Option<bool>) {
    if cfg!(test) { (None, None) } else { controllers_in(&bluetooth_devices()) }
}

fn controllers_in(devices: &[(String, bool)]) -> (Option<bool>, Option<bool>) {
    // One paired again can be there twice: connected counts.
    let of = |side: &str| devices.iter().filter(|(name, _)| name.contains("Sense Controller") && name.contains(side)).map(|(_, on)| *on).reduce(|a, b| a || b);
    (of("(L)"), of("(R)"))
}

/// The paired Bluetooth devices, and whether they're connected. Doesn't search for new ones.
fn bluetooth_devices() -> Vec<(String, bool)> {
    let mut found = vec![];
    // SAFETY: both structures have their size, the search is closed.
    unsafe {
        let mut p: BLUETOOTH_DEVICE_SEARCH_PARAMS = std::mem::zeroed();
        p.dwSize = size_of::<BLUETOOTH_DEVICE_SEARCH_PARAMS>() as u32;
        (p.fReturnAuthenticated, p.fReturnRemembered, p.fReturnConnected) = (1, 1, 1);
        let mut d: BLUETOOTH_DEVICE_INFO = std::mem::zeroed();
        d.dwSize = size_of::<BLUETOOTH_DEVICE_INFO>() as u32;
        let search = BluetoothFindFirstDevice(&p, &mut d);
        if search.is_null() {
            return found;
        }
        loop {
            if d.fAuthenticated != 0 || d.fRemembered != 0 {
                found.push((text(&d.szName), d.fConnected != 0));
            }
            if BluetoothFindNextDevice(search, &mut d) == 0 {
                break;
            }
        }
        BluetoothFindDeviceClose(search);
    }
    found
}

/*
 * The registry, only read here.
 */

fn registry_text(root: HKEY, key: &str, value: &str) -> Option<String> {
    let (key, value) = (wide(key), wide(value));
    let mut size = 0u32;
    // SAFETY: the second call gets a buffer of the size the first one asked for.
    unsafe {
        if RegGetValueW(root, key.as_ptr(), value.as_ptr(), RRF_RT_REG_SZ, null_mut(), null_mut(), &mut size) != ERROR_SUCCESS {
            return None;
        }
        let mut buf = vec![0u16; (size as usize).div_ceil(2)];
        if RegGetValueW(root, key.as_ptr(), value.as_ptr(), RRF_RT_REG_SZ, null_mut(), buf.as_mut_ptr() as *mut c_void, &mut size) != ERROR_SUCCESS {
            return None;
        }
        Some(text(&buf)).filter(|t| !t.is_empty())
    }
}

/// The PC's active OpenXR runtime (its manifest), which apps use without XR_RUNTIME_JSON. For all users: there is none per
/// user on Windows, and changing it needs an administrator.
pub fn active_openxr_runtime() -> Option<PathBuf> {
    registry_text(HKEY_LOCAL_MACHINE, r"SOFTWARE\Khronos\OpenXR\1", "ActiveRuntime").map(PathBuf::from)
}

/// Steam's install folder, as Steam tells Windows.
pub fn steam_root() -> Option<PathBuf> {
    registry_text(HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath")
        .or_else(|| registry_text(HKEY_CURRENT_USER, r"SOFTWARE\Valve\Steam", "SteamPath"))
        .map(|p| PathBuf::from(p.replace('/', "\\")))
}

/// Steam and SteamVR's folder in any of its libraries, and what to say about it.
pub fn detect_steam() -> (Option<PathBuf>, Option<PathBuf>, String) {
    let Some(root) = steam_root().filter(|r| r.join("steamapps").is_dir()) else {
        return (None, None, "Steam not found (its folder isn't in the registry, or is gone)".into());
    };
    for lib in crate::steam_libraries(&root) {
        let vr = lib.join(r"steamapps\common\SteamVR");
        if vr.join(VR_STARTUP).is_file() {
            let note = format!("Steam at {}, SteamVR in library {}", root.display(), lib.display());
            return (Some(root), Some(vr), note);
        }
    }
    let note = format!("Steam at {}, but SteamVR isn't installed in any of its libraries", root.display());
    (Some(root), None, note)
}

/// Steam's folder: the one from Settings, else where Windows says it is.
pub fn steam_folder(set: &str) -> PathBuf {
    Some(PathBuf::from(set.trim())).filter(|p| !p.as_os_str().is_empty()).or_else(steam_root).unwrap_or_default()
}

/// SteamVR's settings file, in the config folder openvrpaths.vrpath names, else Steam's.
pub fn steamvr_settings_file(steam: &str) -> PathBuf {
    let told = fs::read_to_string(crate::openvrpaths_file()).ok().and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok());
    let config = told.and_then(|v| v["config"].get(0).and_then(|c| c.as_str()).map(PathBuf::from));
    config.unwrap_or_else(|| steam_folder(steam).join("config")).join("steamvr.vrsettings")
}

/// SteamVR's compositor: in the folder from Settings, else where Steam has SteamVR.
pub fn compositor_launcher(_: &str, steamvr: &str) -> Option<PathBuf> {
    let set = Some(PathBuf::from(steamvr.trim())).filter(|d| !d.as_os_str().is_empty());
    set.or_else(|| detect_steam().1).map(|d| d.join(r"bin\win64\vrcompositor.exe")).filter(|l| l.is_file())
}

pub fn high_priority_state(_: Option<&Path>) -> Result<bool, &'static str> {
    Err("Only on Linux: it's a capability (CAP_SYS_NICE) Windows doesn't have")
}

/// Whether there is a driver for SteamVR. (No container on Windows: nothing else can be missing from it.)
pub fn container_problems(plugin: &Path) -> Result<Vec<String>, String> {
    match ["driver.vrdrivermanifest", r"bin\win64\driver_monado_psvr2.dll"].iter().map(|f| plugin.join(f)).find(|f| !f.is_file()) {
        Some(f) => Err(format!("{} is missing", f.display())),
        None => Ok(vec![]),
    }
}

/// Replaces a file in one step, as main.rs's; Windows only writes a file through to the disk for who may write to it.
pub fn replace_file(path: &Path, text: &str) -> std::io::Result<()> {
    let real = fs::canonicalize(path).unwrap_or_else(|_| path.to_path_buf());
    let tmp = real.with_file_name(format!(".psvr2-{}-{}", std::process::id(), real.file_name().unwrap_or_default().to_string_lossy()));
    let done = fs::write(&tmp, text).and_then(|_| fs::OpenOptions::new().write(true).open(&tmp)?.sync_all()).and_then(|_| fs::rename(&tmp, &real));
    if done.is_err() {
        let _ = fs::remove_file(&tmp);
    }
    done
}

/*
 * Time and fonts.
 */

/// Now, for file names: 20261224-153012.
pub fn stamp() -> String {
    // SAFETY: a structure of numbers, filled in by the call.
    let t = unsafe {
        let mut t: SYSTEMTIME = std::mem::zeroed();
        GetLocalTime(&mut t);
        t
    };
    format!("{:04}{:02}{:02}-{:02}{:02}{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond)
}

/// Seconds since 1970 of an ISO date: 2026-11-19T14:32:10Z, or +01:00 at the end.
fn unix_time(iso: &str) -> Option<i64> {
    let n = |from: usize, to: usize| iso.get(from..to)?.parse::<i64>().ok();
    let (y, m, d) = (n(0, 4)?, n(5, 7)?, n(8, 10)?);
    let (h, min, s) = (n(11, 13)?, n(14, 16)?, n(17, 19)?);
    let zone = iso.get(19..)?;
    let offset = match zone.as_bytes().first() {
        Some(b'Z') | None => 0,
        Some(sign @ (b'+' | b'-')) => {
            let minutes = zone.get(1..3)?.parse::<i64>().ok()? * 60 + zone.get(zone.len() - 2..)?.parse::<i64>().ok()?;
            if *sign == b'-' { -minutes * 60 } else { minutes * 60 }
        }
        _ => return None,
    };
    // Days since 1970, with the year starting in March (its last day is then the one that comes and goes).
    let (y, m) = if m <= 2 { (y - 1, m + 9) } else { (y, m - 3) };
    let days = 365 * y + y.div_euclid(4) - y.div_euclid(100) + y.div_euclid(400) + (153 * m + 2) / 5 + d - 1 - 719_468;
    Some(days * 86_400 + h * 3600 + min * 60 + s - offset)
}

/// "2026-11-19 14:32" in local time, or the text as it is if it's no date.
pub fn short_date(iso: &str) -> String {
    local_date(iso).unwrap_or_else(|| iso.to_string())
}

fn local_date(iso: &str) -> Option<String> {
    let t = (unix_time(iso)? + 11_644_473_600) as u64 * 10_000_000; // since 1601, in 100 ns
    let file = FILETIME { dwLowDateTime: t as u32, dwHighDateTime: (t >> 32) as u32 };
    // SAFETY: structures of numbers, filled in by the calls.
    unsafe {
        let (mut utc, mut l): (SYSTEMTIME, SYSTEMTIME) = std::mem::zeroed();
        if FileTimeToSystemTime(&file, &mut utc) == 0 || SystemTimeToTzSpecificLocalTime(null(), &utc, &mut l) == 0 {
            return None;
        }
        Some(format!("{:04}-{:02}-{:02} {:02}:{:02}", l.wYear, l.wMonth, l.wDay, l.wHour, l.wMinute))
    }
}

/// One of Windows' own fonts.
pub fn font_file(name: &str) -> Option<Vec<u8>> {
    let windows = std::env::var_os("SystemRoot").map_or_else(|| PathBuf::from(r"C:\Windows"), PathBuf::from);
    fs::read(windows.join("Fonts").join(name)).ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;
    use std::time::{Duration, Instant};

    /// Tests that point LOCALAPPDATA at a folder of their own take turns.
    pub static PROFILE: Mutex<()> = Mutex::new(());

    /// As if a service listened. (Under PROFILE. A pipe with its name would be seen by a DriverKit the user has open.)
    pub static LISTENS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

    /// Not a test: the second copy of this program that run_helper starts while testing.
    #[test]
    fn the_helper() {
        if let Ok(a) = std::env::var("DRIVERKIT_TEST_HELPER") {
            let args: Vec<String> = a.split(' ').map(String::from).collect();
            std::process::exit(helper(&args).unwrap_or(1));
        }
    }

    #[test]
    fn only_the_helper_is_one() {
        let a = |t: &str| t.split(' ').map(String::from).collect::<Vec<_>>();
        assert_eq!(helper(&a("app --status")), None);
        assert_eq!(helper(&a("app --in-console key")), None);
        assert_eq!(helper(&a("app --in-console key x")), None);
        assert_ne!(helper(&a("app --in-console other 4")), Some(0));
    }

    fn ends_within(c: &mut std::process::Child, time: Duration) -> Option<i32> {
        let t0 = Instant::now();
        while t0.elapsed() < time {
            if let Ok(Some(s)) = c.try_wait() {
                return s.code();
            }
            std::thread::sleep(Duration::from_millis(50));
        }
        None
    }

    unsafe extern "C" {
        fn _kbhit() -> i32;
    }

    /// Not a test: a program that waits for a key in its console, as monado-service does, but not for ever.
    #[test]
    fn waits_for_a_key() {
        if std::env::var("DRIVERKIT_TEST_WAITS").is_ok() {
            for _ in 0..400 {
                // SAFETY: from the C library, no arguments.
                if unsafe { _kbhit() } != 0 {
                    std::process::exit(7);
                }
                std::thread::sleep(Duration::from_millis(50));
            }
            std::process::exit(8);
        }
    }

    fn one_that_waits() -> std::process::Child {
        let mut cmd = Command::new(std::env::current_exe().unwrap());
        cmd.args(["--exact", "win::tests::waits_for_a_key"]).env("DRIVERKIT_TEST_WAITS", "1").stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
        let mut c = quiet(&mut cmd).spawn().unwrap();
        assert_eq!(ends_within(&mut c, Duration::from_millis(1000)), None);
        c
    }

    #[test]
    fn a_key_ends_a_program_that_waits_for_one() {
        let mut c = one_that_waits();
        assert!(press_key(c.id()));
        assert_eq!(ends_within(&mut c, Duration::from_secs(10)), Some(7));
        assert!(!press_key(c.id()), "gone: said so");
    }

    #[test]
    fn a_program_without_windows_is_asked_with_ctrl_break() {
        let (mut c, mut other) = (one_that_waits(), one_that_waits());
        ask_to_end(c.id());
        assert_eq!(ends_within(&mut c, Duration::from_secs(10)), Some(0xC000_013Au32 as i32));
        assert_eq!(ends_within(&mut other, Duration::from_millis(500)), None, "only that one");
        assert!(press_key(other.id()));
        assert_eq!(ends_within(&mut other, Duration::from_secs(10)), Some(7));
    }

    #[test]
    fn programs_by_name() {
        let me = std::env::current_exe().unwrap();
        assert!(process_ids(&me.file_stem().unwrap().to_string_lossy()).contains(&std::process::id()));
        assert!(process_ids("no such program").is_empty());
        assert!(processes_of(&me).contains(&std::process::id()));
        // A copy of it in another folder is another program.
        let copy = std::env::temp_dir().join(me.file_name().unwrap());
        fs::copy(&me, &copy).unwrap();
        assert!(processes_of(&copy).is_empty());
        let _ = fs::remove_file(&copy);
    }

    #[test]
    fn one_place_has_many_names() {
        for other in [r"C:\Users\me\Programs\DK", r"c:\users\ME\programs\dk", "C:/Users/me/Programs/DK", r"C:\Users\me\Programs\DK\"] {
            assert!(same_path(r"C:\Users\me\Programs\DK", other), "{other}");
        }
        assert!(!same_path(r"C:\a\b", r"C:\a") && !same_path(r"C:\a", r"D:\a") && !same_path("", r"C:\"));
    }

    #[test]
    fn a_program_that_ended_doesnt_run() {
        assert!(runs(std::process::id()));
        let mut c = quiet(Command::new("cmd").args(["/d", "/c", "exit"])).spawn().unwrap();
        c.wait().unwrap();
        assert!(!runs(c.id()));
    }

    #[test]
    fn devices() {
        assert_eq!(present_devices(r"USB\VID_FFFF&PID_FFFF"), 0);
        let d = |n: &str, on| (n.to_string(), on);
        let (l, r) = ("PlayStation VR2 Sense Controller (L)", "PlayStation VR2 Sense Controller (R)");
        assert_eq!(controllers_in(&[]), (None, None));
        assert_eq!(controllers_in(&[d("Headphones (R)", true), d(l, false)]), (Some(false), None));
        assert_eq!(controllers_in(&[d(r, true), d(l, false), d(r, false)]), (Some(false), Some(true)));
    }

    #[test]
    fn the_registry() {
        assert!(registry_text(HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows NT\CurrentVersion", "ProductName").is_some());
        assert_eq!(registry_text(HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows NT\CurrentVersion", "not there"), None);
    }

    #[test]
    fn dates() {
        assert_eq!(unix_time("1970-01-01T00:00:00Z"), Some(0));
        assert_eq!(unix_time("2026-12-24T14:32:10Z"), Some(1_798_122_730));
        assert_eq!(unix_time("2026-12-24T15:32:10+01:00"), Some(1_798_122_730));
        assert_eq!(unix_time("2026-12-24T09:02:10-05:30"), Some(1_798_122_730));
        assert_eq!(unix_time("2024-02-29T00:00:00Z"), Some(1_709_164_800));
        for bad in ["", "yesterday", "2026-12-24", "2026-12-24T14:32:10?"] {
            assert_eq!(unix_time(bad), None, "{bad}");
        }
        assert_eq!((short_date("2026-12-24T14:32:10Z").len(), short_date("no date")), (16, "no date".into()));
        let s = stamp();
        assert!(s.len() == 15 && s.starts_with("20") && s.as_bytes()[8] == b'-', "{s}");
    }
}
