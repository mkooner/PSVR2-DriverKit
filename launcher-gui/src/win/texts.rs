// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! What the app says differently on Windows, where the driver comes ready-made (Driver tab) and some of what the texts name
//! is Linux's. Linux's texts stay where they are, in main.rs.

use crate::{Setting, Target};

/// What isn't beside this app: package.ps1 puts it there, and it isn't looked for anywhere else. (package::missing says it of
/// the rest.)
pub const NO_STEAMVR: &str = r"Our SteamVR plugin isn't in DriverKit's folder, or not all of it: steamvr-monado-psvr2 needs driver.vrdrivermanifest and bin\win64\driver_monado_psvr2.dll. Unpack the whole package together.";
pub const NO_LAUNCH_SCRIPT: &str = r"kit\launch-steamvr.ps1, which starts SteamVR, isn't in DriverKit's folder: unpack the whole package together.";
pub const NO_STOP_SCRIPT: &str = r"kit\tools\stop-steamvr.ps1, which stops SteamVR, isn't in DriverKit's folder: unpack the whole package together.";
pub const NO_EYE_CALIBRATION: &str = r"The calibration program, bin\psvr2-eye-calibration.exe, isn't in DriverKit's folder: unpack the whole package together.";
pub const NO_RECOLOR: &str = "Not available on Windows yet: the program that runs the AI model isn't ported.";

/// On Undo of the PS VR2 features: undo_psvr2_settings puts the whole file back.
pub const UNDO: &str = "Puts SteamVR's whole settings file back as it was before the features were turned on here. Whatever changed in SteamVR's settings since then is lost.";

/// The driver's words for a display that NVIDIA's driver hides (comp_window_direct_mswin.c). Start Monado OpenXR has it shown to
/// Windows first (headset.rs) and doesn't start the service otherwise, so this is a later try, for an app that connects, after
/// the display was hidden again: Stop and Start switch it over anew.
const HIDDEN: &str = "NVIDIA's driver keeps its display from Windows";

/// @p said with a full stop, unless it ends as a sentence already.
fn sentence(said: &str) -> String {
    let said = said.trim();
    if said.ends_with(['.', '!', '?']) { said.into() } else { format!("{said}.") }
}

/// monado-service can't use the headset's display, and said @p why (nothing: it didn't). A test compares this with the driver.
/// Its variables for a terminal (XRT_...) and pages that aren't in the package are left out.
pub fn no_picture(why: &str) -> String {
    let mut to_do = "OpenXR apps won't start with it; press Stop Monado OpenXR.";
    let mut why: String = if why.contains(HIDDEN) {
        to_do = "OpenXR apps won't start until the headset is switched over: press Stop Monado OpenXR, then Start Monado OpenXR.";
        "NVIDIA's driver keeps the headset's display from Windows. Nothing is wrong with your headset or its cable.".into()
    } else if why.contains("XRT_HAVE_WINRT") {
        "this build of the driver was made without the part that shows pictures on the headset's own display. Get a complete package.".into()
    } else {
        why.split_inclusive(". ").filter(|s| !s.contains("XRT_") && !s.contains("windows/")).collect::<String>().trim().to_string()
    };
    if why.is_empty() {
        why = "it can't use the headset's display".into();
    }
    format!("Monado OpenXR can't show a picture in the PS VR2: {} {to_do}", sentence(&why))
}

/// monado-service couldn't set up the headset for another reason, @p why.
pub fn no_headset(why: &str) -> String {
    format!("Monado OpenXR runs, but couldn't set up the headset, so OpenXR apps won't start: {}", sentence(why))
}

/// Launch app, when the service couldn't set up the headset. Only an app that connects makes it try again.
pub fn not_started(why: &str) -> String {
    format!("The app wasn't started. {why} Launch app, pressed again, starts it all the same: Monado OpenXR then tries the headset once more, which helps if it was off or unplugged.")
}

/// Start Monado OpenXR on an NVIDIA card: before monado-service starts.
pub const SWITCHING: &str = "Switching the headset over to Monado OpenXR...";
pub const NOT_LISTED: &str = "Monado OpenXR wasn't started: NVIDIA's driver let go of the headset, but Windows doesn't list its display. Turn the headset off and on, then press Start Monado OpenXR again.";
/// After it.
pub const HIDDEN_AGAIN: &str = "The headset is switched back, and NVIDIA's driver hands out its display again: SteamVR should be able to use it.";
pub const SERVICE_AND_HIDDEN: &str = "Monado OpenXR has ended by itself (see its log). The headset is switched back, and NVIDIA's driver hands out its display again: SteamVR should be able to use it.";
pub const SWITCHES_BACK: &str = "The headset is still being switched back: start SteamVR in a moment.";
pub const HIDDEN_FOR_STEAMVR: &str = "SteamVR was started, so the headset was switched back for it, and Monado OpenXR ended.";
pub const WATCHER_HIDES: &str = "The program that switches the headset ended unexpectedly, so Monado OpenXR ended too. The headset is being switched back; the headset log says whether that worked.";
pub const STILL_SHOWN: &str = "The headset couldn't be switched back, so Windows can take it for another screen. Do this, one after the other, until that's gone: start SteamVR and close it again; pull the headset's cable; restart the PC.";

