// SPDX-License-Identifier: GPL-2.0-or-later
import NtfsmacClient

/// What a person can do about a finding of the service.
public enum Fix: Equatable, Sendable {
    case openExtensions, openFullDiskAccess, getMacFUSE
}

extension Finding {
    /// From `name`, whose meaning ADR-030 promises. A name that is not known here has no button, only its sentence.
    public var fix: Fix? {
        guard !ok else { return nil }
        return switch name {
        case "macfuse_extension": .openExtensions
        case "disk_access": .openFullDiskAccess
        case "macfuse_installed", "macfuse_version": .getMacFUSE
        default: nil
        }
    }

    /// Without these an NTFS disk is not mounted. A finding that is missing is not a good result (ADR-030, rule 2).
    static let needed: Set = ["macfuse_installed", "macfuse_version", "macfuse_extension", "disk_access"]

    public static func allReady(_ findings: [Finding]) -> Bool {
        needed.isSubset(of: findings.map(\.name)) && findings.allSatisfy { $0.ok && !$0.isUnknown }
    }

    /// The service could not find it out: neither good nor bad.
    public var isUnknown: Bool { cause == "not_determined" }
}
