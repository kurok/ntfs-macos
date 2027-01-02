// SPDX-License-Identifier: GPL-2.0-or-later
import NtfsmacClient
import NtfsmacModel
import SwiftUI

/// The setup, step by step (T-M7-189). The first step that is not done is open and says what to do.
struct SetupView: View {
    @ObservedObject var store: Store

    var body: some View {
        List {
            if let problem = store.problem ?? store.checkProblem { Label(problem, systemImage: "exclamationmark.triangle") }
            if !store.steps.isEmpty {
                Section { header }
                Section("Steps") {
                    ForEach(store.steps) { step in
                        StepRow(title: step.kind.title, state: step.state) {
                            if step.id == SetupStep.current(store.steps)?.id { StepHelp(store: store, step: step) }
                        }
                    }
                    StepRow(title: "Try it with a disk", state: store.diskWorks ? .done : .later) {
                        if ready, !store.diskWorks { Text("Plug in an NTFS disk. It appears here and in Finder.").foregroundStyle(.secondary) }
                    }
                }
            }
            if let more = store.findings?.filter({ !$0.isSetupCondition }), !more.isEmpty {
                Section("More checks") { ForEach(Array(more.enumerated()), id: \.offset) { _, finding in row(finding) } }
            }
        }
        .overlay { if store.checking, store.steps.isEmpty { ProgressView() } }
        .toolbar {
            Button("Copy Report", systemImage: "doc.on.doc") { store.copyReport() }
                .help("Copy the state of the setup as text, for a request for help. It has no names of disks or people.")
                .disabled(store.steps.isEmpty)
            Button("Check Again", systemImage: "arrow.clockwise") { store.check() }.disabled(store.checking)
        }
        .navigationTitle("Setup")
        .onAppear { store.check() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            store.check() // back from System Settings, where something can be on or off now
        }
        .task { await store.watchExtension() }
    }

    private var ready: Bool { SetupStep.current(store.steps) == nil }

    @ViewBuilder private var header: some View {
        if ready, store.problem != nil {
            Text("The service does not answer now.").font(.headline)
        } else if ready {
            Label("Everything is ready.", systemImage: "checkmark.seal.fill").font(.headline).foregroundStyle(.green)
        } else {
            let left = store.steps.filter { $0.state != .done }.count
            Text(left == 1 ? "One step is left before NTFS disks can be used." : "\(left) steps are left before NTFS disks can be used.")
                .font(.headline)
        }
    }

    private func row(_ finding: Finding) -> some View {
        HStack(alignment: .firstTextBaseline) {
            StateIcon(state: finding.isUnknown ? .unknown : finding.ok ? .done : .todo)
            Text(Texts.finding(finding)).fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 2)
    }
}

extension SetupStep.Kind {
    var title: String {
        switch self {
        case .mac: "Mac and macOS"
        case .drivers: "No other NTFS driver"
        case .macfuse: "macFUSE"
        case .macfuseExtension: "Extension of macFUSE"
        case .service: "Service of ntfs-macos"
        case .diskAccess: "Full Disk Access"
        }
    }
}

struct StateIcon: View {
    let state: SetupStep.State

    var body: some View {
        switch state {
        case .done: Image(systemName: "checkmark.circle.fill").foregroundStyle(.green).accessibilityLabel("Done")
        case .todo: Image(systemName: "exclamationmark.circle.fill").foregroundStyle(.orange).accessibilityLabel("To do")
        case .unknown: Image(systemName: "questionmark.circle").foregroundStyle(.gray).accessibilityLabel("Not known")
        case .later: Image(systemName: "circle").foregroundStyle(.gray).accessibilityLabel("Later")
        }
    }
}

struct StepRow<Help: View>: View {
    let title: String
    let state: SetupStep.State
    @ViewBuilder let help: Help

    var body: some View {
        HStack(alignment: .firstTextBaseline) {
            StateIcon(state: state)
            VStack(alignment: .leading, spacing: 8) {
                Text(title).font(.headline).foregroundStyle(state == .later ? .secondary : .primary)
                help
            }
        }
        .padding(.vertical, 2)
    }
}

/// What is wrong in a step, and what to do about it.
struct StepHelp: View {
    @ObservedObject var store: Store
    let step: SetupStep

