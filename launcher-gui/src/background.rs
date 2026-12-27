// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! DriverKit without its window: the tray icon (StatusNotifierItem: KDE, the bars of Hyprland and Sway, Cinnamon, XFCE,
//! LXQt, GNOME with the AppIndicator extension), and one DriverKit at a time.
//!
//! On Wayland a window can't be hidden and shown again, so closing it ends the window and the app goes on; showing makes
//! a new one. Without a tray, starting DriverKit again shows the window of the one that runs, so it can't be lost.

#[cfg(target_os = "linux")]
use ksni::blocking::TrayMethods;
#[cfg(unix)]
use std::io::{Read, Write};
#[cfg(unix)]
use std::os::unix::net::{UnixListener, UnixStream};
#[cfg(unix)]
use std::path::{Path, PathBuf};
#[cfg(unix)]
use std::sync::atomic::{AtomicBool, Ordering};
#[cfg(unix)]
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
#[cfg(unix)]
use std::time::Duration;

#[cfg(windows)]
pub use crate::win::tray::{show_running, socket_path, start, Background};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Msg {
    Show,
    Quit,
}

/// What closing the window does.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OnClose {
    Quit,
    Background,
    /// No tray to come back from: say how, once.
    Ask,
}

pub fn on_close(keep_running: bool, tray_shown: bool, told: bool) -> OnClose {
    match (keep_running, tray_shown || told) {
        (false, _) => OnClose::Quit,
        (true, true) => OnClose::Background,
        (true, false) => OnClose::Ask,
    }
}

/// What the tray says (its tooltip and the top of its menu).
pub fn summary(steamvr: bool, service: bool, compiling: bool) -> &'static str {
    match (compiling, steamvr, service) {
        (true, _, _) => "Compiling the driver",
        (_, true, _) => "SteamVR is running",
        (_, _, true) => "monado-service is running",
        _ => "Nothing is running",
    }
}

#[cfg(target_os = "linux")]
struct Tray {
    tx: Sender<Msg>,
    wake: Wake,
    shown: Arc<AtomicBool>,
    text: String,
    icons: Vec<ksni::Icon>,
}

#[cfg(target_os = "linux")]
impl Tray {
    fn send(&self, m: Msg) {
        let _ = self.tx.send(m);
        self.wake.wake();
    }
}

#[cfg(target_os = "linux")]
impl ksni::Tray for Tray {
    fn id(&self) -> String {
        "psvr2-driverkit".into()
    }
    fn title(&self) -> String {
        "PSVR2-DriverKit".into()
    }
    fn category(&self) -> ksni::Category {
        ksni::Category::Hardware
    }
    fn icon_pixmap(&self) -> Vec<ksni::Icon> {
        self.icons.clone()
    }
    fn tool_tip(&self) -> ksni::ToolTip {
        ksni::ToolTip { title: "PSVR2-DriverKit".into(), description: self.text.clone(), icon_name: String::new(), icon_pixmap: vec![] }
    }
    fn activate(&mut self, _x: i32, _y: i32) {
        self.send(Msg::Show);
    }
    // Hosts that open the menu on the left click (GNOME's extension) have Open first in it.
    fn menu(&self) -> Vec<ksni::MenuItem<Self>> {
        use ksni::menu::*;
        vec![
            StandardItem { label: "Open DriverKit".into(), activate: Box::new(|t: &mut Tray| t.send(Msg::Show)), ..Default::default() }.into(),
            StandardItem { label: self.text.clone(), enabled: false, ..Default::default() }.into(),
            MenuItem::Separator,
            StandardItem { label: "Quit".into(), activate: Box::new(|t: &mut Tray| t.send(Msg::Quit)), ..Default::default() }.into(),
        ]
    }
    fn watcher_online(&self) {
        self.shown.store(true, Ordering::SeqCst);
    }
    fn watcher_offline(&self, _reason: ksni::OfflineReason) -> bool {
        self.shown.store(false, Ordering::SeqCst);
        true // a bar that starts later, or again, shows it
    }
}

/// Wakes the window, while there is one, to look at the messages.
#[derive(Clone, Default)]
pub struct Wake(Arc<Mutex<Option<eframe::egui::Context>>>);

