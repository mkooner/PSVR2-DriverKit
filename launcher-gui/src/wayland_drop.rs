// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! Files dropped on the window on Wayland. The window library (winit 0.30) only hears of them on X11, so this listens on
//! the window's own connection to the compositor, with a queue of its own: wl_data_device, taking text/uri-list.
//!
//! What was copied comes over the same wl_data_device, and the window library has one too, for pasting. GNOME keeps only one
//! of a program's: one made while the program has no focus puts the one before it off the list for good. So this one takes
//! both jobs, and main.rs asks it first when something is pasted.

use std::fs::File;
use std::io::Read;
use std::os::fd::{AsFd, AsRawFd, FromRawFd};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};
use wayland_client::backend::Backend;
use wayland_client::globals::{registry_queue_init, GlobalListContents};
use wayland_client::protocol::wl_data_device::{self, WlDataDevice};
use wayland_client::protocol::wl_data_device_manager::{DndAction, WlDataDeviceManager};
use wayland_client::protocol::wl_data_offer::{self, WlDataOffer};
use wayland_client::protocol::wl_registry::WlRegistry;
use wayland_client::protocol::wl_seat::WlSeat;
use wayland_client::{delegate_noop, event_created_child, Connection, Dispatch, EventQueue, Proxy, QueueHandle};

const FILES: &str = "text/uri-list";
/// Copied text, the best first.
const TEXT: [&str; 3] = ["text/plain;charset=utf-8", "UTF8_STRING", "text/plain"];
/// How long a program may take to hand over what was copied from it.
const PASTE: Duration = Duration::from_secs(1);

/// Listens for files dragged over the window, on a thread that sleeps until something comes. It has to go before the
/// window does.
pub struct Drops {
    conn: Connection,
    queue: QueueHandle<State>,
    seat: WlSeat,
    manager: WlDataDeviceManager,
    device: WlDataDevice,
    shared: Arc<Mutex<Shared>>,
    focused: bool,
    /// Closed to end the thread.
    stop: Option<File>,
    thread: Option<JoinHandle<()>>,
}

/// What the thread and the window tell each other.
#[derive(Default)]
struct Shared {
    /// The window has a place for files now.
    wanted: bool,
    /// Some are being dragged over it.
    over: bool,
    dropped: Vec<PathBuf>,
    /// What was copied last, and the kind of text to ask for. Told when the window gets the focus, and while it has it.
    copied: Option<(WlDataOffer, &'static str)>,
    /// The compositor told of the clipboard since the window last got the focus: the device is on its list.
    heard: bool,
}

type Wake = Arc<dyn Fn() + Send + Sync>;

struct State {
    shared: Arc<Mutex<Shared>>,
    /// Has the window drawn again.
    wake: Wake,
    /// What other programs offer (a drag, the clipboard), and as what.
    offers: Vec<(WlDataOffer, Vec<String>)>,
    /// The drag over the window that has files for it.
    over: Option<WlDataOffer>,
}

impl Drops {
    /// @p display: the window's wl_display, valid for as long as this lives. @p wake is called when there's something new,
    /// from another thread. None if the compositor has no drag and drop.
    ///
    /// # Safety
    /// @p display must be a live wl_display.
    pub unsafe fn new(display: *mut std::ffi::c_void, wake: impl Fn() + Send + Sync + 'static) -> Option<Self> {
        // SAFETY: the caller's word.
        let conn = Connection::from_backend(unsafe { Backend::from_foreign_display(display.cast()) });
        let (globals, mut queue) = registry_queue_init::<State>(&conn).ok()?;
        let q = queue.handle();
        let seat: WlSeat = globals.bind(&q, 1..=1, ()).ok()?;
        let manager: WlDataDeviceManager = globals.bind(&q, 3..=3, ()).ok()?;
        let device = manager.get_data_device(&seat, &q, ());
        let shared = Arc::new(Mutex::new(Shared::default()));
        let mut state = State { shared: shared.clone(), wake: Arc::new(wake), offers: Vec::new(), over: None };
        let (stopped, stop) = pipe().ok()?;
        let c = conn.clone();
        let thread = thread::Builder::new().name("dropped files".into()).spawn(move || listen(&c, &mut queue, &mut state, &stopped)).ok()?;
        Some(Drops { conn, queue: q, seat, manager, device, shared, focused: true, stop: Some(stop), thread: Some(thread) })
    }