/// The headset is hidden again, but NVIDIA's driver didn't hand out its display as SteamVR asks for it: @p why.
pub fn still_taken(why: &str) -> String {
    format!("Monado OpenXR has ended, but NVIDIA's driver doesn't give the headset's display to SteamVR ({why}), so SteamVR would show no picture in it. The headset log says more.")
}

/// The headset is hidden again, and @p why that couldn't be tried.
pub fn unchecked(why: &str) -> String {
    format!("Monado OpenXR has ended and the headset is hidden from Windows again. Whether SteamVR can use it wasn't checked: {why}.")
}

/// Why the headset wasn't switched over: @p said is the line of headset-visibility.exe (headset_visibility.c).
pub fn not_switched(said: &str) -> String {
    let (what, rest) = said.split_once(' ').unwrap_or((said, ""));
    let why = match what {
        "refused" => format!("NVIDIA's driver refused to hand over the headset ({rest}). Nothing was changed. SteamVR with our driver still works."),
        "error" => format!("NVIDIA's driver answered with an error ({rest}). Is the headset on, and plugged into the NVIDIA card?"),
        // (With another maker's card and the headset on, monado-service starts all the same: headset.rs.)
        "no-headset" => "the headset is off, or not plugged into the NVIDIA card. Turn it on, then press Start Monado OpenXR again.".into(),
        "not-hidden" => "NVIDIA's driver says the headset isn't hidden, but Windows doesn't list its display. Turn the headset off and on, then try again.".into(),
        "several" => "there is more than one Sony display on the NVIDIA card. Unplug the others, then try again.".into(),
        "running" => format!("{rest} is running. Close it first."),
        "busy" => "the headset is still being switched back from the last time. Try again in a moment.".into(),
        _ if rest.is_empty() => "the program that switches the headset ended unexpectedly (see the headset log).".into(),
        _ => sentence(rest),
    };
    format!("Monado OpenXR wasn't started: {why}")
}

/// Settings that only mean something on Linux, left out here (the user's decision, 2026-12-24): a layer and a switch of
/// SteamVR for Linux, and WayVR, a program for Linux.
const LINUX_ONLY: [&str; 3] = ["LINUX_FIXES", "ASYNC", "WAYVR"];

/// The settings on Windows, with help that fits it: how to get the feature, or what it is here.
pub fn settings(mut all: Vec<Setting>) -> Vec<Setting> {
    all.retain(|s| !LINUX_ONLY.contains(&s.key.as_str()));
    all.push(crate::toggle(
        "XRT_COMPOSITOR_FORCE_MSWIN_DIRECT_CORE",
        "Picture through Windows",
        "Off (default): Monado OpenXR sends its picture to the headset through the graphics card's driver, or on an AMD or Intel card through Windows by itself. On: always through Windows' own display functions, which needs Windows 11. Try it if Monado OpenXR runs but the headset stays dark. Used from the next Start Monado OpenXR.",
        false,
    ).monado());
    let hands = "Known limitations: background clutter and noise make tracking less reliable (shelves, cables, plants, busy patterns, people or things moving behind your hands, a dim room's grainy camera picture). Use a clear area with a plain background for the best results.";
    for s in &mut all {
        let help = match (s.key.as_str(), s.target) {
            ("PSVR2_HAND_TRACKING", Target::SteamVR) => format!("On by default. Tracks your bare hands with the headset's cameras while a Sense controller is off, and shows them as 3D hands in SteamVR's dashboard. Uses the hand tracking models (Driver tab). {hands}"),
            ("PSVR2_HAND_TRACKING", _) => format!("Off by default. Use your bare hands in OpenXR apps: point, pinch to click, make a fist to grab (a held fist can let go by itself). Works in apps that support hands or the simple or generic controller. Uses the hand tracking models (Driver tab). {hands}"),
            ("RECOLOR_CAMERA", _) => "Experimental. Colours the headset's black-and-white camera picture with an AI model running on your GPU, for Mixed Reality games: games that show your room behind or around them.".into(),
            ("RECORD_HANDS", _) => "For finding out why hand tracking lost a hand: every camera picture for up to 2.5 minutes from when the headset is on (4 to 6 GB a minute, needs 20 GB free, logs folder). It ends earlier if the drive can't keep up; what was recorded until then is kept. The pictures show your room; they stay on this PC. Turn it off afterwards.".into(),
            ("PSVR2_PASSTHROUGH", _) => {
                // There's no WayVR here: monado-service shows the sky and the room by itself.
                s.enabled = true;
                "On by default. Shows a sky in the headset while no game runs. The headset's function button switches between the sky and your room, and in a game between the game and your room. Off: the headset stays black until a game starts.".into()
            }
            ("PSVR2_SKYBOX", _) => "The sky shown while no game runs, until you switch to your room with the headset's function button.".into(),
            ("PSVR2_CONTROLLER_MODELS", _) => {
                // Over the sky, which is on here too.
                s.enabled = true;
                "On by default. Shows your controllers in 3D while no game runs, or your hands while a controller is off and hand tracking is on. Needs Camera passthrough on, as they're shown in front of its sky. Used from the next Start Monado OpenXR.".into()
            }
            ("OVRN_THEATER_GAMEPAD", _) => "On: play flat games on the theater screen with the Sense controllers as a gamepad. Options is the menu button. D-pad: hold both grips and move the right stick.".into(),
            _ => continue,
        };
        s.help = help;
    }
    all
}

