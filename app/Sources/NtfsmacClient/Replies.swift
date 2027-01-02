// SPDX-License-Identifier: GPL-2.0-or-later
// The replies of ntfsmacd (docs/ARCHITECTURE.md section 3.4), read as rule 2 of ADR-030 says: members by name,
// in any order, and a member that this client does not know is ignored. Words stay strings, because a newer
// daemon can send new ones. Only `mount` of a volume is a closed set: a reply with another word is not read.

public struct Volume: Codable, Equatable, Sendable {
    public enum Access: String, Codable, Sendable {
        case readWrite = "rw"
        case readOnly = "ro"
        /// No mount of ntfs-macos is shown. It does not mean that the disk may be unplugged.
        case none
    }

    /// What `state` means (point c of ADR-030). Each word without a promise is `working`: ask again.
    public enum Phase: Equatable, Sendable {
        /// Attached, and `mount` may be asked. It does not say that all data was written.
        case ready
        case mounted
        /// Do not unplug.
        case unmounting
        case failed
        case working
    }

    public let bsd: String
    /// To show only. It does not identify a volume.
    public let label: String
    public let state: String
    public let access: Access
    /// It can be there without a mount; `access` says whether the volume is mounted.
    public let mountpoint: String
    /// A word of docs/REASONS.md, "Reasons of a volume", or empty.
    public let reason: String

    enum CodingKeys: String, CodingKey {
        case bsd, label, state, mountpoint, reason
        case access = "mount"
    }

    public var phase: Phase {
        switch state {
        case "Appeared": .ready
        case "Mounted": .mounted
        case "Unmounting": .unmounting
        case "Failed": .failed
        default: .working
        }
    }
}

public struct Probe: Codable, Equatable, Sendable {
    public let state: String
    public let serial: String
    public let reasonCodes: [String]
    public let logfile: String
    public let hiberfile: String
    public let volumeFlags: [String]
    public let nonNFCCount: Int64
    public let nonNFCPaths: [String]

    enum CodingKeys: String, CodingKey {
        case state, serial, logfile, hiberfile
        case reasonCodes = "reason_codes"
        case volumeFlags = "volume_flags"
        case nonNFCCount = "nonnfc_count"
        case nonNFCPaths = "nonnfc_paths"
    }
}

public struct Journal: Codable, Equatable, Sendable {
    public let state: String
    public let warning: String
    public let marker: String?
    public let leftOpen: String?

    enum CodingKeys: String, CodingKey {
        case state, warning, marker
        case leftOpen = "left_open"
    }
}

/// The reply to `status`. The two `restart_` members are not part of the contract (point d of ADR-030) and
/// are not here: `doctor` has the same facts.
public struct VolumeStatus: Codable, Equatable, Sendable {
    public let volume: Volume
    public let probe: Probe?
    public let journal: Journal?

    /// The serial number that names this disk in a request, unchanged. None when it was not read.
    public var serial: String? {
        guard let serial = probe?.serial, !serial.isEmpty, serial != "0x0000000000000000" else { return nil }
        return serial
    }
}

public struct Finding: Codable, Equatable, Sendable {
    public let code: Int64
    public let ok: Bool
    /// Its meaning is not promised. Use `name` and `cause`.
    public let value: Int64
    public let name: String
    public let cause: String?
}

/// A failed reply. After `mount` and `unmount` the client gives it only when the request has ended;
/// `timeout`, `internal` and words that it does not know become `ClientError.outcomeUnknown`.
public struct Refusal: Codable, Equatable, Sendable {
    public let error: String
    public let reason: String?
    public let status: String?
    /// One program that held the volume at that moment; 0: none is known. Show it, never end it by this number.
    public let busyPID: Int64?
    public let volume: Volume?

    enum CodingKeys: String, CodingKey {
        case error, reason, status, volume
        case busyPID = "busy_pid"
    }

    /// Another disk has the name now, or the disk went. Nothing was done: show `list` again.
    public var diskChanged: Bool { reason == "disk_changed" }
}

public struct ServiceVersion: Codable, Equatable, Sendable {
    /// To show only.
    public let version: String
    public let `protocol`: Int
}

/// What is known when the daemon has accepted `mount`.
public enum MountResult: Equatable, Sendable {
    /// Look at `access` of the volume: it can be read-only. Without a volume this is not known: ask `list`.
    case mounted(Volume?)
    /// Not the end, also for a word of a newer daemon: ask `list` until the state stays. The volume can still
    /// show the attempt before, also as `failed`.
    case running(String, Volume?)
}

/// `automount` is a word of the service, `auto` or `ro`; an older service does not send it.
public struct VolumeList: Codable, Sendable {
    public let automount: String?
    public let volumes: [Volume]
}
struct DoctorReply: Codable { let findings: [Finding] }
struct MountReply: Codable { let result: String; let volume: Volume? }
struct UnmountReply: Codable { let result: String }
struct OkMember: Codable { let ok: Bool }
struct ProtocolMember: Codable { let `protocol`: Int }
