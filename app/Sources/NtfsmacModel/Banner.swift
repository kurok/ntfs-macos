// SPDX-License-Identifier: GPL-2.0-or-later

/// A run of the program for one notification: `ntfs-macos --notify text=TEXT` (T-M7-188).
public enum BannerRun {
    /// How it ends; the service reads it (NTFSMAC_BANNER_APP_* in src/daemon/internal.h).
    public enum End: Int32, CaseIterable, Sendable { case shown = 0, notAsked = 10, off = 11, failed = 12, noAnswer = 13 }

    public static func isOne(_ arguments: [String]) -> Bool { arguments.dropFirst().first == "--notify" }

    /// Bytes, not characters: a label can start with a mark that joins the "=" before it.
    public static func text(_ arguments: [String]) -> String? {
        let prefix = "text=".utf8
        guard arguments.count == 3, isOne(arguments), arguments[2].utf8.starts(with: prefix) else { return nil }
        return String(decoding: arguments[2].utf8.dropFirst(prefix.count), as: UTF8.self)
    }
}