/// Why a setting does nothing on Windows yet (it's shown, but can't be turned on); None: it does.
pub fn without_effect(s: &Setting) -> Option<&'static str> {
    Some(match s.key.as_str() {
        "RECOLOR_CAMERA" => NO_RECOLOR,
        "OVRN_THEATER_GAMEPAD" | "OVRN_DIRECT_MODE" => "Not available on Windows yet.",
        _ => return None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Nothing sends a Windows user to compile, or to a tab that isn't there.
    #[test]
    fn no_setting_tells_to_compile() {
        for s in crate::default_settings() {
            let t = s.help.to_lowercase();
            assert!(!t.contains("compile") && !t.contains("aur ") && !t.contains("appimage"), "{}: {}", s.key, s.help);
        }
    }

    /// Nor do the files with Windows' own texts.
    #[test]
    fn no_text_of_ours_tells_to_compile() {
        for (name, file) in [("tabs", include_str!("tabs.rs")), ("driver_tab", include_str!("driver_tab.rs")), ("launcher", include_str!("launcher.rs")), ("package", include_str!("package.rs")), ("steamvr", include_str!("steamvr.rs")), ("checks", include_str!("checks.rs"))] {
            let code = file.split("#[cfg(test)]").next().unwrap();
            for l in code.lines().filter(|l| !l.trim_start().starts_with("//")) {
                assert!(!l.to_lowercase().contains("compile") || l.contains("Tab::Compile") || l.contains("fn compile_tab"), "{name}: {l}");
            }
        }
    }

    /// What's Linux's isn't there, what isn't available yet is off and says why, and the rest can be used.
    #[test]
    fn the_settings_windows_has() {
        let of = |t: Target, works: bool| -> Vec<String> { crate::default_settings().into_iter().filter(|s| s.target == t && without_effect(s).is_none() == works).map(|s| s.key).collect() };
        assert_eq!(of(Target::Monado, true), ["PSVR2_PASSTHROUGH", "PSVR2_SKYBOX", "PSVR2_CONTROLLER_MODELS", "PSVR2_HAND_TRACKING", "PSVR2_HAND_RATE", "PSVR2_HAND_CAMERAS", "T_CONSTELLATION_HEAD_CALIB_RECALIBRATE", "XRT_COMPOSITOR_FORCE_MSWIN_DIRECT_CORE"]);
        assert_eq!(of(Target::Monado, false), ["RECOLOR_CAMERA"]);
        assert_eq!(
            of(Target::SteamVR, true),
            ["PLAY_AREA", "OVRN_LEGACY_CONTROLLER", "OVRN_CAMERA_HALF", "OVRN_CAMERA_MODE", "RECORD_DATASET", "RECORD_SLAM", "RECORD_CAMERA", "RECORD_HANDS", "PSVR2_HAND_TRACKING", "PSVR2_HAND_RATE", "PSVR2_HAND_CAMERAS", "T_CONSTELLATION_HEAD_CALIB_RECALIBRATE"]
        );
        assert_eq!(of(Target::SteamVR, false), ["OVRN_THEATER_GAMEPAD", "OVRN_DIRECT_MODE", "RECOLOR_CAMERA"]);
        assert!(crate::default_settings().iter().all(|s| without_effect(s).is_none() || !s.enabled));
        let all: String = crate::default_settings().iter().map(|s| format!("{} {}\n", s.label, s.help)).collect();
        assert!(!all.contains("WayVR") && !all.contains("Linux"), "{all}");
    }
}
