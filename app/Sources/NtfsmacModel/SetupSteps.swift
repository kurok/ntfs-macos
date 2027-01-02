// SPDX-License-Identifier: GPL-2.0-or-later

/// One setup condition of docs/REASONS.md, "Setup conditions" (ADR-031).
public struct SetupCondition: Equatable, Sendable {
    public enum Answer: String, Sendable { case yes, no, unknown }

    public let name: String
    public let answer: Answer
    public let cause: String

    public init(name: String, answer: Answer, cause: String = "") {
        self.name = name
        self.answer = answer
        self.cause = cause
    }
}

/// The steps of the setup in their order, as in packaging/setup.sh. What was done is not stored: each look finds out
/// where a person is, also after a restart of the Mac or an update that turned something off (T-M7-189).
public struct SetupStep: Equatable, Identifiable, Sendable {
    public enum Kind: CaseIterable, Sendable {
        case mac, drivers, macfuse, macfuseExtension, service, diskAccess

        var names: [String] {
            switch self {
            case .mac: ["macos_version", "apple_silicon"]
            case .drivers: ["conflict_none"]
            case .macfuse: ["macfuse_installed", "macfuse_version", "libfuse_root_only"]
            case .macfuseExtension: ["macfuse_extension"]
            case .service: ["service_installed", "service_running"]
            case .diskAccess: ["disk_access"]
            }
        }
    }

    /// `later`: it cannot be found out before the steps above are done.
    public enum State: Sendable { case done, todo, unknown, later }

    public let kind: Kind
    public let state: State
    /// The conditions that do not hold or are not known. A condition without an answer is not known.
    public let open: [SetupCondition]
    public var id: Kind { kind }

    /// `diskWorks`: a disk is mounted now. Then what the service could not find out about the extension and about Full
    /// Disk Access is in order (docs/REASONS.md: "Nothing, if volumes mount").
    public static func steps(_ conditions: [SetupCondition], diskWorks: Bool = false) -> [SetupStep] {
        var before = true // each step so far is done
        return Kind.allCases.map { kind in
            let open = kind.names
                .map { name in conditions.first { $0.name == name } ?? SetupCondition(name: name, answer: .unknown) }
                .filter { $0.answer != .yes && !(diskWorks && $0.answer == .unknown && $0.cause == "not_determined") }
            let state: State = if open.isEmpty { .done } else if open.contains(where: { $0.answer == .no }) { .todo }
                else { before ? .unknown : .later }
            if state != .done { before = false }
            return SetupStep(kind: kind, state: state, open: open)
        }
    }

    /// The step to show open: the first that is not done.
    public static func current(_ steps: [SetupStep]) -> SetupStep? { steps.first { $0.state != .done } }

    /// What a person can do about the first condition that is open. Nil: its sentence says all.
    public var advice: Advice? {
        guard let first = open.first else { return nil }
        return switch (first.name, first.answer, first.cause) {
        case ("conflict_none", .no, _): .removeDriver
        case ("conflict_none", _, _): .lookForDriver
        case ("macfuse_installed", _, _), ("macfuse_version", _, _): .getMacFUSE
        case ("libfuse_root_only", _, _), ("service_installed", _, _): .runSetupAgain
        case ("service_running", _, _): .restartMac
        case ("macfuse_extension", .no, "not_found"): .registerExtensions
        case ("macfuse_extension", _, _): .turnOnExtensions
        case ("disk_access", .no, _): .giveDiskAccess
        case ("disk_access", _, _): .tryDisk
        default: nil
        }
    }

    public enum Advice: Sendable {
        case removeDriver, lookForDriver, getMacFUSE, runSetupAgain, restartMac, registerExtensions, turnOnExtensions,
             giveDiskAccess, tryDisk
    }
}

/// When to ask the service again while the page waits for the switch of macFUSE: once for each time it is turned on.
/// The service can have no answer although the Mac has one, and it must not be asked again and again (ADR-030, rule 6).
public struct SwitchWatch: Sendable {
    private var on = false
    public init() {}

    public mutating func sees(_ conditions: [SetupCondition]) -> Bool {
        let now = conditions.contains { $0.name == "macfuse_extension" && $0.answer == .yes }
        defer { on = now }
        return now && !on
    }
}
