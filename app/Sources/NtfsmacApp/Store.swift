// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import NtfsmacClient
import NtfsmacModel
import ServiceManagement

/// What the windows show. It asks the service with `list` every two seconds while a window is open, else every ten.
@MainActor
final class Store: ObservableObject {
    static let shared = Store()

    struct Disk: Identifiable {
        var volume: Volume
        /// The reply that the person sees; a request names the disk by it (ADR-030, T-M7-174).
        var status: VolumeStatus?
        var size: Int64?
        var space: DiskFacts.Space?
        var speed = Speed()
        var total: Transfer?
        var id: String { volume.bsd }
        var name: String { volume.label.isEmpty ? volume.bsd : volume.label }
    }

    enum Page: String, CaseIterable, Identifiable {
        case disks = "Disks", activity = "Activity", checks = "Setup", settings = "Settings"
        var id: String { rawValue }
        var symbol: String {
            switch self {
            case .disks: "externaldrive"
            case .activity: "waveform.path.ecg"
            case .checks: "checklist"
            case .settings: "gearshape"
            }
        }
    }

    @Published var page: Page? = .disks
    @Published private(set) var disks: [Disk] = []
    @Published private(set) var problem: String?
    @Published private(set) var answered = false
    @Published private(set) var events = EventLog()
    @Published private(set) var working: Set<String> = []
    @Published private(set) var findings: [Finding]?
    @Published private(set) var checkProblem: String?
    @Published private(set) var checking = false
    @Published private(set) var automount: Automount?
    @Published private(set) var savingAutomount = false
    @Published private(set) var version: ServiceVersion?
    @Published private(set) var loginItem = SMAppService.mainApp.status
    @Published var message: String?
    /// How many windows are open.
    var windows = 0 { didSet { if windows > oldValue { Task { await look() } } } }

    private let client = DaemonClient()
    private var looking = false
    private var askingSpace: Set<String> = []

    init() {
        Task { [weak self] in
            while let self {
                await self.look()
                try? await Task.sleep(for: .seconds(self.windows > 0 ? 2 : 10))
            }
        }
    }

    var hasProblem: Bool { problem != nil || disks.contains { $0.volume.phase == .failed } }

    /// The file of this program when it was started.
    private let program = Store.programFile()

    private var replacing = false

    private static func programFile() -> ino_t? {
        var info = stat()
        guard let path = Bundle.main.executablePath, stat(path, &info) == 0 else { return nil }
        return info.st_ino
    }

    /// After an update this program is the old one, and after the removal nobody needs it.
    private func followInstallation() {
        let now = Store.programFile()
        guard program != nil, now != program, !replacing else { return }
        if now != nil {
            let start = NSWorkspace.OpenConfiguration()
            start.createsNewApplicationInstance = true
            start.activates = false
            replacing = true // one new copy, however long its start takes
            NSWorkspace.shared.openApplication(at: Bundle.main.bundleURL, configuration: start) { _, error in
                Task { @MainActor in
                    if error == nil { NSApp.terminate(nil) } else { self.replacing = false }
                }
            }
        } else {
            NSApp.terminate(nil)
        }
    }

    func look() async {
        guard !looking else { return }
        followInstallation()
        looking = true
        defer { looking = false }
        do {
            let list = try await client.list()
            let volumes = list.volumes
            automount = list.automount.flatMap(Automount.init)
            problem = nil
            answered = true
            events.see(volumes)
            let old = Dictionary(disks.map { ($0.id, $0) }, uniquingKeysWith: { first, _ in first })
            var new: [Disk] = []
            for volume in volumes {
                var disk = old[volume.bsd] ?? Disk(volume: volume)
                if disk.volume != volume || disk.status == nil {
                    if disk.volume.label != volume.label { disk = Disk(volume: volume) }
                    disk.volume = volume
                    disk.status = try? await client.status(of: volume)
                    // The row and the serial number of a request come from one reply.
                    if let status = disk.status { disk.volume = status.volume }
                }
                if volume.access == .none { disk.space = nil }
                let facts = DiskFacts.look(volume.bsd)
                disk.size = facts.size
                disk.total = facts.transfer
                if let total = facts.transfer { disk.speed.add(total, uptime: ProcessInfo.processInfo.systemUptime) }
                new.append(disk)
            }
            disks = new
            for disk in new where disk.volume.access != .none && disk.volume.phase == .mounted { askSpace(disk) }
            if version == nil { version = try? await client.version() }
        } catch {
            // No answer says nothing about the disks: show none, and say that their state is not known.
            disks = []
            version = nil
            problem = Texts.error(error)
            automount = nil
            events.lost()
        }
    }