    var body: some View {
        switch step.advice {
        case .giveDiskAccess: access
        case .turnOnExtensions where step.state == .todo: switches
        default:
            ForEach(store.sentences(step), id: \.self) { Text($0).fixedSize(horizontal: false, vertical: true) }
            more
        }
    }

    @ViewBuilder private var more: some View {
        switch step.advice {
        case .removeDriver: note("Remove the other driver with its own uninstaller.")
        case .lookForDriver: note("Look in Finder for an NTFS driver in /Library/Filesystems and /Library/Extensions.")
        case .getMacFUSE:
            note("Download macFUSE, open the file and install it. Then come back here.")
            Button("Open the macFUSE Website") { store.openWebsite() }
        case .runSetupAgain: note("Run setup.sh of the release again. It puts this in order.")
        case .restartMac: note("Wait a minute and check again. If it stays so, restart the Mac.")
        case .registerExtensions:
            note("The button tells macOS about them and opens System Settings. Turn on “macFUSE (local)” and “macFUSE” there. If they are not in the list, restart the Mac. If that does not help, install macFUSE again.")
            settings
        case .turnOnExtensions:
            note("Turn on “macFUSE (local)” and “macFUSE” in System Settings, if they are off.")
            settings
        case .tryDisk: note("Plug in an external NTFS disk. If it is mounted, all is well.")
        case .giveDiskAccess, nil: EmptyView()
        }
    }

    private func note(_ text: String) -> some View {
        Text(text).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
    }

    private var settings: some View {
        Button("Open System Settings") { store.openExtensions() }.buttonStyle(.borderedProminent)
    }

    @ViewBuilder private var switches: some View {
        Text("macOS lets only you turn this on. It is what shows NTFS disks in Finder.")
        Line(1) { settings }
        Line(2) { Text("Turn on both switches of macFUSE:") }
        Sketch(title: "File System Extensions", rows: ["macFUSE (local)", "macFUSE"])
        HStack {
            ProgressView().controlSize(.small)
            note("This page goes on by itself when both are on.")
        }
    }

    @ViewBuilder private var access: some View {
        Text("The service needs this to read an external disk. It can then read every file on this Mac.")
            .fixedSize(horizontal: false, vertical: true)
        Line(1) { Button("Open System Settings") { store.openFullDiskAccess() }.buttonStyle(.borderedProminent) }
        Line(2) {
            Text("If “ntfsmacd” is in the list already, select it and remove it with the minus button: an old entry does not count.")
                .fixedSize(horizontal: false, vertical: true)
        }
        Line(3) {
            Text("Drag this file into the list:")
            HStack(spacing: 6) {
                Image(nsImage: NSWorkspace.shared.icon(forFile: Store.serviceFile.path)).resizable().frame(width: 24, height: 24)
                Text("ntfsmacd")
            }
            .padding(.horizontal, 8).padding(.vertical, 4)
            .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 8))
            .onDrag { NSItemProvider(object: Store.serviceFile as NSURL) }
            .accessibilityHidden(true) // the button does the same
            Button("Show in Finder") { store.showServiceFile() }
        }
        Line(4) {
            Button("Start the Service Again") { store.restartService() }.disabled(store.savingAutomount)
            note("macOS asks for an administrator.")
        }
    }
}

/// A numbered line with what to press in it.
struct Line<Content: View>: View {
    let number: Int
    @ViewBuilder let content: Content
    init(_ number: Int, @ViewBuilder content: () -> Content) { self.number = number; self.content = content() }

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) { Text("\(number).").monospacedDigit(); content }
    }
}

/// How the page of System Settings looks when the step is done. Drawn, so that it follows the colours of the Mac.
struct Sketch: View {
    let title: String
    let rows: [String]

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(title).font(.caption).foregroundStyle(.secondary)
            VStack(spacing: 0) {
                ForEach(rows, id: \.self) { row in
                    HStack {
                        Text(row)
                        Spacer()
                        Capsule().fill(.blue).frame(width: 30, height: 18)
                            .overlay(alignment: .trailing) { Circle().fill(.white).padding(2) }
                    }
                    .padding(.horizontal, 10).padding(.vertical, 7)
                    if row != rows.last { Divider() }
                }
            }
            .background(.background, in: .rect(cornerRadius: 6))
        }
        .padding(10).frame(width: 320)
        .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 8))
        .accessibilityHidden(true)
    }
}
