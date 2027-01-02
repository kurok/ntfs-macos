// SPDX-License-Identifier: GPL-2.0-or-later
// U-APP-05 to U-APP-09: the client against a fake daemon on a real socket.
import Darwin
import Foundation
import Testing

@testable import NtfsmacClient

private let ask = #"{"cmd":"version"}"#
private let list = #"{"cmd":"list"}"#

private func client(_ path: String, uid: uid_t? = getuid(), timeout: Duration = .seconds(10),
                    pauses: [Duration] = [.milliseconds(10), .milliseconds(10)]) -> DaemonClient {
    DaemonClient(path: path, serverUID: uid, timeout: timeout, pauses: pauses)
}

private func shown(serial: String? = "0x123456789ABCDEF0", label: String = "Disk") throws -> VolumeStatus {
    let volume = Volume(bsd: "disk4s1", label: label, state: "Appeared", access: .none, mountpoint: "", reason: "")
    let probe = serial.map {
        Probe(state: "clean", serial: $0, reasonCodes: [], logfile: "clean", hiberfile: "absent", volumeFlags: [],
              nonNFCCount: 0, nonNFCPaths: [])
    }
    return VolumeStatus(volume: volume, probe: probe, journal: nil)
}

private func file(_ name: String) throws -> String { String(decoding: try recorded("daemon/\(name)"), as: UTF8.self) }

/// The error that `body` ends with.
private func failure<R>(_ body: () async throws -> R) async -> ClientError? {
    do {
        _ = try await body()
        return nil
    } catch {
        return error as? ClientError
    }
}

@Test("U-APP-05: the requests are those that the daemon's parser accepts (tests/requests/app.txt)", .timeLimit(.minutes(1)))
func requests() async throws {
    let (empty, volume) = (try file("list-empty"), try file("status-volume"))
    let (ok, mounted, unmounting) = (try file("doctor-ok"), try file("mount-mounted-rw"), try file("unmount-unmounting"))
    let daemon = FakeDaemon { line, _ in
        if line == list { return .reply(empty) }
        if line.contains("status") { return .reply(volume) }
        if line.contains("doctor") { return .reply(ok) }
        return .reply(line.contains("unmount") ? unmounting : mounted)
    }
    let client = client(daemon.path)
    #expect(try await client.version().version == "1.2.3")
    #expect(try await client.list().volumes.isEmpty)
    let row = try DaemonClient.read(Array(volume.utf8), as: VolumeStatus.self).volume
    #expect(try await client.status(of: row).volume == row)
    #expect(try await client.doctor().isEmpty == false)
    guard case .mounted(let result?) = try await client.mount(shown()) else { Issue.record("not mounted"); return }
    #expect(result.access == .readWrite)
    _ = try await client.mount(shown(), mode: .readOnly)
    _ = try await client.mount(shown(serial: nil))
    #expect(try await client.unmount(shown()) == "unmounting")
    _ = try await client.unmount(shown(), force: true)
    _ = try await client.unmount(shown(serial: nil))
    let lines = daemon.stop()
    // each request on a connection of its own, after the version
    #expect(lines.allSatisfy { $0.first == ask && $0.count <= 2 })
    let text = try String(contentsOf: repository.appending(path: "tests/requests/app.txt"), encoding: .utf8)
    #expect([ask] + lines.dropFirst().map { $0[1] } == text.split(separator: "\n").map(String.init))
}

@Test("U-APP-05: nothing is sent without what the request needs", .timeLimit(.minutes(1)))
func notSent() async throws {
    let daemon = FakeDaemon(all: true) { _, _ in .close }
    let client = client(daemon.path)
    #expect(await failure { try await client.unmount(shown(serial: nil), force: true) } == .serialNotKnown)
    #expect(await failure { try await client.unmount(shown(serial: "0x0000000000000000"), force: true) } == .serialNotKnown)
    let long = Volume(bsd: String(repeating: "d", count: 5000), label: "", state: "", access: .none, mountpoint: "", reason: "")
    #expect(await failure { try await client.status(of: long) } == .invalidRequest)
    #expect(daemon.stop().isEmpty)
}

@Test("U-APP-05: a name that another volume has now", .timeLimit(.minutes(1)))
func anotherVolume() async throws {
    let reply = try file("status-volume")
    let daemon = FakeDaemon { _, _ in .reply(reply) }
    let client = client(daemon.path)
    let row = try DaemonClient.read(Array(reply.utf8), as: VolumeStatus.self).volume
    let old = Volume(bsd: row.bsd, label: "Other", state: row.state, access: .none, mountpoint: "", reason: "")
    #expect(await failure { try await client.status(of: old) } == .viewOutdated)
    _ = daemon.stop()
}

