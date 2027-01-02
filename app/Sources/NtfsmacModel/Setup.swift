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

    /// The service could not find it out: neither good nor bad.
    public var isUnknown: Bool { cause == "not_determined" }
}
