// SPDX-License-Identifier: GPL-2.0-or-later
import CryptoKit
import Foundation

/// The label of a build (scripts/lib/label.sh): "0.3.0" for a release, "0.3.0-dev.20270102.g58903828fdef" for a preview.
public struct BuildLabel: Comparable, CustomStringConvertible, Sendable {
    public let description: String
    let version: [Int]
    /// The day of a preview; nil for a release, which comes after all previews of its version.
    let day: Int?

    public var isPreview: Bool { day != nil }
    /// Without the commit.
    public var short: String { version.map(String.init).joined(separator: ".") + (day.map { " (preview \($0))" } ?? "") }

    public init?(_ text: String) {
        guard let match = text.wholeMatch(of: /([0-9]{1,6}(?:\.[0-9]{1,6}){1,3})(?:-dev\.([0-9]{8})(?:\.g[0-9a-f]{7,40})?)?(?:\.dirty)?/) else { return nil }
        description = text
        var version = match.1.split(separator: ".").compactMap { Int($0) }
        while version.count > 3, version.last == 0 { version.removeLast() }
        while version.count < 3 { version.append(0) }
        self.version = version
        day = match.2.flatMap { Int($0) }
    }

    public static func < (a: Self, b: Self) -> Bool {
        if a.version != b.version { return a.version.lexicographicallyPrecedes(b.version) }
        return (a.day ?? .max) < (b.day ?? .max)
    }

    /// The same commit is not asked for: two previews of one day cannot be put in an order.
    public static func == (a: Self, b: Self) -> Bool { a.version == b.version && a.day == b.day }

    /// The installed build, from the file BUILD-INFO of the package.
    public static func installed(buildInfo: String) -> BuildLabel? {
        buildInfo.split(separator: "\n").first { $0.hasPrefix("package ") }?
            .split(separator: " ").last.flatMap { $0.hasPrefix("ntfs-macos-") ? BuildLabel(String($0.dropFirst(11))) : nil }
    }
}

/// A release on GitHub that the app can check and install. Only names come from GitHub's answer, never an address.
public struct Release: Equatable, Sendable {
    public static let project = "https://github.com/kurok/ntfs-macos"
    public static let list = URL(string: "https://api.github.com/repos/kurok/ntfs-macos/releases?per_page=30")!

    public let label: BuildLabel
    let tag: String

    public var package: String { "ntfs-macos-\(label).pkg" }
    public var page: URL { URL(string: "\(Self.project)/releases/tag/\(tag)")! }
    public func file(_ name: String) -> URL { URL(string: "\(Self.project)/releases/download/\(tag)/\(name)")! }

    /// The newest one after the installed build. A preview is offered only to a person who has a preview. A release
    /// without a signature is left out, because the app would not install it.
    public static func newest(in answer: Data, after installed: BuildLabel) throws -> Release? {
        struct Entry: Decodable {
            struct Asset: Decodable { let name: String }
            let tag_name: String
            let draft: Bool
            let assets: [Asset]
        }
        return try JSONDecoder().decode([Entry].self, from: answer).compactMap { entry -> Release? in
            let names = Set(entry.assets.map(\.name))
            guard !entry.draft, entry.tag_name.wholeMatch(of: /v[0-9A-Za-z.\-]{1,80}/) != nil,
                  names.isSuperset(of: ["SHA256SUMS", "SHA256SUMS.sig"]) else { return nil }
            let labels = names.compactMap { name in
                name.hasPrefix("ntfs-macos-") && name.hasSuffix(".pkg") ? BuildLabel(String(name.dropFirst(11).dropLast(4))) : nil
            }
            guard labels.count == 1, let label = labels.first, label > installed, installed.isPreview || !label.isPreview else { return nil }
            return Release(label: label, tag: entry.tag_name)
        }.max { $0.label < $1.label }
    }
}

/// The signature of SHA256SUMS, made with `ssh-keygen -Y sign` (scripts/sign-release.sh), checked in memory, so that no
/// other program can exchange a file between the check and the use.
public enum ReleaseSignature {
    /// The line in packaging/release-signers; a test compares them.
    public static let key = "AAAAC3NzaC1lZDI1NTE5AAAAIDWllKXvwGJEmma4INgOJLSEaNf6CvWfGre7ajhV1mbf"
    static let namespace = "ntfs-macos-release"

