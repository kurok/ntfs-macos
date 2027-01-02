// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

/// The removal of ntfs-macos by its own `uninstall.sh` (T-M7-190).
public enum Removal {
    /// The line that root runs. It is fixed: nothing in it comes from a person, a disk or the service. It always ends
    /// well, so that AppleScript gives all the text and not only an error; the last line has the real end.
    public static func shellCommand(withHistory: Bool) -> String {
        "/usr/local/libexec/ntfs-macos/uninstall.sh\(withHistory ? " --purge-state" : "") 2>&1; echo exit $?"
    }

    public enum End: Equatable, Sendable {
        case removed
        /// Nothing was removed.
        case refused(String)
        /// It stopped on the way.
        case partly(String)
    }

    /// `untouched`: the service still runs and its files and the app are there after the run.
    public static func end(_ output: String, untouched: Bool) -> End {
        var lines = output.split(whereSeparator: \.isNewline).map(String.init)
        if lines.last == "exit 0" { return .removed }
        if lines.last?.hasPrefix("exit ") == true { lines.removeLast() }
        // The last line can speak of a folder that a line before it names. Each failed unmount is in the last line too.
        let why = lines.filter { !$0.hasPrefix("uninstall: unmount of ") }.map { line in
            let text = line.hasPrefix("uninstall: ") ? line.dropFirst(11) : line[...]
            return text.prefix(1).uppercased() + text.dropFirst()
        }
        let text = why.isEmpty ? "The uninstaller gave no reason." : why.joined(separator: "\n")
        return untouched ? .refused(text) : .partly(text)
    }

    public static let job = "org.ntfs-macos.ntfsmacd"
    public static let right = "org.ntfs-macos.journal-modify"

    /// Without one of these, the removal has begun.
    public static let needed = ["/usr/local/libexec/ntfs-macos/ntfsmacd", "/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist"]

    /// What has to be gone: the top folders and files of `packaging/manifest.txt`, the folder of the socket and the
    /// receipts of the Installer.
    public static let places = [
        "/usr/local/libexec/ntfs-macos", "/Library/Application Support/ntfs-macos",
        "/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist", "/usr/local/bin/ntfsmac", "/Applications/ntfs-macos.app",
        "/var/run/ntfs-macos", "/usr/local/share/doc/ntfs-macos", // the second is from the first pre-release
        "/var/db/receipts/org.ntfs-macos.pkg.v2.plist", "/var/db/receipts/org.ntfs-macos.pkg.plist",
    ]
    /// The list of unsafe disks, the setting for attached disks and the log. They stay unless the person wants them gone.
    public static let history = ["/var/db/ntfs-macos", "/var/log/ntfsmacd.log"]

    /// The paths that are there. A link counts by itself, not by what it leads to.
    public static func there(_ paths: [String], below root: String = "") -> [String] {
        paths.filter { path in
            var info = stat()
            return lstat(root + path, &info) == 0
        }
    }
}
