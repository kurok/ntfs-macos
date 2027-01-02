<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Install and uninstall

This page is for people who install the release package `ntfs-macos-<label>.pkg`. Read
[LIMITATIONS.md](LIMITATIONS.md) first: it lists what the product does not guarantee, durability
and access control included.

> **Pre-release.** The package is verified in virtual machines and on disk images. On real
> hardware only one USB stick was tried by hand; the hardware test
> (`docs/HARDWARE_TEST_PROTOCOL.md`) has not been run yet. Keep a copy of every volume you care about
> until it has.

## Requirements

| Item | Requirement |
|---|---|
| Mac | Apple silicon (arm64). Intel Macs are not supported by this package. |
| macOS | 27 or newer |
| macFUSE | 5.5.0 or newer, installed, with its file system extension turned on in System Settings (General > Login Items & Extensions). The guided setup can download and install it for you. Or get the installer from <https://macfuse.github.io/>. After an install or update with Homebrew one more command is needed, see "If the installer refuses". ntfs-macos does not contain macFUSE, and its package does not download it. |
| Other NTFS drivers | A Paragon or Tuxera driver, another `*ntfs*.fs` file system bundle or an `*ntfs*.kext` makes the installer refuse (owner decision of 2026-11-26; see "If the installer refuses"). Apple's own read-only NTFS driver is not a conflict. |

The installer stops with a reason if a requirement is not met (see "If the installer refuses"). It
checks that macFUSE is present and new enough; it does not check that the macFUSE extension is
approved (see "First use"). An upgrade over an install of this package works. It first unmounts
the NTFS volumes that ntfs-macos has mounted: an idle volume is unmounted cleanly and mounted again
by the new version. While a volume is in use (a program has a file open there, or a copy to it
runs) the upgrade is refused and nothing changes; see "If the installer refuses". The installer
waits up to 15 s after each unmount until ntfs-macos has ended the volume's session cleanly (so
that the volume mounts read/write again); if that takes
longer, it refuses the same way and you run it again a minute later.

## Download and check

