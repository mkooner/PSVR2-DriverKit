// main.swift — `displays`: list, watch, set and restore display modes.
//
// WP-05 of the macOS port (docs/macos-port/WORK_PACKAGES.md). Prepared for
// headset-day tests H-02, H-03 and the "picture in the headset" milestone.
//
// Rules honoured here (CLAUDE.md):
// - `set` refuses the built-in screen; external displays only.
// - `set` saves the previous mode and `restore` puts it back.
// - No serial numbers or personal data are printed: display IDs, vendor and
//   model numbers (hex), sizes and modes only.
// - macOS-only tool; nothing here is compiled by the Linux or Windows builds.
//
// Build: macos/tools/displays/build.sh (Command Line Tools only).

import CoreGraphics
import Foundation

// MARK: - Exit codes

enum ExitCode: Int32 {
    case ok = 0
    case usage = 1          // bad arguments
    case noSuchDisplay = 2  // id not online
    case refusedBuiltin = 3 // built-in screen: never touch it
    case noSuchMode = 4     // resolution or refresh not offered
    case applyFailed = 5    // CoreGraphics refused the change
    case noSavedState = 6   // nothing to restore
    case modeDidNotStick = 7 // the display did not keep the mode we set
}

func fail(_ message: String, _ code: ExitCode) -> Never {
    FileHandle.standardError.write((message + "\n").data(using: .utf8)!)
    exit(code.rawValue)
}

// MARK: - Online displays

func onlineDisplays() -> [CGDirectDisplayID] {
    var ids = [CGDirectDisplayID](repeating: 0, count: 16)
    var count: UInt32 = 0
    let err = CGGetOnlineDisplayList(16, &ids, &count)
    guard err == .success else { return [] }
    return Array(ids.prefix(Int(count)))
}

func requireOnline(_ id: CGDirectDisplayID) {
    guard onlineDisplays().contains(id) else {
        fail("displays: no online display with ID \(id). Run `displays list`.", .noSuchDisplay)
    }
}

// MARK: - Modes

/// All modes of a display, including the HiDPI ("looks like") ones.
/// Without kCGDisplayShowDuplicateLowResolutionModes, macOS hides the scaled
/// modes and the current mode may not appear in the list at all.
func allModes(_ display: CGDirectDisplayID) -> [CGDisplayMode] {
    let options = [kCGDisplayShowDuplicateLowResolutionModes: true] as CFDictionary
    guard let cfModes = CGDisplayCopyAllDisplayModes(display, options) else { return [] }
    return cfModes as! [CGDisplayMode]
}

func modeInfos(_ display: CGDirectDisplayID) -> [ModeInfo] {
    var infos: [ModeInfo] = []
    for mode in allModes(display) {
        infos.append(ModeInfo(width: Int(mode.pixelWidth),
                              height: Int(mode.pixelHeight),
                              refreshHz: mode.refreshRate))
    }
    // De-duplicate: the same pixel size can appear as a HiDPI and a low-res
    // entry; for choosing a mode the pixels are what matter.
    var seen = Set<String>()
    var unique: [ModeInfo] = []
    for info in infos where seen.insert("\(info.width)x\(info.height)@\(info.refreshHz)").inserted {
        unique.append(info)
    }
    return unique.sorted { a, b in
        if a.width != b.width { return a.width < b.width }
        if a.height != b.height { return a.height < b.height }
        return a.refreshHz < b.refreshHz
    }
}

/// The CGDisplayMode object for a ModeInfo, taken from the display's own list.
/// With duplicates (HiDPI vs low-res at the same pixel size) the first
/// match in the system's order wins, which keeps `set` deterministic.
func modeObject(_ display: CGDirectDisplayID, _ info: ModeInfo) -> CGDisplayMode? {
    for mode in allModes(display)
    where Int(mode.pixelWidth) == info.width
        && Int(mode.pixelHeight) == info.height
        && abs(mode.refreshRate - info.refreshHz) <= 0.5 {
        return mode
    }
    return nil
}