    /// Takes the files dropped since the last call, and whether some are over the window now. @p wanted: it has a place for
    /// them; else the compositor shows that they can't be dropped here.
    pub fn poll(&mut self, wanted: bool, focused: bool) -> (Vec<PathBuf>, bool) {
        let mut s = self.shared.lock().unwrap();
        s.wanted = wanted;
        if std::mem::replace(&mut self.focused, focused) && !focused && !std::mem::take(&mut s.heard) && !s.over {
            // Off GNOME's list: the window library's device came later. A new one goes before it.
            let new = self.manager.get_data_device(&self.seat, &self.queue, ());
            std::mem::replace(&mut self.device, new).release();
            let _ = self.conn.flush();
        }
        (std::mem::take(&mut s.dropped), s.over)
    }

    /// The copied text, to paste. None if this has none to give: the window library may.
    pub fn paste(&self) -> Option<String> {
        let (read, write) = pipe().ok()?;
        {
            let s = self.shared.lock().unwrap();
            let (offer, kind) = s.copied.as_ref()?;
            offer.receive((*kind).into(), write.as_fd());
        }
        self.conn.flush().ok()?;
        drop(write); // ours: the end comes when theirs closes
        read_for(read, PASTE)
    }
}

impl Drop for Drops {
    fn drop(&mut self) {
        drop(self.stop.take());
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
        if let Some((o, _)) = self.shared.lock().unwrap().copied.take() {
            o.destroy();
        }
        self.device.release();
        let _ = self.conn.flush();
    }
}

/// The thread: waits for the compositor beside the window's own event loop (libwayland lets each take its queue's events),
/// until @p stopped closes.
fn listen(conn: &Connection, queue: &mut EventQueue<State>, state: &mut State, stopped: &File) {
    loop {
        if queue.dispatch_pending(state).is_err() || conn.flush().is_err() {
            return;
        }
        let Some(read) = conn.prepare_read() else { continue };
        let mut fds = [read.connection_fd().as_raw_fd(), stopped.as_raw_fd()].map(|fd| libc::pollfd { fd, events: libc::POLLIN, revents: 0 });
        // SAFETY: two valid pollfds, whose files stay open here.
        let n = unsafe { libc::poll(fds.as_mut_ptr(), 2, -1) };
        if fds[1].revents != 0 || (n < 0 && std::io::Error::last_os_error().kind() != std::io::ErrorKind::Interrupted) {
            return;
        }
        if n > 0 && fds[0].revents != 0 && matches!(read.read(), Err(wayland_client::backend::WaylandError::Io(e)) if e.kind() != std::io::ErrorKind::WouldBlock) {
            return;
        }
    }
}

/// A pipe, to read from and to write to (std::io::pipe needs Rust 1.87).
fn pipe() -> std::io::Result<(File, File)> {
    let mut fds = [0; 2];
    // SAFETY: room for both ends, which are ours alone from here on.
    unsafe {
        if libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) != 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok((File::from_raw_fd(fds[0]), File::from_raw_fd(fds[1])))
    }
}

/// All that comes out of @p pipe, as text. None if its other end doesn't finish in @p time.
fn read_for(mut pipe: File, time: Duration) -> Option<String> {
    let (end, mut all, mut part) = (Instant::now() + time, Vec::new(), [0; 4096]);
    loop {
        let left = end.saturating_duration_since(Instant::now()).as_millis() as i32;
        let mut fd = libc::pollfd { fd: pipe.as_raw_fd(), events: libc::POLLIN, revents: 0 };
        // SAFETY: one valid pollfd, whose file stays open here.
        if left == 0 || unsafe { libc::poll(&mut fd, 1, left) } == 0 {
            return None;
        }
        match pipe.read(&mut part) {
            Ok(0) => return Some(String::from_utf8_lossy(&all).replace("\r\n", "\n")),
            Ok(n) => all.extend_from_slice(&part[..n]),
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
            Err(_) => return None,
        }
    }
}

impl State {
    fn forget(&mut self, offer: &WlDataOffer) {
        self.offers.retain(|(o, _)| o != offer);
        offer.destroy();
    }

    fn set_over(&mut self, offer: Option<WlDataOffer>) -> Option<WlDataOffer> {
        self.shared.lock().unwrap().over = offer.is_some();
        (self.wake)();
        std::mem::replace(&mut self.over, offer)
    }
}

