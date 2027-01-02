// SPDX-License-Identifier: GPL-2.0-or-later
import Darwin

/// How a volume is mounted when it is attached. The file belongs to root and everybody can read it; only
/// `ntfsmac automount`, run as root, changes it (ADR-033).
public enum Automount: String, CaseIterable, Sendable {
    case readWrite = "auto"
    case readOnly = "ro"

    public static let file = "/var/db/ntfs-macos/automount-mode"
    static let command = "/usr/local/libexec/ntfs-macos/ntfsmac"

    /// As the service reads it (src/daemon/config.c): no file is read/write, and anything that is not valid read-only.
    public static func current(path: String = file) -> Automount {
        let descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)
        guard descriptor >= 0 else { return errno == ENOENT ? .readWrite : .readOnly }
        defer { close(descriptor) }
        var bytes = [UInt8](repeating: 0, count: 16)
        let count = read(descriptor, &bytes, bytes.count)
        guard count > 0 else { return .readOnly }
        let text = String(decoding: bytes[..<count], as: UTF8.self)
        return text == "auto" || text == "auto\n" ? .readWrite : .readOnly
    }

    /// The line that root runs. It is fixed: nothing in it comes from a person, a disk or the service.
    public var shellCommand: String { "\(Self.command) automount \(rawValue) 2>&1" }
}
