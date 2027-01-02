// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import NtfsmacClient

/// Something that the app saw between two looks at the service.
public struct Event: Identifiable, Equatable, Sendable {
    public enum Kind: Equatable, Sendable {
        case attached, mounted(readOnly: Bool), ended, failed, gone
        case serviceLost, serviceBack
    }

    public let id: Int
    public let date: Date
    public let kind: Kind
    public let disk: String
    public let reason: String

    public init(id: Int, date: Date, kind: Kind, disk: String = "", reason: String = "") {
        (self.id, self.date, self.kind, self.disk, self.reason) = (id, date, kind, disk, reason)
    }
}

/// The last events, the newest first. It is kept only while the app runs.
public struct EventLog: Sendable {
    public static let limit = 200
    public private(set) var events: [Event] = []
    private var last: [Volume]?
    private var reachable = true
    private var next = 0

    public init() {}

    public mutating func see(_ volumes: [Volume], at date: Date = Date()) {
        if !reachable { add(.serviceBack, at: date) }
        reachable = true
        // The first look and the one after a pause: what is there now, without a guess about what happened before.
        let before = Dictionary((last ?? []).map { ($0.bsd, $0) }, uniquingKeysWith: { first, _ in first })
        for volume in volumes {
            let old = before[volume.bsd].flatMap { $0.label == volume.label ? $0 : nil }
            if old == nil { add(.attached, volume, at: date) }
            if volume.access != .none, old?.access != volume.access {
                add(.mounted(readOnly: volume.access == .readOnly), volume, at: date)
            } else if volume.access == .none, let old, old.access != .none {
                add(.ended, volume, at: date)
            }
            if volume.phase == .failed, old?.phase != .failed || old?.reason != volume.reason {
                add(.failed, volume, at: date)
            }
        }
        for old in last ?? [] where !volumes.contains(where: { $0.bsd == old.bsd && $0.label == old.label }) {
            add(.gone, old, at: date)
        }
        last = volumes
    }

    /// No answer says nothing about the disks.
    public mutating func lost(at date: Date = Date()) {
        if reachable { add(.serviceLost, at: date) }
        reachable = false
    }

    private mutating func add(_ kind: Event.Kind, _ volume: Volume? = nil, at date: Date) {
        let name = volume.map { $0.label.isEmpty ? $0.bsd : $0.label } ?? ""
        events.insert(Event(id: next, date: date, kind: kind, disk: name, reason: volume?.reason ?? ""), at: 0)
        next += 1
        if events.count > Self.limit { events.removeLast() }
    }
}

/// What a disk has read and written since it was attached.
public struct Transfer: Equatable, Sendable {
    public let read: UInt64
    public let written: UInt64
    public init(read: UInt64, written: UInt64) { (self.read, self.written) = (read, written) }
}

/// Bytes in each second between the last two looks, and some looks before, for a small chart.
public struct Speed: Equatable, Sendable {
    public static let limit = 60
    public struct Sample: Equatable, Sendable { public let read, written: Double }
    public private(set) var samples: [Sample] = []
    private var last: (Transfer, TimeInterval)?

    public init() {}
    public var now: Sample { samples.last ?? Sample(read: 0, written: 0) }

    /// `uptime` is a clock that never goes back.
    public mutating func add(_ total: Transfer, uptime: TimeInterval) {
        defer { last = (total, uptime) }
        guard let (old, then) = last, uptime > then else { return }
        // Smaller than before: another disk has the name now.
        guard total.read >= old.read, total.written >= old.written else { samples = []; return }
        let time = uptime - then
        samples.append(Sample(read: Double(total.read - old.read) / time,
                              written: Double(total.written - old.written) / time))
        if samples.count > Self.limit { samples.removeFirst() }
    }

    public static func == (a: Speed, b: Speed) -> Bool { a.samples == b.samples }
}
