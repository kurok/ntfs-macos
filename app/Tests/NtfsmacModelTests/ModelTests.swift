// SPDX-License-Identifier: GPL-2.0-or-later
// U-APP-MOD-01..05 (T-M7-187, T-M7-188): what the windows show, without a window and without a service.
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

@Test func automountSetting() {
    #expect(Automount(rawValue: "auto") == .readWrite && Automount(rawValue: "ro") == .readOnly)
    #expect(Automount(rawValue: "never") == nil) // a word that is not known is no setting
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

@Test func readyOnlyWithEachNeededFinding() throws {
    let all = try Finding.needed.map { try finding($0, ok: true) }
    #expect(Finding.allReady(all))
    #expect(!Finding.allReady([]))
    #expect(!Finding.allReady(Array(all.dropFirst())))
    #expect(!Finding.allReady(all + [try finding("other_driver", ok: false)]))
    #expect(!Finding.allReady(all + [try finding("new_one", ok: true, cause: "not_determined")]))
}

@Test func textOfANotification() throws {
    // the last three start with a mark that Swift joins to the "=" before it
    for text in ["Photos is mounted read/write.", "-e is mounted", "", "\u{1F3FB} unmounted", "\u{FF9E}a", "\u{0E33}a"] {
        #expect(BannerRun.text(["app", "--notify", "text=" + text]).map { Array($0.utf8) } == Array(text.utf8))
    }
    for wrong in [["app"], ["app", "--notify"], ["app", "--notify", "Photos"], ["app", "--notify", "text=a", "b"], ["app", "-x", "text=a"]] {
        #expect(BannerRun.text(wrong) == nil)
    }
    #expect(BannerRun.isOne(["app", "--notify"]))
    #expect(!BannerRun.isOne(["app"]))
    // the same numbers in the service
    let root = URL(filePath: #filePath).deletingLastPathComponent().appending(path: "../../..")
    let header = try String(contentsOf: root.appending(path: "src/daemon/internal.h"), encoding: .utf8)
    for (name, end) in [("NOT_ASKED", BannerRun.End.notAsked), ("OFF", .off), ("FAILED", .failed), ("NO_ANSWER", .noAnswer)] {
        #expect(header.contains("#define NTFSMAC_BANNER_APP_\(name) \(end.rawValue) "))
    }
}
