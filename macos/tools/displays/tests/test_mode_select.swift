// test_mode_select.swift — unit tests for the mode-selection logic.
//
// Runs on any Mac with the Command Line Tools, no display attached and no
// CoreGraphics involved (see Sources/ModeSelect.swift). Built by run-tests.sh.

import Foundation

var failures = 0
var checks = 0

func check(_ name: String, _ condition: Bool) {
    checks += 1
    if condition {
        print("ok   - \(name)")
    } else {
        failures += 1
        print("FAIL - \(name)")
    }
}

// A sample PS VR2-like mode list, as CGDisplayCopyAllDisplayModes would give.
// The headset offers 1920x1080@60 (cinematic mode) plus its VR modes.
let psvr2Modes: [ModeInfo] = [
    ModeInfo(width: 4000, height: 2040, refreshHz: 89.91),
    ModeInfo(width: 4000, height: 2040, refreshHz: 119.98),
    ModeInfo(width: 2448, height: 2450, refreshHz: 89.91),
    ModeInfo(width: 1920, height: 1080, refreshHz: 59.94),
    ModeInfo(width: 1280, height: 720, refreshHz: 59.94),
]

// A sample external-monitor list with several refresh rates at one size.
let monitorModes: [ModeInfo] = [
    ModeInfo(width: 1920, height: 1080, refreshHz: 50.0),
    ModeInfo(width: 1920, height: 1080, refreshHz: 59.94),
    ModeInfo(width: 1920, height: 1080, refreshHz: 60.0),
    ModeInfo(width: 1920, height: 1080, refreshHz: 120.0),
    ModeInfo(width: 2560, height: 1440, refreshHz: 59.95),
]

// --- parsing ---------------------------------------------------------------

check("parse 1920x1080@60",
      parseModeSpec("1920x1080@60") == DesiredMode(width: 1920, height: 1080, refreshHz: 60))
check("parse 1920x1080@59.94",
      parseModeSpec("1920x1080@59.94") == DesiredMode(width: 1920, height: 1080, refreshHz: 59.94))
check("parse 4000x2040@89.91",
      parseModeSpec("4000x2040@89.91") == DesiredMode(width: 4000, height: 2040, refreshHz: 89.91))
check("reject missing refresh", parseModeSpec("1920x1080") == nil)
check("reject missing @", parseModeSpec("1920x1080-60") == nil)
check("reject garbage", parseModeSpec("hello") == nil)
check("reject zero size", parseModeSpec("0x1080@60") == nil)
check("reject negative refresh", parseModeSpec("1920x1080@-60") == nil)
check("reject empty", parseModeSpec("") == nil)

// --- exact selection ---------------------------------------------------------

if case .exact(let m) = selectMode(modes: psvr2Modes,
                                   want: DesiredMode(width: 1920, height: 1080, refreshHz: 60)) {
    check("1080p60 ask picks 1920x1080@59.94 exactly (within 0.5 Hz)",
          m == ModeInfo(width: 1920, height: 1080, refreshHz: 59.94))
} else {
    check("1080p60 ask picks 1920x1080@59.94 exactly (within 0.5 Hz)", false)
}

if case .exact(let m) = selectMode(modes: psvr2Modes,
                                   want: DesiredMode(width: 4000, height: 2040, refreshHz: 89.91)) {
    check("exact 4000x2040@89.91 picks itself",
          m == ModeInfo(width: 4000, height: 2040, refreshHz: 89.91))
} else {
    check("exact 4000x2040@89.91 picks itself", false)
}

// --- nearest-refresh selection ----------------------------------------------

if case .nearestRefresh(let m, let asked) = selectMode(modes: monitorModes,
        want: DesiredMode(width: 1920, height: 1080, refreshHz: 75)) {
    // distances: 50 -> 25, 59.94 -> 15.06, 60 -> 15, 120 -> 45. Nearest is 60.
    check("75 Hz ask on a 50/60/120 monitor picks 60 Hz as nearest",
          m.refreshHz == 60.0 && asked == 75)
} else {
    check("75 Hz ask on a 50/60/120 monitor picks 60 Hz as nearest", false)
}

if case .nearestRefresh(let m, _) = selectMode(modes: monitorModes,
        want: DesiredMode(width: 1920, height: 1080, refreshHz: 110)) {
    // distances: 60 -> 50, 120 -> 10. Nearest is 120.
    check("110 Hz ask picks 120 Hz", m.refreshHz == 120.0)
} else {
    check("110 Hz ask picks 120 Hz", false)
}

// Tie between 50 and 70 for an ask of 60: prefer the higher rate.
let tieModes = [ModeInfo(width: 1000, height: 100, refreshHz: 50),
                ModeInfo(width: 1000, height: 100, refreshHz: 70)]
if case .nearestRefresh(let m, _) = selectMode(modes: tieModes,
        want: DesiredMode(width: 1000, height: 100, refreshHz: 60)) {
    check("tie 50 vs 70 for a 60 Hz ask prefers 70", m.refreshHz == 70)
} else {
    check("tie 50 vs 70 for a 60 Hz ask prefers 70", false)
}

