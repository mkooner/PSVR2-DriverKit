// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! background.rs's Windows part: the icon in the notification area, and one DriverKit at a time (a named pipe where Linux
//! has a socket).

use super::{icon, wide};
use crate::background::{summary, Msg, Wake};
use std::cell::{Cell, RefCell};
use std::fs::{File, OpenOptions};
use std::io::Write;
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::AsRawHandle;
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::Arc;
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};
use windows_sys::Win32::Foundation::*;
use windows_sys::Win32::Storage::FileSystem::{ReadFile, WriteFile, FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_ACCESS_DUPLEX, SECURITY_IDENTIFICATION};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::System::Pipes::*;
use windows_sys::Win32::System::Shutdown::{ShutdownBlockReasonCreate, ShutdownBlockReasonDestroy};
use windows_sys::Win32::UI::HiDpi::{GetDpiForSystem, GetDpiForWindow, GetSystemMetricsForDpi};
use windows_sys::Win32::UI::Shell::*;
use windows_sys::Win32::UI::WindowsAndMessaging::*;

/*
 * The door for another DriverKit.
 */

/// A pipe's server end. One, used again for each caller.
pub struct Pipe(HANDLE);

// SAFETY: a handle can be used from any thread.
unsafe impl Send for Pipe {}

impl Pipe {
    /// None: another program has a pipe with this name. Others on the network can't reach it, and other users of this PC
    /// can't write to it (Windows' default).
    pub fn first(name: &str) -> Option<Pipe> {
        // SAFETY: a valid name; the handle is checked.
        let h = unsafe {
            CreateNamedPipeW(
                wide(name).as_ptr(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1,
                64,
                64,
                0,
                null(),
            )
        };
        (h != INVALID_HANDLE_VALUE).then_some(Pipe(h))
    }

    /// Waits for a caller.
    fn accept(&self) -> bool {
        // SAFETY: our handle.
        unsafe { ConnectNamedPipe(self.0, null_mut()) != 0 || GetLastError() == ERROR_PIPE_CONNECTED }
    }

    pub fn write(&self, what: &[u8]) -> bool {
        let mut n = 0;
        // SAFETY: @p what is valid for its length.
        unsafe { WriteFile(self.0, what.as_ptr(), what.len() as u32, &mut n, null_mut()) != 0 }
    }

    fn hang_up(&self) {
        // SAFETY: our handle.
        unsafe { DisconnectNamedPipe(self.0) };
    }
}

impl Drop for Pipe {
    fn drop(&mut self) {
        // SAFETY: ours, and used no more.
        unsafe { CloseHandle(self.0) };
    }
}

/// How much there is to read; None: the other end is gone.
fn waiting(pipe: HANDLE) -> Option<u32> {
    let mut n = 0;
    // SAFETY: only the count is asked for.
    unsafe { (PeekNamedPipe(pipe, null_mut(), 0, null_mut(), &mut n, null_mut()) != 0).then_some(n) }
}

/// All of @p buf, if it comes in @p time.
fn read_within(pipe: HANDLE, buf: &mut [u8], time: Duration) -> bool {
    let end = Instant::now() + time;
    while waiting(pipe).is_some_and(|n| (n as usize) < buf.len()) && Instant::now() < end {
        thread::sleep(Duration::from_millis(5));
    }
    let mut n = 0;
    // SAFETY: @p buf is valid for its length; as much is there, so this doesn't wait.
    waiting(pipe).is_some_and(|n| n as usize >= buf.len()) && unsafe { ReadFile(pipe, buf.as_mut_ptr(), buf.len() as u32, &mut n, null_mut()) != 0 } && n as usize == buf.len()
}

/// The pipe's name: pipes are the whole PC's, so with the user's in it.
pub fn socket_path() -> PathBuf {
    PathBuf::from(format!(r"\\.\pipe\psvr2-driverkit-{}", std::env::var("USERNAME").unwrap_or_default()))
}

/// None: nobody has the pipe. It's busy for a moment while another is answered.
fn call(pipe: &Path) -> Option<File> {
    let end = Instant::now() + Duration::from_secs(2);
    loop {
        match OpenOptions::new().read(true).write(true).security_qos_flags(SECURITY_IDENTIFICATION).open(pipe) {
            Ok(f) => return Some(f),
            Err(e) if e.raw_os_error() == Some(ERROR_PIPE_BUSY as i32) && Instant::now() < end => thread::sleep(Duration::from_millis(20)),
            Err(_) => return None,
        }
    }
}

/// Started to uninstall (shell::UNINSTALL), or asked by a DriverKit that was: the window asks about it.
pub static ASKED_TO_UNINSTALL: AtomicBool = AtomicBool::new(false);

/// Asks a DriverKit that runs already to show its window. True: it will.
pub fn show_running(pipe: &Path) -> bool {
    show(pipe, ASKED_TO_UNINSTALL.load(Ordering::SeqCst))
}

fn show(pipe: &Path, uninstall: bool) -> bool {
    let Some(mut s) = call(pipe) else {
        return false;
    };
    // Windows only lets the program the user just started bring a window to the front: hand that on.
    let mut pid = 0;
    // SAFETY: our handle, and a number.
    unsafe {
        if GetNamedPipeServerProcessId(s.as_raw_handle(), &mut pid) != 0 {
            AllowSetForegroundWindow(pid);
        }
    }
    let mut answer = [0u8; 2];
    let word: &[u8; 5] = if uninstall { b"gone\n" } else { b"show\n" };
    s.write_all(word).is_ok() && read_within(s.as_raw_handle(), &mut answer, Duration::from_secs(2)) && &answer == b"ok"
}

/// False: another DriverKit has it. @p asked: set when that one was started to uninstall.
fn listen(name: &Path, tx: Sender<Msg>, wake: Wake, asked: &'static AtomicBool) -> bool {
    let Some(p) = Pipe::first(&name.to_string_lossy()) else {
        return false;
    };
    thread::spawn(move || loop {
        if !p.accept() {
            thread::sleep(Duration::from_millis(100));
        }
        let mut b = [0u8; 5];
        if read_within(p.0, &mut b, Duration::from_secs(1)) && [b"show\n", b"gone\n"].contains(&&b) {
            if &b == b"gone\n" {
                asked.store(true, Ordering::SeqCst);
            }
            let _ = tx.send(Msg::Show);
            wake.wake();
            p.write(b"ok");
            // Hanging up takes back what wasn't read yet: only once it has closed its end.
            let end = Instant::now() + Duration::from_secs(1);
            while waiting(p.0).is_some() && Instant::now() < end {
                thread::sleep(Duration::from_millis(5));
            }
        }
        p.hang_up();
    });
    true
}

/*
 * The icon.
 */

/// From the icon: what the user did with it.
const ICON: u32 = WM_APP + 1;
/// From DriverKit: a new text (Tray::text).
const TEXT: u32 = WM_APP + 2;
/// Picked with the keyboard (NIN_SELECT | NINF_KEY).
const NIN_KEYSELECT: u32 = NIN_SELECT | 1;
const OPEN: usize = 1;
const QUIT: usize = 2;

struct Tray {
    tx: Sender<Msg>,
    wake: Wake,
    shown: Arc<AtomicBool>,
    text: Arc<std::sync::Mutex<String>>,
    /// In the size the taskbar wants, and that size.
    icon: Cell<(HICON, i32)>,
    /// What Windows sends when the taskbar is new (Explorer started again): the icon has to be added again.
    taskbar_created: u32,
}

thread_local! {
    /// The icon's thread has one window, and this is its.
    static TRAY: RefCell<Option<Tray>> = const { RefCell::new(None) };
}

impl Tray {
    fn send(&self, m: Msg) {
        let _ = self.tx.send(m);
        self.wake.wake();
    }

