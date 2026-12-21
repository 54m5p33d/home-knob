// Knob Helper: a small menu bar app that feeds the desk knob over its USB serial port.
// Sends the next calendar event (with its meeting link), CPU / memory / battery, the app in front, and the time.
// The knob sends back "HELPER join" when you press Join; the helper then opens the meeting link.
import AppKit
import EventKit
import IOKit
import IOKit.serial
import IOKit.ps
import ServiceManagement
import WebKit

// ---- the knob's serial port (USB vendor 0x303A, product 0x4005)
final class Port {
    private var fd: Int32 = -1
    private var source: DispatchSourceRead?
    private var pending = Data()
    var onLine: ((String) -> Void)?
    var onChange: ((Bool) -> Void)?
    var isOpen: Bool { fd >= 0 }

    static func find() -> String? {
        var it: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(kIOSerialBSDServiceValue), &it) == KERN_SUCCESS else { return nil }
        defer { IOObjectRelease(it) }
        while case let s = IOIteratorNext(it), s != 0 {
            defer { IOObjectRelease(s) }
            let opts = IOOptionBits(kIORegistryIterateRecursively | kIORegistryIterateParents)
            let vid = IORegistryEntrySearchCFProperty(s, kIOServicePlane, "idVendor" as CFString, kCFAllocatorDefault, opts) as? Int
            let pid = IORegistryEntrySearchCFProperty(s, kIOServicePlane, "idProduct" as CFString, kCFAllocatorDefault, opts) as? Int
            if vid == 0x303A, pid == 0x4005, let path = IORegistryEntryCreateCFProperty(s, kIOCalloutDeviceKey as CFString, kCFAllocatorDefault, 0)?.takeRetainedValue() as? String { return path }
        }
        return nil
    }

    func open(_ path: String) -> Bool {
        let f = Darwin.open(path, O_RDWR | O_NOCTTY | O_NONBLOCK)
        guard f >= 0 else { return false }
        var t = termios(); tcgetattr(f, &t); cfmakeraw(&t); t.c_cflag |= tcflag_t(CLOCAL | CREAD); tcsetattr(f, TCSANOW, &t)
        fd = f
        let src = DispatchSource.makeReadSource(fileDescriptor: f, queue: .main)
        src.setEventHandler { [weak self] in self?.readAvailable() }
        src.setCancelHandler { Darwin.close(f) }
        src.resume(); source = src
        onChange?(true)
        return true
    }

    func close() { source?.cancel(); source = nil; fd = -1; pending.removeAll(); onChange?(false) }

    private func readAvailable() {
        var buf = [UInt8](repeating: 0, count: 4096)
        let n = Darwin.read(fd, &buf, buf.count)
        if n <= 0 { if n == 0 || (errno != EAGAIN && errno != EINTR) { close() }; return }
        pending.append(contentsOf: buf[0..<n])
        while let i = pending.firstIndex(of: 10) {
            let line = String(decoding: pending[pending.startIndex..<i], as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            pending.removeSubrange(pending.startIndex...i)
            if !line.isEmpty { onLine?(line) }
        }
    }

    func send(_ s: String) {
        guard fd >= 0 else { return }
        let d = Array((s.replacingOccurrences(of: "\n", with: " ") + "\n").utf8)
        let n = d.withUnsafeBytes { Darwin.write(fd, $0.baseAddress, d.count) }
        if n < 0 && errno != EAGAIN { close() }
    }
}

