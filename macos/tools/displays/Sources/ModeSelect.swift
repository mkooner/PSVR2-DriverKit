// ModeSelect.swift — pure display-mode selection for the `displays` tool.
//
// WP-05 of the macOS port (docs/macos-port/WORK_PACKAGES.md). No CoreGraphics
// here on purpose: the selection logic is unit-testable with the Command Line
// Tools alone, with sample mode lists and no display attached (tests/).
//
// macOS-only tool. Not compiled by any Linux or Windows build.

import Foundation

/// One mode, stripped of CoreGraphics types so it can be tested.
struct ModeInfo: Equatable, CustomStringConvertible {
    let width: Int          // pixel width
    let height: Int         // pixel height
    let refreshHz: Double   // e.g. 60.0 or 59.94

    var description: String {
        if refreshHz == refreshHz.rounded() {
            return "\(width)x\(height)@\(Int(refreshHz))"
        }
        return String(format: "%dx%d@%.2f", width, height, refreshHz)
    }
}

/// What the user asked for on the command line.
struct DesiredMode: Equatable {
    let width: Int
    let height: Int
    let refreshHz: Double
}

/// Outcome of selectMode.
enum ModeChoice {
    /// A mode matches width, height and refresh exactly (within 0.5 Hz).
    case exact(ModeInfo)
    /// No exact refresh, but the resolution exists: the closest refresh rate.
    case nearestRefresh(ModeInfo, askedHz: Double)
    /// The resolution is not offered at all.
    case noResolution(asked: DesiredMode, available: [ModeInfo])
}

/// Parses "1920x1080@60" or "1920x1080@59.94".
/// The refresh part is required: at headset day an ambiguous pick is worse
/// than a clear error.
func parseModeSpec(_ spec: String) -> DesiredMode? {
    let parts = spec.split(separator: "@", maxSplits: 1)
    guard parts.count == 2 else { return nil }
    let wh = parts[0].split(separator: "x", maxSplits: 1)
    guard wh.count == 2,
          let w = Int(wh[0]), let h = Int(wh[1]),
          w > 0, h <= 16384,
          let hz = Double(parts[1]), hz > 0, hz < 1000
    else { return nil }
    return DesiredMode(width: w, height: h, refreshHz: hz)
}

// MARK: - Mirrored-headset warning (GAV technique, follow-up round 2026-12-26)
//
// Source: docs/macos-port/audit/gav-learnings.md, recommendation 1 (display
// handling), technique read at .refs/gav/player/main.swift:2060-2080 (pin
// 2dea230c): a display that mirrors another one and has EDID vendor 0x4DD9
// ("SNY") or any mode 4000 pixels wide looks like the PS VR2 headset; a
// mirrored headset cannot carry per-eye stereo. Pure functions only — the
// CoreGraphics plumbing lives in main.swift.
//
// Caveat from the audit: the width-4000 check alone can false-positive on a
// real 4000-wide display, so the tool words this as "looks like", never as
// identity (audit rec 1: warning label, never identity).

/// EDID vendor number "SNY" = 0x4DD9, the signature GAV checks for.
let psvr2EdidVendorNumber: UInt32 = 0x4DD9
/// The headset's widest offered mode is 4000 pixels (4000x2040).
let psvr2ModePixelWidth = 4000

/// Does this display carry the PS VR2 headset signature? EDID vendor 0x4DD9
/// or any offered mode 4000 pixels wide. A label for warnings, not identity.
func looksLikePSVR2(vendorNumber: UInt32, modePixelWidths: [Int]) -> Bool {
    if vendorNumber == psvr2EdidVendorNumber { return true }
    return modePixelWidths.contains(psvr2ModePixelWidth)
}

/// The mirroring warning for one display, or nil when there is nothing to
/// warn about. `isMirroring` is `CGDisplayMirrorsDisplay(id) != 0`.
func mirroringWarning(displayID: UInt32, isMirroring: Bool,
                      vendorNumber: UInt32, modePixelWidths: [Int]) -> String? {
    guard isMirroring else { return nil }
    var line = "WARNING: display \(displayID) is mirroring another display — "
        + "a mirrored headset cannot carry per-eye stereo; "
        + "unmirror in System Settings > Displays"
    if looksLikePSVR2(vendorNumber: vendorNumber, modePixelWidths: modePixelWidths) {
        line += " — this looks like the PS VR2 headset; set it to an Extended display"
    }
    return line
}

// MARK: - Mode read-back (GAV technique, follow-up round 2026-12-26)
//
// Source: docs/macos-port/audit/gav-learnings.md §3.1 (display handling),
// recommendations 1-2: GAV reads the actual mode back with
// CGDisplayCopyDisplayMode after configuring (.refs/gav/player/main.swift:
// 2226-2229 at the pin). Pure comparison; the read itself is in main.swift.

/// Did the display keep the mode we asked for? Same width, height, and
/// refresh within the ±0.5 Hz tolerance the selector already uses.
func modeStuck(asked: ModeInfo, actual: ModeInfo) -> Bool {
    return actual.width == asked.width
        && actual.height == asked.height
        && abs(actual.refreshHz - asked.refreshHz) <= 0.5
}

/// Picks the mode to apply.
///
/// Rules, in order:
/// 1. exact: same pixel size and refresh within 0.5 Hz (covers 59.94 vs 60),
/// 2. nearestRefresh: same pixel size, refresh rate closest to the ask
///    (ties go to the higher rate),
/// 3. noResolution: the size is not offered.
func selectMode(modes: [ModeInfo], want: DesiredMode) -> ModeChoice {
    let sameSize = modes.filter { $0.width == want.width && $0.height == want.height }
    if let exact = sameSize.first(where: { abs($0.refreshHz - want.refreshHz) <= 0.5 }) {
        return .exact(exact)
    }
    if let near = sameSize.min(by: { a, b in
        let da = abs(a.refreshHz - want.refreshHz)
        let db = abs(b.refreshHz - want.refreshHz)
        if da != db { return da < db }
        return a.refreshHz > b.refreshHz   // tie: prefer the higher rate
    }) {
        return .nearestRefresh(near, askedHz: want.refreshHz)
    }
    return .noResolution(asked: want, available: modes)
}
