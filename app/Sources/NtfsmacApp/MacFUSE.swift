// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

enum MacFUSE {
    /// Tell macOS about the two extensions of macFUSE, for this user.
    static func register() {
        for name in ["macfuse", "macfuse-local"] {
            let run = Process()
            run.executableURL = URL(fileURLWithPath: "/usr/bin/pluginkit")
            run.arguments = ["-a", "/Library/Filesystems/macfuse.fs/Contents/Resources/macfuse.app/Contents/Extensions/io.macfuse.app.fsmodule.\(name).appex"]
            guard (try? run.run()) != nil else { continue }
            run.waitUntilExit()
        }
    }
}
