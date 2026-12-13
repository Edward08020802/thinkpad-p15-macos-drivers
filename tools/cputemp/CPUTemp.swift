// CPUTemp: menu-bar CPU temperature for the P15 (Hackintosh). Reads the SMC keys that VirtualSMC's
// SMCProcessor publishes: TC0P = package, TC1C..TCnC = cores, PCPR = package power (W).
// Activity Monitor has no temperature column on any Mac, so this lives in the menu bar instead.
import AppKit
import ServiceManagement

final class SMC {
    private let conn: io_connect_t
    init?() {
        conn = smcOpen()
        if conn == 0 { return nil }
    }
    deinit { IOServiceClose(conn) }

    func value(_ key: String) -> Double? {
        let k = key.utf8.reduce(UInt32(0)) { $0 << 8 | UInt32($1) }
        var type: UInt32 = 0
        var bytes = [UInt8](repeating: 0, count: 32)
        let size = bytes.withUnsafeMutableBufferPointer { smcRead(conn, k, &type, $0.baseAddress) }
        guard size > 0 else { return nil }
        var v = 0.0
        let ok = bytes.withUnsafeBufferPointer { smcDecode(type, $0.baseAddress, size, &v) }
        return ok ? v : nil
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    private let menu = NSMenu()
    private var smc: SMC?
    private var timer: Timer?
    private var coreKeys: [String] = []

    func applicationDidFinishLaunching(_ note: Notification) {
        smc = SMC()
        // Cores the SMC actually reports (TC1C, TC2C, ...), stop at the first missing one.
        if let smc {
            for i in 1...32 {
                let key = "TC\(String(i, radix: 36).uppercased())C"
                guard smc.value(key) != nil else { break }
                coreKeys.append(key)
            }
        }
        menu.delegate = self
        item.menu = menu
        if let button = item.button {
            button.image = NSImage(systemSymbolName: "thermometer.medium", accessibilityDescription: "CPU temperature")
            button.imagePosition = .imageLeading
        }
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in self?.refresh() }
        timer?.tolerance = 0.5
    }

    private func packageTemp() -> Double? {
        guard let smc else { return nil }
        for key in ["TC0P", "TC0D", "TC0E", "TC0F"] {
            if let v = smc.value(key), v > 0 { return v }
        }
        return coreKeys.compactMap { smc.value($0) }.max()
    }

    private func refresh() {
        guard let button = item.button else { return }
        guard let t = packageTemp() else {
            button.title = " --"
            button.toolTip = "AppleSMC not readable (is VirtualSMC + SMCProcessor loaded?)"
            return
        }
        let color: NSColor = t >= 90 ? .systemRed : t >= 80 ? .systemOrange : .labelColor
        button.attributedTitle = NSAttributedString(
            string: String(format: " %.0f°", t),
            attributes: [.foregroundColor: color, .font: NSFont.monospacedDigitSystemFont(ofSize: 0, weight: .regular)])
        button.toolTip = String(format: "CPU package %.0f °C", t)
    }

    // Rebuild the menu each time it opens so the numbers are current.
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let package = packageTemp()
        menu.addItem(info(package.map { String(format: "CPU package   %.0f °C", $0) } ?? "CPU package   --"))
        if let watts = smc?.value("PCPR"), watts > 0 {
            menu.addItem(info(String(format: "Package power %.1f W", watts)))
        }
        menu.addItem(.separator())
        for (i, key) in coreKeys.enumerated() {
            let v = smc?.value(key)
            menu.addItem(info(v.map { String(format: "Core %d        %.0f °C", i + 1, $0) } ?? "Core \(i + 1)  --"))
        }
        menu.addItem(.separator())
        let login = NSMenuItem(title: "Open at Login", action: #selector(toggleLogin), keyEquivalent: "")
        login.target = self
        login.state = SMAppService.mainApp.status == .enabled ? .on : .off
        menu.addItem(login)
        let am = NSMenuItem(title: "Open Activity Monitor", action: #selector(openActivityMonitor), keyEquivalent: "")
        am.target = self
        menu.addItem(am)
        menu.addItem(NSMenuItem(title: "Quit CPUTemp", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
    }

    private func info(_ title: String) -> NSMenuItem {
        let mi = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        mi.attributedTitle = NSAttributedString(string: title, attributes: [
            .font: NSFont.monospacedDigitSystemFont(ofSize: NSFont.systemFontSize, weight: .regular)])
        return mi
    }

    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled {
                try SMAppService.mainApp.unregister()
            } else {
                try SMAppService.mainApp.register()
            }
        } catch {
            let alert = NSAlert()
            alert.messageText = "Could not change Open at Login"
            alert.informativeText = error.localizedDescription
            alert.runModal()
        }
    }

    @objc private func openActivityMonitor() {
        NSWorkspace.shared.openApplication(at: URL(fileURLWithPath: "/System/Applications/Utilities/Activity Monitor.app"),
                                           configuration: NSWorkspace.OpenConfiguration())
    }
}

// `CPUTemp --print`: same SMC path as the menu, printed once (for checking without the GUI).
if CommandLine.arguments.contains("--print") {
    guard let smc = SMC() else { print("AppleSMC not readable"); exit(1) }
    for key in ["TC0P", "TC0D", "PCPR"] { print(key, smc.value(key).map { String(format: "%.2f", $0) } ?? "--") }
    for i in 1...32 {
        let key = "TC\(String(i, radix: 36).uppercased())C"
        guard let v = smc.value(key) else { break }
        print("core \(i) \(key) \(String(format: "%.0f", v))")
    }
    exit(0)
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
