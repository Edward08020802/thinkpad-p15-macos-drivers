// Brightness: menu-bar brightness control for the P15 (Hackintosh) built-in panel.
// macOS's own slider/keys do nothing here (no "brightness" display parameter, see bklt.h), so this drives the
// raw backlight ("bklt") directly: a slider in the menu, Control-Option-Up/Down hotkeys, and the last level
// restored at launch, after wake and after display changes. After every wake it also re-applies the gamma,
// which is what brings the picture back on this machine (see reapplySoon).
import AppKit
import Carbon
import IOKit
import os
import ServiceManagement

enum Backlight {
    static let floorFraction = 0.005   // never fully off: 0 % on the slider is ~0.5 % PWM
    static let gamma = 2.0             // finer steps at the dark end

    static func percent() -> Double? {
        var v: Int32 = 0, mx: Int32 = 0
        guard bkltGet(&v, &mx) else { return nil }
        let floor = Double(mx) * floorFraction
        let x = max(0, (Double(v) - floor) / (Double(mx) - floor))
        return min(100, pow(x, 1 / gamma) * 100)
    }

    @discardableResult
    static func set(percent p: Double) -> Bool {
        var v: Int32 = 0, mx: Int32 = 0
        guard bkltGet(&v, &mx) else { return false }
        let floor = Double(mx) * floorFraction
        let x = pow(min(100, max(0, p)) / 100, gamma)
        return bkltSet(Int32((floor + (Double(mx) - floor) * x).rounded()))
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    private let menu = NSMenu()
    private let slider = NSSlider(value: 50, minValue: 0, maxValue: 100, target: nil, action: nil)
    private let label = NSTextField(labelWithString: "")
    private var hotKeys: [EventHotKeyRef?] = []
    private var titleTimer: Timer?
    private let step = 100.0 / 16
    private let savedKey = "percent"

    private var level: Double {
        get { UserDefaults.standard.object(forKey: savedKey) as? Double ?? Backlight.percent() ?? 50 }
        set { UserDefaults.standard.set(newValue, forKey: savedKey) }
    }

    func applicationDidFinishLaunching(_ note: Notification) {
        if let button = item.button {
            button.image = NSImage(systemSymbolName: "sun.max", accessibilityDescription: "Brightness")
            button.imagePosition = .imageLeading
        }
        buildMenu()
        item.menu = menu
        apply(level, show: false)
        registerHotKeys()
        watchDisplayPower()
        let ws = NSWorkspace.shared.notificationCenter
        ws.addObserver(forName: NSWorkspace.didWakeNotification, object: nil, queue: .main) { [weak self] _ in
            self?.reapplySoon()
        }
        ws.addObserver(forName: NSWorkspace.screensDidWakeNotification, object: nil, queue: .main) { [weak self] _ in
            self?.reapplySoon()
        }
        NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification,
                                               object: nil, queue: .main) { [weak self] _ in self?.reapplySoon() }
    }

    // After a display or system wake the IGFB driver re-lights the panel with black gamma and WindowServer never
    // sends the gamma ramp again, so the picture stays black (logs: "Black gamma is enabled in modeset", no
    // "Setting gamma ramp" after it). Re-applying the ColorSync gamma makes WindowServer send it (tested
    // 2026-11-09 11:01: picture back the moment this ran). NSWorkspace's screensDidWake did not arrive here
    // (11:03 test), so the trigger is the display wrangler's own power-on message from IOKit.
    private let wakeLog = Logger(subsystem: "org.irisxemetal.Brightness", category: "wake")
    private var notifyPort: IONotificationPortRef?
    private var wranglerNotifier: io_object_t = 0

    private func watchDisplayPower() {
        let wrangler = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IODisplayWrangler"))
        guard wrangler != 0 else { wakeLog.error("no IODisplayWrangler"); return }
        defer { IOObjectRelease(wrangler) }
        notifyPort = IONotificationPortCreate(kIOMainPortDefault)
        IONotificationPortSetDispatchQueue(notifyPort, .main)
        let kr = IOServiceAddInterestNotification(notifyPort, wrangler, kIOGeneralInterest, { refcon, _, msg, _ in
            guard let refcon else { return }
            let me = Unmanaged<AppDelegate>.fromOpaque(refcon).takeUnretainedValue()
            if msg == 0xE000_0230 {   // kIOMessageDeviceHasPoweredOn
                me.wakeLog.notice("display powered on, restoring gamma")
                me.reapplySoon()
            }
        }, Unmanaged.passUnretained(self).toOpaque(), &wranglerNotifier)
        wakeLog.notice("watching IODisplayWrangler power: \(kr == KERN_SUCCESS ? "ok" : "failed \(kr)", privacy: .public)")
    }

