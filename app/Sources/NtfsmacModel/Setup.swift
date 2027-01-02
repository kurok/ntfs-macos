// SPDX-License-Identifier: GPL-2.0-or-later
import NtfsmacClient

extension Finding {
    /// The steps of the setup show it, so it is not one of the other checks.
    public var isSetupCondition: Bool {
        name.hasPrefix("conflict_") || SetupStep.Kind.allCases.contains { $0.names.contains(name) }
    }

    /// The service could not find it out: neither good nor bad.
    public var isUnknown: Bool { cause == "not_determined" }
}