// ---- computer stats
final class Stats {
    private var last: host_cpu_load_info?
    func cpu() -> Int {
        var info = host_cpu_load_info(); var count = mach_msg_type_number_t(MemoryLayout<host_cpu_load_info>.size / MemoryLayout<integer_t>.size)
        let r = withUnsafeMutablePointer(to: &info) { $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) { host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, $0, &count) } }
        guard r == KERN_SUCCESS else { return 0 }
        defer { last = info }
        guard let p = last else { return 0 }
        let user = Double(info.cpu_ticks.0 &- p.cpu_ticks.0), sys = Double(info.cpu_ticks.1 &- p.cpu_ticks.1), idle = Double(info.cpu_ticks.2 &- p.cpu_ticks.2), nice = Double(info.cpu_ticks.3 &- p.cpu_ticks.3)
        let total = user + sys + idle + nice
        return total > 0 ? Int(((user + sys + nice) / total * 100).rounded()) : 0
    }
    func memory() -> Int {
        var v = vm_statistics64(); var count = mach_msg_type_number_t(MemoryLayout<vm_statistics64>.size / MemoryLayout<integer_t>.size)
        let r = withUnsafeMutablePointer(to: &v) { $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) { host_statistics64(mach_host_self(), HOST_VM_INFO64, $0, &count) } }
        guard r == KERN_SUCCESS else { return 0 }
        let page = Double(vm_kernel_page_size), used = Double(UInt64(v.active_count) + UInt64(v.wire_count) + UInt64(v.compressor_page_count)) * page
        return Int((used / Double(ProcessInfo.processInfo.physicalMemory) * 100).rounded())
    }
    private var lastBytes: (UInt64, UInt64, Date)?
    func network() -> (Int, Int) {   // kilobits per second, down and up, over Wi-Fi and Ethernet
        var inB: UInt64 = 0, outB: UInt64 = 0, list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0, let first = list else { return (0, 0) }
        defer { freeifaddrs(list) }
        var p: UnsafeMutablePointer<ifaddrs>? = first
        while let a = p {
            let name = String(cString: a.pointee.ifa_name)
            if name.hasPrefix("en"), let addr = a.pointee.ifa_addr, addr.pointee.sa_family == UInt8(AF_LINK), let d = a.pointee.ifa_data {
                let data = d.assumingMemoryBound(to: if_data.self).pointee; inB += UInt64(data.ifi_ibytes); outB += UInt64(data.ifi_obytes)
            }
            p = a.pointee.ifa_next
        }
        let now = Date(); defer { lastBytes = (inB, outB, now) }
        guard let l = lastBytes, now.timeIntervalSince(l.2) > 0.5, inB >= l.0, outB >= l.1 else { return (0, 0) }
        let t = now.timeIntervalSince(l.2)
        return (Int(Double(inB - l.0) * 8 / 1000 / t), Int(Double(outB - l.1) * 8 / 1000 / t))
    }
    func battery() -> Int {   // -1: no battery (desktop Mac)
        guard let blob = IOPSCopyPowerSourcesInfo()?.takeRetainedValue(), let list = IOPSCopyPowerSourcesList(blob)?.takeRetainedValue() as? [CFTypeRef] else { return -1 }
        for ps in list {
            if let d = IOPSGetPowerSourceDescription(blob, ps)?.takeUnretainedValue() as? [String: Any], let cap = d[kIOPSCurrentCapacityKey] as? Int, let max = d[kIOPSMaxCapacityKey] as? Int, max > 0 { return cap * 100 / max }
        }
        return -1
    }
}

// ---- calendar: the next event today, and its meeting link
final class Meetings {
    let store = EKEventStore()
    var allowed = false
    var joinURL: URL?
    func ask(_ done: @escaping () -> Void) {
        let finish: (Bool, Error?) -> Void = { ok, _ in DispatchQueue.main.async { self.allowed = ok; done() } }
        if #available(macOS 14.0, *) { store.requestFullAccessToEvents(completion: finish) } else { store.requestAccess(to: .event, completion: finish) }
    }
    static func link(in e: EKEvent) -> URL? {
        let text = [e.url?.absoluteString, e.location, e.notes].compactMap { $0 }.joined(separator: " ")
        let pattern = #"https://(teams\.microsoft\.com/l/meetup-join/[^\s<>"]+|teams\.live\.com/meet/[^\s<>"]+|[\w.-]*zoom\.us/j/[^\s<>"]+|meet\.google\.com/[a-z-]+|[\w.-]*webex\.com/[^\s<>"]+)"#
        guard let r = text.range(of: pattern, options: .regularExpression) else { return nil }
        return URL(string: String(text[r]))
    }
    func next() -> EKEvent? {
        guard allowed else { return nil }
        let now = Date(), end = Calendar.current.startOfDay(for: now).addingTimeInterval(36 * 3600)   // today and early tomorrow
        let events = store.events(matching: store.predicateForEvents(withStart: now.addingTimeInterval(-6 * 3600), end: end, calendars: nil))
            .filter { !$0.isAllDay && $0.endDate > now && ($0.attendees?.first(where: { $0.isCurrentUser })?.participantStatus != .declined) }
            .sorted { $0.startDate < $1.startDate }
        return events.first
    }
}

