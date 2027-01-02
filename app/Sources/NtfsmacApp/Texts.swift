// SPDX-License-Identifier: GPL-2.0-or-later
import CNtfsmacTexts
import Foundation
import NtfsmacClient
import NtfsmacModel

/// The sentences for a person. Those about disks and the service come from the C library, as in `ntfsmac`.
enum Texts {
    private static func from(_ call: (UnsafeMutablePointer<CChar>, Int) -> UnsafePointer<CChar>?) -> String? {
        withUnsafeTemporaryAllocation(of: CChar.self, capacity: 512) { buffer in
            call(buffer.baseAddress!, buffer.count).map { String(cString: $0) }
        }
    }

    static func reason(_ word: String) -> String? {
        guard !word.isEmpty else { return nil }
        return from { ntfsmac_cli_vreason_text(word, $0, $1) } ?? "Reason: \(word)."
    }

    static func finding(_ finding: Finding) -> String {
        from { ntfsmac_cli_doctor_text(Int32(clamping: finding.code), finding.ok, Int(finding.value), $0, $1) }
            ?? "\(finding.name): \(finding.ok ? "no problem" : "a problem")"
    }

    static func condition(_ number: ntfsmac_setup_cond, _ result: ntfsmac_setup_result) -> String? {
        withUnsafePointer(to: result) { result in from { ntfsmac_cli_setup_text(number, result, $0, $1) } }
    }

    static func state(_ volume: Volume) -> String {
        switch (volume.phase, volume.access) {
        case (.unmounting, _): "Unmounting. Do not unplug the disk."
        case (_, .readWrite): "Read and write"
        case (_, .readOnly): "Read-only"
        case (.failed, _): "Not mounted: a problem was found"
        case (.ready, _): "Not mounted"
        default: "Working…"
        }
    }

    static func event(_ event: Event) -> String {
        switch event.kind {
        case .attached: "\(event.disk) is attached"
        case .mounted(readOnly: false): "\(event.disk) is mounted for reading and writing"
        case .mounted(readOnly: true): "\(event.disk) is mounted read-only"
        case .ended: "\(event.disk) is no longer mounted"
        case .failed: "There is a problem with \(event.disk)"
        case .gone: "\(event.disk) is no longer there"
        case .serviceLost: "The ntfs-macos service does not answer"
        case .serviceBack: "The ntfs-macos service answers again"
        }
    }

    static func error(_ error: Error, mounting: Bool = false) -> String {
        guard let error = error as? ClientError else { return error.localizedDescription }
        switch error {
        case .notRunning: return "The ntfs-macos service is not running. Restart the Mac, or install ntfs-macos again."
        case .busyOrNotRunning, .closed, .timedOut: return "The ntfs-macos service does not answer right now."
        case .noPermission: return "This user may not use the ntfs-macos service."
        case .notTheService: return "Another program answers in place of the ntfs-macos service."
        case .unreadable: return "The ntfs-macos service gave an answer that this app cannot read."
        case .serviceTooOld: return "The service is older than this app. Install ntfs-macos again."
        case .appTooOld: return "The service is newer than this app. Install ntfs-macos again."
        case .outcomeUnknown: return "It is not known how this ended. Look at the state of the disk."
        case .serialNotKnown: return "The serial number of this disk is not known, so this is not possible."
        case .viewOutdated: return "Another disk is there now. Nothing was done."
        case .invalidRequest: return "The request is not valid. Nothing was sent."
        case .system(let code): return String(cString: strerror(code))
        case .refused(let no):
            if no.diskChanged { return "Another disk is there now. Nothing was done." }
            if no.status == "busy", !mounting {
                let program = no.busyPID.flatMap { $0 > 1 ? programName(pid_t(clamping: $0)) : nil }
                return program.map { "The disk is in use by “\($0)”. Close its files, then try again." }
                    ?? "The disk is in use. Close the files and programs that use it, then try again."
            }
            if mounting, let word = no.reason, let text = from({ ntfsmac_cli_mount_failed_text(word, $0, $1) }) { return text }
            return no.reason.flatMap(reason) ?? ntfsmac_cli_error_text(no.error).map { String(cString: $0) }
                ?? "The service refused this (\(no.error))."
        }
    }

    private static func programName(_ pid: pid_t) -> String? {
        var name = [UInt8](repeating: 0, count: 256)
        let count = proc_name(pid, &name, UInt32(name.count))
        return count > 0 ? String(decoding: name.prefix(Int(count)), as: UTF8.self) : nil
    }
}