func describeMode(_ info: ModeInfo) -> String {
    var s = "\(info.width)x\(info.height) @ "
    if info.refreshHz == info.refreshHz.rounded() {
        s += "\(Int(info.refreshHz)) Hz"
    } else {
        s += String(format: "%.2f Hz", info.refreshHz)
    }
    return s
}

func currentModeInfo(_ display: CGDirectDisplayID) -> ModeInfo? {
    guard let mode = CGDisplayCopyDisplayMode(display) else { return nil }
    return ModeInfo(width: Int(mode.pixelWidth),
                    height: Int(mode.pixelHeight),
                    refreshHz: mode.refreshRate)
}

/// Applies a mode for this login session. CGDisplaySetDisplayMode is not used: its header says the mode "automatically
/// reverts to the permanent setting when the program terminates", and this program ends right after setting it.
func applyMode(_ display: CGDirectDisplayID, _ mode: CGDisplayMode) -> CGError {
    var config: CGDisplayConfigRef?
    var err = CGBeginDisplayConfiguration(&config)
    guard err == .success else { return err }
    err = CGConfigureDisplayWithDisplayMode(config, display, mode, nil)
    guard err == .success else {
        CGCancelDisplayConfiguration(config)
        return err
    }
    return CGCompleteDisplayConfiguration(config, .forSession)
}

func describeDisplay(_ id: CGDirectDisplayID) -> String {
    let builtin = CGDisplayIsBuiltin(id) != 0
    let vendor = CGDisplayVendorNumber(id)
    let model = CGDisplayModelNumber(id)
    let size = CGDisplayScreenSize(id) // millimetres
    var s = "Display \(id)"
    s += builtin ? " (built-in)" : " (external)"
    s += String(format: ", vendor 0x%04X, model 0x%04X", vendor, model)
    if size.width > 0 && size.height > 0 {
        s += String(format: ", %.1f cm x %.1f cm", size.width / 10, size.height / 10)
    }
    // macos/app/launch.sh doesn't put the headset's picture there.
    if CGMainDisplayID() == id { s += ", main screen" }
    return s
}

/// The mirroring warning for one display, via the pure function in
/// ModeSelect.swift (GAV technique; audit/gav-learnings.md rec 1,
/// .refs/gav/player/main.swift:2060-2080). nil when not mirroring.
func mirroringWarningLine(_ id: CGDirectDisplayID) -> String? {
    let mirrored = CGDisplayMirrorsDisplay(id)
    return mirroringWarning(displayID: UInt32(id),
                            isMirroring: mirrored != 0,
                            vendorNumber: CGDisplayVendorNumber(id),
                            modePixelWidths: modeInfos(id).map(\.width))
}

// MARK: - Saved state for `restore`

struct SavedMode: Codable {
    let displayID: UInt32
    let width: Int
    let height: Int
    let refreshHz: Double
    let savedAt: String
}

var savedStateURL: URL {
    let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
        ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Library/Application Support")
    return base.appendingPathComponent("psvr2-displays").appendingPathComponent("restore.json")
}

func loadSavedModes() -> [SavedMode] {
    guard let data = try? Data(contentsOf: savedStateURL),
          let list = try? JSONDecoder().decode([SavedMode].self, from: data) else {
        return []
    }
    return list
}

func saveModes(_ entries: [SavedMode]) {
    let dir = savedStateURL.deletingLastPathComponent()
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    if let data = try? JSONEncoder().encode(entries) {
        try? data.write(to: savedStateURL, options: .atomic)
    }
}

// MARK: - Commands