impl Dispatch<WlDataDevice, ()> for State {
    fn event(state: &mut Self, _: &WlDataDevice, event: wl_data_device::Event, _: &(), conn: &Connection, _: &QueueHandle<Self>) {
        match event {
            wl_data_device::Event::DataOffer { id } => state.offers.push((id, Vec::new())),
            wl_data_device::Event::Enter { serial, id: Some(offer), .. } => {
                let files = state.offers.iter().any(|(o, kinds)| *o == offer && kinds.iter().any(|k| k == FILES));
                if files && state.shared.lock().unwrap().wanted {
                    offer.accept(serial, Some(FILES.into()));
                    offer.set_actions(DndAction::Copy, DndAction::Copy);
                    state.set_over(Some(offer));
                } else {
                    offer.accept(serial, None);
                }
            }
            wl_data_device::Event::Leave => {
                if let Some(o) = state.set_over(None) {
                    state.forget(&o);
                }
            }
            wl_data_device::Event::Drop => {
                let Some(offer) = state.set_over(None) else { return };
                state.offers.retain(|(o, _)| *o != offer);
                let Ok((read, write)) = pipe() else {
                    offer.destroy();
                    return;
                };
                offer.receive(FILES.into(), write.as_fd());
                let _ = conn.flush();
                drop(write); // ours: the end comes when theirs closes
                let (shared, wake, conn) = (state.shared.clone(), state.wake.clone(), conn.clone());
                thread::spawn(move || {
                    let mut text = Vec::new();
                    let _ = read.take(1 << 20).read_to_end(&mut text);
                    offer.finish();
                    offer.destroy();
                    let _ = conn.flush();
                    shared.lock().unwrap().dropped.extend(files_in(&String::from_utf8_lossy(&text)));
                    wake();
                });
            }
            wl_data_device::Event::Selection { id } => {
                let new = id.and_then(|offer| {
                    let kinds = state.offers.iter().position(|(o, _)| *o == offer).map(|i| state.offers.swap_remove(i).1).unwrap_or_default();
                    let kind = TEXT.into_iter().find(|t| kinds.iter().any(|k| k == t));
                    if kind.is_none() {
                        offer.destroy();
                    }
                    Some((offer, kind?))
                });
                let mut s = state.shared.lock().unwrap();
                s.heard = true;
                if let Some((old, _)) = std::mem::replace(&mut s.copied, new) {
                    old.destroy();
                }
            }
            _ => {}
        }
    }

    event_created_child!(State, WlDataDevice, [
        wl_data_device::EVT_DATA_OFFER_OPCODE => (WlDataOffer, ()),
    ]);
}

impl Dispatch<WlDataOffer, ()> for State {
    fn event(state: &mut Self, offer: &WlDataOffer, event: wl_data_offer::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let wl_data_offer::Event::Offer { mime_type } = event {
            if let Some((_, kinds)) = state.offers.iter_mut().find(|(o, _)| o == offer) {
                kinds.push(mime_type);
            }
        }
    }
}

impl Dispatch<WlRegistry, GlobalListContents> for State {
    fn event(_: &mut Self, _: &WlRegistry, _: <WlRegistry as Proxy>::Event, _: &GlobalListContents, _: &Connection, _: &QueueHandle<Self>) {}
}

delegate_noop!(State: ignore WlSeat);
delegate_noop!(State: ignore WlDataDeviceManager);

/// The local files in a text/uri-list (RFC 2483): a URI a line, # for comments.
fn files_in(list: &str) -> Vec<PathBuf> {
    list.lines()
        .filter_map(|l| l.trim().strip_prefix("file://"))
        .filter_map(|l| l.find('/').map(|i| &l[i..])) // without the host
        .map(|l| {
            let (b, mut out, mut i) = (l.as_bytes(), Vec::new(), 0);
            while i < b.len() {
                let code = (b[i] == b'%').then(|| l.get(i + 1..i + 3)).flatten().and_then(|h| u8::from_str_radix(h, 16).ok());
                out.push(code.unwrap_or(b[i]));
                i += if code.is_some() { 3 } else { 1 };
            }
            PathBuf::from(<std::ffi::OsString as std::os::unix::ffi::OsStringExt>::from_vec(out))
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn files_in_a_drop() {
        let list = "# from Files\r\nfile:///games/My%20Game%20%26%20Co.exe\r\nfile://host/a/%E6%B8%B8\r\nhttps://example.org/x\r\nfile:///100%\r\n\r\n";
        assert_eq!(files_in(list), ["/games/My Game & Co.exe", "/a/游", "/100%"].map(PathBuf::from));
        assert!(files_in("").is_empty());
    }

    #[test]
    fn pasted_text_is_read_whole_or_not_at_all() {
        use std::io::Write;
        let (r, mut w) = pipe().unwrap();
        let long = "a line\r\n".repeat(20_000); // more than a pipe holds
        let t = thread::spawn(move || w.write_all(long.as_bytes()).unwrap());
        assert_eq!(read_for(r, Duration::from_secs(10)), Some("a line\n".repeat(20_000)));
        t.join().unwrap();
        // A program that never finishes doesn't stop the window.
        let (r, mut w) = pipe().unwrap();
        w.write_all(b"half").unwrap();
        assert_eq!(read_for(r, Duration::from_millis(30)), None);
    }
}
