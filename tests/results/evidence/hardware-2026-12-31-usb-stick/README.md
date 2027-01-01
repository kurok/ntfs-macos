# One USB stick, by hand: eject of the whole disk, and Full Disk Access

2026-12-31 and 2027-01-01. Apple silicon Mac, macOS 27.3.1 (26C91), System Integrity Protection on, macFUSE 5.5.0. Developer
install of the preset `product`. One 32 GB USB flash drive with one MBR partition that holds the generated image `clean-256m-4k`.
A person used Finder and watched the screen. This is not the run of `docs/HARDWARE_TEST_PROTOCOL.md`: no Windows PC, no SSD or
hard disk, no unplug without an eject, no check of the file contents by hash.

| Step | Commit | Result |
|---|---|---|
| Attach, with Full Disk Access | d5d98a48, 021ba333 | Mounted rw both times |
| A file copied in Finder, then the eject button (H-FND-01 step 6) | d5d98a48 | The session ended clean. macOS no longer listed the disk while the stick was still in the port. Banner "clean256m4k ejected, all data written.", seen on the screen |
| The stick plugged in again | d5d98a48 | Mounted rw, the file was there |
| `ntfsmac unmount` | d5d98a48 | The session ended clean, the disk stayed in `diskutil list` |
| The eject button again | 021ba333 | The disk was ejected, the same banner was sent (both from the log) |
| Attach before Full Disk Access was given | d5d98a48 | Refused, errno 1. That build said only `probe_failed`, without the cause (issue 239) |
| Attach of a new build; the permission had been given to the earlier build, its entry was still recorded | 021ba333 | Refused 2 of 2 times: `Failed`, reason `disk_access`, in `list`, `status`, `doctor` and a banner seen on the screen. macOS mounted the volume itself, read-only. Mounted rw after the entry was removed and added again. Not tried: this build on a Mac that never had an entry |

Findings of the run: issues 239 to 243. The log lines are in `daemon.log`.
