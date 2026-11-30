// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! DriverKit without its window: the tray icon (StatusNotifierItem: KDE, the bars of Hyprland and Sway, Cinnamon, XFCE,
//! LXQt, GNOME with the AppIndicator extension), and one DriverKit at a time.
//!
//! On Wayland a window can't be hidden and shown again, so closing it ends the window and the app goes on; showing makes
//! a new one. Without a tray, starting DriverKit again shows the window of the one that runs, so it can't be lost.

use ksni::blocking::TrayMethods;
use std::io::{Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::Duration;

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

struct Tray {
    tx: Sender<Msg>,
    wake: Wake,
    shown: Arc<AtomicBool>,
    text: String,
    icons: Vec<ksni::Icon>,
}

impl Tray {
    fn send(&self, m: Msg) {
        let _ = self.tx.send(m);
        self.wake.wake();
    }
}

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

pub struct Background {
    pub rx: Receiver<Msg>,
    pub wake: Wake,
    shown: Arc<AtomicBool>,
    tray: Option<ksni::blocking::Handle<Tray>>,
    text: String,
    socket: Option<PathBuf>,
}

impl Background {
    /// Whether something shows our tray icon.
    pub fn tray_shown(&self) -> bool {
        self.shown.load(Ordering::SeqCst)
    }

    pub fn set_text(&mut self, text: &str) {
        if self.text != text {
            self.text = text.into();
            if let Some(t) = &self.tray {
                let s = self.text.clone();
                t.update(move |t: &mut Tray| t.text = s);
            }
        }
    }
}

impl Drop for Background {
    fn drop(&mut self) {
        if let Some(p) = &self.socket {
            let _ = std::fs::remove_file(p);
        }
    }
}

pub fn socket_path() -> PathBuf {
    let dir = std::env::var("XDG_RUNTIME_DIR").ok().filter(|d| !d.is_empty());
    match dir {
        Some(d) => Path::new(&d).join("psvr2-driverkit.sock"),
        None => std::env::temp_dir().join(format!("psvr2-driverkit-{}.sock", std::env::var("USER").unwrap_or_default())),
    }
}

/// Asks a DriverKit that runs already to show its window. True: it will.
pub fn show_running(socket: &Path) -> bool {
    let Ok(mut s) = UnixStream::connect(socket) else {
        return false;
    };
    let _ = s.set_read_timeout(Some(Duration::from_secs(2)));
    let mut answer = [0u8; 2];
    s.write_all(b"show\n").is_ok() && s.read_exact(&mut answer).is_ok() && &answer == b"ok"
}

/// Nobody answered there: ours now (a file left by one that was killed is replaced).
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

/// A visor, light with a dark edge so it shows on any bar, at the sizes trays ask for (ARGB, the highest byte first).
fn icons() -> Vec<ksni::Icon> {
    [22usize, 32, 48, 64].iter().map(|&n| icon(n)).collect()
}

fn icon(n: usize) -> ksni::Icon {
    // How far a point (the icon is -1 to 1) is outside the visor: a rounded box, without a nose at the bottom.
    let visor = |x: f32, y: f32| {
        let (qx, qy) = (x.abs() - 0.60, y.abs() - 0.22);
        let body = qx.max(0.0).hypot(qy.max(0.0)) + qx.max(qy).min(0.0) - 0.28;
        let nose = 0.24 - x.hypot((y - 0.56) * 0.9);
        body.max(nose)
    };
    const S: usize = 4;
    let mut data = Vec::with_capacity(n * n * 4);
    for y in 0..n {
        for x in 0..n {
            let (mut sum, mut alpha) = ([0f32; 3], 0f32);
            for k in 0..S * S {
                let at = |v: usize, sub: usize| (v as f32 + (sub as f32 + 0.5) / S as f32) / n as f32 * 2.0 - 1.0;
                let (px, py) = (at(x, k % S), at(y, k / S));
                let d = visor(px, py);
                let color = if d < -0.12 {
                    // The two lenses, in the app's blue.
                    let lens = (px.abs() - 0.40).hypot(py + 0.06) < 0.20;
                    if lens { [42.0, 122.0, 255.0] } else { [244.0, 246.0, 250.0] }
                } else {
                    [28.0, 34.0, 48.0]
                };
                if d < 0.0 {
                    alpha += 1.0;
                    for c in 0..3 {
                        sum[c] += color[c];
                    }
                }
            }
            data.push((alpha / (S * S) as f32 * 255.0).round() as u8);
            data.extend(sum.map(|c| if alpha > 0.0 { (c / alpha).round() as u8 } else { 0 }));
        }
    }
    ksni::Icon { width: n as i32, height: n as i32, data }
}

/// The tray icon and the door for another DriverKit. Works without either (no session bus, no runtime folder).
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn closing() {
        assert_eq!(on_close(false, true, true), OnClose::Quit);
        assert_eq!(on_close(false, false, false), OnClose::Quit);
        assert_eq!(on_close(true, true, false), OnClose::Background);
        assert_eq!(on_close(true, false, false), OnClose::Ask);
        assert_eq!(on_close(true, false, true), OnClose::Background);
    }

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

    #[test]
    fn the_icon() {
        let i = icons();
        assert_eq!(i.iter().map(|i| i.width).collect::<Vec<_>>(), [22, 32, 48, 64]);
        for i in &i {
            assert_eq!(i.data.len(), (i.width * i.height * 4) as usize);
            assert!(i.data.chunks(4).filter(|p| p[0] > 200).count() > i.data.len() / 4 / 10, "something to see");
            assert!(i.data.chunks(4).any(|p| p[0] == 0), "see-through around it");
        }
        // ARGB: a lens is blue, the corner nothing.
        let b = icon(64);
        let at = |x: usize, y: usize| &b.data[(y * 64 + x) * 4..][..4];
        assert_eq!(at(0, 0)[0], 0);
        assert_eq!(at(19, 30), [255, 42, 122, 255]);
    }

    #[test]
    fn what_it_says() {
        assert_eq!(summary(true, true, true), "Compiling the driver");
        assert_eq!(summary(true, false, false), "SteamVR is running");
        assert_eq!(summary(false, true, false), "monado-service is running");
        assert_eq!(summary(false, false, false), "Nothing is running");
    }
}