func cmdList() {
    let displays = onlineDisplays()
    if displays.isEmpty {
        print("No online displays.")
        return
    }
    for id in displays {
        print(describeDisplay(id))
        let cur = currentModeInfo(id)
        if let cur {
            print("  current: \(describeMode(cur))")
        } else {
            print("  current: unknown")
        }
        let modes = modeInfos(id)
        print("  \(modes.count) modes offered (pixel sizes; HiDPI modes deduplicated):")
        for m in modes {
            // Show what the mode looks like when it is scaled.
            var note = ""
            for cg in allModes(id)
            where Int(cg.pixelWidth) == m.width
                && Int(cg.pixelHeight) == m.height
                && abs(cg.refreshRate - m.refreshHz) < 0.001
                && (Int(cg.width) != m.width || Int(cg.height) != m.height) {
                note = " (scaled, looks like \(cg.width)x\(cg.height))"
                break
            }
            let mark = (cur != nil && cur == m) ? "*" : " "
            print("   \(mark) \(describeMode(m))\(note)")
        }
        // GAV technique: a mirrored headset cannot carry per-eye stereo.
        if let warning = mirroringWarningLine(id) {
            print("  \(warning)")
        }
    }
    print("\n* = current mode")
}

func cmdSet(_ args: [String]) {
    var idText: String?
    var spec: String?
    var dryRun = false
    var i = 0
    while i < args.count {
        switch args[i] {
        case "--dry-run":
            dryRun = true
        default:
            if idText == nil { idText = args[i] }
            else if spec == nil { spec = args[i] }
            else { fail("displays set: unexpected argument '\(args[i])'", .usage) }
        }
        i += 1
    }
    guard let idText, let spec, let id = UInt32(idText) else {
        fail("usage: displays set <id> <WxH@Hz> [--dry-run]\nexample: displays set 2 1920x1080@60", .usage)
    }
    guard let want = parseModeSpec(spec) else {
        fail("displays set: cannot read '\(spec)'; expected WxH@Hz, e.g. 1920x1080@60", .usage)
    }
    requireOnline(CGDirectDisplayID(id))

    if CGDisplayIsBuiltin(CGDirectDisplayID(id)) != 0 {
        fail("displays set: refusing display \(id): it is the built-in screen.\n"
            + "This tool changes external displays only (headset-day rule).", .refusedBuiltin)
    }

    let modes = modeInfos(CGDirectDisplayID(id))
    switch selectMode(modes: modes, want: want) {
    case .exact(let chosen), .nearestRefresh(let chosen, _):
        guard let modeObj = modeObject(CGDirectDisplayID(id), chosen) else {
            fail("displays set: selected \(chosen.description) but could not resolve it to a mode object", .applyFailed)
        }
        if dryRun {
            print("dry run: would set display \(id) to \(describeMode(chosen)) (not applied)")
            return
        }
        // Save the previous mode so `displays restore` can put it back.
        var saved = loadSavedModes().filter { $0.displayID != id }
        if let cur = currentModeInfo(CGDirectDisplayID(id)) {
            let stamp = ISO8601DateFormatter().string(from: Date())
            saved.append(SavedMode(displayID: id, width: cur.width, height: cur.height,
                                   refreshHz: cur.refreshHz, savedAt: stamp))
            saveModes(saved)
        }
        let err = applyMode(CGDirectDisplayID(id), modeObj)
        guard err == .success else {
            fail("displays set: CoreGraphics error \(err.rawValue) setting \(chosen.description)", .applyFailed)
        }
        // GAV technique (audit/gav-learnings.md rec 2, .refs/gav/player/
        // main.swift:2226-2229): read the mode back; trust the display,
        // not the call.
        guard let actual = currentModeInfo(CGDirectDisplayID(id)) else {
            fail("WARNING: display \(id): mode did not stick — asked \(describeMode(chosen)), "
                + "but the display reports no current mode after the change", .modeDidNotStick)
        }
        print("display \(id) set to \(describeMode(chosen))")
        print("actual mode after set: \(describeMode(actual))")
        guard modeStuck(asked: chosen, actual: actual) else {
            fail("WARNING: display \(id): the mode did not stick — asked \(describeMode(chosen)), "
                + "the display now reports \(describeMode(actual)). "
                + "Run `displays restore` to put the previous mode back.", .modeDidNotStick)
        }
        print("Run `displays restore` to put the previous mode back.")
    case .noResolution(let asked, let available):
        var msg = "displays set: display \(id) does not offer \(asked.width)x\(asked.height) at \(asked.refreshHz) Hz.\nModes offered:"
        for m in available { msg += "\n  \(m.description)" }
        fail(msg, .noSuchMode)
    }
}