1. Open the [Releases](https://github.com/kurok/ntfs-macos/releases) page and download, from the
   release you want, into one folder:
   - `ntfs-macos-<label>.pkg`
   - `setup.sh`, if you want the guided setup, and `uninstall.sh` and `manifest.txt` for a removal later
   - `SHA256SUMS`
   - `SHA256SUMS.sig`
2. Get the project's release key, `packaging/release-signers`, from a clone of the repository, not
   from the release page (a release from before 2026-11-26 has no `SHA256SUMS.sig`; see below). If
   you already have a clone or a copy of the file from an earlier release, use that copy instead: it
   is the stronger check (see "What the signature proves" below).

   ```sh
   git clone https://github.com/kurok/ntfs-macos.git
   cp ntfs-macos/packaging/release-signers .
   ```

3. Check the signature, then the checksums, in Terminal, in the folder that holds the files:

   ```sh
   ssh-keygen -Y verify -f release-signers -I ntfs-macos-release -n ntfs-macos-release -s SHA256SUMS.sig < SHA256SUMS
   shasum -a 256 -c SHA256SUMS --ignore-missing
   head -1 SHA256SUMS
   ```

   - The first command must print
     `Good "ntfs-macos-release" signature for ntfs-macos-release with ED25519 key SHA256:...`. The
     `SHA256:...` part is the key fingerprint: it must be the one the release notes name under
     "Signing key fingerprint", and the same as for the releases you checked before.
   - The line for the `.pkg` must end with `OK`, and so must the lines for the other files.
   - The last command prints `# release <label>`. That label, and the `<label>` in the name of the
     `.pkg` line, must be the release you chose to install (the version on the release page and in
     its notes). The label is part of the signed file, so an older signed release cannot be passed
     off as a newer one under another name.

   If any of this fails, delete the files and do not install.

### What the signature proves

| Check | Proves | Does not prove |
|---|---|---|
| `shasum -c SHA256SUMS` alone | the download is complete and not damaged | anything about who made it: whoever can replace the package on the release page can replace `SHA256SUMS` with it |
| the signature of `SHA256SUMS` | `SHA256SUMS`, and so every file it lists (the package, `setup.sh`, `uninstall.sh`, `manifest.txt`, `BUILD-INFO` and the source archive), and its release label were signed with the key in your `release-signers` | that this key is the owner's; see below |
| `pkgutil --check-signature` / `spctl` | only for a release that says it is signed with an Apple Developer ID (see below) | |

**Where the key comes from (trust on first use).** The owner keeps the private key off GitHub, but
the public key and the release notes that name its fingerprint are both on GitHub. Whoever controls
the GitHub account could change both together, and a first-time user who takes the key from a fresh
clone cannot tell. The owner has not yet published the fingerprint at a place that the GitHub account
does not control (owner decision pending: ADR-011, amendment 2026-11-26, and packaging/README.md
"Release signing key"). Until then the check protects you only if you already have an earlier copy
of `release-signers` (or noted its fingerprint) and the key has not changed since; on a first
download it proves no more than that the files belong together.

**What no check here can detect:** an attacker who controls the release page can keep showing an
older, genuinely signed release as the newest one ("frozen latest"). Each file checks out; only a
statement of the current version from a place off GitHub could show that a newer one exists, and
there is none yet (same owner decision).

The package is still not signed with an Apple Developer ID; the signature above is a separate check
that needs no Apple account. A release without `SHA256SUMS.sig` (the pre-release `v0.1.0-dev.20261116`)
can be checked only with `shasum`, which proves no more than the first row.

## Guided setup

`setup.sh` of the release leads through the whole installation. Do the checks of the previous section, then run it in
Terminal, in the folder that holds the files, as your own user without `sudo`:

```sh
sh ./setup.sh
```

It checks each step first and skips what is done, so you can stop it with Ctrl-C and start it again at any time. The
installation itself is not cut off by Ctrl-C. Keep the Terminal window open until it ends.

| Step | What it does | What you do |
|---|---|---|
| 1. Mac and macOS, 2. other NTFS drivers | Checks them, and says what to do when one does not fit | |
| 3. macFUSE | Checks it. When it is missing, it asks, downloads macFUSE 5.5.0 (23 MB) from its release page on GitHub, checks the checksum and the signature, and installs it. It does not replace an older one | Say `y` and enter your password, or say `n` and install macFUSE by hand |
| 4. macFUSE's extension | Opens System Settings and goes on when the extension is on | Turn on both macFUSE and macFUSE (local). When an older ntfs-macos runs, press Return after it |
| 5. The ntfs-macos service | Names the changes and asks. Then it installs the package. After an install of macFUSE with Homebrew it also gives `/usr/local/lib` and `/usr/local/include` back to root | Say `y` and enter your password |
| 6. Full Disk Access | Opens System Settings, and starts the service again. No restart of the Mac is needed | Add `ntfsmacd` ("First use", step 2) and press Return |

It normally asks for your password once: while it waits for you in System Settings, `sudo` stays allowed in this Terminal window, for at most 30
minutes at a time. It ends with `sudo -k`. It exits 0 when everything is ready.

macFUSE is not part of ntfs-macos and has its
[own licence](https://github.com/macfuse/macfuse/blob/release/macfuse/LICENSE.txt). It is the only thing that the setup
downloads. `--uninstall` does not remove it.

When macOS does not list macFUSE's extensions, it registers them for your user, as in "Problems", step 2.

- `sh ./setup.sh --check` says what is missing, and if the installed build is the one of this release. It changes
  nothing and needs no password. It exits 0 when nothing is missing, else 1.
- `sh ./setup.sh --uninstall` removes ntfs-macos with the `uninstall.sh` next to it; see "Uninstall".

At the end it opens the app; see "The app".

The sections "Install" and "First use" describe the same steps by hand.

## Install

### Gatekeeper and the unsigned package (ADR-011)

Until a release says it is signed and notarized, the package is **not signed with an Apple Developer
ID and not notarized**. Gatekeeper therefore **blocks a double-click install** in Finder: macOS shows
a dialog that it cannot verify the package and does not open the installer (the exact wording
depends on the macOS release). That is expected for this package; it does not mean the download is
damaged.

The supported way to install it is the `installer` tool in Terminal. `installer` does not run the
Gatekeeper check that a double-click does: `sudo installer -pkg ... -target /` installed the unsigned
package with the `com.apple.quarantine` attribute set (exit 0, checked in a virtual machine on
macOS 27.2, test I-PKG-03; log in
`tests/results/evidence/pkg-release/2026-11-26-63ff4ef/i-pkg-03-04.txt`).
Check the download first (previous section), then:

```sh
sudo installer -pkg ntfs-macos-<label>.pkg -target /
```

Do not remove the quarantine flag or turn Gatekeeper off to make a double-click work; that weakens
the Mac for every program. If you do not want to install a binary you cannot verify through Apple,
build the package yourself (see "Build from source" below).

A release that is signed and notarized is installed the same way, and a double-click also works.
Check which kind you have with `spctl -a -t install -vv ntfs-macos-<label>.pkg` (`accepted` means
signed and notarized). The release notes say which it is.

### What is installed

| Path | Content |
|---|---|
| `/usr/local/libexec/ntfs-macos/` (0755) | `ntfsmacd` (the daemon), `ntfsmac` (the command line tool, ad hoc signed with the hardened runtime), `ntfsmac-worker` (NTFS-3G with this project's patch series), `ntfsmac-probe`, `ntfsmac-volmark`, `mkntfs`, `ntfsfix`, `ntfsinfo`, `ntfslabel`, `uninstall.sh` (all 0755), and `manifest.txt` (0644) |
| `/Library/Application Support/ntfs-macos/` (0755) | `cli-requirement` (0644; written by the package's postinstall script from the installed CLI's cdhash) |
| `/Library/Application Support/ntfs-macos/sandbox/` (0755) | `probe.sb`, `volmark.sb`, `worker.sb` (0644) |
| `/Library/Application Support/ntfs-macos/doc/` (0755) | `COPYING`, `Unicode-3.0.txt` (the Unicode License v3 notice for the Unicode tables in the programs), `README.md`, `BUILD-INFO` (0644). There is no `LICENSES/` directory |
| `/Library/Application Support/ntfs-macos/ntfs-macos.app` | the Mac app ("The app") |
| `/Applications/ntfs-macos.app` | a symbolic link to the app. It is not made when something else has that name |
| `/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist` (0644) | the launchd job that runs the daemon as root |
| `/usr/local/bin/ntfsmac` | **optional** symbolic link to `/usr/local/libexec/ntfs-macos/ntfsmac`. The postinstall script makes it only when `/usr/local/bin` is owned by root and not writable by others and nothing exists at that path. Otherwise the install still succeeds and has no link (the install log says so) |
| authorization right `org.ntfs-macos.journal-modify` | in the system authorization database, not a file |
| `/var/db/ntfs-macos/`, `/var/log/ntfsmacd.log` | kept by uninstall unless `--purge-state`; made by the daemon at run time: the journal of volumes that were not unmounted cleanly, and the daemon log |

Everything installed is owned by root:wheel. Nothing is installed in `/usr/local/share`. The daemon
runs as root from launchd, because only root may open a disk device. It opens a volume read-only
first, and starts the NTFS-3G worker in a sandbox.

An upgrade from the earlier layout (a preview package, such as the pre-release
`v0.1.0-dev.20261116`) removes the old `/usr/local/bin/ntfsmac` file and
`/usr/local/share/doc/ntfs-macos`, but only where every directory on the way is a real directory
owned by root and not writable by others. This package has the identifier `org.ntfs-macos.pkg.v2`;
the earlier layout used `org.ntfs-macos.pkg`. When the old files were all removed, that old receipt
is forgotten. When some had to stay (for example in a `/usr/local/share/doc` that your user owns),
the install log names them and the old receipt stays: check those files, then run
`sudo /usr/local/libexec/ntfs-macos/uninstall.sh --old-receipt`. Do not run the pre-release's own
`uninstall.sh`; it follows symbolic links.

**Running `ntfsmac`.** The commands in this page are written as `ntfsmac`. That works when the link
`/usr/local/bin/ntfsmac` exists (check with `ls -l /usr/local/bin/ntfsmac`). If it does not, run the
tool by its full path, `/usr/local/libexec/ntfs-macos/ntfsmac`, or put the directory on your PATH
for the shell you use, for example in `~/.zshrc`:

```sh
export PATH="$PATH:/usr/local/libexec/ntfs-macos"
```

(That directory also holds the daemon and the engine tools; the link is the cleaner choice.) With
`sudo`, use the full path, because `sudo` does not read your `~/.zshrc`.

To see which build is installed:

```sh
cat "/Library/Application Support/ntfs-macos/doc/BUILD-INFO"
pkgutil --pkg-info org.ntfs-macos.pkg.v2
```

### If the installer refuses

The package checks the Mac before it copies anything and stops with a reason in these cases:

| Reason | What to do |
|---|---|
| macOS below 27, or not Apple silicon (arm64) | This Mac is not supported. |
| The target is not the startup volume | Install onto the startup volume (`-target /`). |
| macFUSE missing, below 5.5.0, or `/usr/local/lib/libfuse.2.dylib` missing | Install or update macFUSE from <https://macfuse.github.io/>, turn its extension on, run the installer again. |
| A Paragon or Tuxera NTFS driver, another `*ntfs*.fs` bundle, or an `*ntfs*.kext` is installed. The installer refuses (owner decision of 2026-11-26): two drivers could write to one volume | Remove the other driver with its own uninstaller, then install again. This project never removes another vendor's driver. |
| `/usr/local/lib/libfuse.2.dylib`, the macFUSE library that the ntfs-macos worker loads for every NTFS volume, is not root-only: `/usr/local/lib` or a directory above it is owned by a user (after `brew install --cask macfuse`, or a Homebrew moved from an Intel Mac by Migration Assistant), is writable by group or others, has an access control entry that allows changes, or is a symbolic link; or the library is not owned by root, is writable by group or others, or is a link other than one to an absolute path or to a name in `/usr/local/lib` whose directory and file pass the same test. `dev-install.sh` refuses the same before it builds | Do not force it: whoever can write that directory could replace the code that runs for every NTFS volume. The message names the directory or file that failed; give the directory to root and remove the write permission of group and others, then install again. After an install of macFUSE with Homebrew, see "macFUSE from Homebrew" below. Unlike `/usr/local/bin` above, a user-owned `/usr/local/lib` blocks the install. |
| A path of the package already belongs to other software, a symbolic link stands at one of its paths, or a directory above them (`/usr/local/libexec`, `/usr/local`, `/Library/Application Support`, `/Library/LaunchDaemons` and their parents) is a symbolic link or is not root-only (owned by root and not writable by group or others). A link is refused even when it points to a root-only directory. A user-owned `/usr/local/bin` does not block the install; the package then makes no `ntfsmac` link | Do not force it. A user-writable `/usr/local/libexec`, or a link there in a user-writable `/usr/local`, would let a user plant a program that runs as root. The message names the directory; replace a link by a real directory, or give the directory to root and remove the write permission of group and others, or move the other software, then install again. |
| An NTFS volume is in use: a program has a file open on it, or a copy to it runs. The upgrade first unmounts the volumes that ntfs-macos has mounted and refuses when one cannot be unmounted, with nothing installed or removed and the running version still serving the volume | Quit the program or wait for the copy to end, eject the volume in Finder, then run the installer again. Volumes that the installer had already unmounted are named in the message; attach them again or run `ntfsmac mount`. |

An upgrade over an install of this package is not refused for any other reason. Idle NTFS volumes
are unmounted before the upgrade and mounted again by the new version. A USB disk is mounted
again only after you have given the new version Full Disk Access ("First use", step 2).

### macFUSE from Homebrew

`brew install --cask macfuse` makes you the owner of `/usr/local/lib` and `/usr/local/include`. Any
program that you run could then replace the macFUSE library that is loaded for every NTFS volume, so
the installer refuses. Give both directories back to root, then run the installer again:

```sh
sudo chown root:wheel /usr/local/lib /usr/local/include
```

An update of macFUSE with Homebrew can change the owner again. ntfs-macos then mounts no volume:
`ntfsmac list` shows it `Failed` with the reason `spawn`, and `ntfsmac doctor` names
`/usr/local/lib/libfuse.2.dylib`. Run the same command and attach the disk again. If you use a Homebrew
in `/usr/local` (moved from an Intel Mac), it can no longer write to these directories after the command.

### If the installation fails after the files are copied

The last step of the package (its postinstall script) sets up the authorization right, records the
installed command line tool, makes the `ntfsmac` link and starts the daemon. If one of these fails,
for example because the daemon does not start within 30 s, the installer says "The installation
failed" and the install log (`/var/log/install.log`) has a line with `ntfs-macos postinstall:
FAILED:` and the reason. In that case the package stops the daemon's launchd job and removes its
plist `/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist`, so no daemon runs, now or after a
restart, and no NTFS volume is mounted by ntfs-macos. The other installed files stay, and so do
the authorization right and `/Library/Application Support/ntfs-macos/cli-requirement` when their
steps had run. The next log line says so: "the launchd job was unloaded and its plist removed, so
the daemon does not run". This is the same for a first install and an upgrade. macOS writes no
package receipt in this case (checked on macOS 27); both remedies below work without one. Then
either:

- fix the cause named in the log and run the installer again (it repeats every step and puts the
  plist back), or
- remove the rest with `sudo /usr/local/libexec/ntfs-macos/uninstall.sh` (see "Uninstall" below).

If the log says instead that the plist could not be removed, the daemon would run at the next
start: remove the named file by hand
(`sudo rm /Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist`) or run `uninstall.sh`. If it says
that the job could not be unloaded, the daemon may run now: run
`sudo /usr/local/libexec/ntfs-macos/uninstall.sh` (it boots the job out).

## First use

1. **Turn macFUSE on once.** In System Settings > General > Login Items & Extensions, open "File System
   Extensions" (in the view "By Category") and turn on both macFUSE and macFUSE (local). Nothing is
   mounted until you do. If they are not in the list, see "Problems".
2. **Give the daemon Full Disk Access.** macOS lets only programs with this permission read a USB disk,
   also when they run as root. In System Settings > Privacy & Security > Full Disk Access click `+`,
   press Cmd+Shift+G, enter `/usr/local/libexec/ntfs-macos/ntfsmacd`, and turn the new entry on. Then
   the daemon has to start again: run `sh ./setup.sh` ("Guided setup"), which does it when you press Return at its
   last step, or restart the Mac. The permission lets the daemon read every file on this Mac. It uses it only for
   disks that can hold NTFS; `ntfsmac doctor` also opens the system's privacy database to see if the
   permission is there, and reads nothing from it. Without it a USB disk stays with macOS, read-only, and
   `ntfsmac list` shows it `Failed` with the reason `disk_access`.
   **After every upgrade** do this step again: macOS ties the permission to one build of the daemon, and the old entry still
   looks turned on. Remove `ntfsmacd` from the list with the minus button and add it again.
3. **Check the installation.**

   ```sh
   ntfsmac doctor
   ```

   Every line should begin with `ok`. The sentence after `problem` says what is wrong; `unknown` means that it
   could not be found out. The command also works when the daemon does not run, and then shows less. A finding about the macFUSE extension is step 1, one about Full Disk
   Access is step 2.
4. **Attach an NTFS drive.** When the daemon runs it takes over the drive before Apple's own
   read-only NTFS driver does, probes it (read-only) and mounts it under `/Volumes`. A clean volume
   mounts read/write. A volume that is dirty, hibernated (Windows Fast Startup), has an unclean log,
   or was left open by an earlier session of this product mounts read-only. Eject in Finder: this
   also ejects the disk, unless another volume on it is in use. A notification, if macOS shows it, says which.
   `ntfsmac unmount` only unmounts the volume; the disk stays attached. A drive that is connected when the Mac starts, or plugged in at the
   login window, is mounted when a user logs in: until then `ntfsmac list` shows it `Failed` with
   the reason `no_console_user`, and nothing needs to be done. A `ntfsmac mount` made while nobody
   is logged in waits the same way and is carried out at login as asked (`--ro` stays read-only);
   the command itself exits 1 then, because nothing is mounted yet, and says that nobody is logged in.
   What happens to a mounted volume at
   logout and at fast user switching is not examined yet; unmount it first
   ([LIMITATIONS.md](LIMITATIONS.md)).
5. **Commands.** `ntfsmac` talks to the daemon; BSD names such as `disk4s1` come from `list`.

   | Command | What it does |
   |---|---|
   | `ntfsmac list` | show NTFS volumes |
   | `ntfsmac status <bsd>` | show one volume and its last check. [REASONS.md](REASONS.md) explains every reason word |
   | `ntfsmac mount [--ro] <bsd>` | mount a volume (read-only with `--ro`). It waits up to 3 s and exits 0 when the volume is mounted, 1 when this mount failed or could not start (the reason and the volume are printed on stderr), and 0 with `result: started` when the mount is still in progress or has not begun yet; `ntfsmac list` then shows the final state |
   | `ntfsmac unmount [--force] <bsd>` | unmount a volume |
   | `ntfsmac doctor` | check the installation |
   | `ntfsmac setup-check` | the same check of the setup for a script: one line of fixed words for each condition ([REASONS.md](REASONS.md), "Setup conditions"), exit status 0 when all are `yes`, else 1 |
   | `ntfsmac --version` | show the version of this command and its protocol number (`ntfsmac <version>, protocol 1`); the daemon is not asked |
   | `sudo ntfsmac journal-clear [--label TEXT --serial HEX8] <bsd>` | clear a session journal entry (administrator) |
   | `sudo ntfsmac repair --clear-dirty [--label TEXT --serial HEX8] <bsd>` | clear the dirty flag (administrator) |
   | `sudo ntfsmac repair --sync-mirror [--label TEXT --serial HEX8] <bsd>` | repair a stale MFT mirror (administrator) |

   `journal-clear` and `repair` ask for the label shown by `list` and the last 8 hex digits of the
   serial. They need `sudo` in the current release. Use them only when you know why a volume is
   read-only; Windows `chkdsk` is the safer way to make a volume clean again.
6. **Always unmount or eject before you unplug.** Unmount writes all data the file system
   received and asks the drive to flush; whether the drive confirmed it is shown by the session
   report ([LIMITATIONS.md](LIMITATIONS.md), N1 to N5). If unmount says the volume is busy, close the
   programs that use it; `--force` unmounts anyway, and the volume may then be mounted read-only next time.
   Do not unplug the disk while `ntfsmac list` shows any volume on it as `Unmounting` or with a
   mount point, or while another volume on it is mounted. If `ntfsmac list` cannot reach the daemon,
   it does not tell you that the disk is free. After a read/write mount `ntfsmac` sends a
   notification. Only one that says "all data written" means that the session ended cleanly. macOS
   may not show it, and a missing one says nothing, good or bad. A volume that was mounted read-only
   has no such notification.
   An unmount after heavy writes can take an hour or more: wait as long as you can. Only if it still
   does not end, shut down the Mac and unplug the disk when the Mac is off. This stops the unmount:
   data that was not written yet can be lost, and the volume may then be mounted read-only next time.

`diskutil mount` is not routed to this product; use `ntfsmac mount`.

## The app

`ntfs-macos` in the Applications folder shows what the service does. It also has an item in the menu bar.

| Page | What it shows |
|---|---|
| Disks | Each NTFS disk: read and write or read-only, the reason, the free space, and buttons to mount, unmount and show it in Finder. To eject the disk, use Finder |
| Activity | How fast each disk reads and writes, and what happened since the app was opened |
| Setup | The steps of the setup and which are done. The first open one says what to do and has the buttons for it. The other checks of `ntfsmac doctor` are below, and "Copy Report" copies all of it as text for a request for help |
| Settings | Whether attached disks are mounted for writing or read-only, and whether the app opens when you log in |

When it is opened for the first time, macOS asks whether `ntfs-macos` may send notifications. They tell you how a disk was
mounted, when all data was written, and when something went wrong. A click on one opens the app.
Until you have answered, macOS may show them as notifications of Script Editor, and a click then opens that program.

When it is started and something is left to do, the app opens this page by itself, for example after an update that needs Full Disk Access again. You
can close it and go on later. The report has no names of disks, no serial numbers and no name of a person.

The disks work without the app: you can quit it at any time. It runs as your user and never opens a disk. The setting for
attached disks counts for the whole Mac, so macOS asks for an administrator, and no NTFS disk may be mounted then.
Disks that are still attached are mounted again in the new way: unplug nothing that is mounted.
Repairs (`ntfsmac repair`, `ntfsmac journal-clear`) are not in the app.

## Read-only automount

By default a clean volume is mounted read/write when you attach it. To have every attached volume
mounted read-only instead (no journal entry, no dirty flag, nothing written to it) until you run
`ntfsmac mount` for it, choose it in the app ("Settings"), or unmount every NTFS disk and run:

```sh
sudo /usr/local/libexec/ntfs-macos/ntfsmac automount ro
```

`automount auto` goes back to the default, and `ntfsmac automount` shows the setting. Disks that are still attached
are mounted again in the new way. The command writes the file
`/var/db/ntfs-macos/automount-mode` and starts the daemon again.

The daemon reads the file only when it starts. The file must contain exactly `ro` or `auto` (a final
newline is allowed) and be a regular file owned by root that group and others cannot write. A file that is not like that also gives read-only automount, and the daemon log
`/var/log/ntfsmacd.log` says why.

The setting survives upgrades: the file is not part of the package. `uninstall.sh` keeps it;
`uninstall.sh --purge-state` removes it with the rest of `/var/db/ntfs-macos`. Do not edit
`/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist` for this: every upgrade replaces that file.
An earlier release documented an argument `--automount-mode=ro` in it; when you upgrade an install
whose plist has that argument, the installer writes `ro` into the file once (if the file is not
there yet) and says so in `/var/log/install.log`.

## Update

In the app, "Settings" shows whether there is a new version. The app looks once a day while it is open, until you turn off
"Look for a new version once a day"; "Check Now" looks at once. The app then asks GitHub for the list of releases, and GitHub sees the address of your network. The app uses
the network for nothing else. A preview is offered only when you have a preview.

"Install…" downloads the release, checks the signature of `SHA256SUMS` with the key that came with your installed version, and
compares the package with it. So a changed key on GitHub does not help an attacker here; what is said about a "frozen latest" above stays
true. Unmount NTFS disks first: the app does not start an update while it sees one that is mounted. When the service does not answer, the
package itself unmounts the disks, and refuses while one is in use. macOS asks for an administrator. Then give Full Disk
Access again; the app leads you through it.

By hand, an update is the same as an installation: download, check, and run `setup.sh` or `installer`.

## Uninstall

### In the app

Open the app, then "Settings" and "Uninstall ntfs-macos…". The page says what goes and what stays, and has one question: whether
to delete the list of unsafe disks, the setting for attached disks and the log too. macOS then asks for an administrator, and the app runs the
installed `uninstall.sh`. At the end the app looks whether something of ntfs-macos is left, names it, and leads to the
two things that only you can remove: the entry `ntfsmacd` in Full Disk Access, and macFUSE. VoiceOver cannot read this last
page, because macOS gives no information about an app whose files are gone. Use the Terminal then; it says the same.

What is in `/Applications` is only a link. If you drag it to the Trash, the service stays and NTFS disks keep working. To remove
the rest, open `/Library/Application Support/ntfs-macos/ntfs-macos.app`, or use the command below.

### In Terminal

Use the `uninstall.sh` that came with the release you downloaded, after checking it against the
release's `SHA256SUMS` (previous sections), from the directory that holds both:

```sh
shasum -a 256 -c SHA256SUMS
sudo sh ./uninstall.sh
```

`sh ./setup.sh --uninstall` does the same: it compares both files with `SHA256SUMS`, asks once, runs `uninstall.sh`, and
says what only you can remove.

The installed copy, `sudo /usr/local/libexec/ntfs-macos/uninstall.sh`, does the same and is a
convenience. If a directory above it were not root-only, another user could have replaced it, so
the checked copy is the safer one.

The script reads the manifest next to it and removes exactly the paths that it lists: the files
above with the app, the launchd job (it is booted out first) and the authorization right. Before the job is
booted out it unmounts the NTFS volumes that ntfs-macos has mounted; while one is in use (a program
has a file open there, or a copy to it runs) it stops with nothing removed and names the volume:
quit the program or wait for the copy to end, eject the volume in Finder, then run it again.
`--dry-run` names the volumes it would unmount. It checks every path
first and stops with nothing removed if one lies outside the directories that the manifest names,
or if a directory above one of them is a symbolic link or is not owned by root and protected from
other users. It names that directory; fix it, then run the script again.
`--allow-unsafe-ancestors` removes the rest anyway, but never a path below such a directory: those
are kept and named, and the script exits 1. A directory is removed only if it is empty afterwards.
For a package installed with `installer` it also removes the files of the package receipt
(`org.ntfs-macos.pkg.v2`, and `org.ntfs-macos.pkg` of the earlier layout, including the
pre-release's documents in `/usr/local/share/doc/ntfs-macos`) and then each receipt. Add
`--dry-run` to see what it would remove without removing anything. `--old-receipt` removes only
what is left of the earlier layout and keeps the current install.

The journal of unsafe volumes (`/var/db/ntfs-macos`) and the daemon log stay unless you add
`--purge-state`. Keep them if you may mount a volume again: the journal is what makes the next
mount read-only after an unclean session.

macFUSE stays installed. Remove it with its own uninstaller if you no longer need it.

## Build from source

Use this if you want a package or an install you built yourself, which is also the way around the
Gatekeeper block on an unsigned package.

Prerequisites: a Mac with macOS 27 on Apple silicon, macFUSE 5.5.0 or newer installed (the worker
links its `libfuse`), Xcode command line tools, CMake 3.28 or newer, pkgconf, and Ninja (optional).
Check with `scripts/bootstrap.sh --install`; it installs nothing.

```sh
git clone https://github.com/kurok/ntfs-macos.git
cd ntfs-macos
scripts/bootstrap.sh --install       # checks the prerequisites
scripts/fetch-deps.sh ntfs-3g        # downloads the pinned NTFS-3G tarball and checks its SHA-256
packaging/dev-install.sh             # builds, installs and loads the job; run as your own user
ntfsmac doctor
```

`dev-install.sh` calls `sudo` for the install steps and installs the layout of
`packaging/manifest.txt`. To build the `.pkg` instead of installing, use `packaging/build-pkg.sh`
(output in `dist/<label>/`); `scripts/release-local.sh` does that in a disposable virtual machine and
tests the result. Details of both, and of the unsigned path, are in
[packaging/README.md](../packaging/README.md).

The binaries are licensed under GPL-2.0-or-later. A release lists the commit it was built from
(`source` in `BUILD-INFO`) and its tag. The corresponding source is the source release archive
`ntfs-macos-<label>-source.tar.gz`, which is published next to every binary package (criterion 6.5,
T-M6-05). It holds, under one directory `ntfs-macos-<label>-source/`:

- the file set that the build got, as one git tree (its id is in `SOURCES.txt`): the release commit's
  tree, or, for a build with `--allow-dirty` and for a host build, the tree of the tracked files, the
  force-added ignored files and the new files that are not ignored, with their contents as they were
  when the build started (the sources, the build scripts, the documents),
- the NTFS-3G patch series in `third_party/patches/ntfs-3g/`,
- the unmodified NTFS-3G release tarball in `third_party/cache/`, the one pinned in
  `third_party/deps.lock`,
- `SOURCES.txt`, which states the GPL licence and the corresponding-source statement and lists the
  base commit, the tree id, whether the tree differs from the commit (dirty) with the changed paths,
  the tarball digest, the patches and the git version.

macFUSE (libfuse and its headers) is a system prerequisite and is not part of the archive; install
macFUSE 5.5.0 or newer from <https://macfuse.github.io/> first. The build finds it with
`pkg-config fuse`.

`scripts/make-source-release.sh` makes the archive, checks the tarball against its pin (it never
downloads), and writes the archive and its line in `SHA256SUMS` into `dist/<label>/`.
`scripts/release-local.sh` makes that tree once before it builds, gives it to the build (sent to the
VM, or extracted and built on the host, never the live working tree), and archives the same tree id
after the build for the commit it read at the start. An edit made during the build changes neither.
If the archive fails, or `HEAD` moved, it removes the package, so a package never exists without its
source. A tree that differs from the commit gets the label suffix `.dirty` in the label, `BUILD-INFO`
and `SOURCES.txt`. `packaging/sign-and-notarize.sh` checks the archive against its `SHA256SUMS` line,
copies it into the signed output set and lists it in the new `SHA256SUMS`, so the signed release has
it too. The same tree and the same git version give the same bytes. To build from it:

```sh
tar -xzf ntfs-macos-<label>-source.tar.gz
cd ntfs-macos-<label>-source
shasum -a 256 third_party/cache/ntfs-3g_ntfsprogs-*.tgz      # equals the pin in third_party/deps.lock
# base commit, its time and the label are in SOURCES.txt; the label names the package
NTFSMAC_SOURCE_REV=<base commit> SOURCE_DATE_EPOCH=<commit time> packaging/build-pkg.sh --label <label>
```

The archive is not a git clone; `NTFSMAC_SOURCE_REV` makes `BUILD-INFO` of the package name the base
commit, and `SOURCE_DATE_EPOCH` (the commit time) is its date and the time of every file in the
package. Without the two variables `build-pkg.sh` reads both from `SOURCES.txt`; it never takes them
from a git repository that merely contains the extracted directory. A build from the archive gives the
same bytes as the released package only with the same work directory and user (the absolute build
path is in the debug map of the programs that link NTFS-3G) and the same toolchain image (the golden
VM: Xcode tools, SDK, macFUSE headers); see "Reproducibility" in
[packaging/README.md](../packaging/README.md). `packaging/dev-install.sh` reads the commit from git and records `unknown` here, so use
`build-pkg.sh` for a build from the archive.

## Problems

### macFUSE is not in the list of file system extensions

Seen on one Mac after an install of macFUSE 5.5.0 with Homebrew. Look again after each step, in System
Settings > General > Login Items & Extensions, in the view "By Category", at "File System Extensions".
In the view "By App" the switches may not work.

1. Restart the Mac.
2. Register the two extensions, as your own user without `sudo`, then restart once more:

   ```sh
   cd /Library/Filesystems/macfuse.fs/Contents/Resources/macfuse.app/Contents/Extensions
   pluginkit -a "$PWD/io.macfuse.app.fsmodule.macfuse.appex"
   pluginkit -a "$PWD/io.macfuse.app.fsmodule.macfuse-local.appex"
   ```

3. Install macFUSE again from <https://macfuse.github.io/>.

On that Mac the extensions could be turned on after step 2; which part of it helped is not known.
`ntfsmac doctor` says "macOS does not know the macFUSE file system extension" when the extension that
ntfs-macos uses, macFUSE (local), is missing, and "not approved" when it is there and turned off.

### Everything else

Open an issue at <https://github.com/kurok/ntfs-macos/issues>. Include the contents of
`BUILD-INFO`, your macOS version, your macFUSE version and the output of `ntfsmac doctor`. Do not
post the details of a security problem in a public issue; open an issue that asks for a private
contact instead.