    fn data(&self, window: HWND) -> NOTIFYICONDATAW {
        // SAFETY: numbers and arrays of them.
        let mut d: NOTIFYICONDATAW = unsafe { std::mem::zeroed() };
        d.cbSize = size_of::<NOTIFYICONDATAW>() as u32;
        (d.hWnd, d.uID, d.uFlags, d.uCallbackMessage, d.hIcon) = (window, 1, NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP, ICON, self.icon.get().0);
        let tip = wide(tip(&self.text.lock().unwrap()));
        let n = tip.len().min(d.szTip.len() - 1);
        d.szTip[..n].copy_from_slice(&tip[..n]);
        d.Anonymous.uVersion = NOTIFYICON_VERSION_4;
        d
    }

    fn add(&self, window: HWND) {
        let d = self.data(window);
        // SAFETY: a filled in structure.
        let ok = unsafe { Shell_NotifyIconW(NIM_ADD, &d) != 0 && Shell_NotifyIconW(NIM_SETVERSION, &d) != 0 };
        self.shown.store(ok, Ordering::SeqCst);
    }

    /// The icon in the size of the taskbar's screen now, if it isn't. Whether it's another one.
    fn fit(&self) -> bool {
        let (old, size) = self.icon.get();
        let now = icon_size();
        if now == size {
            return false;
        }
        self.icon.set((icon::load(icon::TRAY, now), now));
        // SAFETY: ours; the taskbar has a copy of its own.
        unsafe { DestroyIcon(old) };
        true
    }
}

/// What the taskbar shows icons in: it's on the main screen, with that one's scaling.
fn icon_size() -> i32 {
    // SAFETY: a valid name.
    unsafe {
        let bar = FindWindowW(wide("Shell_TrayWnd").as_ptr(), null());
        let dpi = if bar.is_null() { GetDpiForSystem() } else { GetDpiForWindow(bar) };
        GetSystemMetricsForDpi(SM_CXSMICON, dpi)
    }
}

fn tip(text: &str) -> String {
    format!("PSVR2-DriverKit\n{text}")
}

/// The menu, at the mouse. Waits for the user; what was picked.
fn menu(window: HWND, text: &str) -> usize {
    // SAFETY: the menu is destroyed again; the texts are valid during the calls.
    unsafe {
        let m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, OPEN, wide("Open DriverKit").as_ptr());
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, wide(text).as_ptr());
        AppendMenuW(m, MF_SEPARATOR, 0, null());
        AppendMenuW(m, MF_STRING, QUIT, wide("Quit").as_ptr());
        SetMenuDefaultItem(m, OPEN as u32, 0);
        let mut at = POINT { x: 0, y: 0 };
        GetCursorPos(&mut at);
        SetForegroundWindow(window); // else a click beside the menu doesn't close it
        let picked = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, window, null());
        PostMessageW(window, WM_NULL, 0, 0);
        DestroyMenu(m);
        picked as usize
    }
}

