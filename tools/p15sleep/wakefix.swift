// wakefix: diagnose the black picture after display wake on the P15 (WindowServer never re-sends the gamma ramp;
// the IGFB log shows "Black gamma is enabled in modeset" and no "Setting gamma ramp" afterwards).
// Waits for the display to power off and on again, then tries one remedy every 4 s and announces each step
// aloud ("step one", ...) so the user can say which one brought the picture back. Log lines are fsync'd so they
// survive a forced power-off. Run from the logged-in user's session (needs WindowServer).
//   wakefix [seconds]     (default 120 s to wait for the sleep/wake)
import CoreGraphics
import Foundation
import IOKit
import IOKit.graphics

let logPath = NSHomeDirectory() + "/NvidiaTuringDriver/build/waketest/wakefix-\(Int(Date().timeIntervalSince1970)).log"
FileManager.default.createFile(atPath: logPath, contents: nil)
let logFD = open(logPath, O_WRONLY | O_APPEND)

func log(_ s: String) {
    let f = DateFormatter(); f.dateFormat = "HH:mm:ss.SSS"
    let line = "\(f.string(from: Date())) \(s)\n"
    FileHandle.standardOutput.write(line.data(using: .utf8)!)
    _ = line.withCString { write(logFD, $0, strlen($0)) }
    fsync(logFD)
}

func say(_ s: String) {
    let p = Process(); p.launchPath = "/usr/bin/say"; p.arguments = [s]
    try? p.run(); p.waitUntilExit()
}

func displayPower() -> Int {
    let svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IODisplayWrangler"))
    defer { IOObjectRelease(svc) }
    guard svc != 0, let pm = IORegistryEntryCreateCFProperty(svc, "IOPowerManagement" as CFString, nil, 0)?
        .takeRetainedValue() as? [String: Any] else { return -1 }
    return pm["CurrentPowerState"] as? Int ?? -1
}

func bkltNudge() -> String {
    let d = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleBacklightDisplay"))
    defer { IOObjectRelease(d) }
    var v: Int32 = 0, mn: Int32 = 0, mx: Int32 = 0
    guard d != 0, IODisplayGetIntegerRangeParameter(d, 0, "bklt" as CFString, &v, &mn, &mx) == kIOReturnSuccess else {
        return "bklt not readable"
    }
    let other = v > 1000 ? v - 700 : v + 700
    let r1 = IODisplaySetIntegerParameter(d, 0, "bklt" as CFString, other); IODisplayCommitParameters(d, 0)
    usleep(300_000)
    let r2 = IODisplaySetIntegerParameter(d, 0, "bklt" as CFString, v); IODisplayCommitParameters(d, 0)
    return "bklt \(v) -> \(other) (\(r1)) -> \(v) (\(r2))"
}

let wait = Double(CommandLine.arguments.dropFirst().first ?? "") ?? 120
let main = CGMainDisplayID()
log("start: display \(main) builtin=\(CGDisplayIsBuiltin(main)) power=\(displayPower()); waiting \(Int(wait)) s for off -> on")

// wait for the display to go off, then on again
let deadline = Date().addingTimeInterval(wait)
var sawOff = false
while Date() < deadline {
    let p = displayPower()
    if p >= 0 && p < 4 && !sawOff { sawOff = true; log("display off (power \(p))") }
    if sawOff && p == 4 { log("display on again"); break }
    usleep(200_000)
}
guard sawOff, displayPower() == 4 else { log("no off -> on seen, exiting"); exit(0) }

let steps: [(String, () -> String)] = [
    ("re-apply ColorSync gamma", {
        CGDisplayRestoreColorSyncSettings(); return "CGDisplayRestoreColorSyncSettings done"
    }),
    ("force a gamma table, then restore", {
        let r = CGSetDisplayTransferByFormula(main, 0, 1, 1, 0, 1, 1, 0, 1, 1)
        usleep(300_000); CGDisplayRestoreColorSyncSettings()
        return "CGSetDisplayTransferByFormula -> \(r.rawValue), restored"
    }),
    ("nudge the backlight", { bkltNudge() }),
    ("re-set the display mode", {
        guard let mode = CGDisplayCopyDisplayMode(main) else { return "no current mode" }
        var cfg: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&cfg) == .success else { return "begin config failed" }
        CGConfigureDisplayWithDisplayMode(cfg, main, mode, nil)
        let r = CGCompleteDisplayConfiguration(cfg, .forSession)
        return "mode \(mode.width)x\(mode.height) re-applied -> \(r.rawValue)"
    }),
]
let words = ["one", "two", "three", "four"]
sleep(2)
for (i, step) in steps.enumerated() {
    say("step \(words[i])")
    log("step \(i + 1): \(step.0)")
    log("   \(step.1())")
    sleep(4)
}
say("done")
log("done")
