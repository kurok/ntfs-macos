// SPDX-License-Identifier: GPL-2.0-or-later
// U-APP-01 and U-APP-02: the recorded replies that the daemon, ntfsmac and the app share (tests/replies).
import Foundation
import Testing

@testable import NtfsmacClient

let repository = URL(filePath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
    .deletingLastPathComponent().deletingLastPathComponent()

func recorded(_ name: String) throws -> [UInt8] {
    var bytes = Array(try Data(contentsOf: repository.appending(path: "tests/replies/\(name).json")))
    #expect(bytes.popLast() == 0x0A)
    return bytes
}

func names(_ directory: String) throws -> [String] {
    try FileManager.default.contentsOfDirectory(atPath: repository.appending(path: "tests/replies/\(directory)").path)
        .filter { $0.hasSuffix(".json") }.map { "\(directory)/\($0.dropLast(5))" }.sorted()
}

private func object(_ data: Data) throws -> NSMutableDictionary {
    try #require(try JSONSerialization.jsonObject(with: data, options: .mutableContainers) as? NSMutableDictionary)
}

/// What the client has read, written as JSON again: a member that it lost or changed is a difference.
private func reread(_ name: String) throws -> NSMutableDictionary {
    func encode<R: Codable>(_ type: R.Type) throws -> NSMutableDictionary {
        let out: NSMutableDictionary
        do throws(ClientError) {
            let reply = try DaemonClient.read(try! recorded(name), as: type)
            out = try! object(JSONEncoder().encode(reply))
            out["ok"] = true
        } catch {
            guard case .refused(let refusal) = error else { throw error }
            out = try object(JSONEncoder().encode(refusal))
            out["ok"] = false
        }
        return out
    }
    let file = String(name.split(separator: "/")[1])
    switch file.prefix(while: { $0 != "-" }) {
    case "version", "error": return try encode(ServiceVersion.self)
    case "list": return try encode(VolumeList.self)
    case "status": return try encode(VolumeStatus.self)
    case "mount": return try encode(MountReply.self)
    case "unmount": return try encode(UnmountReply.self)
    case "doctor": return try encode(DoctorReply.self)
    default: throw ClientError.unreadable
    }
}

@Test("U-APP-01: every reply of the daemon is read with each member", arguments: try names("daemon"))
func daemonReplies(name: String) throws {
    let want = try object(Data(recorded(name)))
    // not part of the contract (point d of ADR-030)
    want.removeObject(forKey: "restart_left_mounted")
    want.removeObject(forKey: "restart_reconcile_incomplete")
    #expect(try reread(name) == want)
}

@Test("U-APP-02: every reply of a newer daemon is read", arguments: try names("newer"))
func newerReplies(name: String) throws {
    let want = try object(Data(recorded(name)))
    let got = try reread(name)
    for (key, value) in got where key as? String != "volume" && key as? String != "volumes" {
        if let known = want[key] as? String { #expect(value as? String == known) }
    }
    #expect(got["ok"] as? Bool == want["ok"] as? Bool)
}

@Test("U-APP-02: unknown words are never success, writable or the end")
func newerWords() throws {
    let volumes = try DaemonClient.read(recorded("newer/list-words"), as: VolumeList.self).volumes
    #expect(volumes.map(\.phase) == [.working, .mounted])
    #expect(volumes.map(\.access) == [.none, .readWrite])
    #expect(volumes[0].reason == "too_cold")
    let status = try DaemonClient.read(recorded("newer/status-words"), as: VolumeStatus.self)
    #expect(status.probe?.state == "sleepy")
    #expect(status.probe?.reasonCodes == ["FLAG_DIRTY", "TOO_COLD"])
    #expect(status.journal?.marker == "half")
    let findings = try DaemonClient.read(recorded("newer/doctor-findings"), as: DoctorReply.self).findings
    #expect(findings.first { $0.code == 20 }?.cause == "no_network")
}

@Test("U-APP-03: a state is what ADR-030 promises", arguments: [
    ("Appeared", Volume.Phase.ready), ("Mounted", .mounted), ("Unmounting", .unmounting), ("Failed", .failed),
    ("Probing", .working), ("Deciding", .working), ("Mounting", .working), ("Gone", .working), ("mounted", .working),
    ("", .working),
])
func phases(state: String, phase: Volume.Phase) {
    #expect(Volume(bsd: "", label: "", state: state, access: .none, mountpoint: "", reason: "").phase == phase)
}

@Test("U-APP-03: a reply that breaks the contract is not read", arguments: [
    "", "{", "[]", "null", "{}", #"{"volumes":[]}"#, #"{"ok":1,"volumes":[]}"#, #"{"ok":"true","volumes":[]}"#,
    #"{"ok":true}"#, #"{"ok":true,"volumes":null}"#, #"{"ok":false}"#, #"{"ok":false,"volumes":[]}"#,
    #"{"ok":true,"volumes":[{"bsd":"disk4s1","label":"D","state":"Mounted","mountpoint":"","reason":""}]}"#,
    #"{"ok":true,"volumes":[{"bsd":"disk4s1","label":"D","state":"Mounted","mount":"rx","mountpoint":"","reason":""}]}"#,
    #"{"ok":true,"volumes":[]} x"#,
])
func brokenReplies(line: String) {
    #expect(throws: ClientError.unreadable) { try DaemonClient.read(Array(line.utf8), as: VolumeList.self) }
}

@Test("U-APP-03: a serial number that was not read is none")
func serials() throws {
    func serial(_ text: String?) throws -> String? {
        let volume = #"{"bsd":"disk4s1","label":"D","state":"Appeared","mount":"none","mountpoint":"","reason":""}"#
        let probe = text.map {
            #","probe":{"state":"clean","serial":"\#($0)","reason_codes":[],"logfile":"clean","hiberfile":"absent","#
                + #""volume_flags":[],"nonnfc_count":0,"nonnfc_paths":[]}"#
        }
        return try DaemonClient.read(Array(#"{"ok":true,"volume":\#(volume)\#(probe ?? "")}"#.utf8), as: VolumeStatus.self)
            .serial
    }
    #expect(try serial("0x123456789ABCDEF0") == "0x123456789ABCDEF0")
    #expect(try serial("0x0000000000000000") == nil)
    #expect(try serial("") == nil)
    #expect(try serial(nil) == nil)
}

@Test("U-APP-04: only the number of the protocol decides", arguments: [
    (#"{"ok":true,"version":"9.9","protocol":1,"new":[]}"#, nil),
    (#"{"ok":true,"protocol":1}"#, nil),
    (#"{"ok":true,"version":"1.2.3","protocol":0}"#, ClientError.serviceTooOld),
    (#"{"ok":true,"version":"1.2.3","protocol":2}"#, .appTooOld),
    (#"{"ok":false,"error":"unknown_command"}"#, .serviceTooOld),
    (#"{"ok":false,"error":"denied","reason":"peer_not_allowed"}"#,
     .refused(Refusal(error: "denied", reason: "peer_not_allowed", status: nil, busyPID: nil, volume: nil))),
    (#"{"ok":true,"version":"1.2.3"}"#, .unreadable),
    (#"{"ok":true,"version":"1.2.3","protocol":"1"}"#, .unreadable),
    (#"{"ok":true,"version":"1.2.3","protocol":true}"#, .unreadable),
    (#"{"ok":true,"version":"1.2.3","protocol":1.5}"#, .unreadable),
    ("hello", .unreadable),
] as [(String, ClientError?)])
func protocolNumbers(line: String, want: ClientError?) {
    var got: ClientError?
    do { try DaemonClient.checkProtocol(Array(line.utf8)) } catch { got = error }
    #expect(got == want)
}