unsafe extern "system" fn proc(window: HWND, message: u32, w: WPARAM, l: LPARAM) -> LRESULT {
    let with = |f: &dyn Fn(&Tray)| TRAY.with_borrow(|t| if let Some(t) = t { f(t) });
    match message {
        ICON => match (l as u32) & 0xFFFF {
            NIN_SELECT | NIN_KEYSELECT => with(&|t| t.send(Msg::Show)),
            WM_CONTEXTMENU => {
                // Not while TRAY is borrowed: the menu has this window's messages handled meanwhile.
                let text = TRAY.with_borrow(|t| t.as_ref().map(|t| t.text.lock().unwrap().clone())).unwrap_or_default();
                match menu(window, &text) {
                    OPEN => with(&|t| t.send(Msg::Show)),
                    QUIT => with(&|t| t.send(Msg::Quit)),
                    _ => {}
                }
            }
            _ => {}
        },
        // SAFETY: a filled in structure.
        TEXT => with(&|t| unsafe {
            Shell_NotifyIconW(NIM_MODIFY, &t.data(window));
        }),
        // SAFETY: our own window and icon, on its thread.
        WM_CLOSE => unsafe {
            with(&|t| {
                Shell_NotifyIconW(NIM_DELETE, &t.data(window));
            });
            DestroyWindow(window);
        },
        WM_DESTROY => unsafe { PostQuitMessage(0) },
        // Another screen, or another scaling: our window isn't on any, so Windows only tells it about the settings.
        WM_DISPLAYCHANGE | WM_DPICHANGED | WM_SETTINGCHANGE => with(&|t| {
            if t.fit() {
                // SAFETY: a filled in structure.
                unsafe { Shell_NotifyIconW(NIM_MODIFY, &t.data(window)) };
            }
        }),
        // The user logs off or turns the PC off: the headset and the controllers are turned off first, and Windows waits.
        WM_QUERYENDSESSION => {
            if super::launcher::service_runs() {
                // SAFETY: our own window, a valid text.
                unsafe { ShutdownBlockReasonCreate(window, wide("Turning the headset and the controllers off").as_ptr()) };
            }
            return 1;
        }
        WM_ENDSESSION => {
            if w != 0 {
                super::launcher::end_with_windows();
            }
            // SAFETY: our own window.
            unsafe { ShutdownBlockReasonDestroy(window) };
        }
        _ => {
            with(&|t| {
                if message == t.taskbar_created {
                    t.add(window);
                }
            });
            // SAFETY: what Windows gave us.
            return unsafe { DefWindowProcW(window, message, w, l) };
        }
    }
    0
}

