// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
@testable import NtfsmacModel
import Testing

private let root = URL(filePath: #filePath).deletingLastPathComponent().appending(path: "../../..")
private func label(_ text: String) throws -> BuildLabel { try #require(BuildLabel(text)) }

@Test func orderOfTheBuilds() throws {
    let order = ["0.1.9", "0.2.0-dev.20270102.g58903828fdef", "0.2.0-dev.20270103.g000000000000", "0.2.0", "0.2.1-dev.20270101", "0.10.0", "1.0"]
    for (a, b) in zip(order, order.dropFirst()) { #expect(try label(a) < label(b) && !(label(b) < label(a))) }
    // no order between two previews of one day, and none is newer than itself
    #expect(try !(label("0.2.0-dev.20270102.g1111111") < label("0.2.0-dev.20270102.g2222222")))
    #expect(try label("1.0") == label("1.0.0") && label("1.0.0.0") == label("1.0"))
    for wrong in ["", "v1.0", "1", "0.2.0-repro.g58903828fdef", "0.2.0 ", "0.2.0-dev.x", "0.2.0/../..", "0.2.0$(id)"] { #expect(BuildLabel(wrong) == nil) }
    #expect(BuildLabel.installed(buildInfo: "package      ntfs-macos-0.2.0-dev.20270102.g58903828fdef\nversion      0.2.0\n")?.description == "0.2.0-dev.20270102.g58903828fdef")
    #expect(BuildLabel.installed(buildInfo: "version 0.2.0\n") == nil)
}

private func answer(_ releases: [(tag: String, assets: [String], draft: Bool)]) throws -> Data {
    try JSONSerialization.data(withJSONObject: releases.map { release in
        ["tag_name": release.tag, "draft": release.draft, "assets": release.assets.map { ["name": $0] }] as [String: Any]
    })
}

@Test func releaseToOffer() throws {
    func signed(_ label: String) -> [String] { ["ntfs-macos-\(label).pkg", "SHA256SUMS", "SHA256SUMS.sig", "setup.sh"] }
    let data = try answer([
        ("v0.3.0-dev.20270201", signed("0.3.0-dev.20270201.g111111111111"), false),
        ("v0.2.1", signed("0.2.1"), false),
        ("v0.9.0", ["ntfs-macos-0.9.0.pkg", "SHA256SUMS"], false), // not signed
        ("v0.8.0", signed("0.8.0"), true), // a draft
        ("v0.7.0/../x", signed("0.7.0"), false),
        ("v0.6.0", signed("0.6.0") + ["ntfs-macos-0.6.1.pkg"], false),
    ])
    let preview = try #require(try Release.newest(in: data, after: label("0.2.0-dev.20270102.g58903828fdef")))
    #expect(preview.package == "ntfs-macos-0.3.0-dev.20270201.g111111111111.pkg")
    #expect(preview.file("SHA256SUMS").absoluteString == "https://github.com/kurok/ntfs-macos/releases/download/v0.3.0-dev.20270201/SHA256SUMS")
    // a person with a release gets no preview
    #expect(try Release.newest(in: data, after: label("0.2.0"))?.label.description == "0.2.1")
    #expect(try Release.newest(in: data, after: label("0.2.1")) == nil)
    #expect(throws: (any Error).self) { try Release.newest(in: Data("{\"message\":\"x\"}".utf8), after: label("0.2.0")) }
}

/// The check agrees with ssh-keygen, which makes the signature of a release.
@Test func signatureOfARelease() throws {
    let signers = try String(contentsOf: root.appending(path: "packaging/release-signers"), encoding: .utf8)
    let lines = signers.split(separator: "\n").filter { !$0.hasPrefix("#") }
    #expect(lines == ["ntfs-macos-release namespaces=\"ntfs-macos-release\" ssh-ed25519 \(ReleaseSignature.key)"])

    let folder = FileManager.default.temporaryDirectory.appending(path: UUID().uuidString)
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: folder) }
    func keygen(_ arguments: String...) throws {
        let run = Process()
        run.executableURL = URL(filePath: "/usr/bin/ssh-keygen")
        run.arguments = arguments
        run.currentDirectoryURL = folder
        (run.standardInput, run.standardOutput, run.standardError) = (FileHandle.nullDevice, FileHandle.nullDevice, FileHandle.nullDevice)
        try run.run()
        run.waitUntilExit()
        try #require(run.terminationStatus == 0)
    }
    let message = Data("# release 0.3.0\nabc\n".utf8)
    func sign(_ options: String...) throws -> Data {
        try message.write(to: folder.appending(path: "m"))
        try? FileManager.default.removeItem(at: folder.appending(path: "m.sig"))
        let run = ["-Y", "sign", "-f", "key"] + options + ["m"]
        switch run.count {
        case 7: try keygen(run[0], run[1], run[2], run[3], run[4], run[5], run[6])
        default: try keygen(run[0], run[1], run[2], run[3], run[4], run[5], run[6], run[7], run[8])
        }
        return try Data(contentsOf: folder.appending(path: "m.sig"))
    }
    try keygen("-q", "-t", "ed25519", "-N", "", "-f", "key")
    let key = try String(contentsOf: folder.appending(path: "key.pub"), encoding: .utf8).split(separator: " ")[1]
    let good = try sign("-n", "ntfs-macos-release")
    #expect(ReleaseSignature.isGood(good, of: message, key: String(key)))
    #expect(try ReleaseSignature.isGood(sign("-n", "ntfs-macos-release", "-O", "hashalg=sha256"), of: message, key: String(key)))
    #expect(!ReleaseSignature.isGood(good, of: message)) // another key than the one of the project
    #expect(!ReleaseSignature.isGood(good, of: message + Data("\n".utf8), key: String(key)))
    #expect(try !ReleaseSignature.isGood(sign("-n", "file"), of: message, key: String(key)))
    // no change of one byte and no shorter file is good, and none ends the program
    let text = try #require(String(data: good, encoding: .utf8)).split(separator: "\n")
    let blob = try #require(Data(base64Encoded: text.dropFirst().dropLast().joined()))
    func armor(_ data: Data) -> Data { Data("\(text[0])\n\(data.base64EncodedString())\n\(text.last!)\n".utf8) }
    #expect(ReleaseSignature.isGood(armor(blob), of: message, key: String(key)))
    for index in blob.indices {
        var changed = blob
        changed[index] ^= 0x81
        #expect(!ReleaseSignature.isGood(armor(changed), of: message, key: String(key)), "byte \(index)")
        #expect(!ReleaseSignature.isGood(armor(blob.prefix(index)), of: message, key: String(key)))
    }
    #expect(!ReleaseSignature.isGood(armor(blob + Data([0])), of: message, key: String(key)))
    for wrong in ["", "x", "-----BEGIN SSH SIGNATURE-----\n-----END SSH SIGNATURE-----"] { #expect(!ReleaseSignature.isGood(Data(wrong.utf8), of: message)) }
}

@Test func checksumOfThePackage() throws {
    let release = Release(label: try label("0.3.0"), tag: "v0.3.0"), sum = String(repeating: "ab", count: 32)
    func find(_ text: String) -> String? { Update.checksum(in: Data(text.utf8), of: release) }
    #expect(find("# release 0.3.0\n\(sum)  ntfs-macos-0.3.0.pkg\n\(sum)  setup.sh\n") == sum)
    for wrong in [
        "# release 0.2.0\n\(sum)  ntfs-macos-0.3.0.pkg\n", // an older list under a new name
        "\(sum)  ntfs-macos-0.3.0.pkg\n", "# release 0.3.0\n# release 0.3.0\n\(sum)  ntfs-macos-0.3.0.pkg\n",
        "# release 0.3.0\n\(sum)  ntfs-macos-0.2.0.pkg\n", "# release 0.3.0\n\(sum)  ntfs-macos-0.3.0.pkg\n\(sum)  ntfs-macos-0.3.0.pkg\n",
        "# release 0.3.0\n\(sum.dropLast())  ntfs-macos-0.3.0.pkg\n", "# release 0.3.0\n\(sum)  x  ntfs-macos-0.3.0.pkg\n",
    ] { #expect(find(wrong) == nil, "\(wrong)") }
    #expect(Update.checksum(of: Data("abc".utf8)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
}

@Test func installationRunsOneLine() throws {
    let sum = String(repeating: "ab", count: 32)
    let line = try #require(Update.shellCommand(package: "/var/folders/a_b/T/x-1/ntfs-macos.pkg", checksum: sum))
    #expect(!line.contains("\"") && !line.contains("\\")) // it is put into a text of AppleScript
    for path in ["/a b", "/a'b", "/a;b", "/a$b", "a/b", "/a\nb", "/a\"b"] { #expect(Update.shellCommand(package: path, checksum: sum) == nil) }
    for wrong in ["", sum + "a", String(sum.dropLast()) + "G", String(sum.dropLast()) + " "] { #expect(Update.shellCommand(package: "/a", checksum: wrong) == nil) }

    // Run it with another checksum: it stops before the Installer and leaves nothing.
    let file = FileManager.default.temporaryDirectory.appending(path: UUID().uuidString)
    try Data("x".utf8).write(to: file)
    defer { try? FileManager.default.removeItem(at: file) }
    func copies() throws -> Int { try FileManager.default.contentsOfDirectory(atPath: "/private/tmp").filter { $0.hasPrefix("ntfs-macos-update.") }.count }
    let before = try copies(), pipe = Pipe(), run = Process()
    run.executableURL = URL(filePath: "/bin/sh")
    run.arguments = ["-c", try #require(Update.shellCommand(package: file.path, checksum: sum))]
    run.standardOutput = pipe
    try run.run()
    let output = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    #expect(output == "exit 3\n" && Update.end(output) == .changed)
    #expect(try copies() == before)
}

@Test func endOfTheInstallation() {
    #expect(Update.end("installer: The install was successful.\rexit 0") == .installed)
    for text in ["", "exit 1", "exit 0\rx"] { #expect(Update.end(text) == .failed) }
    let log = """
    2027-01-02 20:37:35+00 Mac package_script_service[677]: ./preinstall: ntfs-macos preinstall: macFUSE 5.5.0 found
    2027-01-02 20:37:35+00 Mac package_script_service[677]: ./preinstall: ntfs-macos preinstall: REFUSED: an NTFS volume is in use.
    2027-01-02 20:37:35+00 Mac package_script_service[677]: ./preinstall: ntfs-macos preinstall: REFUSED: an NTFS volume is in use.
    """
    #expect(Update.reasons(inLog: log) == ["an NTFS volume is in use."])
}
