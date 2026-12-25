// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! In wayland_drop.rs's place: on Windows the window library hears of dropped files and of what's pasted by itself.

use std::path::PathBuf;

/// There is never one.
pub enum Drops {}

impl Drops {
    pub fn poll(&mut self, _wanted: bool, _focused: bool) -> (Vec<PathBuf>, bool) {
        match *self {}
    }

    pub fn paste(&self) -> Option<String> {
        match *self {}
    }
}
