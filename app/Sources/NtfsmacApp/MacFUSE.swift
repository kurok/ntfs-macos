// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import NtfsmacModel

enum MacFUSE {
    static let bundle = "/Library/Filesystems/macfuse.fs"
    static let uninstaller = bundle + "/Contents/Resources/uninstall_macfuse.app"

    /// Tell macOS about the two extensions of macFUSE, for this user.
    static func register() {
        for name in ["macfuse", "macfuse-local"] {
            let run = Process()
            run.executableURL = URL(fileURLWithPath: "/usr/bin/pluginkit")
            run.arguments = ["-a", "\(bundle)/Contents/Resources/macfuse.app/Contents/Extensions/io.macfuse.app.fsmodule.\(name).appex"]
            guard (try? run.run()) != nil else { continue }
            run.waitUntilExit()
        }
    }
}

enum Service {
    /// Whether launchd still has the job of the service.
    static var isLoaded: Bool {
        let run = Process()
        run.executableURL = URL(fileURLWithPath: "/bin/launchctl")
        run.arguments = ["print", "system/\(Removal.job)"]
        (run.standardOutput, run.standardError) = (FileHandle.nullDevice, FileHandle.nullDevice)
        guard (try? run.run()) != nil else { return false }
        run.waitUntilExit()
        return run.terminationStatus == 0
    }
}
