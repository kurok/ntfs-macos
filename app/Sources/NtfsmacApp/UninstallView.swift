// SPDX-License-Identifier: GPL-2.0-or-later
import NtfsmacModel
import SwiftUI

/// What goes, what stays, one question and the button (T-M7-190).
struct UninstallView: View {
    @ObservedObject var store: Store

    var body: some View {
        Form {
            if let refusal = store.refusal {
                Section {
                    Label("ntfs-macos was not removed.", systemImage: "exclamationmark.triangle").font(.headline)
                    Text(refusal).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
                }
            }
            Section("This is removed") {
                Label("The service that mounts NTFS disks", systemImage: "gearshape.2")
                Label("The command ntfsmac", systemImage: "terminal")
                Label("This app", systemImage: "macwindow")
            }
            Section("This stays") {
                Label("Your disks and the files on them", systemImage: "externaldrive")
                Label("macFUSE, because other programs can need it", systemImage: "shippingbox")
            }
            Section {
                Toggle("Also delete the list of unsafe disks, the setting for attached disks and the log", isOn: $store.deleteHistory)
            } footer: {
                Text("The list names the disks that were unplugged without an unmount. Keep it if you may install ntfs-macos again: it makes sure that such a disk is not written to before it was checked.")
            }
            Section {
                HStack {
                    Button("Cancel") { store.page = .settings }
                    Spacer()
                    if store.uninstalling { ProgressView().controlSize(.small); Text("Removing…").foregroundStyle(.secondary) }
                    Button("Uninstall…", role: .destructive) { store.askUninstall = true }
                }
                .disabled(store.uninstalling)
            } footer: {
                Text("NTFS disks are unmounted first. If a program uses one, nothing is removed. macOS can ask for an administrator.")
            }
        }
        .formStyle(.grouped)
        .navigationTitle("Uninstall ntfs-macos")
        .confirmationDialog("Remove ntfs-macos from this Mac?", isPresented: $store.askUninstall) {
            Button("Uninstall", role: .destructive) { store.uninstall() }
        } message: {
            Text("After that, NTFS disks can only be read, as macOS does it without ntfs-macos.")
        }
    }
}

/// The last page. The files of this app are gone already; the program runs until the window is closed.
struct RemovedView: View {
    @ObservedObject var store: Store
    let removed: Store.Removed

    var body: some View {
        List {
            Section {
                if removed.left.isEmpty {
                    Label("ntfs-macos was removed.", systemImage: "checkmark.seal.fill").font(.headline).foregroundStyle(.green)
                } else {
                    Label("ntfs-macos was removed, but not completely.", systemImage: "exclamationmark.triangle").font(.headline)
                    if let problem = removed.problem { Text(problem).textSelection(.enabled).fixedSize(horizontal: false, vertical: true) }
                    Text("This is still there:")
                    ForEach(removed.left, id: \.self) { Text($0).textSelection(.enabled) }
                    Text("Look at it before you delete it. A folder can hold files that ntfs-macos did not install. While such a folder is there, ntfs-macos cannot be installed again.")
                        .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
            }
            Section("Only you can remove this") {
                VStack(alignment: .leading, spacing: 8) {
                    Text("The entry “ntfsmacd” in Full Disk Access").font(.headline)
                    Text("Select it in the list and press the minus button.").foregroundStyle(.secondary)
                    Button("Open System Settings") { store.openFullDiskAccess() }
                }
                .padding(.vertical, 4)
                if removed.macFUSE {
                    VStack(alignment: .leading, spacing: 8) {
                        Text("macFUSE").font(.headline)
                        Text("Remove it only if no other program needs it. It has its own uninstaller.").foregroundStyle(.secondary)
                        Button("Show the macFUSE Uninstaller") { store.showMacFUSEUninstaller() }
                    }
                    .padding(.vertical, 4)
                }
            }
            if !removed.history.isEmpty {
                Section("Kept, as you wanted") {
                    Text("The list of unsafe disks, the setting for attached disks and the log:")
                    ForEach(removed.history, id: \.self) { Text($0).textSelection(.enabled).foregroundStyle(.secondary) }
                }
            }
            Section { Button("Done") { NSApp.terminate(nil) }.buttonStyle(.borderedProminent) }
        }
    }
}