    private func askSpace(_ disk: Disk) {
        let path = disk.volume.mountpoint
        guard askingSpace.insert(path).inserted else { return } // the file system has not answered the last question yet
        Task {
            let space = await Task.detached { DiskFacts.space(at: path) }.value
            askingSpace.remove(path)
            if let index = disks.firstIndex(where: { $0.id == disk.id && $0.volume.mountpoint == path }) { disks[index].space = space }
        }
    }

    func mount(_ disk: Disk, readOnly: Bool) {
        act(disk) { [client] status in
            do {
                // While it runs, the volume in the reply can show the attempt before. The row shows how it ends.
                _ = try await client.mount(status, mode: readOnly ? .readOnly : .auto)
                return nil
            } catch { return Texts.error(error, mounting: true) }
        }
    }

    /// The answer is never the end of it: a volume that stays mounted was refused (ADR-030, rule 6).
    func unmount(_ disk: Disk) {
        act(disk) { [client, weak self] status in
            do { _ = try await client.unmount(status) } catch { return Texts.error(error) }
            for _ in 0..<15 {
                await self?.look()
                guard let now = self?.disks.first(where: { $0.id == disk.id }), now.volume.label == disk.volume.label,
                      now.volume.access != .none || now.volume.phase == .unmounting else { return nil }
                try? await Task.sleep(for: .seconds(2))
            }
            return "The disk is still mounted. Close the files and programs that use it, then try again."
        }
    }

    private func act(_ disk: Disk, _ run: @escaping @MainActor (VolumeStatus) async -> String?) {
        guard let status = disk.status else { message = "The state of this disk is not known yet. Try again."; return }
        guard working.insert(disk.id).inserted else { return }
        Task {
            if let text = await run(status) { message = text }
            working.remove(disk.id)
            await look()
        }
    }

    func open(_ disk: Disk) { NSWorkspace.shared.open(URL(fileURLWithPath: disk.volume.mountpoint, isDirectory: true)) }

    func check() {
        guard !checking else { return }
        checking = true
        Task {
            do {
                findings = try await client.doctor()
                checkProblem = nil
            } catch {
                findings = nil
                checkProblem = Texts.error(error)
            }
            checking = false
        }
    }

    func fix(_ fix: Fix) {
        let link = switch fix {
        case .openExtensions: "x-apple.systempreferences:com.apple.LoginItems-Settings.extension"
        case .openFullDiskAccess: "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles"
        case .getMacFUSE: "https://macfuse.github.io/"
        }
        if fix == .openFullDiskAccess { showServiceFile() }
        if let url = URL(string: link) { NSWorkspace.shared.open(url) }
    }

    /// The file to drag into the list of System Settings.
    func showServiceFile() {
        NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: "/usr/local/libexec/ntfs-macos/ntfsmacd")])
    }

    /// macOS asks for an administrator's name and password in its own window; the app never sees them.
    func setAutomount(_ mode: Automount) {
        guard mode != automount, !savingAutomount else { return }
        if disks.contains(where: { $0.volume.access != .none || $0.volume.phase == .working || $0.volume.phase == .unmounting }) {
            message = "Unmount every NTFS disk first. The service has to start again to use this setting. Disks that are attached then are mounted again in the new way."
            return
        }
        savingAutomount = true
        // In the app itself, so that the window of macOS names the app. AppleScript wants the main thread.
        var error: NSDictionary?
        let script = NSAppleScript(source: "do shell script \"\(mode.shellCommand)\" with administrator privileges")
        script?.executeAndReturnError(&error)
        if let error, error[NSAppleScript.errorNumber] as? Int != -128 { // -128: cancelled
            message = error[NSAppleScript.errorMessage] as? String ?? "The setting could not be changed."
        }
        Task {
            try? await Task.sleep(for: .seconds(1)) // the service has just started again
            await look()
            savingAutomount = false
        }
    }

    func setLoginItem(_ on: Bool) {
        do { try on ? SMAppService.mainApp.register() : SMAppService.mainApp.unregister() }
        catch { message = error.localizedDescription }
        loginItem = SMAppService.mainApp.status
        if loginItem == .requiresApproval { SMAppService.openSystemSettingsLoginItems() }
    }
}
