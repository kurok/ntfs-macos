// SPDX-License-Identifier: GPL-2.0-or-later
// U-APP-MOD-01..10 (T-M7-187..189): what the windows show, without a window and without a service.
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

private func conditions(_ changed: [String: (SetupCondition.Answer, String)] = [:]) -> [SetupCondition] {
    SetupStep.Kind.allCases.flatMap(\.names).map { name in
        SetupCondition(name: name, answer: changed[name]?.0 ?? .yes, cause: changed[name]?.1 ?? "")
    }
}

@Test func stepsOfTheSetup() {
    let ready = SetupStep.steps(conditions())
    #expect(ready.map(\.kind) == SetupStep.Kind.allCases && ready.allSatisfy { $0.state == .done })
    #expect(SetupStep.current(ready) == nil)
    // nothing is good without an answer
    #expect(SetupStep.steps([]).map(\.state) == [.unknown, .later, .later, .later, .later, .later])

    let off = SetupStep.steps(conditions(["macfuse_extension": (.no, "turned_off"), "disk_access": (.no, "no_access")]))
    #expect(off.map(\.state) == [.done, .done, .done, .todo, .done, .todo])
    #expect(SetupStep.current(off)?.kind == .macfuseExtension)
    #expect(off[3].advice == .turnOnExtensions && off[5].advice == .giveDiskAccess)

    let stopped = SetupStep.steps(conditions(["service_running": (.no, ""), "disk_access": (.unknown, "no_service")]))
    #expect(stopped.map(\.state) == [.done, .done, .done, .done, .todo, .later])
    let unsure = SetupStep.steps(conditions(["disk_access": (.unknown, "not_determined")]))
    #expect(SetupStep.current(unsure)?.state == .unknown)
    // a mounted disk proves what the service could not find out, but not what it knows to be wrong
    let works = conditions(["macfuse_extension": (.unknown, "not_determined"), "disk_access": (.unknown, "not_determined")])
    #expect(SetupStep.current(SetupStep.steps(works, diskWorks: true)) == nil)
    #expect(SetupStep.current(SetupStep.steps(conditions(["disk_access": (.no, "no_access")]), diskWorks: true))?.state == .todo)
}

