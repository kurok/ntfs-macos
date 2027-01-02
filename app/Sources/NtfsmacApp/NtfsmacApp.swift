// SPDX-License-Identifier: GPL-2.0-or-later
// @State is a macro in the SDK of macOS 27 and needs the full Xcode. This code has none, so that the command line
// tools build it: what changes is in Store.
import NtfsmacClient
import NtfsmacModel
import SwiftUI

@main
enum Main {
    static func main() {
        if BannerRun.isOne(CommandLine.arguments) { Banner.run(BannerRun.text(CommandLine.arguments)) }
        NtfsmacApp.main()
    }
}

struct NtfsmacApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    @StateObject private var store = Store.shared

    var body: some Scene {
        Window("ntfs-macos", id: "main") {
            MainView(store: store).frame(minWidth: 680, minHeight: 420)
        }
        .defaultSize(width: 800, height: 600)
        .commands {
            CommandGroup(replacing: .appSettings) {
                OpenMain(store: store, page: .settings, title: "Settings…").keyboardShortcut(",")
            }
        }
        MenuBarExtra("ntfs-macos", systemImage: store.hasProblem ? "externaldrive.badge.exclamationmark" : "externaldrive") {
            MenuView(store: store)
        }
    }
}

struct OpenMain: View {
    @Environment(\.openWindow) private var openWindow
    let store: Store
    let page: Store.Page
    let title: String

    var body: some View {
        Button(title) {
            store.page = page
            openWindow(id: "main")
            NSApp.activate()
        }
    }
}

struct MenuView: View {
    @ObservedObject var store: Store

    var body: some View {
        if store.removed != nil {
            OpenMain(store: store, page: .disks, title: "ntfs-macos was removed. Show what is left")
            Button("Quit ntfs-macos") { NSApp.terminate(nil) }
        } else { menu }
    }

    @ViewBuilder private var menu: some View {
        if let problem = store.problem { Text(problem) }
        else if store.disks.isEmpty { Text("No NTFS disks") }
        ForEach(store.disks) { disk in
            Menu("\(disk.name): \(Texts.state(disk.volume))") { DiskButtons(store: store, disk: disk) }
        }
        Divider()
        if case .found(let release) = store.update {
            OpenMain(store: store, page: .settings, title: "Version \(release.label.short) Is Available…")
        }
        OpenMain(store: store, page: .disks, title: "Open ntfs-macos")
        OpenMain(store: store, page: .settings, title: "Settings…")
        Divider()
        Button("Quit ntfs-macos") { NSApp.terminate(nil) }
        Text("NTFS disks keep working after you quit.")
    }
}

/// The same buttons in the window and in the menu. The service decides whether the disk is safe to write to.
struct DiskButtons: View {
    @ObservedObject var store: Store
    let disk: Store.Disk

    var body: some View {
        if disk.volume.access != .none, disk.volume.phase == .mounted {
            Button("Show in Finder") { store.open(disk) }
            Button("Unmount") { store.unmount(disk) }.disabled(busy)
        } else if disk.volume.phase == .ready || disk.volume.phase == .failed {
            Button("Mount") { store.mount(disk, readOnly: false) }.disabled(busy)
            Button("Mount Read-Only") { store.mount(disk, readOnly: true) }.disabled(busy)
        }
    }

    private var busy: Bool { store.working.contains(disk.id) }
}

struct MainView: View {
    @ObservedObject var store: Store

    var body: some View {
        ZStack { // not a Group: what follows is for the window, not for the page in it
            if let removed = store.removed { RemovedView(store: store, removed: removed) } else { pages }
        }
        .onAppear { store.windows += 1 }
        .onDisappear { store.windows -= 1 }
        .windowDismissBehavior(store.uninstalling ? .disabled : .automatic)
        .alert("ntfs-macos", isPresented: Binding(get: { store.message != nil }, set: { if !$0 { store.message = nil } })) {
            Button("OK") {}
        } message: { Text(store.message ?? "") }
    }

    private func badge(_ page: Store.Page) -> Int {
        if case .found = store.update, page == .settings { 1 } else { 0 }
    }

    private var pages: some View {
        NavigationSplitView {
            List(Store.Page.listed, selection: $store.page) { page in
                Label(page.rawValue, systemImage: page.symbol).badge(badge(page)).tag(page)
            }
            .navigationSplitViewColumnWidth(170)
        } detail: {
            switch store.page ?? .disks {
            case .disks: DisksView(store: store)
            case .activity: ActivityView(store: store)
            case .checks: SetupView(store: store)
            case .settings: SettingsView(store: store)
            case .uninstall: UninstallView(store: store)
            }
        }
    }
}

struct DisksView: View {
    @ObservedObject var store: Store

    var body: some View {
        Group {
            if let problem = store.problem {
                ContentUnavailableView {
                    Label("The state of the disks is not known", systemImage: "exclamationmark.triangle")
                } description: { Text(problem) } actions: {
                    Button("Check the Setup") { store.page = .checks }
                }
            } else if !store.answered {
                ProgressView()
            } else if store.disks.isEmpty {
                ContentUnavailableView("No NTFS disks", systemImage: "externaldrive",
                                       description: Text("Plug in an NTFS disk. It appears here by itself."))
            } else {
                List(store.disks) { DiskRow(store: store, disk: $0).padding(.vertical, 6) }
            }
        }
        .navigationTitle("Disks")
    }
}

struct DiskRow: View {
    @ObservedObject var store: Store
    let disk: Store.Disk

