// SPDX-License-Identifier: GPL-2.0-or-later
// U-APP-MOD-01..04 (T-M7-187): what the windows show, without a window and without a service.
import Foundation
import NtfsmacClient
import Testing
@testable import NtfsmacModel

private func volume(_ bsd: String = "disk4s1", _ label: String = "Photos", _ state: String = "Mounted",
                    _ mount: String = "rw", reason: String = "") throws -> Volume {
    let text = #"{"bsd":"\#(bsd)","label":"\#(label)","state":"\#(state)","mount":"\#(mount)","mountpoint":"","reason":"\#(reason)"}"#
    return try JSONDecoder().decode(Volume.self, from: Data(text.utf8))
}

private func finding(_ name: String, ok: Bool, cause: String? = nil) throws -> Finding {
    let more = cause.map { #","cause":"\#($0)""# } ?? ""
    return try JSONDecoder().decode(Finding.self, from: Data(#"{"code":1,"ok":\#(ok),"value":0,"name":"\#(name)"\#(more)}"#.utf8))
}

@Test func eventsOfADisk() throws {
    var log = EventLog()
    func kinds() -> [Event.Kind] { log.events.reversed().map(\.kind) }
    log.see([])
    #expect(log.events.isEmpty)
    log.see([try volume("disk4s1", "Photos", "Probing", "none")])
    log.see([try volume()])
    log.see([try volume()])
    #expect(kinds() == [.attached, .mounted(readOnly: false)])
    log.see([try volume("disk4s1", "Photos", "Unmounting", "none")])
    log.see([])
    #expect(kinds() == [.attached, .mounted(readOnly: false), .ended, .gone])
    // another disk with the same name
    log = EventLog()
    log.see([try volume()])
    log.see([try volume("disk4s1", "Backup", "Mounted", "ro", reason: "dirty_flag")])
    #expect(kinds() == [.attached, .mounted(readOnly: false), .attached, .mounted(readOnly: true), .gone])
    #expect(log.events[0].disk == "Photos" && log.events[1].reason == "dirty_flag")
}

@Test func failuresAndNoAnswer() throws {
    var log = EventLog()
    log.see([try volume("disk4s1", "", "Failed", "none", reason: "probe_failed")])
    log.see([try volume("disk4s1", "", "Failed", "none", reason: "probe_failed")])
    #expect(log.events.map(\.kind) == [.failed, .attached])
    #expect(log.events[0].disk == "disk4s1")
    log.lost()
    log.lost()
    #expect(log.events.map(\.kind) == [.serviceLost, .failed, .attached])
    // no answer is not "the disk is gone"
    log.see([try volume("disk4s1", "", "Failed", "none", reason: "probe_failed")])
    #expect(log.events.map(\.kind) == [.serviceBack, .serviceLost, .failed, .attached])
    for _ in 0..<EventLog.limit { log.lost(); log.see([]) }
    #expect(log.events.count == EventLog.limit)
    #expect(Set(log.events.map(\.id)).count == EventLog.limit)
}

@Test func speedOfADisk() {
    var speed = Speed()
    speed.add(Transfer(read: 1000, written: 0), uptime: 10)
    #expect(speed.now == Speed.Sample(read: 0, written: 0))
    speed.add(Transfer(read: 5000, written: 200), uptime: 12)
    #expect(speed.now == Speed.Sample(read: 2000, written: 100))
    speed.add(Transfer(read: 5000, written: 200), uptime: 12) // no time has passed
    #expect(speed.samples.count == 1)
    speed.add(Transfer(read: 10, written: 0), uptime: 14) // another disk
    #expect(speed.samples.isEmpty)
    for i in 0..<100 { speed.add(Transfer(read: 10, written: 0), uptime: 20 + Double(i)) }
    #expect(speed.samples.count == Speed.limit)
}

@Test func automountSetting() throws {
    let folder = FileManager.default.temporaryDirectory.appending(path: UUID().uuidString)
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: folder) }
    let path = folder.appending(path: "mode").path
    #expect(Automount.current(path: path) == .readWrite)
    for (text, mode) in [("auto", Automount.readWrite), ("auto\n", .readWrite), ("ro\n", .readOnly), ("", .readOnly),
                         ("auto\n\n", .readOnly), ("nonsense", .readOnly), (String(repeating: "auto", count: 9), .readOnly)] {
        try Data(text.utf8).write(to: URL(filePath: path))
        #expect(Automount.current(path: path) == mode, "\(text)")
    }
    // one fixed line: nothing that a shell or AppleScript reads in another way
    for mode in Automount.allCases {
        #expect(mode.shellCommand == "/usr/local/libexec/ntfs-macos/ntfsmac automount \(mode.rawValue) 2>&1")
    }
}

@Test func buttonsOfFindings() throws {
    #expect(try finding("macfuse_extension", ok: false, cause: "turned_off").fix == .openExtensions)
    #expect(try finding("disk_access", ok: false).fix == .openFullDiskAccess)
    #expect(try finding("macfuse_version", ok: false).fix == .getMacFUSE)
    #expect(try finding("disk_access", ok: true).fix == nil)
    #expect(try finding("something_new", ok: false).fix == nil)
    #expect(try finding("disk_access", ok: true, cause: "not_determined").isUnknown)
}