/// Each answer of docs/REASONS.md that is not good has advice. macOS and the chip have only their sentence.
@Test func adviceForEachAnswer() throws {
    let root = URL(filePath: #filePath).deletingLastPathComponent().appending(path: "../../..")
    let doc = try String(contentsOf: root.appending(path: "docs/REASONS.md"), encoding: .utf8)
    let rows = doc.matches(of: /\n\| `([a-z_]+)` \| (no|unknown) \| (?:`([a-z_]+)`|-) \|/)
    #expect(rows.count > 25)
    for row in rows where !["macos_version", "apple_silicon"].contains(String(row.1)) {
        let answer = try #require(SetupCondition.Answer(rawValue: String(row.2)))
        let steps = SetupStep.steps(conditions([String(row.1): (answer, String(row.3 ?? ""))]))
        #expect(SetupStep.current(steps)?.advice != nil, "\(row.0)")
    }
    let missing = SetupStep.steps(conditions(["macfuse_extension": (.no, "not_found")]))
    #expect(missing[3].advice == .registerExtensions)
}

@Test func serviceIsAskedOnceForTheSwitch() {
    var watch = SwitchWatch()
    let on = conditions(), off = conditions(["macfuse_extension": (.no, "turned_off")])
    // the service can still not know it after "on": do not ask it again
    let asked = [off, on, on, on, off, on].map { watch.sees($0) }
    #expect(asked == [false, true, false, false, false, true])
}

@Test func namesOfTheSetup() throws {
    // each condition of the C module is in one step
    let root = URL(filePath: #filePath).deletingLastPathComponent().appending(path: "../../..")
    let source = try String(contentsOf: root.appending(path: "src/cli/setup_check.h"), encoding: .utf8)
    let names = source.matches(of: /\tNTFSMAC_SETUP_([A-Z_]+)(?: = 0)?,/).map { $0.1.lowercased() }.filter { !["unknown", "yes"].contains($0) }
    #expect(names.count == 10)
    #expect(Set(names) == Set(SetupStep.Kind.allCases.flatMap(\.names)))
    #expect(try finding("conflict_paragon", ok: false).isSetupCondition)
    #expect(try finding("disk_access", ok: false).isSetupCondition)
    #expect(try !finding("notify_delivery", ok: false).isSetupCondition)
    #expect(try finding("disk_access", ok: true, cause: "not_determined").isUnknown)
}

@Test func reportNamesNoDisk() throws {
    let text = Report.text(app: "0.2.0", service: nil, macOS: "macOS 27", conditions: conditions(["disk_access": (.no, "no_access")]),
                           findings: [try finding("notify_delivery", ok: true, cause: "none_sent")],
                           disks: [try volume("disk4s1", "Private", "Failed", "none", reason: "disk_access")])
    #expect(!text.contains("Private") && !text.contains("disk4"))
    #expect(text.contains("  disk_access no no_access\n") && text.contains("  notify_delivery ok none_sent 0\n"))
    #expect(text.contains("  state Failed, access none, reason disk_access\n") && text.contains("service no answer"))
}

@Test func removalRunsOneFixedLine() {
    #expect(Removal.shellCommand(withHistory: false) == "/usr/local/libexec/ntfs-macos/uninstall.sh 2>&1; echo exit $?")
    #expect(Removal.shellCommand(withHistory: true) == "/usr/local/libexec/ntfs-macos/uninstall.sh --purge-state 2>&1; echo exit $?")
}

@Test func endOfTheRemoval() {
    // AppleScript gives the lines with a carriage return
    #expect(Removal.end("uninstall: forgot the receipt\runinstall: removed ntfs-macos\rexit 0", untouched: false) == .removed)
    #expect(Removal.end("uninstall: unmount of \"/Volumes/a\" failed (call 1 of 3)\runinstall: note\runinstall: an NTFS volume is in use. Nothing was removed.\rexit 1", untouched: true)
        == .refused("Note\nAn NTFS volume is in use. Nothing was removed."))
    #expect(Removal.end("uninstall: removed ntfs-macos except 2 path(s)\nexit 1", untouched: false) == .partly("Removed ntfs-macos except 2 path(s)"))
    // without its own "exit 0" it is never a success
    for text in ["", "exit 1", "uninstall: removed ntfs-macos", "exit 0\rmore"] { #expect(Removal.end(text, untouched: true) != .removed) }
}

/// Each path of the manifest is looked at after the removal.
@Test func placesOfTheRemoval() throws {
    let root = URL(filePath: #filePath).deletingLastPathComponent().appending(path: "../../..")
    let manifest = try String(contentsOf: root.appending(path: "packaging/manifest.txt"), encoding: .utf8)
    var history: [String] = []
    for line in manifest.split(separator: "\n") where !line.hasPrefix("#") {
        let part = line.split(separator: " ", maxSplits: 4, omittingEmptySubsequences: true).map(String.init)
        try #require(part.count == 5)
        switch part[0] {
        case "dir", "file", "link": #expect(Removal.places.contains { part[4] == $0 || part[4].hasPrefix($0 + "/") }, "\(line)")
        case "statedir", "statefile": history.append(part[4])
        case "right": #expect(part[4] == Removal.right)
        default: Issue.record("\(line)")
        }
    }
    #expect(history == Removal.history)

    let folder = FileManager.default.temporaryDirectory.appending(path: UUID().uuidString)
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: folder) }
    try FileManager.default.createSymbolicLink(atPath: folder.path + "/link", withDestinationPath: "/nowhere")
    #expect(Removal.there(["/link", "/other"], below: folder.path) == ["/link"])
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
