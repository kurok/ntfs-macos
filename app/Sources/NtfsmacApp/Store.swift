// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import FSKit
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
        /// Not in the list: a button in the settings leads to it.
        case uninstall = "Uninstall"
        static let listed: [Page] = [.disks, .activity, .checks, .settings]
        var id: String { rawValue }
        var symbol: String {
            switch self {
            case .disks: "externaldrive"
            case .activity: "waveform.path.ecg"
            case .checks: "checklist"
            case .settings: "gearshape"
            case .uninstall: "trash"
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
    @Published private var rows: [SetupLook.Row] = []
    private var checkAgain = false
    @Published private(set) var checkProblem: String?
    @Published private(set) var checking = false
    @Published private(set) var automount: Automount?
    @Published private(set) var savingAutomount = false
    @Published private(set) var version: ServiceVersion?
    @Published private(set) var loginItem = SMAppService.mainApp.status
    @Published var message: String?
    @Published var deleteHistory = false
    @Published var askUninstall = false
    @Published private(set) var uninstalling = false
    @Published private(set) var removed: Removed?
    /// Why nothing was removed.
    @Published private(set) var refusal: String?
    /// How many windows are open.
    var windows = 0 { didSet { if windows > oldValue { Task { await look() } } } }

    private let client = DaemonClient()
    private var looking = false
    private var askingSpace: Set<String> = []

    init() {
        Task { [weak self] in
            // Once at the start: when a step is to do, show the setup, if nobody has chosen another page.
            await self?.runCheck()
            if let self, page == .disks, steps.contains(where: { $0.state == .todo }) { page = .checks }
        }
        Task { [weak self] in
            while let self {
                await self.look()
                try? await Task.sleep(for: .seconds(self.windows > 0 ? 2 : 10))
            }
        }
    }

    /// What the last page shows after the removal.
    struct Removed {
        var problem: String?
        var left: [String]
        var history: [String]
        var macFUSE: Bool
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
        guard !looking, !uninstalling, removed == nil else { return }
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
            if let text = await run(status), removed == nil { message = text }
            working.remove(disk.id)
            await look()
        }
    }

    func open(_ disk: Disk) { NSWorkspace.shared.open(URL(fileURLWithPath: disk.volume.mountpoint, isDirectory: true)) }

    /// The findings and the setup conditions. It asks the service for `doctor`, so never on a timer (ADR-030, rule 6).
    /// `new`: something has changed just now, so a check that already runs is not enough.
    func check(new: Bool = false) { Task { await runCheck(new: new) } }

    private func runCheck(new: Bool = false) async {
        guard removed == nil else { return }
        guard !checking else { checkAgain = checkAgain || new; return }
        checking = true
        repeat {
            checkAgain = false
            var found: [Finding]?
            var failed: String?
            do { found = try await client.doctor() } catch { failed = Texts.error(error) }
            let looked = await SetupLook.look(found)
            (findings, checkProblem, rows) = (found, failed, looked)
        } while checkAgain
        checking = false
    }

    /// The steps for what is known now. A mounted disk is the best proof.
    var steps: [SetupStep] { rows.isEmpty ? [] : SetupStep.steps(rows.map(\.condition), diskWorks: diskWorks) }
    var diskWorks: Bool { disks.contains { $0.volume.access != .none && $0.volume.phase == .mounted } }

    /// While the page waits for the switch of macFUSE, look every three seconds on this Mac, without the service.
    func watchExtension() async {
        var watch = SwitchWatch()
        while !Task.isCancelled {
            try? await Task.sleep(for: .seconds(3))
            guard !Task.isCancelled, !checking, SetupStep.current(steps)?.kind == .macfuseExtension else { continue }
            if watch.sees(await SetupLook.look(nil).map(\.condition)) { check(new: true) }
        }
    }

    /// What is wrong in a step: the sentence of the look on this Mac, which can know more, else the one of the service.
    func sentences(_ step: SetupStep) -> [String] {
        step.open.compactMap { condition in
            rows.first { $0.condition.name == condition.name }?.text
                ?? findings?.first { $0.name == condition.name || condition.name == "conflict_none" && $0.name == condition.cause }
                    .map(Texts.finding)
        }
    }

    func copyReport() {
        let app = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? ""
        let text = Report.text(app: app, service: version, macOS: "macOS \(ProcessInfo.processInfo.operatingSystemVersionString)",
                               conditions: rows.map(\.condition), findings: findings, disks: disks.map(\.volume))
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
        message = "The report was copied. Paste it into your request for help."
    }

    func openExtensions() {
        let missing = SetupStep.current(steps)?.advice == .registerExtensions
        Task {
            // as packaging/setup.sh does: macOS does not list them, so there is no switch to turn on
            if missing { await Task.detached { MacFUSE.register() }.value }
            if !FSClient.shared.openFileSystemExtensionsSettings() {
                open("x-apple.systempreferences:com.apple.LoginItems-Settings.extension")
            }
        }
    }

    func openFullDiskAccess() { open("x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles") }
    func openWebsite() { open("https://macfuse.github.io/") }
    private func open(_ link: String) { if let url = URL(string: link) { NSWorkspace.shared.open(url) } }

    nonisolated static let serviceFile = URL(fileURLWithPath: "/usr/local/libexec/ntfs-macos/ntfsmacd")

    /// The file to drag into the list of System Settings.
    func showServiceFile() { NSWorkspace.shared.activateFileViewerSelecting([Self.serviceFile]) }

    /// A new permission counts only after a new start of the service. Saving the same setting again does just that, and
    /// refuses while a disk is in use.
    func restartService() {
        guard let automount else { message = "The service does not answer. Restart the Mac instead."; return }
        save(automount)
    }

    /// macOS asks for an administrator's name and password in its own window; the app never sees them.
    func setAutomount(_ mode: Automount) {
        guard mode != automount else { return }
        save(mode)
    }

    private func save(_ mode: Automount) {
        guard !savingAutomount, !uninstalling, removed == nil else { return }
        if disks.contains(where: { $0.volume.access != .none || $0.volume.phase == .working || $0.volume.phase == .unmounting }) {
            message = "Unmount every NTFS disk first. The service has to start again. Disks that are attached then are mounted again in the new way."
            return
        }
        savingAutomount = true
        if case .failed(let text) = asAdministrator(mode.shellCommand) { message = text ?? "The setting could not be changed." }
        Task {
            try? await Task.sleep(for: .seconds(1)) // the service has just started again
            await look()
            savingAutomount = false
            if !rows.isEmpty { check(new: true) }
        }
    }

    private enum AdministratorRun { case done(String), cancelled, failed(String?) }

    /// In the app itself, so that the window of macOS names the app. AppleScript wants the main thread.
    private func asAdministrator(_ line: String) -> AdministratorRun {
        var error: NSDictionary?
        let script = NSAppleScript(source: "do shell script \"\(line)\" with administrator privileges")
        let output = script?.executeAndReturnError(&error).stringValue
        if let error {
            return error[NSAppleScript.errorNumber] as? Int == -128 ? .cancelled : .failed(error[NSAppleScript.errorMessage] as? String)
        }
        return .done(output ?? "")
    }

    func openUninstall() {
        refusal = nil
        page = .uninstall
    }

    func uninstall() {
        guard !uninstalling, !savingAutomount else { return }
        uninstalling = true
        refusal = nil
        let login = SMAppService.mainApp.status
        Task {
            try? await Task.sleep(for: .milliseconds(300)) // the page shows that it runs before the main thread waits
            // macOS can take the login item back only while the app is there
            if login == .enabled || login == .requiresApproval { try? await SMAppService.mainApp.unregister() }
            let run = asAdministrator(Removal.shellCommand(withHistory: deleteHistory))
            let loaded = await Task.detached { Service.isLoaded }.value
            let untouched = loaded && Store.programFile() != nil && Removal.there(Removal.needed).count == Removal.needed.count
            let end: Removal.End? = switch run {
            case .done(let output): Removal.end(output, untouched: untouched)
            case .cancelled: nil
            case .failed(let text): Removal.end(text ?? "The uninstaller could not be started.", untouched: untouched)
            }
            switch end {
            case .removed: removed = await whatIsLeft(nil)
            case .partly(let text): removed = await whatIsLeft(text)
            case .refused(let text): refusal = text
            case nil: break
            }
            uninstalling = false
            if removed == nil {
                if login == .enabled {
                    do { try SMAppService.mainApp.register() }
                    catch { message = "ntfs-macos does not open at login any more. Turn it on again in the settings." }
                }
                loginItem = SMAppService.mainApp.status
                await look()
            } else {
                disks = []
            }
        }
    }

    private func whatIsLeft(_ problem: String?) async -> Removed {
        var left = Removal.there(Removal.places)
        if await Task.detached(operation: { Service.isLoaded }).value { left.append("The service \(Removal.job) still runs. Restart the Mac.") }
        if AuthorizationRightGet(Removal.right, nil) == errAuthorizationSuccess { left.append("The right \(Removal.right) of macOS") }
        if SMAppService.mainApp.status == .enabled { left.append("The entry ntfs-macos in System Settings > General > Login Items") }
        let history = Removal.there(Removal.history)
        if deleteHistory { left += history }
        return Removed(problem: problem, left: left, history: deleteHistory ? [] : history, macFUSE: FileManager.default.fileExists(atPath: MacFUSE.bundle))
    }

    func showMacFUSEUninstaller() {
        NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: MacFUSE.uninstaller)])
    }

    /// After the removal: the settings that macOS kept for this app and this user.
    func forgetSettings() {
        guard removed != nil, let id = Bundle.main.bundleIdentifier else { return }
        UserDefaults.standard.removePersistentDomain(forName: id)
        CFPreferencesAppSynchronize(id as CFString) // leaves an empty file
        let library = FileManager.default.homeDirectoryForCurrentUser.appending(path: "Library")
        for path in ["Preferences/\(id).plist", "Saved Application State/\(id).savedState", "Caches/\(id)", "HTTPStorages/\(id)"] {
            try? FileManager.default.removeItem(at: library.appending(path: path))
        }
    }

    func setLoginItem(_ on: Bool) {
        do { try on ? SMAppService.mainApp.register() : SMAppService.mainApp.unregister() }
        catch { message = error.localizedDescription }
        loginItem = SMAppService.mainApp.status
        if loginItem == .requiresApproval { SMAppService.openSystemSettingsLoginItems() }
    }
}