// ---- the app in front decides the App dial profile: 0 browser, 1 photo, 2 video, 3 code
func profile(for bundle: String) -> Int? {
    let b = bundle.lowercased()
    let table: [(Int, [String])] = [
        (0, ["com.apple.safari", "com.google.chrome", "org.mozilla.firefox", "com.microsoft.edgemac", "company.thebrowser.browser", "com.brave.browser", "com.operasoftware.opera", "com.vivaldi.vivaldi"]),
        (1, ["com.adobe.photoshop", "com.adobe.lightroom", "com.adobe.lightroomcc", "com.seriflabs.affinityphoto", "com.pixelmatorteam.pixelmator", "com.figma.desktop", "com.bohemiancoding.sketch3", "com.apple.photos"]),
        (2, ["com.apple.finalcut", "com.adobe.premierepro", "com.blackmagic-design.davinciresolve", "com.apple.imovieapp", "com.adobe.aftereffects", "com.apple.logic10", "com.apple.garageband10"]),
        (3, ["com.apple.dt.xcode", "com.microsoft.vscode", "com.todesktop.230313mzl4w4u92", "com.jetbrains", "com.sublimetext", "com.apple.terminal", "com.googlecode.iterm2", "dev.zed.zed"]),
    ]
    for (p, ids) in table where ids.contains(where: { b.hasPrefix($0) }) { return p }
    return nil
}

// ---- the knob's settings page in a window of its own (WebKit, as in Safari)
final class SettingsWindow: NSObject, WKNavigationDelegate, WKUIDelegate, NSWindowDelegate {
    var window: NSWindow?
    var web: WKWebView?
    func show(_ url: URL) {
        if window == nil {
            let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1040, height: 760), styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView], backing: .buffered, defer: false)
            w.title = "Knob Settings"; w.titlebarAppearsTransparent = true; w.appearance = NSAppearance(named: .darkAqua); w.backgroundColor = .black
            w.minSize = NSSize(width: 420, height: 560); w.isReleasedWhenClosed = false; w.delegate = self; w.center(); w.setFrameAutosaveName("KnobSettings")
            let cfg = WKWebViewConfiguration(); cfg.websiteDataStore = .nonPersistent()   // nothing from the page is kept on disk
            let v = WKWebView(frame: w.contentView!.bounds, configuration: cfg); v.autoresizingMask = [.width, .height]; v.navigationDelegate = self; v.uiDelegate = self
            v.setValue(false, forKey: "drawsBackground"); w.contentView?.addSubview(v); window = w; web = v
        }
        web?.load(URLRequest(url: url))
        NSApp.setActivationPolicy(.regular)   // a Dock icon while the window is open, like any app
        window?.makeKeyAndOrderFront(nil); NSApp.activate(ignoringOtherApps: true)
    }
    func windowWillClose(_ n: Notification) { web?.load(URLRequest(url: URL(string: "about:blank")!)); NSApp.setActivationPolicy(.accessory) }
    // links to other sites (Spotify, Home Assistant help) open in the normal browser
    func webView(_ v: WKWebView, decidePolicyFor a: WKNavigationAction, decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        if let u = a.request.url, let host = u.host, host != v.url?.host, a.navigationType == .linkActivated || a.targetFrame == nil { NSWorkspace.shared.open(u); decisionHandler(.cancel); return }
        decisionHandler(.allow)
    }
    func webView(_ v: WKWebView, createWebViewWith c: WKWebViewConfiguration, for a: WKNavigationAction, windowFeatures: WKWindowFeatures) -> WKWebView? {
        if let u = a.request.url { NSWorkspace.shared.open(u) }; return nil
    }
    func webView(_ v: WKWebView, runOpenPanelWith p: WKOpenPanelParameters, initiatedByFrame f: WKFrameInfo, completionHandler: @escaping ([URL]?) -> Void) {   // firmware upload
        let o = NSOpenPanel(); o.canChooseFiles = true; o.allowsMultipleSelection = p.allowsMultipleSelection
        o.beginSheetModal(for: window!) { completionHandler($0 == .OK ? o.urls : nil) }
    }
    func webView(_ v: WKWebView, runJavaScriptAlertPanelWithMessage m: String, initiatedByFrame f: WKFrameInfo, completionHandler: @escaping () -> Void) {
        let a = NSAlert(); a.messageText = m; a.beginSheetModal(for: window!) { _ in completionHandler() }
    }
    func webView(_ v: WKWebView, runJavaScriptConfirmPanelWithMessage m: String, initiatedByFrame f: WKFrameInfo, completionHandler: @escaping (Bool) -> Void) {
        let a = NSAlert(); a.messageText = m; a.addButton(withTitle: "OK"); a.addButton(withTitle: "Cancel"); a.beginSheetModal(for: window!) { completionHandler($0 == .alertFirstButtonReturn) }
    }
    func webView(_ v: WKWebView, didFailProvisionalNavigation n: WKNavigation!, withError e: Error) {
        v.loadHTMLString("<body style='background:#000;color:#aaa;font:15px system-ui;display:grid;place-items:center;height:90vh'><p>Could not reach the knob: \(e.localizedDescription)</p></body>", baseURL: nil)
    }
}

