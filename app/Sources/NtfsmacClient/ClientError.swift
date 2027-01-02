// SPDX-License-Identifier: GPL-2.0-or-later

/// Why there is no result. Each case without `refused` says nothing about the disks: neither "no disks" nor
/// "unmounted" (ADR-030, T-M7-175).
public enum ClientError: Error, Equatable, Sendable {
    /// There is no socket of the daemon.
    case notRunning
    /// The socket is there and refuses: the daemon is busy, or it ended without removing it.
    case busyOrNotRunning
    case noPermission
    /// The process behind the socket does not run as root. Nothing was sent.
    case notTheService
    /// The connection closed without a reply: the daemon is busy, stops, or does not accept this user.
    case closed
    case timedOut
    /// A reply that this client cannot read.
    case unreadable
    /// The service is older than this client and needs an update. Nothing was done.
    case serviceTooOld
    /// The service is newer than this client: the app needs an update. Nothing was done.
    case appTooOld
    case refused(Refusal)
    /// `mount` or `unmount` was sent, and no answer says how it ended: it may have run or still run. Do not repeat
    /// it: ask `list`, and before a new request `status`.
    case outcomeUnknown
    /// `force` needs the serial number of the disk, and it is not known. Nothing was sent.
    case serialNotKnown
    /// The name belongs to a volume with another label now. Nothing was changed: show `list` again.
    case viewOutdated
    /// The request has no valid form, for example a name that is too long. Nothing was sent.
    case invalidRequest
    /// A system call failed, with its errno.
    case system(Int32)
}
