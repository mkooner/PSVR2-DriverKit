// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! Runs the window as eframe::run_native does, but sees its events first: what's pasted on Wayland comes from our own
//! listener there (wayland_drop.rs says why).

use crate::wayland_drop::Drops;
use eframe::{egui, EframeWinitApplication, UserEvent};
use std::cell::RefCell;
use std::rc::Rc;
use winit::application::ApplicationHandler;
use winit::event::{DeviceEvent, DeviceId, KeyEvent, StartCause, WindowEvent};
use winit::event_loop::{ActiveEventLoop, EventLoop};
use winit::keyboard::{Key, KeyCode, ModifiersState, NamedKey, PhysicalKey};
use winit::platform::run_on_demand::EventLoopExtRunOnDemand;
use winit::window::WindowId;

/// What the window and the events before it share.
#[derive(Default)]
pub struct Link {
    /// The window, once it's there.
    pub ctx: Option<egui::Context>,
    /// Listening on Wayland; None on X11.
    pub drops: Option<Drops>,
    /// Text for the window to paste.
    pub pasted: Vec<String>,
    /// The window was closed, and didn't end by an error.
    pub closed: bool,
}

/// Until the window is closed. @p events is made at the first window and kept: a program can only have one.
pub fn run(events: &mut Option<EventLoop<UserEvent>>, options: eframe::NativeOptions, link: &Rc<RefCell<Link>>, create: eframe::AppCreator<'_>) -> eframe::Result<()> {
    let _ = log::set_logger(&Errors).map(|()| log::set_max_level(log::LevelFilter::Error));
    let events = match events {
        Some(e) => e,
        None => events.insert(EventLoop::with_user_event().build()?),
    };
    let window = eframe::create_native("PSVR2-DriverKit", options, create, events);
    events.run_app_on_demand(&mut Before { window, link: link.clone(), keys: ModifiersState::empty() })?;
    // eframe 0.32 lets go of the window only now, and Wayland hears of that in the next round of events: without one the
    // closed window stays on the screen while DriverKit runs in the tray.
    #[cfg(feature = "old-egui")]
    events.run_app_on_demand(&mut OneRound)?;
    if !link.borrow().closed {
        return Err(eframe::Error::AppCreation("The window ended by the error above.".into()));
    }
    Ok(())
}

/// eframe only logs why a window ended when it's run this way.
struct Errors;

impl log::Log for Errors {
    fn enabled(&self, m: &log::Metadata) -> bool {
        m.level() == log::Level::Error && m.target().starts_with("eframe")
    }
    fn log(&self, r: &log::Record) {
        if self.enabled(r.metadata()) {
            eprintln!("{}", r.args());
        }
    }
    fn flush(&self) {}
}

#[cfg(feature = "old-egui")]
struct OneRound;

#[cfg(feature = "old-egui")]
impl ApplicationHandler<UserEvent> for OneRound {
    fn resumed(&mut self, l: &ActiveEventLoop) {
        l.exit();
    }
    fn window_event(&mut self, _: &ActiveEventLoop, _: WindowId, _: WindowEvent) {}
}

struct Before<'a> {
    window: EframeWinitApplication<'a>,
    link: Rc<RefCell<Link>>,
    keys: ModifiersState,
}

/// Whether a key pastes, as the window library sees it: Paste, or Ctrl and V, where V is in a layout without Latin letters.
fn pastes(logical: &Key, physical: &PhysicalKey, keys: ModifiersState) -> bool {
    match logical {
        Key::Named(NamedKey::Paste) => true,
        Key::Character(c) if c.is_ascii() => keys.control_key() && c.eq_ignore_ascii_case("v"),
        Key::Character(_) | Key::Unidentified(_) => keys.control_key() && *physical == PhysicalKey::Code(KeyCode::KeyV),
        _ => false,
    }
}

impl ApplicationHandler<UserEvent> for Before<'_> {
    fn window_event(&mut self, l: &ActiveEventLoop, id: WindowId, event: WindowEvent) {
        match &event {
            WindowEvent::ModifiersChanged(m) => self.keys = m.state(),
            WindowEvent::KeyboardInput { event: KeyEvent { logical_key, physical_key, state, .. }, .. } if state.is_pressed() && pastes(logical_key, physical_key, self.keys) => {
                let mut link = self.link.borrow_mut();
                if let Some(text) = link.drops.as_ref().and_then(Drops::paste) {
                    link.pasted.push(text);
                    if let Some(c) = &link.ctx {
                        c.request_repaint();
                    }
                    return;
                }
            }
            _ => {}
        }
        self.window.window_event(l, id, event);
    }

    fn resumed(&mut self, l: &ActiveEventLoop) {
        self.window.resumed(l);
    }
    fn suspended(&mut self, l: &ActiveEventLoop) {
        self.window.suspended(l);
    }
    fn new_events(&mut self, l: &ActiveEventLoop, cause: StartCause) {
        self.window.new_events(l, cause);
    }
    fn user_event(&mut self, l: &ActiveEventLoop, event: UserEvent) {
        self.window.user_event(l, event);
    }
    fn device_event(&mut self, l: &ActiveEventLoop, id: DeviceId, event: DeviceEvent) {
        self.window.device_event(l, id, event);
    }
    fn about_to_wait(&mut self, l: &ActiveEventLoop) {
        self.window.about_to_wait(l);
    }
    fn exiting(&mut self, l: &ActiveEventLoop) {
        self.window.exiting(l);
    }
    fn memory_warning(&mut self, l: &ActiveEventLoop) {
        self.window.memory_warning(l);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_keys_that_paste() {
        let (v, x) = (PhysicalKey::Code(KeyCode::KeyV), PhysicalKey::Code(KeyCode::KeyX));
        let (ctrl, none) = (ModifiersState::CONTROL, ModifiersState::empty());
        let c = |s: &str| Key::Character(s.into());
        assert!(pastes(&c("v"), &v, ctrl));
        assert!(pastes(&c("V"), &v, ctrl | ModifiersState::SHIFT));
        assert!(pastes(&c("v"), &x, ctrl)); // where V is elsewhere
        assert!(pastes(&c("м"), &v, ctrl)); // no Latin letters
        assert!(pastes(&Key::Named(NamedKey::Paste), &x, none));
        assert!(!pastes(&c("v"), &v, none));
        assert!(!pastes(&c("k"), &v, ctrl));
        assert!(!pastes(&c("c"), &PhysicalKey::Code(KeyCode::KeyC), ctrl));
    }
}