/// Ends mirroring for one external display, so that it shows a picture of its own. Nothing happens if it has one already.
func cmdExtend(_ args: [String]) {
    guard args.count == 1, let number = UInt32(args[0]) else { fail("usage: displays extend <id>", .usage) }
    let id = CGDirectDisplayID(number)
    requireOnline(id)
    if CGDisplayIsBuiltin(id) != 0 {
        fail("displays extend: refusing display \(id): it is the built-in screen.", .refusedBuiltin)
    }
    // Those that show another one's picture: this one, or others that show this one's.
    let copies = onlineDisplays().filter { CGDisplayMirrorsDisplay($0) != 0 && ($0 == id || CGDisplayMirrorsDisplay($0) == id) }
    if copies.isEmpty {
        print("display \(id) isn't mirrored")
        return
    }
    var config: CGDisplayConfigRef?
    var err = CGBeginDisplayConfiguration(&config)
    for d in copies where err == .success {
        err = CGConfigureDisplayMirrorOfDisplay(config, d, kCGNullDirectDisplay)
    }
    if err == .success { err = CGCompleteDisplayConfiguration(config, .forSession) } else { CGCancelDisplayConfiguration(config) }
    guard err == .success else { fail("displays extend: CoreGraphics error \(err.rawValue)", .applyFailed) }
    guard onlineDisplays().contains(id), CGDisplayMirrorsDisplay(id) == 0 else {
        fail("WARNING: display \(id) is still mirrored", .modeDidNotStick)
    }
    print("display \(id) isn't mirrored any more")
}

func cmdRestore(_ args: [String]) {
    var dryRun = false
    for a in args where a == "--dry-run" { dryRun = true }
    let saved = loadSavedModes()
    if saved.isEmpty {
        fail("displays restore: no saved mode in \(savedStateURL.path). Nothing to restore.", .noSavedState)
    }
    let online = onlineDisplays()
    var didNotStick = false
    for entry in saved {
        let id = CGDirectDisplayID(entry.displayID)
        guard online.contains(id) else {
            print("display \(entry.displayID): not online; skipping (saved \(entry.savedAt))")
            continue
        }
        if CGDisplayIsBuiltin(id) != 0 {
            print("display \(entry.displayID): built-in; refusing (safety rule)")
            continue
        }
        let info = ModeInfo(width: entry.width, height: entry.height, refreshHz: entry.refreshHz)
        guard let modeObj = modeObject(id, info) else {
            print("display \(entry.displayID): saved mode \(info.description) no longer offered; skipping")
            continue
        }
        if dryRun {
            print("dry run: would restore display \(entry.displayID) to \(info.description) (not applied)")
            continue
        }
        let err = applyMode(id, modeObj)
        guard err == .success else {
            print("display \(entry.displayID): CoreGraphics error \(err.rawValue) restoring \(info.description)")
            didNotStick = true
            continue
        }
        // Same read-back as `set`: trust the display, not the call.
        guard let actual = currentModeInfo(id) else {
            print("WARNING: display \(entry.displayID): restore did not stick — "
                + "asked \(info.description), but the display reports no current mode")
            didNotStick = true
            continue
        }
        print("display \(entry.displayID) set back to \(info.description)")
        print("actual mode after restore: \(describeMode(actual))")
        if !modeStuck(asked: info, actual: actual) {
            print("WARNING: display \(entry.displayID): the mode did not stick — "
                + "asked \(info.description), the display now reports \(describeMode(actual))")
            didNotStick = true
        }
    }
    if didNotStick {
        exit(ExitCode.modeDidNotStick.rawValue)
    }
}

