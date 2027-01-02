// SPDX-License-Identifier: GPL-2.0-or-later
import NtfsmacClient

/// A text for a request for help. It names no disk, no serial number, no path and no user.
public enum Report {
    public static func text(app: String, service: ServiceVersion?, macOS: String, conditions: [SetupCondition],
                            findings: [Finding]?, disks: [Volume]) -> String {
        var lines = ["ntfs-macos \(app), service \(service.map { "\($0.version) (protocol \($0.protocol))" } ?? "no answer")", macOS, "", "Setup"]
        lines += conditions.map { "  \($0.name) \($0.answer.rawValue)\($0.cause.isEmpty ? "" : " \($0.cause)")" }
        lines += ["", "Findings of the service"]
        lines += findings?.map { "  \($0.name) \($0.ok ? "ok" : "problem")\($0.cause.map { " \($0)" } ?? "") \($0.value)" } ?? ["  no answer"]
        lines += ["", "NTFS disks: \(disks.count)"]
        lines += disks.map { "  state \($0.state), access \($0.access.rawValue)\($0.reason.isEmpty ? "" : ", reason \($0.reason)")" }
        return lines.joined(separator: "\n") + "\n"
    }
}
