import AppKit
import ApplicationServices
import CoreGraphics

final class RemoteApp: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let networkStatus = NSMenuItem()
    private let audioStatus = NSMenuItem()
    private let access = NSMenuItem(title: "", action: #selector(requestAccess), keyEquivalent: "")
    private let liveMode = NSMenuItem(title: "Live Superwhisper (virtual mic)", action: #selector(toggleLiveSuperwhisper), keyEquivalent: "")
    private let magnetItem = NSMenuItem(title: "Magnetic button snap", action: #selector(toggleMagnet), keyEquivalent: "")
    private var item: NSStatusItem!
    private var receiver: Receiver?
    private var movementTimer: Timer?
    private lazy var microphone = PSPMicrophone(status: { [weak self] message in
        self?.audioStatus.title = message
    })
    private lazy var controls = Controls(microphone: microphone)

    func applicationDidFinishLaunching(_ notification: Notification) {
        item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.image = NSImage(systemSymbolName: "gamecontroller", accessibilityDescription: "PSP Go Remote")
        item.button?.toolTip = "PSP Go Remote"
        let menu = NSMenu()
        menu.delegate = self
        menu.autoenablesItems = false
        networkStatus.title = "Starting receiver…"
        audioStatus.title = "△ Superwhisper transfer (WAV on release)"
        networkStatus.isEnabled = false
        audioStatus.isEnabled = false
        menu.addItem(networkStatus)
        menu.addItem(audioStatus)
        menu.addItem(.separator())
        liveMode.target = self
        liveMode.state = microphone.liveSuperwhisper ? .on : .off
        menu.addItem(liveMode)
        magnetItem.target = self
        magnetItem.state = controls.magnetEnabled ? .on : .off
        menu.addItem(magnetItem)
        access.target = self
        menu.addItem(access)
        menu.addItem(.separator())
        menu.addItem(withTitle: "Quit PSP Go Remote", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        item.menu = menu
        updateAccess()

        let arguments = CommandLine.arguments
        var configURL = FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/PSP Go Remote/remote.cfg")
        if let position = arguments.firstIndex(of: "--config"), arguments.indices.contains(position + 1) {
            configURL = URL(fileURLWithPath: arguments[position + 1])
        }
        do {
            let config = try RemoteConfig(url: configURL)
            let receiver = try Receiver(config: config)
            receiver.onStatus = { [weak self] message in self?.networkStatus.title = message }
            receiver.onInput = { [weak self] frame in self?.controls.apply(frame) }
            receiver.onAudio = { [weak self] data in self?.microphone.append(data) }
            receiver.onDisconnect = { [weak self] in self?.controls.reset() }
            self.receiver = receiver
            receiver.start()
        } catch {
            networkStatus.title = "Receiver inactive · " + error.localizedDescription
            return
        }
        movementTimer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60, repeats: true) { [weak self] _ in
            self?.controls.tick()
        }
        if let movementTimer { RunLoop.main.add(movementTimer, forMode: .common) }
    }

    func menuWillOpen(_ menu: NSMenu) { updateAccess() }

    private func updateAccess() {
        let ax = AXIsProcessTrusted()
        let cg = CGPreflightPostEventAccess()
        let trusted = ax && cg
        remoteLog("access check: AXIsProcessTrusted=\(ax) CGPreflightPostEventAccess=\(cg) bundle=\(Bundle.main.bundlePath)")
        access.title = trusted ? "Mac control authorized" : "Authorize Mac control…"
        access.isEnabled = !trusted
    }

    @objc private func requestAccess() {
        let options: CFDictionary = ["AXTrustedCheckOptionPrompt": true] as CFDictionary
        _ = AXIsProcessTrustedWithOptions(options)
        _ = CGRequestPostEventAccess()
        NSWorkspace.shared.activateFileViewerSelecting([Bundle.main.bundleURL])
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func toggleLiveSuperwhisper() {
        microphone.cancel()
        microphone.liveSuperwhisper.toggle()
        liveMode.state = microphone.liveSuperwhisper ? .on : .off
        audioStatus.title = microphone.liveSuperwhisper
            ? "△ Live Superwhisper (virtual mic)"
            : "△ Superwhisper transfer (WAV on release)"
    }

    @objc private func toggleMagnet() {
        controls.magnetEnabled.toggle()
        magnetItem.state = controls.magnetEnabled ? .on : .off
    }

    func applicationWillTerminate(_ notification: Notification) {
        movementTimer?.invalidate()
        receiver?.stop()
        microphone.cancel()
    }
}

let app = NSApplication.shared
let delegate = RemoteApp()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
