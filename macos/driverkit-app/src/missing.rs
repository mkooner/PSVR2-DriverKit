// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//! What DriverKit has on Linux and not here, with the reason, so that nobody has to look for it. All of it, one by one:
//! docs/macos-port/APP_MACOS.md.

pub const NEVER: [(&str, &str); 6] = [
    ("SteamVR: start, stop, play area, features, GPU queue", "SteamVR doesn't exist for macOS any more."),
    ("Xrizer, Proton VR setup, Steam's launch options", "They run SteamVR and Windows games on Linux."),
    ("Start and stop Monado OpenXR", "Not needed: the driver is loaded into the program that you start. There is no service."),
    ("Our driver as the system's OpenXR runtime", "Left out on purpose: nothing is set up for the whole Mac. The line in the Launcher tab does it for one program."),
    ("XR hardware rules", "They are Linux's. macOS needs none."),
    ("WayVR, legacy and gamepad controllers, direct mode", "Linux programs, or parts of the SteamVR plugin."),
];

pub const LATER: [(&str, &str); 5] = [
    ("Sense controllers, their battery and models", "After the first picture in the headset."),
    ("Hand tracking, eye calibration", "After the first picture in the headset."),
    ("Camera passthrough, sky, recolor, camera calibration", "After the first picture in the headset."),
    ("Recordings of the headset's tracking, cameras and controllers", "After the first picture in the headset."),
    ("Updates and older versions", "When a Mac version is published."),
];
