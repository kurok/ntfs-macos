// SPDX-License-Identifier: GPL-2.0-or-later
import Darwin
import Dispatch
import Foundation
import Synchronization

/// Talks to `ntfsmacd` as ADR-030 says. Each request has a connection of its own, which starts with `version`.
/// The requests of one client run one after the other in the order in which they were made, with the pauses
/// between their tries, and away from the thread of the caller. So use one client for the whole app.
///
/// A method throws `ClientError`, or `CancellationError` when its task is cancelled before the request was sent.
/// A request that was sent cannot be taken back: its result is returned also to a cancelled task. A cancelled
/// task ends only when its turn comes, which can take a minute behind a daemon that hangs: do not wait for it.
///
/// No reply says that a disk may be unplugged, and nothing here may be shown as if it did.
public final class DaemonClient: Sendable {
    /// The numbers of the protocol that this client speaks.
    public static let protocols: ClosedRange<Int> = 1...1

    public enum MountMode: String, Sendable {
        case auto
        case readOnly = "ro"
    }

    let path: String
    let serverUID: uid_t?
    let timeout: Duration
    private let pauses: [Duration]
    private let queue = DispatchQueue(label: "org.ntfs-macos.client")
    /// Ends when the last request that was made has ended.
    private let last = Mutex<Task<Void, Never>?>(nil)

    /// The installed daemon. Only a process that runs as root may answer.
    public convenience init() {
        self.init(path: Limits.socketPath, serverUID: 0)
    }

    /// For tests: another socket, another owner, shorter times.
    init(path: String, serverUID: uid_t?, timeout: Duration = Limits.exchange,
         pauses: [Duration] = [.milliseconds(500), .seconds(1)]) {
        self.path = path
        self.serverUID = serverUID
        self.timeout = timeout
        self.pauses = pauses
    }

    public func version() async throws -> ServiceVersion {
        try await run(nil, as: ServiceVersion.self)
    }

    /// The request for a regular look: it waits for nothing.
    public func list() async throws -> [Volume] {
        try await run(Request(cmd: "list"), as: ListReply.self).volumes
    }

    /// The volume that a row of `list` shows. Show this reply before a request uses it: what a person sees and
    /// the serial number that is sent must come from the same reply (ADR-030, T-M7-174).
    public func status(of row: Volume) async throws -> VolumeStatus {
        let status = try await run(Request(cmd: "status", bsd: row.bsd), as: VolumeStatus.self)
        guard status.volume.bsd == row.bsd, status.volume.label == row.label else { throw ClientError.viewOutdated }
        return status
    }

    /// Can take seconds and can start a helper: only when a person asks for it, never on a timer.
    public func doctor() async throws -> [Finding] {
        try await run(Request(cmd: "doctor"), as: DoctorReply.self).findings
    }

    /// `shown` is the reply that the person saw when they chose the volume. When it has no serial number, the
    /// daemon cannot compare the disk: then send it only when the person has just seen the volume in a fresh
    /// `list` (ADR-030, T-M7-174).
    public func mount(_ shown: VolumeStatus, mode: MountMode = .auto) async throws -> MountResult {
        let request = Request(cmd: "mount", bsd: shown.volume.bsd, mode: mode.rawValue, serial: shown.serial)
        let reply = try await run(request, as: MountReply.self)
        return reply.result == "mounted" ? .mounted(reply.volume) : .running(reply.result, reply.volume)
    }

    /// Returns the word of the daemon. None of them is the end: ask `list` until the state stays.
    /// `force` can lose data that programs have not written yet. For `shown` see `mount`.
    public func unmount(_ shown: VolumeStatus, force: Bool = false) async throws -> String {
        guard !force || shown.serial != nil else { throw ClientError.serialNotKnown }
        let request = Request(cmd: "unmount", bsd: shown.volume.bsd, force: force, serial: shown.serial)
        return try await run(request, as: UnmountReply.self).result
    }

    // MARK: -

    struct Request: Encodable, Sendable {
        var cmd: String
        var bsd: String?
        var mode: String?
        var force: Bool?
        var serial: String?

        /// A repeated request could meet another disk or do the work twice.
        var changes: Bool { cmd == "mount" || cmd == "unmount" }
        /// `list` and `status` only: `doctor` can start a helper each time.
        var repeatable: Bool { cmd == "list" || cmd == "status" }

        func line() throws(ClientError) -> [UInt8] {
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
            guard let data = try? encoder.encode(self), data.count <= Limits.requestMax else { throw .invalidRequest }
            return Array(data)
        }
    }

