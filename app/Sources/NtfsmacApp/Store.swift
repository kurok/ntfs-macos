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
    enum UpdateState: Equatable { case idle, looking, newest, found(Release), loading(Release), installing(Release) }
    @Published private(set) var update = UpdateState.idle
    @Published private(set) var updateProblem: String?
    @Published var askUpdate = false
    /// On until the person turns it off. The app uses the network for nothing else.
    @Published var looksForUpdates = UserDefaults.standard.object(forKey: "LooksForUpdates") as? Bool ?? true {
        didSet {
            UserDefaults.standard.set(looksForUpdates, forKey: "LooksForUpdates")
            if looksForUpdates { lookForUpdate() }
        }
    }
    /// Why nothing was removed.
    @Published private(set) var refusal: String?
    /// How many windows are open.
    var windows = 0 { didSet { if windows > oldValue { Task { await look() } } } }

    private let client = DaemonClient()
    private var looking = false
    private var askingSpace: Set<String> = []

    private static let failedUpdate = "FailedUpdate"

    init() {
        // The copy before this one could not show it for long: the new files were there, so it was replaced.
        if let text = UserDefaults.standard.string(forKey: Self.failedUpdate) {
            UserDefaults.standard.removeObject(forKey: Self.failedUpdate)
            updateProblem = text
            page = .settings
        }
        Task { [weak self] in
            // Once at the start: when a step is to do, show the setup, if nobody has chosen another page.
            await self?.runCheck()
            if let self, page == .disks, steps.contains(where: { $0.state == .todo }) { page = .checks }
        }
        Task { [weak self] in
            while let self {
                self.lookForUpdateOnceADay()
                try? await Task.sleep(for: .seconds(3600))
            }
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
    /// The person has just updated from this window, so the new copy comes to the front.
    private var updatedHere = false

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
            start.activates = updatedHere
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
        guard !looking, !busyAsAdministrator || savingAutomount else { return }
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
        guard !busyAsAdministrator else { return }
        if diskInUse {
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

    /// One thing at a time may stop the service.
    var busyAsAdministrator: Bool {
        if case .installing = update { return true }
        return savingAutomount || uninstalling || removed != nil
    }

    private var diskInUse: Bool {
        disks.contains { $0.volume.access != .none || $0.volume.phase == .working || $0.volume.phase == .unmounting }
    }

    private func lookForUpdateOnceADay() {
        let last = UserDefaults.standard.double(forKey: "LastLookForUpdate"), now = Date.now.timeIntervalSince1970
        // also when the clock was set back
        if looksForUpdates, removed == nil, !askUpdate, now - last > 86400 || now < last { lookForUpdate(quietly: true) }
    }

    /// `quietly`: nobody asked, so a failure is not shown; the next try is in an hour.
    func lookForUpdate(quietly: Bool = false) {
        switch update {
        case .idle, .newest, .found: break
        default: return
        }
        if !quietly { updateProblem = nil }
        guard let installed = Updater.installed() else {
            if !quietly { updateProblem = "This build has no release label, so it cannot be compared with a release." }
            return
        }
        let before = update
        update = .looking
        Task {
            do {
                let found = try await Updater.newest(after: installed)
                update = found.map { .found($0) } ?? .newest
                UserDefaults.standard.set(Date.now.timeIntervalSince1970, forKey: "LastLookForUpdate")
            } catch {
                update = before
                if !quietly { updateProblem = (error as? Updater.Problem)?.text ?? error.localizedDescription }
            }
        }
    }

    /// Download, check, and install through the administrator window of macOS. The new files start this app again.
    func installUpdate() {
        guard case .found(let release) = update, !busyAsAdministrator else { return }
        guard !diskInUse else { updateProblem = Self.unmountFirst; return }
        updateProblem = nil
        update = .loading(release)
        Task {
            do {
                let package = try await Updater.package(of: release)
                try await install(release, package.data, package.checksum)
            } catch {
                update = .found(release)
                updateProblem = (error as? Updater.Problem)?.text ?? error.localizedDescription
            }
        }
    }

    private func install(_ release: Release, _ data: Data, _ checksum: String) async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "ntfs-macos-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        defer { try? FileManager.default.removeItem(at: folder) }
        let file = folder.appending(path: "ntfs-macos.pkg")
        try data.write(to: file)
        guard let line = Update.shellCommand(package: file.path, checksum: checksum) else {
            throw Updater.Problem(text: "The folder for temporary files has an unusual name. Install the release by hand.")
        }
        for _ in 0..<50 where looking { try? await Task.sleep(for: .milliseconds(100)) } // one that began before
        await look() // the download took its time. Without an answer, the package itself refuses while a disk is in use.
        guard !busyAsAdministrator else { throw Updater.Problem(text: "Another change is running. Try again after it.") }
        guard !diskInUse else { throw Updater.Problem(text: Self.unmountFirst) }
        guard let installed = Updater.installed(), release.label > installed else {
            throw Updater.Problem(text: "Another version was installed in the meantime. Check again.")
        }
        update = .installing(release)
        try? await Task.sleep(for: .milliseconds(300)) // the page shows it before the main thread waits
        let log = "/var/log/install.log"
        let start = (try? FileManager.default.attributesOfItem(atPath: log)[.size] as? UInt64) ?? 0
        let run = asAdministrator(line)
        updatedHere = Store.programFile() != program
        switch run {
        case .cancelled: update = .found(release)
        case .failed(let text): throw Updater.Problem(text: text ?? "The Installer could not be started.")
        case .done(let output):
            switch Update.end(output) {
            case .installed: update = .newest // the next look finds the new program and starts it
            case .changed: throw Updater.Problem(text: "The package changed after it was checked. Nothing was installed.")
            case .failed:
                var new = Data()
                if let handle = FileHandle(forReadingAtPath: log) {
                    try? handle.seek(toOffset: start)
                    new = (try? handle.readToEnd()) ?? Data()
                }
                let reasons = Update.reasons(inLog: String(decoding: new, as: UTF8.self))
                let text = reasons.isEmpty ? "The Installer failed. /var/log/install.log says why." : reasons.joined(separator: "\n")
                if updatedHere {
                    let all = "The update to version \(release.label.short) did not end well. Install this release again with its setup.sh.\n\(text)"
                    UserDefaults.standard.set(all, forKey: Self.failedUpdate)
                    throw Updater.Problem(text: all)
                }
                throw Updater.Problem(text: text)
            }
        }
    }

    private static let unmountFirst = "Unmount every NTFS disk first. The service has to start again. Nothing was installed."

    func openPage(of release: Release) { NSWorkspace.shared.open(release.page) }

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
        guard !busyAsAdministrator else { return }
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