impl Wake {
    pub fn set(&self, ctx: Option<eframe::egui::Context>) {
        *self.0.lock().unwrap() = ctx;
    }
    pub fn wake(&self) {
        if let Some(c) = self.0.lock().unwrap().as_ref() {
            c.request_repaint();
        }
    }
}

#[cfg(unix)]
pub struct Background {
    pub rx: Receiver<Msg>,
    pub wake: Wake,
    shown: Arc<AtomicBool>,
    #[cfg(not(target_os = "macos"))]
    tray: Option<ksni::blocking::Handle<Tray>>,
    text: String,
    socket: Option<PathBuf>,
}

#[cfg(unix)]
impl Background {
    /// Whether something shows our tray icon.
    pub fn tray_shown(&self) -> bool {
        self.shown.load(Ordering::SeqCst)
    }

    pub fn set_text(&mut self, text: &str) {
        if self.text != text {
            self.text = text.into();
            #[cfg(not(target_os = "macos"))]
            if let Some(t) = &self.tray {
                let s = self.text.clone();
                t.update(move |t: &mut Tray| t.text = s);
            }
        }
    }
}

#[cfg(unix)]
impl Drop for Background {
    fn drop(&mut self) {
        if let Some(p) = &self.socket {
            let _ = std::fs::remove_file(p);
        }
    }
}

#[cfg(unix)]
pub fn socket_path() -> PathBuf {
    let dir = std::env::var("XDG_RUNTIME_DIR").ok().filter(|d| !d.is_empty());
    match dir {
        Some(d) => Path::new(&d).join("psvr2-driverkit.sock"),
        None => std::env::temp_dir().join(format!("psvr2-driverkit-{}.sock", std::env::var("USER").unwrap_or_default())),
    }
}

/// Asks a DriverKit that runs already to show its window. True: it will.
#[cfg(unix)]
pub fn show_running(socket: &Path) -> bool {
    let Ok(mut s) = UnixStream::connect(socket) else {
        return false;
    };
    let _ = s.set_read_timeout(Some(Duration::from_secs(2)));
    let mut answer = [0u8; 2];
    s.write_all(b"show\n").is_ok() && s.read_exact(&mut answer).is_ok() && &answer == b"ok"
}

/// Nobody answered there: ours now (a file left by one that was killed is replaced).
#[cfg(unix)]
fn listen(socket: &Path, tx: Sender<Msg>, wake: Wake) -> bool {
    if UnixStream::connect(socket).is_err() {
        let _ = std::fs::remove_file(socket);
    }
    let Ok(l) = UnixListener::bind(socket) else {
        return false;
    };
    std::thread::spawn(move || {
        for c in l.incoming() {
            let Ok(mut c) = c else { continue };
            let _ = c.set_read_timeout(Some(Duration::from_secs(1)));
            let mut b = [0u8; 5];
            if c.read_exact(&mut b).is_ok() && &b == b"show\n" {
                let _ = tx.send(Msg::Show);
                wake.wake();
                let _ = c.write_all(b"ok");
            }
        }
    });
    true
}

/// The app's icon, drawn simpler for small sizes, at the ones trays ask for (ARGB, the highest byte first).
#[cfg(target_os = "linux")]
fn icons() -> Vec<ksni::Icon> {
    let files: [&[u8]; 4] =
        [include_bytes!("../assets/icon/22.png"), include_bytes!("../assets/icon/32.png"), include_bytes!("../assets/icon/tray-48.png"), include_bytes!("../assets/icon/tray-64.png")];
    let icon = |png: &[u8]| {
        let i = eframe::icon_data::from_png_bytes(png).ok()?;
        let data = i.rgba.chunks_exact(4).flat_map(|p| [p[3], p[0], p[1], p[2]]).collect();
        Some(ksni::Icon { width: i.width as i32, height: i.height as i32, data })
    };
    files.into_iter().filter_map(icon).collect()
}