func cmdWatch() {
    print("watching displays; Ctrl-C to stop")
    cmdList()
    let callback: CGDisplayReconfigurationCallBack = { display, flags, _ in
        var events: [String] = []
        if flags.contains(.beginConfigurationFlag) { events.append("began") }
        if flags.contains(.setModeFlag) { events.append("mode changed") }
        if flags.contains(.addFlag) { events.append("ADDED") }
        if flags.contains(.removeFlag) { events.append("REMOVED") }
        if flags.contains(.setMainFlag) { events.append("main changed") }
        if flags.contains(.movedFlag) { events.append("moved") }
        if flags.contains(.enabledFlag) { events.append("enabled") }
        if flags.contains(.disabledFlag) { events.append("disabled") }
        if flags.contains(.mirrorFlag) { events.append("mirrored") }
        if flags.contains(.unMirrorFlag) { events.append("unmirrored") }
        if flags.contains(.desktopShapeChangedFlag) { events.append("desktop shape changed") }
        let online = onlineDisplays().map(String.init).joined(separator: ",")
        let stamp = ISO8601DateFormatter().string(from: Date())
        print("[\(stamp)] display \(display): \(events.joined(separator: ", ").isEmpty ? "changed" : events.joined(separator: ", ")); online: [\(online)]")
        // GAV technique: flag any online display that is mirroring, with the
        // headset wording when it looks like the PS VR2.
        for d in onlineDisplays() {
            if let warning = mirroringWarningLine(d) {
                print("[\(stamp)] \(warning)")
            }
        }
        fflush(stdout)
    }
    let err = CGDisplayRegisterReconfigurationCallback(callback, nil)
    guard err == .success else {
        fail("displays watch: could not register callback (error \(err.rawValue))", .applyFailed)
    }
    // Stop cleanly on Ctrl-C: the default disposition would kill the process,
    // which is acceptable, but an explicit handler keeps output flushed.
    signal(SIGINT) { _ in
        print("\nstopped")
        exit(0)
    }
    CFRunLoopRun()
}

func cmdUsage() {
    print("""
    displays — list, watch, set and restore display modes (WP-05, macOS port)

    usage:
      displays list                       ID, vendor/model, size, modes, current mode
      displays watch                      print displays as they come and go
      displays set <id> <WxH@Hz>          set an EXTERNAL display's mode (refuses built-in)
      displays extend <id>                end mirroring for an EXTERNAL display
      displays restore                    put the mode saved by the last `set` back
      displays <command> --dry-run        show what would happen, change nothing

    examples:
      displays set 2 1920x1080@60
      displays restore

    notes:
      - `set` and `restore` read the mode back from the display after
        changing it; if the mode did not stick they warn and exit 7
      - `list` and `watch` warn when a display is mirroring another one:
        a mirrored headset cannot carry per-eye stereo (GAV technique,
        docs/macos-port/audit/gav-learnings.md rec 1)
      - `set` saves the previous mode to
        ~/Library/Application Support/psvr2-displays/restore.json
      - the change applies to this login session's window server; run
        `displays restore` before logging out to be sure
      - no serial numbers or personal data are printed
    """)
}

// MARK: - Entry

let arguments = Array(CommandLine.arguments.dropFirst())
guard let command = arguments.first else { cmdUsage(); exit(ExitCode.usage.rawValue) }
switch command {
case "list": cmdList()
case "watch": cmdWatch()
case "set": cmdSet(Array(arguments.dropFirst()))
case "extend": cmdExtend(Array(arguments.dropFirst()))
case "restore": cmdRestore(Array(arguments.dropFirst()))
case "help", "-h", "--help": cmdUsage()
default:
    cmdUsage()
    exit(ExitCode.usage.rawValue)
}
