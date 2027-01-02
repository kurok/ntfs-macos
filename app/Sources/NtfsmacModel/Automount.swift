// SPDX-License-Identifier: GPL-2.0-or-later

/// How a volume is mounted when it is attached. The service tells it in its answer to `list`; only `ntfsmac automount`,
/// run as root, changes it (ADR-033).
public enum Automount: String, CaseIterable, Sendable {
    case readWrite = "auto"
    case readOnly = "ro"

    static let command = "/usr/local/libexec/ntfs-macos/ntfsmac"

    /// The line that root runs. It is fixed: nothing in it comes from a person, a disk or the service.
    public var shellCommand: String { "\(Self.command) automount \(rawValue) 2>&1" }
}
