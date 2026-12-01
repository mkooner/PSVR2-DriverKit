// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//! Controller Models: WayVR's wrist display further down the forearm, so the controller models don't cover it.
//!
//! WayVR keeps the display's place in `<config>/wayvr/conf.d/zz-saved-state.json5`: `saved_transform` of the overlay
//! "watch" in the set "global", a 3x4 matrix from the hand's aim pose, or null for its own place. Only null is
//! replaced, and only our own place is ever taken back to null: a place the player chose stays. No file, no such
//! entry, or the display on the other hand: nothing is done. WayVR reads the file at its start and writes it itself,
//! so this is for while WayVR is closed.

use std::fs;
use std::path::Path;

/// WayVR's own place and size (0.115), 11 cm further back along the aim pose: the Sense models end at 15.2 cm.
const DOWN: [f64; 12] = [
    0.0, -0.00012952, -0.115, -0.00012952, -0.115, 0.00012952, -0.115, 0.00012952, 0.0, -0.03, -0.01, 0.235,
];
pub const BACKUP_SUFFIX: &str = ".driverkit-backup";
const FILE: &str = "zz-saved-state.json5";

/// WayVR stores the numbers as 32-bit floats: near enough is ours.
fn is_ours(v: &serde_json::Value) -> bool {
    v.as_array().is_some_and(|a| {
        a.len() == DOWN.len() && a.iter().zip(DOWN).all(|(x, d)| x.as_f64().is_some_and(|x| (x - d).abs() < 1e-5))
    })
}

/// The state with the display moved down (or back), None when there is nothing to change.
fn updated(text: &str, down: bool) -> Option<String> {
    let mut state: serde_json::Value = serde_json::from_str(text).ok()?;
    let set = state.get_mut("sets")?.as_array_mut()?.iter_mut().find(|s| s["name"] == "global")?;
    let watch = set.get_mut("overlays")?.get_mut("watch")?;
    if watch["positioning"]["FollowHand"]["hand"] != "Left" {
        return None;
    }
    let place = watch.get_mut("saved_transform")?;
    if down && place.is_null() {
        *place = serde_json::json!(DOWN);
    } else if !down && is_ours(place) {
        *place = serde_json::Value::Null;
    } else {
        return None;
    }
    serde_json::to_string_pretty(&state).ok()
}

/// Moves the display in WayVR's folder `dir`: Ok(true) when the file was changed. The first original is kept.
pub fn apply(dir: &Path, down: bool) -> std::io::Result<bool> {
    let path = dir.join("conf.d").join(FILE);
    let old = match fs::read_to_string(&path) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(e),
    };
    let Some(new) = updated(&old, down) else { return Ok(false) };
    // Not in conf.d: WayVR reads the files there.
    let backup = dir.join(format!("{FILE}{BACKUP_SUFFIX}"));
    if !backup.exists() {
        fs::write(&backup, &old)?;
    }
    let tmp = dir.join(format!("{FILE}.driverkit-tmp"));
    if let Err(e) = fs::write(&tmp, &new).and_then(|_| fs::rename(&tmp, &path)) {
        let _ = fs::remove_file(&tmp);
        return Err(e);
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn state(hand: &str, place: &str) -> String {
        format!(
            r#"{{"sets":[{{"name":"","overlays":{{"kbd":{{"saved_transform":null}}}}}},{{"name":"global","overlays":{{"watch":
            {{"alpha":0.5,"positioning":{{"FollowHand":{{"hand":"{hand}","lerp":1.0}}}},"saved_transform":{place}}}}}}}],"last_set":0}}"#
        )
    }

    #[test]
    fn moves_down_and_back_and_changes_nothing_else() {
        let d = std::env::temp_dir().join(format!("driverkit-watch-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        assert!(!apply(&d, true).unwrap()); // WayVR never ran
        fs::create_dir_all(d.join("conf.d")).unwrap();
        let p = d.join("conf.d").join(FILE);
        let old = state("Left", "null");
        fs::write(&p, &old).unwrap();
        let read = || serde_json::from_str::<serde_json::Value>(&fs::read_to_string(&p).unwrap()).unwrap();
        let before = read();
        assert!(!apply(&d, false).unwrap());
        assert!(apply(&d, true).unwrap());
        let mut expect = before.clone();
        expect["sets"][1]["overlays"]["watch"]["saved_transform"] = serde_json::json!(DOWN);
        assert_eq!(read(), expect);
        assert!(!apply(&d, true).unwrap());
        assert!(apply(&d, false).unwrap());
        assert_eq!(read(), before);
        assert_eq!(fs::read_to_string(d.join(format!("{FILE}{BACKUP_SUFFIX}"))).unwrap(), old);
        assert_eq!(fs::read_dir(d.join("conf.d")).unwrap().count(), 1);
        let _ = fs::remove_dir_all(&d);
    }

    /// As WayVR writes it back: 32-bit floats.
    #[test]
    fn knows_its_own_place_again() {
        let f32s = serde_json::to_string(&DOWN.map(|x| x as f32)).unwrap();
        assert!(updated(&state("Left", &f32s), false).is_some());
    }

    #[test]
    fn the_players_own_place_and_other_files_are_left_alone() {
        let own = "[0.1,0,0,0,0.1,0,0,0,0.1,0.05,0,0.2]";
        for down in [true, false] {
            assert_eq!(updated(&state("Left", own), down), None);
            assert_eq!(updated(&state("Right", "null"), down), None);
            assert_eq!(updated("{}", down), None);
            assert_eq!(updated("[1]", down), None);
            assert_eq!(updated("not json", down), None);
            assert_eq!(updated("{\"sets\":[{\"name\":\"global\",\"overlays\":{}}]}", down), None);
        }
    }
}
