// SPDX-License-Identifier: GPL-2.0-or-later
import CNtfsmacTexts
import Foundation
import NtfsmacClient
import NtfsmacModel

/// The setup conditions from src/cli/setup_check.c, the same code as in `ntfsmac doctor` and setup.sh (ADR-031).
enum SetupLook {
    struct Row: Sendable {
        let condition: SetupCondition
        /// The sentence for a look on this Mac. Nil when the service's finding has it, or the macFUSE line says it.
        let text: String?
    }

    /// Without findings it looks only on this Mac and asks the service nothing. It can take three seconds.
    static func look(_ findings: [Finding]?) async -> [Row] {
        await Task.detached { rows(findings) }.value
    }

    private struct Reply: Encodable { let ok = true; let findings: [Finding] }

    private static func rows(_ findings: [Finding]?) -> [Row] {
        let reply = findings.flatMap { try? JSONEncoder().encode(Reply(findings: $0)) }.map { String(decoding: $0, as: UTF8.self) }
        let count = Int(NTFSMAC_SETUP_COUNT.rawValue)
        var results = [ntfsmac_setup_result](repeating: ntfsmac_setup_result(), count: count)
        ntfsmac_setup_check(nil, reply, &results)
        return results.enumerated().map { index, result in
            let number = ntfsmac_setup_cond(rawValue: UInt32(index))
            let cause = withUnsafeBytes(of: result.cause) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
            let answer = SetupCondition.Answer(rawValue: String(cString: ntfsmac_setup_answer_name(result.answer))) ?? .unknown
            let condition = SetupCondition(name: String(cString: ntfsmac_setup_name(number)), answer: answer, cause: cause)
            return Row(condition: condition, text: result.from_daemon ? nil : Texts.condition(number, result))
        }
    }
}
