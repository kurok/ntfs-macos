// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import NtfsmacModel
import Synchronization
import UserNotifications

/// The notifications about disks (T-M7-188). The service decides when there is one and what it says. It runs this
/// program for it, so that macOS counts it as a notification of this app.
enum Banner {
    private static let handedOver = Atomic(false)

    /// No window, no menu: show it and end. The service waits for at most 10 seconds.
    static func run(_ text: String?) -> Never {
        guard let text else { end(.failed) }
        DispatchQueue.global().asyncAfter(deadline: .now() + 8) {
            end(handedOver.load(ordering: .sequentiallyConsistent) ? .noAnswer : .failed)
        }
        Task.detached { end(await show(text)) }
        dispatchMain()
    }

    private static func end(_ end: BannerRun.End) -> Never { exit(end.rawValue) }

    private static func show(_ text: String) async -> BannerRun.End {
        let center = UNUserNotificationCenter.current()
        switch await center.notificationSettings().authorizationStatus {
        case .authorized, .provisional: break
        case .notDetermined: return .notAsked
        default: return .off
        }
        let content = UNMutableNotificationContent()
        content.title = "ntfs-macos"
        content.body = text
        handedOver.store(true, ordering: .sequentiallyConsistent)
        do {
            try await center.add(UNNotificationRequest(identifier: UUID().uuidString, content: content, trigger: nil))
            return .shown
        } catch { return .failed }
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate, UNUserNotificationCenterDelegate {
    func applicationDidFinishLaunching(_ notification: Notification) {
        let center = UNUserNotificationCenter.current()
        center.delegate = self
        center.requestAuthorization(options: .alert) { _, _ in } // macOS asks only once
    }

    /// After the removal nothing is left to do for the app.
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { Store.shared.removed != nil }

    func applicationWillTerminate(_ notification: Notification) { Store.shared.forgetSettings() }

    /// Also while the app is in front.
    nonisolated func userNotificationCenter(_ center: UNUserNotificationCenter,
                                            willPresent notification: UNNotification) async -> UNNotificationPresentationOptions {
        [.banner, .list]
    }

    /// A click shows the disks.
    nonisolated func userNotificationCenter(_ center: UNUserNotificationCenter, didReceive response: UNNotificationResponse) async {
        await MainActor.run {
            Store.shared.page = .disks
            // As a click in the Dock: SwiftUI opens the window again when it was closed.
            NSWorkspace.shared.open(Bundle.main.bundleURL)
        }
    }
}
