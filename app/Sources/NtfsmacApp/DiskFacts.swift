// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import IOKit
import NtfsmacModel

/// Facts about a disk from macOS, which any user may read. The disk itself is never opened.
enum DiskFacts {
    struct Space: Equatable, Sendable { let free, total: Int64 }

    /// The size of the partition, and the counters of the disk that has it.
    static func look(_ bsd: String) -> (size: Int64?, transfer: Transfer?) {
        let media = IOServiceGetMatchingService(kIOMainPortDefault, IOBSDNameMatching(kIOMainPortDefault, 0, bsd))
        guard media != 0 else { return (nil, nil) }
        defer { IOObjectRelease(media) }
        let size = (property(media, "Size") as? NSNumber)?.int64Value
        // The driver with the counters is above the partition and the disk.
        let options = IOOptionBits(kIORegistryIterateRecursively | kIORegistryIterateParents)
        let found = IORegistryEntrySearchCFProperty(media, kIOServicePlane, "Statistics" as CFString, kCFAllocatorDefault, options)
        guard let counters = found as? [String: Any],
              let read = counters["Bytes (Read)"] as? NSNumber, let written = counters["Bytes (Write)"] as? NSNumber
        else { return (size, nil) }
        return (size, Transfer(read: read.uint64Value, written: written.uint64Value))
    }

    /// This asks the file system and can wait as long as it does: never on the main thread.
    static func space(at path: String) -> Space? {
        var info = statfs()
        guard !path.isEmpty, statfs(path, &info) == 0, text(&info.f_mntonname) == path else { return nil }
        let block = Int64(info.f_bsize)
        return Space(free: Int64(clamping: info.f_bavail) * block, total: Int64(clamping: info.f_blocks) * block)
    }

    /// A C array of characters that ends with a zero.
    static func text<T>(_ field: inout T) -> String {
        withUnsafeBytes(of: &field) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
    }

    private static func property(_ entry: io_registry_entry_t, _ key: String) -> Any? {
        IORegistryEntryCreateCFProperty(entry, key as CFString, kCFAllocatorDefault, 0)?.takeRetainedValue()
    }
}