@Test("U-APP-06: nothing after the version when the numbers differ", .timeLimit(.minutes(1)), arguments: [
    (#"{"ok":true,"version":"1.2.3","protocol":2}"#, ClientError.appTooOld),
    (#"{"ok":true,"version":"1.2.3","protocol":0}"#, .serviceTooOld),
    (#"{"ok":false,"error":"unknown_command"}"#, .serviceTooOld),
    ("no JSON", .unreadable),
])
func otherNumber(reply: String, want: ClientError) async throws {
    let daemon = FakeDaemon(all: true) { _, _ in .reply(reply) }
    let client = client(daemon.path)
    #expect(await failure { try await client.list() } == want)
    #expect(await failure { try await client.mount(shown()) } == want)
    #expect(daemon.stop() == [[ask], [ask]])
}

@Test("U-APP-06: a request that the daemon does not know needs a newer service", .timeLimit(.minutes(1)), arguments: ["bad_field", "unknown_command"])
func olderDaemon(word: String) async throws {
    let daemon = FakeDaemon { _, _ in .reply(#"{"ok":false,"error":"\#(word)"}"#) }
    let client = client(daemon.path)
    #expect(await failure { try await client.unmount(shown(), force: true) } == .serviceTooOld)
    // not sent again without the serial number
    #expect(daemon.stop().count == 1)
}

@Test("U-APP-06: a process that is not the daemon gets no byte", .timeLimit(.minutes(1)))
func wrongOwner() async throws {
    let daemon = FakeDaemon(all: true) { _, _ in .reply(FakeDaemon.version) }
    for _ in 0..<2 {
        #expect(await failure { try await client(daemon.path, uid: getuid() + 1).version() } == .notTheService)
    }
    // the fake daemon takes the second connection only when the first one is closed, or has waited for 3 seconds
    while daemon.connections < 2 { try await Task.sleep(for: .milliseconds(10)) }
    let lines = daemon.stop()
    #expect(lines.allSatisfy { $0.isEmpty })
}

@Test("U-APP-07: no daemon, a socket left by a crash, a path that is too long", .timeLimit(.minutes(1)))
func noDaemon() async throws {
    #expect(await failure { try await client("/tmp/ntfsmac-app-none.sock").list() } == .notRunning)
    #expect(await failure { try await client("/tmp/" + String(repeating: "x", count: 200)).list() } == .invalidRequest)
    // the daemon listens only later: a refused connect is tried again for two seconds
    let late = FakeDaemon(listenAfter: .milliseconds(400)) { _, _ in .reply(#"{"ok":true,"volumes":[]}"#) }
    #expect(try await client(late.path).list().volumes.isEmpty)
    _ = late.stop()
}

@Test("U-APP-07: a socket that nobody serves", .timeLimit(.minutes(1)))
func leftSocket() async throws {
    let directory = "/tmp/ntfsmac-app-left.\(getpid())"
    mkdir(directory, 0o700)
    let path = directory + "/d.sock"
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    var address = sockaddr_un()
    address.sun_family = sa_family_t(AF_UNIX)
    withUnsafeMutableBytes(of: &address.sun_path) { $0.copyBytes(from: Array(path.utf8)) }
    withUnsafePointer(to: &address) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            #expect(bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) == 0)
        }
    }
    close(fd)
    #expect(await failure { try await client(path).list() } == .busyOrNotRunning)
    unlink(path)
    rmdir(directory)
}

@Test("U-APP-08: a close without a reply: what is tried again and what is not", .timeLimit(.minutes(1)))
func closed() async throws {
    // before the request: nothing ran, also for a mount
    let busy = FakeDaemon(all: true) { _, connection in connection < 3 ? .close : .reply(FakeDaemon.version) }
    #expect(try await client(busy.path).version().protocol == 1)
    #expect(busy.stop().count == 3)
    let gone = FakeDaemon(all: true) { _, _ in .close }
    #expect(await failure { try await client(gone.path).mount(shown()) } == .closed)
    #expect(gone.stop() == [[ask], [ask], [ask]])
    // after the request
    let daemon = FakeDaemon { _, _ in .close }
    let client = client(daemon.path)
    #expect(await failure { try await client.list() } == .closed)
    #expect(await failure { try await client.doctor() } == .closed)
    #expect(await failure { try await client.mount(shown()) } == .outcomeUnknown)
    #expect(await failure { try await client.unmount(shown()) } == .outcomeUnknown)
    let commands = ["list", "list", "list", "doctor", "mount", "unmount"]
    let lines = daemon.stop()
    #expect(lines.count == commands.count)
    for (connection, command) in zip(lines, commands) {
        #expect(connection.count == 2 && connection[1].contains(#""cmd":"\#(command)""#))
    }
}

@Test("U-APP-08: no answer in time, and an answer that cannot be read", .timeLimit(.minutes(1)))
func lateOrBroken() async throws {
    let silent = FakeDaemon { _, _ in .silence }
    let quick = client(silent.path, timeout: .seconds(1))
    #expect(await failure { try await quick.list() } == .timedOut)
    #expect(await failure { try await quick.unmount(shown()) } == .outcomeUnknown)
    #expect(silent.stop().count == 2)
    let broken = FakeDaemon { _, _ in .reply("{") }
    #expect(await failure { try await client(broken.path).list() } == .unreadable)
    #expect(await failure { try await client(broken.path).mount(shown()) } == .outcomeUnknown)
    #expect(broken.stop().count == 2)
    let endless = FakeDaemon { _, _ in .bytes([UInt8](repeating: 0x20, count: 200_000), piece: .max) }
    #expect(await failure { try await client(endless.path).list() } == .unreadable)
    _ = endless.stop()
    // bytes after the reply to `version` could be taken for the reply to the request
    let extra = FakeDaemon(all: true) { _, _ in .reply(FakeDaemon.version + "\n" + #"{"ok":true,"volumes":[]}"#) }
    #expect(await failure { try await client(extra.path).list() } == .unreadable)
    #expect(extra.stop() == [[ask]])
}

@Test("U-APP-08: a refusal is an answer", .timeLimit(.minutes(1)))
func refusals() async throws {
    let replies = [try file("unmount-failed-busy"), try file("unmount-failed-disk_changed"), try file("mount-failed-volume")]
    let daemon = FakeDaemon { _, connection in .reply(replies[connection - 1]) }
    let client = client(daemon.path)
    guard case .refused(let busy)? = await failure({ try await client.unmount(shown()) }) else { Issue.record("busy"); return }
    #expect(busy.status == "busy" && busy.busyPID == 4711 && !busy.diskChanged)
    guard case .refused(let other)? = await failure({ try await client.unmount(shown()) }) else { Issue.record("changed"); return }
    #expect(other.diskChanged)
    guard case .refused(let failed)? = await failure({ try await client.mount(shown()) }) else { Issue.record("failed"); return }
    #expect(failed.reason == "macfuse" && failed.volume?.phase == .failed)
    #expect(daemon.stop().count == 3)
}

@Test("U-APP-08: started, and a result of a newer daemon, are not the end", .timeLimit(.minutes(1)))
func notTheEnd() async throws {
    let replies = [try file("mount-started-earlier_failed"), String(decoding: try recorded("newer/mount-result"), as: UTF8.self)]
    let daemon = FakeDaemon { _, connection in .reply(replies[connection - 1]) }
    let client = client(daemon.path)
    for word in ["started", "queued"] {
        guard case .running(word, _?) = try await client.mount(shown()) else { Issue.record("\(word)"); return }
    }
    _ = daemon.stop()
}

@Test("U-APP-09: a long reply in small pieces, and many requests at once", .timeLimit(.minutes(1)))
func sizes() async throws {
    let volume = #"{"bsd":"disk4s1","label":"Café 日 😀","state":"Mounted","mount":"ro","mountpoint":"/Volumes/D","reason":""}"#
    let many = Array(repeating: volume, count: 540).joined(separator: ",")
    let reply = Array((#"{"ok":true,"volumes":["# + many + "]}\n").utf8)
    #expect(reply.count > 60_000 && reply.count <= 65_536)
    let daemon = FakeDaemon { _, _ in .bytes(reply, piece: 1000) }
    let client = client(daemon.path)
    try await withThrowingTaskGroup(of: Int.self) { group in
        for _ in 0..<20 { group.addTask { try await client.list().volumes.count } }
        for try await count in group { #expect(count == 540) }
    }
    let lines = daemon.stop()
    #expect(lines == Array(repeating: [ask, list], count: 20))
}

@Test("U-APP-09: a cancelled request is not tried again", .timeLimit(.minutes(1)))
func cancelled() async throws {
    let daemon = FakeDaemon { _, _ in .close }
    let client = client(daemon.path, pauses: [.seconds(30)])
    let task = Task { try await client.list() }
    while daemon.connections == 0 { try await Task.sleep(for: .milliseconds(10)) }
    try await Task.sleep(for: .milliseconds(200))
    task.cancel()
    await #expect(throws: CancellationError.self) { try await task.value }
    #expect(daemon.stop().count == 1)
}

@Test("U-APP-09: a request that is cancelled while it waits for its turn is not sent", .timeLimit(.minutes(1)))
func cancelledInTurn() async throws {
    let doctor = try file("doctor-ok")
    let go = DispatchSemaphore(value: 0)
    let daemon = FakeDaemon { line, _ in
        if line.contains("doctor") { go.wait() }
        return .reply(line.contains("doctor") ? doctor : #"{"ok":true,"result":"unmounting"}"#)
    }
    let client = client(daemon.path)
    let first = Task { try await client.doctor() }
    while daemon.connections == 0 { try await Task.sleep(for: .milliseconds(10)) }
    let second = Task { try await client.unmount(shown(), force: true) }
    try await Task.sleep(for: .milliseconds(100))
    second.cancel()
    go.signal()
    await #expect(throws: CancellationError.self) { try await second.value }
    _ = try await first.value
    #expect(daemon.stop() == [[ask, #"{"cmd":"doctor"}"#]])
}

@Test("U-APP-09: a request that is cancelled while the version is asked is not sent", .timeLimit(.minutes(1)))
func cancelledAfterVersion() async throws {
    let go = DispatchSemaphore(value: 0)
    let daemon = FakeDaemon(all: true) { _, _ in
        go.wait()
        return .reply(FakeDaemon.version)
    }
    let client = client(daemon.path)
    let task = Task { try await client.unmount(shown(), force: true) }
    while daemon.connections == 0 { try await Task.sleep(for: .milliseconds(10)) }
    task.cancel()
    go.signal()
    await #expect(throws: CancellationError.self) { try await task.value }
    #expect(daemon.stop() == [[ask]])
}

@Test("U-APP-09: a later request waits for the tries of an earlier one", .timeLimit(.minutes(1)))
func order() async throws {
    let daemon = FakeDaemon(all: true) { line, connection in
        if connection == 1 { return .close }
        if line == ask { return .reply(FakeDaemon.version) }
        return .reply(#"{"ok":true,"result":"started"}"#)
    }
    let client = client(daemon.path, pauses: [.milliseconds(600)])
    let mount = Task { try await client.mount(shown()) }
    while daemon.connections == 0 { try await Task.sleep(for: .milliseconds(10)) }
    _ = try await client.unmount(shown())
    _ = try await mount.value
    let lines = daemon.stop()
    #expect(lines.count == 3)
    #expect(lines[1].last?.contains(#""cmd":"mount""#) == true)
    #expect(lines[2].last?.contains(#""cmd":"unmount""#) == true)
}

@Test("U-APP-08: a step that did not end in its time can still run", .timeLimit(.minutes(1)), arguments: [
    #"{"ok":false,"error":"failed","status":"timeout"}"#, #"{"ok":false,"error":"internal"}"#,
    #"{"ok":false,"error":"failed","status":"stalled"}"#, #"{"ok":false,"error":"overloaded"}"#,
])
func stillRunning(reply: String) async throws {
    let daemon = FakeDaemon { _, _ in .reply(reply) }
    let client = client(daemon.path)
    #expect(await failure { try await client.unmount(shown()) } == .outcomeUnknown)
    #expect(await failure { try await client.mount(shown()) } == .outcomeUnknown)
    guard case .refused? = await failure({ try await client.list() }) else { Issue.record("list"); return }
    #expect(daemon.stop().count == 3)
}

@Test("U-APP-06: the client of the app asks the installed daemon, and only root may answer", .timeLimit(.minutes(1)))
func installed() {
    let client = DaemonClient()
    #expect(client.path == "/var/run/ntfs-macos/ntfsmacd.sock")
    #expect(client.serverUID == 0)
    // rule 6 of ADR-030: a client waits at least 20 seconds
    #expect(client.timeout >= .seconds(20))
}

@Test("U-APP-09: two requests of one view at the same moment keep their order", .timeLimit(.minutes(1)))
@MainActor func sameMoment() async throws {
    let daemon = FakeDaemon { _, _ in .reply(#"{"ok":true,"result":"started"}"#) }
    let client = client(daemon.path)
    let view = try shown()
    var tasks: [Task<Void, any Error>] = []
    for _ in 0..<30 {
        tasks.append(Task { _ = try await client.mount(view) })
        tasks.append(Task { _ = try await client.unmount(view) })
    }
    for task in tasks { try await task.value }
    let words = daemon.stop().map { $0.last?.contains("unmount") == true ? "unmount" : "mount" }
    #expect(words == Array(repeating: ["mount", "unmount"], count: 30).flatMap(\.self))
}
