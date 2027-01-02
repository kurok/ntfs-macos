// swift-tools-version: 6.2
// SPDX-License-Identifier: GPL-2.0-or-later
// The Swift code of the Mac app. No package from outside: add none without a decision record.
import PackageDescription

// An async method starts on the actor of its caller, so DaemonClient sees two requests of one view in their order.
let settings: [SwiftSetting] = [.enableUpcomingFeature("NonisolatedNonsendingByDefault")]

let package = Package(
    name: "ntfs-macos-app",
    platforms: [.macOS("27.0")],
    products: [.library(name: "NtfsmacClient", targets: ["NtfsmacClient"])],
    targets: [
        .target(name: "NtfsmacClient", swiftSettings: settings),
        .testTarget(name: "NtfsmacClientTests", dependencies: ["NtfsmacClient"], swiftSettings: settings),
    ]
)