// --- no resolution -----------------------------------------------------------

if case .noResolution(let asked, let available) = selectMode(modes: psvr2Modes,
        want: DesiredMode(width: 3840, height: 2160, refreshHz: 60)) {
    check("3840x2160 not offered -> noResolution keeps the ask and the list",
          asked == DesiredMode(width: 3840, height: 2160, refreshHz: 60)
              && available.count == psvr2Modes.count)
} else {
    check("3840x2160 not offered -> noResolution keeps the ask and the list", false)
}

if case .noResolution = selectMode(modes: [],
        want: DesiredMode(width: 1, height: 1, refreshHz: 1)) {
    check("empty mode list -> noResolution", true)
} else {
    check("empty mode list -> noResolution", false)
}

// Order of the input list must not change the outcome.
let shuffled: [ModeInfo] = [psvr2Modes[3], psvr2Modes[0], psvr2Modes[4], psvr2Modes[1], psvr2Modes[2]]
if case .exact(let m) = selectMode(modes: shuffled,
        want: DesiredMode(width: 1920, height: 1080, refreshHz: 60)) {
    check("shuffled list still selects the same exact mode",
          m == ModeInfo(width: 1920, height: 1080, refreshHz: 59.94))
} else {
    check("shuffled list still selects the same exact mode", false)
}

// --- mirrored-headset warning (GAV technique, round 2) ----------------------

check("looksLikePSVR2: EDID vendor 0x4DD9 alone matches",
      looksLikePSVR2(vendorNumber: 0x4DD9, modePixelWidths: []))
check("looksLikePSVR2: a 4000-pixel-wide mode alone matches",
      looksLikePSVR2(vendorNumber: 0x0610, modePixelWidths: [1920, 4000]))
check("looksLikePSVR2: ordinary vendor and no 4000 mode does not match",
      !looksLikePSVR2(vendorNumber: 0x0610, modePixelWidths: [1920, 2560, 3024]))
check("looksLikePSVR2: 3999 or 4001 pixels is not the headset width",
      !looksLikePSVR2(vendorNumber: 0, modePixelWidths: [3999, 4001]))

check("mirroringWarning: not mirroring -> no warning",
      mirroringWarning(displayID: 1, isMirroring: false,
                       vendorNumber: 0x4DD9, modePixelWidths: [4000]) == nil)

let baseWarning = mirroringWarning(displayID: 2, isMirroring: true,
                                   vendorNumber: 0x0610, modePixelWidths: [1920])
check("mirroringWarning: mirroring an ordinary display warns",
      baseWarning == "WARNING: display 2 is mirroring another display — "
        + "a mirrored headset cannot carry per-eye stereo; "
        + "unmirror in System Settings > Displays")

let headsetWarning = mirroringWarning(displayID: 3, isMirroring: true,
                                      vendorNumber: 0x4DD9, modePixelWidths: [1920])
let expectedHeadsetLine = "WARNING: display 3 is mirroring another display — "
    + "a mirrored headset cannot carry per-eye stereo; "
    + "unmirror in System Settings > Displays"
    + " — this looks like the PS VR2 headset; set it to an Extended display"
check("mirroringWarning: EDID 0x4DD9 adds the explicit headset wording",
      headsetWarning == expectedHeadsetLine)

let wideWarning = mirroringWarning(displayID: 4, isMirroring: true,
                                   vendorNumber: 0, modePixelWidths: [4000, 2040])
check("mirroringWarning: a 4000-pixel mode adds the explicit headset wording",
      wideWarning?.contains("this looks like the PS VR2 headset") == true)

// --- mode read-back (GAV technique, round 2) --------------------------------

let asked60 = ModeInfo(width: 1920, height: 1080, refreshHz: 59.94)
check("modeStuck: identical mode stuck",
      modeStuck(asked: asked60, actual: ModeInfo(width: 1920, height: 1080, refreshHz: 59.94)))
check("modeStuck: 60.0 vs 59.94 within tolerance",
      modeStuck(asked: ModeInfo(width: 1920, height: 1080, refreshHz: 60),
                actual: ModeInfo(width: 1920, height: 1080, refreshHz: 59.94)))
check("modeStuck: 0.6 Hz off is outside tolerance",
      !modeStuck(asked: ModeInfo(width: 1920, height: 1080, refreshHz: 60),
                 actual: ModeInfo(width: 1920, height: 1080, refreshHz: 60.6)))
check("modeStuck: wrong width is not stuck",
      !modeStuck(asked: asked60, actual: ModeInfo(width: 1280, height: 1080, refreshHz: 59.94)))
check("modeStuck: wrong height is not stuck",
      !modeStuck(asked: asked60, actual: ModeInfo(width: 1920, height: 720, refreshHz: 59.94)))
check("modeStuck: fallback to another refresh is not stuck",
      !modeStuck(asked: asked60, actual: ModeInfo(width: 1920, height: 1080, refreshHz: 30)))

print("\(checks - failures)/\(checks) checks passed")
exit(failures == 0 ? 0 : 1)
