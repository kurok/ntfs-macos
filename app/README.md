<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# The Mac app

`ntfs-macos.app` shows the disks, what they do, the setup and the settings (ADR-030 and ADR-033 in
[TECHNICAL_DECISIONS.md](../docs/TECHNICAL_DECISIONS.md)). It uses no code from outside.

| Directory | Content |
|---|---|
| `Sources/NtfsmacClient` | talks to `ntfsmacd` |
| `Sources/NtfsmacModel` | events, speed, the setting for attached disks: what can be tested without a window |
| `Sources/NtfsmacApp` | the windows |
| `Sources/CNtfsmacTexts` | the sentences of `ntfsmac`, from its C library |

`app/build-app.sh BUILD_DIR OUT_DIR` makes the app from a CMake build that has `ntfsmac_cli`. The code has no `@State`: in the
SDK of macOS 27 that is a macro, which needs the full Xcode.

```bash
swift test --package-path app
```

The Xcode command line tools are enough. The quick local CI runs the same tests as `app.client`.

What a view has to know:

- No reply says that a disk may be unplugged. Do not say it. `unmounting` is "do not unplug".
- `mount` and `unmount` take the reply of `status(of:)` that the person saw, not a row of `list()`. So the serial
  number that is sent is the one of the disk that was shown. Without a serial number the daemon compares nothing:
  send such a request only when the person has just seen the volume in a fresh `list()`.
- Use one `DaemonClient` for the whole app. It keeps the requests in their order.
- A cancelled task stops a request that was not sent yet, and nothing after that. Show the cancel at once: the task
  itself ends only when its turn comes.
- `MountResult.running` and each word of `unmount` are not the end. Ask `list()` until the state stays.
- After `outcomeUnknown` ask `list()`. Do not send the request again by yourself.
- An error says nothing about the disks. Show that the state is not known.
- `list()` is for a regular look. `doctor()` is only for a person who asks.
