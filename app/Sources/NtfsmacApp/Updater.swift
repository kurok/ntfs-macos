// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import NtfsmacModel

/// The only part of the app that uses the network (T-M7-191). It sends nothing but the request itself. It runs beside the
/// main thread, so that the window stays alive.
enum Updater {
    struct Problem: Error { let text: String }

    static func installed() -> BuildLabel? {
        (try? String(contentsOfFile: "/Library/Application Support/ntfs-macos/doc/BUILD-INFO", encoding: .utf8)).flatMap(BuildLabel.installed)
    }

    @concurrent static func newest(after installed: BuildLabel) async throws -> Release? {
        let answer = try await get(Release.list, atMost: 4 << 20)
        do { return try Release.newest(in: answer, after: installed) }
        catch { throw Problem(text: "GitHub gave an answer that this app cannot read.") }
    }

    /// The package, checked against the signed list of the release.
    @concurrent static func package(of release: Release) async throws -> (data: Data, checksum: String) {
        let sums = try await get(release.file("SHA256SUMS"), atMost: 1 << 16)
        let signature = try await get(release.file("SHA256SUMS.sig"), atMost: 1 << 14)
        guard ReleaseSignature.isGood(signature, of: sums), let checksum = Update.checksum(in: sums, of: release) else {
            throw Problem(text: "The signature of the release is not good. Nothing was installed.")
        }
        let data = try await get(release.file(release.package), atMost: 1 << 26)
        guard Update.checksum(of: data) == checksum else {
            throw Problem(text: "The package is damaged or is not the one that was signed. Nothing was installed.")
        }
        return (data, checksum)
    }

    @concurrent private static func get(_ url: URL, atMost limit: Int) async throws -> Data {
        let setup = URLSessionConfiguration.ephemeral // no cookies and no cache
        setup.timeoutIntervalForRequest = 30
        setup.timeoutIntervalForResource = 600
        setup.httpAdditionalHeaders = ["User-Agent": "ntfs-macos"]
        let session = URLSession(configuration: setup)
        defer { session.invalidateAndCancel() }
        let bytes: URLSession.AsyncBytes, response: URLResponse
        do { (bytes, response) = try await session.bytes(from: url) }
        catch { throw Problem(text: "GitHub could not be reached: \(error.localizedDescription)") }
        switch (response as? HTTPURLResponse)?.statusCode {
        case 200: break
        case 403, 429: throw Problem(text: "GitHub does not answer now, because there were too many requests from your network. Try again in an hour.")
        case let code: throw Problem(text: "GitHub gave an unexpected answer (\(code ?? 0)). Try again later.")
        }
        var data = Data()
        do {
            for try await byte in bytes {
                data.append(byte)
                if data.count > limit { throw Problem(text: "GitHub sent more than expected. Nothing was installed.") }
            }
        } catch let problem as Problem { throw problem }
        catch { throw Problem(text: "The download was interrupted: \(error.localizedDescription)") }
        return data
    }
}