    /// One try: whether the request itself was sent decides what may be done after a failure.
    private struct Failure: Error {
        /// None: cancelled before the request was sent.
        let error: ClientError?
        let sent: Bool
    }

    /// `request` nil: only `version`.
    private func run<Reply: Decodable & Sendable>(_ request: Request?, as type: Reply.Type) async throws -> Reply {
        let line = try request?.line()
        let (stream, ended) = AsyncStream<Never>.makeStream()
        defer { ended.finish() }
        let earlier = last.withLock { last in
            let earlier = last
            last = Task { for await _ in stream {} }
            return earlier
        }
        await earlier?.value
        var left = pauses[...]
        while true {
            try Task.checkCancellation()
            switch await attempt(line, as: type) {
            case .success(let reply):
                return reply
            case .failure(let failure):
                guard let error = failure.error else { throw CancellationError() }
                // Too busy to answer: try again after a pause, a few times, when nothing can have run twice.
                if error == .closed, !failure.sent || request?.repeatable == true, let pause = left.popFirst() {
                    try await Task.sleep(for: pause)
                    continue
                }
                // Rule 5 of ADR-030: this client sends only valid values, so the daemon does not know the request.
                if case .refused(let no) = error, failure.sent, ["unknown_command", "bad_field"].contains(no.error) {
                    throw ClientError.serviceTooOld
                }
                if failure.sent, request?.changes == true, !error.isEnd { throw ClientError.outcomeUnknown }
                throw error
            }
        }
    }

    private func attempt<Reply: Decodable & Sendable>(_ line: [UInt8]?, as type: Reply.Type) async
        -> Result<Reply, Failure>
    {
        let cancelled = Flag()
        return await withTaskCancellationHandler {
            await attempt(line, as: type, unless: cancelled)
        } onCancel: {
            cancelled.value.store(true, ordering: .sequentiallyConsistent)
        }
    }

    private final class Flag: Sendable { let value = Atomic(false) }

    private func attempt<Reply: Decodable & Sendable>(_ line: [UInt8]?, as type: Reply.Type, unless cancelled: Flag)
        async -> Result<Reply, Failure>
    {
        await withCheckedContinuation { continuation in
            queue.async { [self] in
                var sent = false
                do throws(ClientError) {
                    let connection = try Connection(path: path, serverUID: serverUID)
                    let version = try connection.exchange(Array(#"{"cmd":"version"}"#.utf8), timeout: timeout)
                    try DaemonClient.checkProtocol(version)
                    var reply = version
                    if let line {
                        if cancelled.value.load(ordering: .sequentiallyConsistent) {
                            continuation.resume(returning: .failure(Failure(error: nil, sent: false)))
                            return
                        }
                        sent = true
                        reply = try connection.exchange(line, timeout: timeout)
                    }
                    continuation.resume(returning: .success(try DaemonClient.read(reply, as: type)))
                } catch {
                    continuation.resume(returning: .failure(Failure(error: error, sent: sent)))
                }
            }
        }
    }

    /// Rule 4 of ADR-030. Only the number decides, never the product version.
    static func checkProtocol(_ reply: [UInt8]) throws(ClientError) {
        let number: Int
        do {
            number = try read(reply, as: ProtocolMember.self).protocol
        } catch .refused(let refusal) where refusal.error == "unknown_command" {
            throw .serviceTooOld
        }
        if number < protocols.lowerBound { throw .serviceTooOld }
        if number > protocols.upperBound { throw .appTooOld }
    }

    static func read<Reply: Decodable>(_ line: [UInt8], as type: Reply.Type) throws(ClientError) -> Reply {
        let data = Data(line)
        let decoder = JSONDecoder()
        guard let head = try? decoder.decode(OkMember.self, from: data) else { throw .unreadable }
        if head.ok {
            guard let reply = try? decoder.decode(type, from: data) else { throw .unreadable }
            return reply
        }
        guard let refusal = try? decoder.decode(Refusal.self, from: data) else { throw .unreadable }
        throw .refused(refusal)
    }
}

extension ClientError {
    /// The daemon said that it did nothing, or that what it did has ended. After `timeout` a step can still run
    /// (docs/REASONS.md), and `internal` does not say how far the daemon came. A new word can stand for a part
    /// of these two (rule 2 of ADR-030), so only the words that are known to be an end count.
    fileprivate var isEnd: Bool {
        guard case .refused(let refusal) = self else { return false }
        guard ["bad_json", "line_too_long", "denied", "not_implemented", "failed"].contains(refusal.error) else {
            return false
        }
        guard let status = refusal.status else { return true }
        return ["not_implemented", "invalid_argument", "wrong_state", "busy", "io_error", "denied", "over_limit"]
            .contains(status)
    }
}
