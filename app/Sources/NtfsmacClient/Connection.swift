// SPDX-License-Identifier: GPL-2.0-or-later
// One connection to the daemon's socket. It blocks, so it runs on the queue of DaemonClient only.
import Darwin

enum Limits {
    static let socketPath = "/var/run/ntfs-macos/ntfsmacd.sock"
    static let requestMax = 4096
    static let replyMax = 65536
    /// Rule 6 of ADR-030: after the connect an exchange ends in less than 20 seconds.
    static let exchange: Duration = .seconds(20)
    /// A full queue of a live daemon refuses a connect at once, as a socket left by a crash does.
    static let connectRetry: Duration = .seconds(2)
    static let connectStep: Duration = .milliseconds(100)
}

final class Connection {
    private let fd: Int32
    private var buffer: [UInt8] = []

    /// `serverUID` nil: any process may answer (tests only).
    init(path: String, serverUID: uid_t?) throws(ClientError) {
        fd = try Connection.connect(path)
        guard let serverUID else { return }
        // Before the first byte is sent, so that a socket of someone else gets nothing.
        var cred = xucred()
        var length = socklen_t(MemoryLayout<xucred>.size)
        let rc = getsockopt(fd, SOL_LOCAL, LOCAL_PEERCRED, &cred, &length)
        if rc != 0 || cred.cr_version != XUCRED_VERSION || cred.cr_uid != serverUID {
            throw .notTheService
        }
    }

    deinit { close(fd) }

    /// Sends one line and returns the reply line without its end.
    func exchange(_ line: [UInt8], timeout: Duration = Limits.exchange) throws(ClientError) -> [UInt8] {
        // Bytes that belong to no request: what follows could be the reply to an earlier one.
        guard buffer.isEmpty else { throw .unreadable }
        let end = ContinuousClock.now + timeout
        try send(line + [0x0A], until: end)
        var searched = 0
        while true {
            if let newline = buffer[searched...].firstIndex(of: 0x0A) {
                let reply = Array(buffer[..<newline])
                buffer.removeSubrange(...newline)
                return reply
            }
            searched = buffer.count
            guard buffer.count < Limits.replyMax else { throw .unreadable }
            try wait(POLLIN, until: end)
            var chunk = [UInt8](repeating: 0, count: Limits.replyMax - buffer.count)
            let n = recv(fd, &chunk, chunk.count, 0)
            if n > 0 {
                buffer += chunk[..<n]
            } else if n == 0 || errno == ECONNRESET {
                throw .closed
            } else if errno != EINTR && errno != EAGAIN {
                throw .system(errno)
            }
        }
    }

    private func send(_ bytes: [UInt8], until end: ContinuousClock.Instant) throws(ClientError) {
        var rest = bytes[...]
        while !rest.isEmpty {
            let n = rest.withUnsafeBytes { Darwin.send(fd, $0.baseAddress, $0.count, 0) }
            if n >= 0 {
                rest = rest.dropFirst(n)
            } else if errno == EPIPE || errno == ECONNRESET {
                return  // the daemon closed early: it may have said why, and the reader sees the end
            } else if errno == EAGAIN {
                try wait(POLLOUT, until: end)
            } else if errno != EINTR {
                throw .system(errno)
            }
        }
    }

    private func wait(_ events: Int32, until end: ContinuousClock.Instant) throws(ClientError) {
        while true {
            // At the end still one look: the answer can be there already, for example after the Mac slept.
            let left = max(end - ContinuousClock.now, .zero)
            var poller = pollfd(fd: fd, events: Int16(events), revents: 0)
            let ms = left.components.seconds * 1000 + left.components.attoseconds / 1_000_000_000_000_000 + (left > .zero ? 1 : 0)
            let n = poll(&poller, 1, Int32(min(ms, 60_000)))
            if n > 0 { return }
            if n == 0 && left == .zero { throw .timedOut }
            if n < 0 && errno != EINTR { throw .system(errno) }
        }
    }

    private static func connect(_ path: String) throws(ClientError) -> Int32 {
        var address = sockaddr_un()
        address.sun_family = sa_family_t(AF_UNIX)
        address.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
        let bytes = Array(path.utf8)
        guard bytes.count < MemoryLayout.size(ofValue: address.sun_path), !bytes.contains(0) else {
            throw .invalidRequest
        }
        withUnsafeMutableBytes(of: &address.sun_path) { $0.copyBytes(from: bytes) }
        let end = ContinuousClock.now + Limits.connectRetry
        while true {
            let fd = socket(AF_UNIX, SOCK_STREAM, 0)
            guard fd >= 0 else { throw .system(errno) }
            _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
            var on: Int32 = 1
            _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
            _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
            let rc = withUnsafePointer(to: &address) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
                }
            }
            if rc == 0 { return fd }
            let error = errno
            close(fd)
            switch error {
            case EINTR: continue
            case ENOENT: throw .notRunning
            case EACCES, EPERM: throw .noPermission
            case ECONNREFUSED, EAGAIN:
                guard ContinuousClock.now + Limits.connectStep < end else { throw .busyOrNotRunning }
                _ = poll(nil, 0, 100)
            default: throw .system(error)
            }
        }
    }
}