    var body: some View {
        HStack(alignment: .top, spacing: 12) {
            Image(systemName: disk.volume.phase == .failed ? "externaldrive.badge.exclamationmark" : "externaldrive")
                .font(.title).foregroundStyle(disk.volume.phase == .failed ? .orange : .secondary).accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 4) {
                Text(disk.name).font(.headline)
                HStack(spacing: 6) {
                    if store.working.contains(disk.id) || disk.volume.phase == .working { ProgressView().controlSize(.small) }
                    Text(Texts.state(disk.volume))
                }
                if let reason = Texts.reason(disk.volume.reason) {
                    Text(reason).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                if let space = disk.space, space.total > 0 {
                    ProgressView(value: Double(space.total - space.free), total: Double(space.total))
                        .accessibilityLabel("Used space")
                    Text("\(bytes(space.free)) free of \(bytes(space.total))").font(.caption).foregroundStyle(.secondary)
                } else if let size = disk.size {
                    Text(bytes(size)).font(.caption).foregroundStyle(.secondary)
                }
            }
            Spacer()
            VStack(alignment: .trailing) { DiskButtons(store: store, disk: disk) }
        }
    }
}

func bytes(_ count: Int64) -> String { count.formatted(.byteCount(style: .file)) }

struct ActivityView: View {
    @ObservedObject var store: Store

    var body: some View {
        List {
            Section("Now") {
                let shown = store.disks.filter { $0.total != nil }
                if shown.isEmpty { Text("No NTFS disk is attached.").foregroundStyle(.secondary) }
                ForEach(shown) { disk in
                    VStack(alignment: .leading, spacing: 6) {
                        Text(disk.name).font(.headline)
                        HStack(spacing: 24) {
                            rate("Reading", disk.speed.now.read, disk.total?.read ?? 0, .blue)
                            rate("Writing", disk.speed.now.written, disk.total?.written ?? 0, .orange)
                        }
                        Chart(samples: disk.speed.samples).frame(height: 48).accessibilityHidden(true)
                    }
                    .padding(.vertical, 4)
                }
            }
            Section("Since the app was opened") {
                if store.events.events.isEmpty { Text("Nothing yet.").foregroundStyle(.secondary) }
                ForEach(store.events.events) { event in
                    HStack(alignment: .firstTextBaseline) {
                        Text(event.date, format: .dateTime.hour().minute().second()).monospacedDigit().foregroundStyle(.secondary)
                        VStack(alignment: .leading) {
                            Text(Texts.event(event))
                            if let reason = Texts.reason(event.reason) { Text(reason).font(.caption).foregroundStyle(.secondary) }
                        }
                    }
                }
            }
        }
        .navigationTitle("Activity")
    }

    private func rate(_ title: String, _ now: Double, _ total: UInt64, _ color: Color) -> some View {
        VStack(alignment: .leading) {
            Label("\(title): \(bytes(Int64(now)))/s", systemImage: "circle.fill").labelStyle(Dot(color: color)).monospacedDigit()
            Text("\(bytes(Int64(clamping: total))) since it was attached").font(.caption).foregroundStyle(.secondary)
        }
        .frame(minWidth: 200, alignment: .leading)
    }

    struct Dot: LabelStyle {
        let color: Color
        func makeBody(configuration: Configuration) -> some View {
            HStack(spacing: 6) { Circle().fill(color).frame(width: 8, height: 8); configuration.title }
        }
    }
}

/// The last two minutes, the newest at the right.
struct Chart: View {
    let samples: [Speed.Sample]

    var body: some View {
        Canvas { context, size in
            let top = max(samples.map { max($0.read, $0.written) }.max() ?? 0, 1)
            let step = size.width / Double(Speed.limit - 1)
            func line(_ value: (Speed.Sample) -> Double) -> Path {
                Path { path in
                    for (index, sample) in samples.enumerated() {
                        let point = CGPoint(x: size.width - Double(samples.count - 1 - index) * step,
                                            y: size.height - 1 - value(sample) / top * (size.height - 2))
                        if index == 0 { path.move(to: point) } else { path.addLine(to: point) }
                    }
                }
            }
            context.stroke(line(\.read), with: .color(.blue), lineWidth: 1.5)
            context.stroke(line(\.written), with: .color(.orange), lineWidth: 1.5)
        }
        .background(.quaternary.opacity(0.4), in: .rect(cornerRadius: 4))
    }
}

struct SettingsView: View {
    @ObservedObject var store: Store

    var body: some View {
        Form {
            Section {
                Picker("When an NTFS disk is attached", selection: Binding(get: { store.automount }, set: { if let mode = $0 { store.setAutomount(mode) } })) {
                    Text("Mount for reading and writing").tag(Automount?.some(.readWrite))
                    Text("Mount read-only").tag(Automount?.some(.readOnly))
                }
                .pickerStyle(.inline)
                .disabled(store.busyAsAdministrator || store.automount == nil)
            } footer: {
                Text("This counts for all users of this Mac, so macOS asks for an administrator. Unmount NTFS disks first. Disks that are attached then are mounted again in the new way. A disk with a problem is never mounted for writing.")
            }
            Section {
                Toggle("Open ntfs-macos when I log in", isOn: Binding(get: { store.loginItem == .enabled }, set: store.setLoginItem))
            } footer: {
                Text("NTFS disks work without this app. It only shows them and changes settings.")
            }
            UpdateSection(store: store)
            Section {
                LabeledContent("App", value: Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "")
                LabeledContent("Service", value: store.version?.version ?? "no answer")
            }
            Section {
                Button("Uninstall ntfs-macos…") { store.openUninstall() }.disabled(store.busyAsAdministrator)
            }
        }
        .formStyle(.grouped)
        .navigationTitle("Settings")
    }
}