// ---- the app
final class Helper: NSObject, NSApplicationDelegate {
    let port = Port(), stats = Stats(), cal = Meetings(), settings = SettingsWindow()
    var item: NSStatusItem!
    var statusLine = NSMenuItem(title: "Looking for the knob…", action: nil, keyEquivalent: "")
    var eventLine = NSMenuItem(title: "", action: nil, keyEquivalent: "")
    var lastEvent = ""
    let loginItem = NSMenuItem(title: "Start at login", action: nil, keyEquivalent: "")
    var settingsAsked: Date?, inBrowser = false

    func applicationDidFinishLaunching(_ n: Notification) {
        if offerMove() { return }
        item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.image = NSImage(systemSymbolName: "dial.medium", accessibilityDescription: "Knob Helper") ?? NSImage(systemSymbolName: "circle", accessibilityDescription: nil)
        let m = NSMenu()
        m.addItem(statusLine); m.addItem(eventLine)
        m.addItem(.separator())
        m.addItem(NSMenuItem(title: "Knob settings…", action: #selector(openSettings), keyEquivalent: ","))
        let alt = NSMenuItem(title: "Knob settings in browser…", action: #selector(openSettingsInBrowser), keyEquivalent: ","); alt.keyEquivalentModifierMask = [.command, .option]; alt.isAlternate = true; m.addItem(alt)
        m.addItem(.separator())
        if #available(macOS 13.0, *) { loginItem.target = self; loginItem.action = #selector(toggleLogin); m.addItem(loginItem); updateLoginItem() }
        m.addItem(NSMenuItem(title: "Allow calendar access…", action: #selector(askCalendar), keyEquivalent: ""))
        m.addItem(NSMenuItem(title: "Quit Knob Helper", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
        item.menu = m
        eventLine.isHidden = true

        port.onChange = { [weak self] up in self?.connected(up) }
        port.onLine = { [weak self] l in self?.received(l) }
        NSWorkspace.shared.notificationCenter.addObserver(self, selector: #selector(frontChanged(_:)), name: NSWorkspace.didActivateApplicationNotification, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(calendarChanged), name: .EKEventStoreChanged, object: cal.store)
        cal.ask { [weak self] in self?.sendEvent(force: true) }

        Timer.scheduledTimer(withTimeInterval: 3, repeats: true) { [weak self] _ in self?.connect() }
        Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in self?.sendStats() }
        Timer.scheduledTimer(withTimeInterval: 30, repeats: true) { [weak self] _ in self?.sendEvent(force: false) }
        connect()
    }

    func connect() {
        guard !port.isOpen, let path = Port.find() else { return }
        _ = port.open(path)
    }
    func connected(_ up: Bool) {
        statusLine.title = up ? "Knob connected" : "Looking for the knob…"
        guard up else { return }
        port.send("helper hello")
        port.send("clock \(Int(Date().timeIntervalSince1970))")
        lastEvent = ""; sendEvent(force: true); sendStats()
        if let app = NSWorkspace.shared.frontmostApplication { sendApp(app) }
    }
    func received(_ line: String) {
        guard line.hasPrefix("HELPER ") else { return }   // everything else is the knob's own log
        if line == "HELPER join", let u = cal.joinURL { NSWorkspace.shared.open(u) }
        if line.hasPrefix("HELPER web ") {   // the knob turned its settings page on; the code is in the part of the address browsers never send
            let rest = String(line.dropFirst(11))
            if rest == "offline" { alert("The knob is not on Wi-Fi", "Set up Wi-Fi on the knob first: Settings, Wi-Fi.") }
            else if let u = URL(string: rest), let asked = settingsAsked, Date().timeIntervalSince(asked) < 20 {
                settingsAsked = nil; if inBrowser { NSWorkspace.shared.open(u) } else { settings.show(u) }
            }
        }
        if line == "HELPER monitor" { NSWorkspace.shared.open(URL(fileURLWithPath: "/System/Applications/Utilities/Activity Monitor.app")) }
    }
    func sendStats() { guard port.isOpen else { return }; let n = stats.network(); port.send("stat \(stats.cpu()) \(stats.memory()) \(stats.battery()) \(n.0) \(n.1)") }
    func sendEvent(force: Bool) {
        let e = cal.next(); cal.joinURL = e.flatMap(Meetings.link)
        var msg = "evt none"
        if let e = e {
            let title = (e.title ?? "Busy").replacingOccurrences(of: "\n", with: " ").prefix(80)
            msg = "evt \(Int(e.startDate.timeIntervalSince1970)) \(Int(e.endDate.timeIntervalSince1970)) \(cal.joinURL == nil ? 0 : 1) \(title)"
            let f = DateFormatter(); f.dateFormat = "HH:mm"
            eventLine.title = "Next: \(f.string(from: e.startDate)) \(title)"; eventLine.isHidden = false
        } else { eventLine.isHidden = !cal.allowed; eventLine.title = "Nothing more today" }
        if !cal.allowed { eventLine.title = "Calendar not allowed"; eventLine.isHidden = false }
        if force || msg != lastEvent { lastEvent = msg; port.send(msg) }
    }
    @objc func openSettings() {
        guard port.isOpen else { alert("The knob is not connected", "Plug the knob into this Mac with its USB cable."); return }
        inBrowser = false; settingsAsked = Date(); port.send("web open")
    }
    @objc func openSettingsInBrowser() { guard port.isOpen else { openSettings(); return }; inBrowser = true; settingsAsked = Date(); port.send("web open") }
    func alert(_ title: String, _ text: String) {
        NSApp.activate(ignoringOtherApps: true); let a = NSAlert(); a.messageText = title; a.informativeText = text; a.runModal()
    }
    @available(macOS 13.0, *) func updateLoginItem() { loginItem.state = SMAppService.mainApp.status == .enabled ? .on : .off }
    @objc func toggleLogin() {
        guard #available(macOS 13.0, *) else { return }
        do { if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() } else { try SMAppService.mainApp.register() } }
        catch { alert("Could not change Start at login", error.localizedDescription) }
        updateLoginItem()
    }
    // Run from a download or build folder: offer to move into the user's own Applications folder (no admin needed), then start from there.
    func offerMove() -> Bool {
        let here = Bundle.main.bundleURL, home = FileManager.default.homeDirectoryForCurrentUser
        let apps = home.appendingPathComponent("Applications"), dest = apps.appendingPathComponent(here.lastPathComponent)
        if here.path.hasPrefix("/Applications/") || here.path.hasPrefix(apps.path + "/") { return false }
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert(); a.messageText = "Move Knob Helper to your Applications folder?"
        a.informativeText = "It will live in Applications inside your home folder, so it can start at login. No administrator password is needed."
        a.addButton(withTitle: "Move"); a.addButton(withTitle: "Not now")
        guard a.runModal() == .alertFirstButtonReturn else { return false }
        do {
            try FileManager.default.createDirectory(at: apps, withIntermediateDirectories: true)
            if FileManager.default.fileExists(atPath: dest.path) { try FileManager.default.removeItem(at: dest) }
            try FileManager.default.copyItem(at: here, to: dest)
            let p = Process(); p.executableURL = URL(fileURLWithPath: "/usr/bin/open"); p.arguments = ["-n", dest.path]; try p.run()
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { NSApp.terminate(nil) }
            return true
        } catch { alert("Could not move Knob Helper", error.localizedDescription); return false }
    }
    @objc func calendarChanged() { sendEvent(force: false) }
    @objc func askCalendar() {
        cal.ask { [weak self] in
            self?.sendEvent(force: true)
            if self?.cal.allowed == false, let u = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Calendars") { NSWorkspace.shared.open(u) }
        }
    }
    @objc func frontChanged(_ n: Notification) { if let app = n.userInfo?[NSWorkspace.applicationUserInfoKey] as? NSRunningApplication { sendApp(app) } }
    func sendApp(_ app: NSRunningApplication) { if let b = app.bundleIdentifier, let p = profile(for: b) { port.send("app \(p)") } }
}

let app = NSApplication.shared
let delegate = Helper()
app.delegate = delegate
app.setActivationPolicy(.accessory)   // menu bar only, no Dock icon
app.run()