/// The icon's thread: its window (not seen, but a real one: only those hear of a new taskbar) and its messages.
fn run(tray: Tray, made: Sender<isize>) {
    // SAFETY: the usual window, with valid names; everything stays on this thread.
    unsafe {
        let (class, instance) = (wide("PSVR2-DriverKit tray"), GetModuleHandleW(null()));
        let c = WNDCLASSW { lpfnWndProc: Some(proc), hInstance: instance, lpszClassName: class.as_ptr(), ..std::mem::zeroed() };
        RegisterClassW(&c);
        let window = CreateWindowExW(0, class.as_ptr(), class.as_ptr(), WS_OVERLAPPED, 0, 0, 0, 0, null_mut(), null_mut(), instance, null());
        if window.is_null() {
            return; // `made` goes: start() hears of it
        }
        tray.add(window);
        TRAY.set(Some(tray));
        let _ = made.send(window as isize);
        let mut m: MSG = std::mem::zeroed();
        while GetMessageW(&mut m, null_mut(), 0, 0) > 0 {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
}

pub struct Background {
    pub rx: Receiver<Msg>,
    pub wake: Wake,
    shown: Arc<AtomicBool>,
    text: Arc<std::sync::Mutex<String>>,
    /// The icon's window and thread.
    tray: Option<(isize, JoinHandle<()>)>,
}

impl Background {
    /// Whether the taskbar has our icon (Windows may keep it behind its arrow).
    pub fn tray_shown(&self) -> bool {
        self.shown.load(Ordering::SeqCst)
    }

    pub fn set_text(&mut self, text: &str) {
        {
            let mut t = self.text.lock().unwrap();
            if *t == text {
                return;
            }
            *t = text.into();
        }
        if let Some((w, _)) = &self.tray {
            // SAFETY: no pointers.
            unsafe { PostMessageW(*w as HWND, TEXT, 0, 0) };
        }
    }
}

impl Drop for Background {
    fn drop(&mut self) {
        if let Some((w, t)) = self.tray.take() {
            // SAFETY: no pointers.
            unsafe { PostMessageW(w as HWND, WM_CLOSE, 0, 0) };
            let _ = t.join();
        }
    }
}

/// Another DriverKit has the door.
static SECOND: AtomicBool = AtomicBool::new(false);

/// Whether this is the one DriverKit that runs: what only one may do goes by it.
pub fn the_one() -> bool {
    !SECOND.load(Ordering::SeqCst)
}

fn open_door(name: &Path, tx: Sender<Msg>, wake: Wake, asked: &'static AtomicBool) {
    SECOND.store(!listen(name, tx, wake, asked), Ordering::SeqCst);
}

/// The icon and the door for another DriverKit. Works without either.
pub fn start() -> Background {
    let (tx, rx) = channel();
    let wake = Wake::default();
    open_door(&socket_path(), tx.clone(), wake.clone(), &ASKED_TO_UNINSTALL);
    let shown = Arc::new(AtomicBool::new(false));
    let text = Arc::new(std::sync::Mutex::new(summary(false, false, false).to_string()));
    let (made, window) = channel();
    let (wake2, shown2, text2) = (wake.clone(), shown.clone(), text.clone());
    let thread = thread::spawn(move || {
        // SAFETY: a valid name.
        let taskbar_created = unsafe { RegisterWindowMessageW(wide("TaskbarCreated").as_ptr()) };
        let size = icon_size();
        run(Tray { tx, wake: wake2, shown: shown2, text: text2, icon: Cell::new((icon::load(icon::TRAY, size), size)), taskbar_created }, made);
    });
    let tray = window.recv().ok().map(|w| (w, thread));
    Background { rx, wake, shown, text, tray }
}

#[cfg(test)]
pub mod tests {
    use super::*;

    /// What Windows sends at the end of a session.
    pub fn end_the_session(b: &Background) {
        let w = b.tray.as_ref().unwrap().0 as HWND;
        // SAFETY: no pointers.
        unsafe {
            assert_eq!(SendMessageW(w, WM_QUERYENDSESSION, 0, 0), 1);
            SendMessageW(w, WM_ENDSESSION, 1, 0);
        }
    }

    /// For look_after's tests. (Under PROFILE.)
    pub fn second(yes: bool) {
        SECOND.store(yes, Ordering::SeqCst);
    }

    #[test]
    fn one_at_a_time() {
        // Its own: the app's belongs to other tests at the same time.
        static ASKED: AtomicBool = AtomicBool::new(false);
        let p = PathBuf::from(format!(r"\\.\pipe\psvr2-dk-test-{}", std::process::id()));
        assert!(!show(&p, false));
        let (tx, rx) = channel();
        assert!(listen(&p, tx, Wake::default(), &ASKED));
        assert!(show(&p, false));
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)), Ok(Msg::Show));
        assert!(!ASKED.load(Ordering::SeqCst));
        assert!(show(&p, true)); // the second one, started by Installed apps
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)), Ok(Msg::Show));
        assert!(ASKED.swap(false, Ordering::SeqCst));
        {
            let mut s = call(&p).unwrap(); // something else's words do nothing
            s.write_all(b"quit\n").unwrap();
            assert!(rx.recv_timeout(Duration::from_millis(300)).is_err());
        }
        assert!(show(&p, false)); // and don't stop it
        let silent = call(&p).unwrap(); // nor does one that says nothing
        assert!(show(&p, false));
        drop(silent);
        let (tx2, _rx2) = channel();
        assert!(!listen(&p, tx2, Wake::default(), &ASKED)); // a second one doesn't take it
        assert!(show(&p, false));
        // And knows that it's the second.
        let _turn = crate::win::tests::PROFILE.lock().unwrap_or_else(|e| e.into_inner());
        for (name, one) in [(p.clone(), false), (PathBuf::from(format!("{}-free", p.display())), true)] {
            open_door(&name, channel().0, Wake::default(), &ASKED);
            assert_eq!(the_one(), one);
        }
    }
}
