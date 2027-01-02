// SPDX-License-Identifier: GPL-2.0-or-later
// A daemon for the tests: a socket in a directory of its own, and one answer for each request line.
import Darwin
import Foundation

@testable import NtfsmacClient

final class FakeDaemon: @unchecked Sendable {
    enum Answer {
        case reply(String)
        /// These bytes as they are, in pieces of this size.
        case bytes([UInt8], piece: Int)
        case close
        /// Nothing, until the client closes.
        case silence
    }

    static let version = #"{"ok":true,"version":"1.2.3","protocol":1}"#

    let path: String
    private let directory: String
    private let listener: Int32
    private let lock = NSLock()
    private let ended = DispatchSemaphore(value: 0)
    private var lines: [[String]] = []
    private var stopping = false
    private let answer: @Sendable (_ line: String, _ connection: Int) -> Answer

    /// `answer` gets each line but `version`, and that one too when `all` is set.
    init(all: Bool = false, listenAfter: Duration? = nil,
         _ answer: @escaping @Sendable (_ line: String, _ connection: Int) -> Answer) {
        var template = Array("/tmp/ntfsmac-app.XXXXXX".utf8CString)
        directory = String(cString: mkdtemp(&template))
        path = directory + "/d.sock"
        self.answer = { line, connection in
            !all && line == #"{"cmd":"version"}"# ? .reply(FakeDaemon.version) : answer(line, connection)
        }
        listener = socket(AF_UNIX, SOCK_STREAM, 0)
        var address = sockaddr_un()
        address.sun_family = sa_family_t(AF_UNIX)
        withUnsafeMutableBytes(of: &address.sun_path) { $0.copyBytes(from: Array(path.utf8)) }
        let rc = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(listener, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        precondition(rc == 0, "bind")
        Thread.detachNewThread { [self] in
            if let listenAfter { usleep(UInt32(listenAfter.components.attoseconds / 1_000_000_000_000)) }
            listen(listener, 16)
            serve()
            ended.signal()
        }
    }

    /// The lines of each connection. After this the daemon is gone.
    func stop() -> [[String]] {
        lock.withLock { stopping = true }
        ended.wait()
        close(listener)
        unlink(path)
        rmdir(directory)
        return lines
    }

    private var stopped: Bool { lock.withLock { stopping } }

    /// How many connections there were until now.
    var connections: Int { lock.withLock { lines.count } }

    private func readable(_ fd: Int32, limit: Duration = .seconds(3600)) -> Bool {
        let end = ContinuousClock.now + limit
        while !stopped && ContinuousClock.now < end {
            var poller = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            if poll(&poller, 1, 20) > 0 { return true }
        }
        return false
    }

    private func serve() {
        while readable(listener) {
            let fd = accept(listener, nil, nil)
            guard fd >= 0 else { continue }
            var on: Int32 = 1
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
            // nor may a client that does not read stop them
            var limit = timeval(tv_sec: 3, tv_usec: 0)
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))
            lock.withLock { lines.append([]) }
            talk(fd)
            close(fd)
        }
    }

    private func talk(_ fd: Int32) {
        var buffer: [UInt8] = []
        // a client that leaks its connection must not stop the tests
        while readable(fd, limit: .seconds(3)) {
            var chunk = [UInt8](repeating: 0, count: 8192)
            let n = read(fd, &chunk, chunk.count)
            guard n > 0 else { return }
            buffer += chunk[..<n]
            while let end = buffer.firstIndex(of: 0x0A) {
                let line = String(decoding: buffer[..<end], as: UTF8.self)
                buffer.removeSubrange(...end)
                // a client sends the next request only after the reply
                if !buffer.isEmpty { lock.withLock { lines[lines.count - 1].append("TOO EARLY") } }
                // and has one connection at a time
                var waiting = pollfd(fd: listener, events: Int16(POLLIN), revents: 0)
                if poll(&waiting, 1, 0) > 0 { lock.withLock { lines[lines.count - 1].append("OVERLAP") } }
                let connection = lock.withLock {
                    lines[lines.count - 1].append(line)
                    return lines.count
                }
                switch answer(line, connection) {
                case .reply(let text): put(fd, Array((text + "\n").utf8), piece: .max)
                case .bytes(let bytes, let piece): put(fd, bytes, piece: piece)
                case .close: return
                case .silence: break
                }
            }
        }
        if !stopped { lock.withLock { lines[lines.count - 1].append("LEFT OPEN") } }
    }

    private func put(_ fd: Int32, _ bytes: [UInt8], piece: Int) {
        var rest = bytes[...]
        while !rest.isEmpty {
            let n = rest.prefix(piece).withUnsafeBytes { write(fd, $0.baseAddress, $0.count) }
            guard n > 0 else { return }
            rest = rest.dropFirst(n)
        }
    }
}
