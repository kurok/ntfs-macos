// SPDX-License-Identifier: GPL-2.0-or-later
import NtfsmacModel
import SwiftUI

/// The update notice in the settings (T-M7-191). The person decides about each step.
struct UpdateSection: View {
    @ObservedObject var store: Store

    var body: some View {
        Section {
            if case .found(let release) = store.update { offer(release) }
            HStack {
                state
                Spacer()
                Button("Check Now") { store.lookForUpdate() }.disabled(running)
            }
            if let problem = store.updateProblem {
                Label(problem, systemImage: "exclamationmark.triangle").textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
            }
            Toggle("Look for a new version once a day", isOn: $store.looksForUpdates)
        } footer: {
            Text("For this, the app asks GitHub for the list of releases. GitHub sees the address of your network, as for every website. Nothing is installed without you.")
        }
        .confirmationDialog("Install the new version?", isPresented: $store.askUpdate) {
            Button("Install") { store.installUpdate() }
        } message: {
            Text("The service starts again, so unmount NTFS disks first. macOS then asks for an administrator. After the update, Full Disk Access has to be given again; the app leads you through it.")
        }
    }

    private func offer(_ release: Release) -> some View {
        HStack {
            Label("Version \(release.label.short) is available", systemImage: "arrow.down.circle.fill").font(.headline)
            Spacer()
            Button("What Is New") { store.openPage(of: release) }
            Button("Install…") { store.askUpdate = true }.buttonStyle(.borderedProminent).disabled(store.busyAsAdministrator)
        }
    }

    private var running: Bool {
        switch store.update {
        case .looking, .loading, .installing: true
        default: store.busyAsAdministrator
        }
    }

    @ViewBuilder private var state: some View {
        switch store.update {
        case .idle: Text("New versions")
        case .looking: wait("Looking…")
        case .newest: Text("You have the newest version.")
        case .found: Text("New versions")
        case .loading: wait("Downloading and checking the signature…")
        case .installing: wait("Installing…")
        }
    }

    private func wait(_ text: String) -> some View {
        HStack { ProgressView().controlSize(.small); Text(text) }
    }
}