    /// The format is PROTOCOL.sshsig of OpenSSH.
    public static func isGood(_ signature: Data, of message: Data, key: String = key) -> Bool {
        guard let text = String(data: signature, encoding: .utf8) else { return false }
        var lines = text.split(whereSeparator: \.isNewline)
        guard lines.count > 2, lines.removeFirst() == "-----BEGIN SSH SIGNATURE-----", lines.removeLast() == "-----END SSH SIGNATURE-----",
              let blob = Data(base64Encoded: lines.joined()), let wanted = Data(base64Encoded: key) else { return false }
        var reader = Reader(rest: blob)
        guard reader.take(6) == Data("SSHSIG".utf8), reader.take(4) == Data([0, 0, 0, 1]),
              reader.field() == wanted, reader.field() == Data(namespace.utf8), let reserved = reader.field(), reserved.isEmpty,
              let algorithm = reader.field(), var signed = reader.field().map(Reader.init), reader.rest.isEmpty,
              signed.field() == Data("ssh-ed25519".utf8), let raw = signed.field(), signed.rest.isEmpty else { return false }
        let hash: Data
        switch algorithm {
        case Data("sha512".utf8): hash = Data(SHA512.hash(data: message))
        case Data("sha256".utf8): hash = Data(SHA256.hash(data: message))
        default: return false
        }
        var public_ = Reader(rest: wanted)
        guard public_.field() == Data("ssh-ed25519".utf8), let point = public_.field(),
              let verifier = try? Curve25519.Signing.PublicKey(rawRepresentation: point) else { return false }
        let content = [Data(namespace.utf8), Data(), algorithm, hash].reduce(into: Data("SSHSIG".utf8)) { all, part in
            withUnsafeBytes(of: UInt32(part.count).bigEndian) { all.append(contentsOf: $0) }
            all.append(part)
        }
        return verifier.isValidSignature(raw, for: content)
    }

    private struct Reader {
        var rest: Data
        mutating func take(_ count: Int) -> Data? {
            guard count <= rest.count else { return nil }
            defer { rest = Data(rest.dropFirst(count)) }
            return Data(rest.prefix(count))
        }
        mutating func field() -> Data? { take(4).flatMap { take($0.reduce(0) { $0 << 8 | Int($1) }) } }
    }
}

public enum Update {
    /// The checksum that the signed list has for the package, if the list is the one of this release. An older signed
    /// release under a new name has another label in its first line.
    public static func checksum(in sums: Data, of release: Release) -> String? {
        guard let text = String(data: sums, encoding: .utf8) else { return nil }
        let lines = text.split(separator: "\n", omittingEmptySubsequences: false)
        guard lines.first == "# release \(release.label)", lines.filter({ $0.hasPrefix("#") }).count == 1 else { return nil }
        let found = lines.filter { $0.hasSuffix("  \(release.package)") }
        guard found.count == 1, let sum = found.first?.prefix(64), isChecksum(String(sum)),
              found[0] == "\(sum)  \(release.package)" else { return nil }
        return String(sum)
    }

    public static func checksum(of data: Data) -> String { SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined() }

    static func isChecksum(_ text: String) -> Bool { text.wholeMatch(of: /[0-9a-f]{64}/) != nil }

    /// The line that root runs. Root copies the package to a folder of its own and compares the checksum there, as
    /// packaging/setup.sh does. Nil when the path or the checksum has a character that a shell could read.
    public static func shellCommand(package path: String, checksum: String) -> String? {
        guard isChecksum(checksum), path.wholeMatch(of: /\/[A-Za-z0-9\/_+.\-]+/) != nil else { return nil }
        let copy = "$d/ntfs-macos.pkg"
        return "/usr/bin/env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin /bin/sh -c '"
            + "umask 022; d=$(mktemp -d /private/tmp/ntfs-macos-update.XXXXXX) || exit 1; r=3; "
            + "if cp \(path) \(copy) && [ x$(shasum -a 256 <\(copy) | cut -c1-64) = x\(checksum) ]; "
            + "then installer -pkg \(copy) -target /; r=$?; fi; rm -rf $d; exit $r' 2>&1; echo exit $?"
    }

    public enum End: Equatable, Sendable { case installed, changed, failed }

    public static func end(_ output: String) -> End {
        switch output.split(whereSeparator: \.isNewline).last {
        case "exit 0": .installed
        case "exit 3": .changed
        default: .failed
        }
    }

    /// Why our package refused, from the lines that its scripts wrote into /var/log/install.log.
    public static func reasons(inLog text: String) -> [String] {
        var reasons: [String] = []
        for line in text.split(whereSeparator: \.isNewline) {
            for mark in ["ntfs-macos preinstall: REFUSED: ", "ntfs-macos postinstall: FAILED: "] {
                if let range = line.range(of: mark) {
                    let reason = String(line[range.upperBound...])
                    if !reasons.contains(reason) { reasons.append(reason) }
                }
            }
        }
        return reasons
    }
}