    private func reapplySoon() {
        for delay in [0.6, 1.5, 3.0] {
            DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
                guard let self else { return }
                CGDisplayRestoreColorSyncSettings()
                self.apply(self.level, show: false)
                self.wakeLog.notice("gamma restored (+\(delay, privacy: .public) s)")
            }
        }
    }

    private func apply(_ p: Double, show: Bool) {
        let p = min(100, max(0, p))
        level = p
        let ok = Backlight.set(percent: p)
        slider.doubleValue = p
        label.stringValue = ok ? String(format: "%.0f%%", p) : "n/a"
        item.button?.toolTip = ok ? String(format: "Brightness %.0f%%", p) : "Backlight not available"
        if show { flashTitle(ok ? String(format: " %.0f%%", p) : " n/a") }
    }

    private func flashTitle(_ s: String) {
        item.button?.attributedTitle = NSAttributedString(string: s, attributes: [
            .font: NSFont.monospacedDigitSystemFont(ofSize: 0, weight: .regular)])
        titleTimer?.invalidate()
        titleTimer = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: false) { [weak self] _ in
            self?.item.button?.title = ""
        }
    }

    private func buildMenu() {
        menu.delegate = self
        let view = NSView(frame: NSRect(x: 0, y: 0, width: 240, height: 30))
        let sun1 = NSImageView(image: NSImage(systemSymbolName: "sun.min", accessibilityDescription: nil)!)
        sun1.frame = NSRect(x: 14, y: 7, width: 16, height: 16)
        slider.frame = NSRect(x: 34, y: 5, width: 150, height: 20)
        slider.isContinuous = true
        slider.target = self
        slider.action = #selector(sliderMoved)
        label.frame = NSRect(x: 190, y: 7, width: 44, height: 16)
        label.font = .monospacedDigitSystemFont(ofSize: NSFont.systemFontSize, weight: .regular)
        label.alignment = .right
        view.addSubview(sun1); view.addSubview(slider); view.addSubview(label)
        let sliderItem = NSMenuItem()
        sliderItem.view = view
        menu.addItem(sliderItem)
        menu.addItem(.separator())
        let up = NSMenuItem(title: "Brighter", action: #selector(brighter), keyEquivalent: String(UnicodeScalar(NSUpArrowFunctionKey)!))
        up.keyEquivalentModifierMask = [.control, .option]; up.target = self
        let down = NSMenuItem(title: "Dimmer", action: #selector(dimmer), keyEquivalent: String(UnicodeScalar(NSDownArrowFunctionKey)!))
        down.keyEquivalentModifierMask = [.control, .option]; down.target = self
        menu.addItem(up); menu.addItem(down)
        menu.addItem(.separator())
        let login = NSMenuItem(title: "Open at Login", action: #selector(toggleLogin), keyEquivalent: "")
        login.target = self
        login.tag = 1
        menu.addItem(login)
        menu.addItem(NSMenuItem(title: "Quit Brightness", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        if let p = Backlight.percent() { slider.doubleValue = p; label.stringValue = String(format: "%.0f%%", p) }
        menu.item(withTag: 1)?.state = SMAppService.mainApp.status == .enabled ? .on : .off
    }

    @objc private func sliderMoved() { apply(slider.doubleValue, show: false) }
    @objc func brighter() { apply((level / step).rounded() * step + step, show: true) }
    @objc func dimmer() { apply((level / step).rounded() * step - step, show: true) }

    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() }
            else { try SMAppService.mainApp.register() }
        } catch {
            let alert = NSAlert()
            alert.messageText = "Could not change Open at Login"
            alert.informativeText = error.localizedDescription
            alert.runModal()
        }
    }

    // Global hotkeys (Carbon; no Accessibility permission needed): Control-Option-Up / Down.
    private func registerHotKeys() {
        var spec = EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed))
        InstallEventHandler(GetApplicationEventTarget(), { _, event, userData in
            var id = EventHotKeyID()
            GetEventParameter(event, EventParamName(kEventParamDirectObject), EventParamType(typeEventHotKeyID),
                              nil, MemoryLayout<EventHotKeyID>.size, nil, &id)
            let me = Unmanaged<AppDelegate>.fromOpaque(userData!).takeUnretainedValue()
            if id.id == 1 { me.brighter() } else if id.id == 2 { me.dimmer() }
            return noErr
        }, 1, &spec, Unmanaged.passUnretained(self).toOpaque(), nil)
        let mods = UInt32(controlKey | optionKey)
        for (i, key) in [(1, kVK_UpArrow), (2, kVK_DownArrow)] {
            var ref: EventHotKeyRef?
            RegisterEventHotKey(UInt32(key), mods, EventHotKeyID(signature: OSType(0x50313542), id: UInt32(i)),
                                GetApplicationEventTarget(), 0, &ref)
            hotKeys.append(ref)
        }
    }
}

// CLI for checking without the GUI: `Brightness --get`, `Brightness --set <percent>`.
let args = CommandLine.arguments
if args.count >= 2 && args[1] == "--get" {
    var v: Int32 = 0, mx: Int32 = 0
    guard bkltGet(&v, &mx) else { print("backlight not available"); exit(1) }
    print(String(format: "%.0f%% (bklt %d of %d)", Backlight.percent() ?? -1, v, mx))
    exit(0)
}
if args.count >= 3 && args[1] == "--set", let p = Double(args[2]) {
    guard Backlight.set(percent: p) else { print("backlight not available"); exit(1) }
    var v: Int32 = 0, mx: Int32 = 0
    _ = bkltGet(&v, &mx)
    print(String(format: "set %.0f%% (bklt %d of %d)", p, v, mx))
    exit(0)
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