/// The tray icon and the door for another DriverKit. Works without either (no session bus, no runtime folder).
#[cfg(target_os = "linux")]
pub fn start() -> Background {
    let (tx, rx) = channel();
    let wake = Wake::default();
    let shown = Arc::new(AtomicBool::new(false));
    let path = socket_path();
    let socket = listen(&path, tx.clone(), wake.clone()).then_some(path);
    let text = summary(false, false, false).to_string();
    let tray = Tray { tx, wake: wake.clone(), shown: shown.clone(), text: text.clone(), icons: icons() };
    // A bar may start after us, or never: not an error. Shown until it says it isn't.
    shown.store(true, Ordering::SeqCst);
    let tray = match tray.assume_sni_available(true).spawn() {
        Ok(t) => Some(t),
        Err(e) => {
            eprintln!("DriverKit: no tray icon: {e}");
            shown.store(false, Ordering::SeqCst);
            None
        }
    };
    Background { rx, wake, shown, tray, text, socket }
}

#[cfg(target_os = "macos")]
/// The door for another DriverKit; no icon in the menu bar: nothing stays in the background on a Mac.
pub fn start() -> Background {
    let (tx, rx) = channel();
    let wake = Wake::default();
    let path = socket_path();
    let socket = listen(&path, tx, wake.clone()).then_some(path);
    Background { rx, wake, shown: Arc::default(), text: String::new(), socket }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn closing() {
        assert_eq!(on_close(false, true, true), OnClose::Quit);
        #[cfg(windows)]
        {
            // Closing the window leaves the app in the taskbar's corner, also with settings of the test version that ended it.
            let mut old = serde_json::to_value(crate::Config::default()).unwrap();
            assert!(old.as_object_mut().unwrap().remove("keep_running").is_some());
            old["keep_running_without_window"] = false.into();
            let cfg: crate::Config = serde_json::from_value(old).unwrap();
            assert_ne!(on_close(cfg.keep_running, true, true), OnClose::Quit);
        }
        assert_eq!(on_close(false, false, false), OnClose::Quit);
        assert_eq!(on_close(true, true, false), OnClose::Background);
        assert_eq!(on_close(true, false, false), OnClose::Ask);
        assert_eq!(on_close(true, false, true), OnClose::Background);
    }

    #[cfg(unix)]
    #[test]
    fn one_at_a_time() {
        let p = std::env::temp_dir().join(format!("psvr2-dk-test-{}.sock", std::process::id()));
        let _ = std::fs::remove_file(&p);
        assert!(!show_running(&p));
        std::fs::write(&p, b"").unwrap(); // left by one that was killed
        assert!(!show_running(&p));
        let (tx, rx) = channel();
        assert!(listen(&p, tx, Wake::default()));
        assert!(show_running(&p));
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)), Ok(Msg::Show));
        let mut s = UnixStream::connect(&p).unwrap(); // something else's words do nothing
        s.write_all(b"quit\n").unwrap();
        assert!(rx.recv_timeout(Duration::from_millis(300)).is_err());
        assert!(show_running(&p)); // and don't stop it
        let (tx2, _rx2) = channel();
        assert!(!listen(&p, tx2, Wake::default())); // a second one doesn't take it
        assert!(show_running(&p));
        let _ = std::fs::remove_file(&p);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn the_icon() {
        let i = icons();
        assert_eq!(i.iter().map(|i| i.width).collect::<Vec<_>>(), [22, 32, 48, 64]);
        for i in &i {
            assert_eq!(i.data.len(), (i.width * i.height * 4) as usize);
            assert!(i.data.chunks(4).filter(|p| p[0] > 200).count() > i.data.len() / 4 / 10, "something to see");
            assert!(i.data.chunks(4).any(|p| p[0] == 0), "see-through around it");
        }
        // ARGB: the corner nothing, the visor dark, its prompt green, the band above it white.
        let at = |x: usize, y: usize| &i[3].data[(y * 64 + x) * 4..][..4];
        assert_eq!(at(0, 0)[0], 0);
        assert_eq!(at(40, 28), [255, 7, 11, 44]);
        assert_eq!(at(38, 38), [255, 184, 255, 217]);
        assert_eq!(at(32, 12), [255, 244, 246, 255]);
    }

    #[test]
    fn what_it_says() {
        assert_eq!(summary(true, true, true), "Compiling the driver");
        assert_eq!(summary(true, false, false), "SteamVR is running");
        assert_eq!(summary(false, true, false), "monado-service is running");
        assert_eq!(summary(false, false, false), "Nothing is running");
    }
}
