# Packaging

Local, unsigned developer packages (ADR-011 unsigned path). Packages are built in the git-ignored
`dist/` directory. Only the owner uploads a package, by hand, as a GitHub pre-release (ADR-015,
amended 2026-11-16); user instructions are in [docs/INSTALL.md](../docs/INSTALL.md).

## Build a package

```sh
scripts/release-local.sh --sign-key ~/path/outside/the/repo/release_key   # a release
scripts/release-local.sh --unsigned                                      # a test build, not published
```

| Stage | What happens |
|---|---|
| ci | `scripts/ci-local.sh --quick` on the host |
| build | `packaging/build-pkg.sh` in a disposable clone of the golden VM (macOS 27 + macFUSE), started without network; the build stops if the guest accepts a network login (see "Build guest" below). The host computes `SHA256SUMS` from the files it copied; the guest's own `SHA256SUMS` must agree |
| verify | a second fresh clone installs the package (preflight and postinstall run), checks that the daemon runs and `ntfsmac doctor`, runs `setup.sh --check`, which must know the installed build, runs each installed program, runs `uninstall.sh` and checks that nothing is left |
| sign | on the host, after every check: `scripts/sign-release.sh` signs `SHA256SUMS` into `SHA256SUMS.sig` and checks it against `packaging/release-signers` (see "Release signature" below). Skipped only with `--unsigned` |

Result: `dist/<label>/` with `ntfs-macos-<label>.pkg`, `setup.sh`, `uninstall.sh`, `BUILD-INFO`,
`SHA256SUMS` and, for a signed release, `SHA256SUMS.sig`. The label is `<version>` when `HEAD` carries the tag `v<version>`, else
`<version>-dev.<date>.g<commit>`. The working tree must be clean (`--allow-dirty` adds `.dirty` and
also sends the files that are not yet tracked and not ignored).

Options: `--sign-key FILE` or `--unsigned` (one is required; there is no default key), `--no-ci`,
`--no-verify`, `--keep-vm`, and `--host` to build on this Mac when macFUSE is installed here (no
verify stage). `ci-local.sh` (stage `package`) passes `--unsigned`.

## Release signature (T-M7-08, ADR-011 amendment 2026-11-26)

`SHA256SUMS` next to the package on the release page proves only that a download is intact: whoever
can replace the package there (a stolen GitHub token or account) replaces `SHA256SUMS` with it. So
`SHA256SUMS` is signed with an SSH key that the owner keeps off GitHub, and users check the signature
against the public key committed in [release-signers](release-signers), from a clone of the
repository (docs/INSTALL.md):

```sh
ssh-keygen -Y verify -f release-signers -I ntfs-macos-release -n ntfs-macos-release -s SHA256SUMS.sig < SHA256SUMS
shasum -a 256 -c SHA256SUMS --ignore-missing
head -1 SHA256SUMS
```

The `Good ... with ED25519 key SHA256:...` line of the first command names the key fingerprint;
the last prints `# release <label>`. What this proves and does not prove (trust on first use, a
"frozen latest"): docs/INSTALL.md, "What the signature proves".

```text
scripts/sign-release.sh --key FILE [--label L] [--signers FILE] DIR   # sign DIR/SHA256SUMS (release-local.sh does this)
scripts/sign-release.sh --verify [--signers FILE] DIR                 # check a release directory
```

`SHA256SUMS` of a release from `release-local.sh` has a first line `# release <label>` (shasum skips
it; it binds the label into the signed content, so an older signed release cannot be renamed) and
the lines of the package, `setup.sh`, `uninstall.sh`, `manifest.txt`, `BUILD-INFO` and the source archive, all
computed on the host. `sign-release.sh` requires exactly one label line and the line of
`ntfs-macos-<label>.pkg`, checks every file against `SHA256SUMS` (plain names only, each once),
refuses (sign and `--verify`, exit 1, naming the file) a plain file in the directory that
`SHA256SUMS` does not list, so every file of a release directory must be listed (`SHA256SUMS.sig`
and `release-signers` are exempt; subdirectories such as `signed/` and dot names are not looked at),
signs with `ssh-keygen -Y sign -n ntfs-macos-release`, verifies the result against
`release-signers` and prints the label and the fingerprint of the key that made the signature (from
the `ssh-keygen -Y verify` output) for the release notes. `--key` is the private key file, or the
public key file of a key held in `ssh-agent`. There is no default; a private key inside the
repository is refused. Exit 3 means `release-signers` has no key yet. `--signers` is for tests only.
A package signed and notarized by `sign-and-notarize.sh` gets a new `SHA256SUMS` without the label
line that lists all six files of `signed/`, `BUILD-INFO` included: run
`scripts/sign-release.sh --key FILE --label LABEL signed/` on that directory before publishing it
(`--label` adds the label line). `release-local.sh --sign-key` refuses
`--host`, `--no-verify` and `--allow-dirty`: a signed release is built in the isolated VM from a
committed tree and verified. Unit test: U-PKG-10 (`ctest -R packaging.release_signing`), with a
throw-away key in a temporary directory; it also runs every command of this section and of
docs/INSTALL.md "Download and check" as written.

### Release signing key (owner, once)

Owner decision 2026-11-27: an Ed25519 SSH key with a passphrase (not on a hardware key), made and kept
only by the owner on the release Mac, fingerprint `SHA256:9HTpLUcepKXtepwwMAcSywIMm4mwE1o/NhHH3WbahVQ`,
in `release-signers` since 2026-11-27. The rule stays: the private key is kept only by the owner,
on the release Mac or in `ssh-agent`, never in the repository, a VM, a script default or GitHub (not
as an SSH or signing key of the GitHub account either, so a stolen GitHub login cannot replace it).

1. Make the key, outside the repository (the owner runs this; no script does):

   ```sh
   ssh-keygen -t ed25519 -C ntfs-macos-release -f ~/.ssh/ntfs-macos-release
   ```

   (`-t ed25519-sk` for a FIDO hardware key.)
2. Add its public key to `packaging/release-signers` as one line, and commit it with a signed commit
   if you sign commits:

   ```sh
   printf 'ntfs-macos-release namespaces="ntfs-macos-release" %s\n' "$(cut -d' ' -f1,2 ~/.ssh/ntfs-macos-release.pub)" >>packaging/release-signers
   ssh-keygen -lf ~/.ssh/ntfs-macos-release.pub
   ```

   The second command prints the fingerprint (`SHA256:...`). (`ssh-keygen -lf` does not read the
   allowed-signers format of `release-signers` itself.)
3. Publish the fingerprint in every release's notes ("Signing key fingerprint",
   [docs/releases/TEMPLATE.md](../docs/releases/TEMPLATE.md)) and, so that a first-time user does not
   have to trust GitHub alone, at a place that the GitHub account does not control. Where, and
   whether to also publish a statement of the current version there (the only way to detect a
   "frozen latest"), is the owner's decision, pending. Until then the signature protects only users
   who already have an earlier copy of the key (docs/INSTALL.md).
4. Release with `scripts/release-local.sh --sign-key ~/.ssh/ntfs-macos-release`, or with the key in
   `ssh-agent`: `--sign-key ~/.ssh/ntfs-macos-release.pub`.

Release tags are not signed (decision 2026-11-27, ADR-011): `SHA256SUMS.sig` is the check.

A key change (a new or lost key) is a commit to `release-signers` and a note in the next release;
remove the old line only when no supported release is signed with it.

## Build guest (T-M7-17)

The golden VM is the base image with its public login `admin`/`admin`, passwordless `sudo`, and
Remote Login (TCP 22) and Screen Sharing (TCP 5900) on. `release-local.sh` therefore:

- starts the build clone with `vm/macos/tart.sh run --no-network`: its network interface is wired to
  a socket that a host process drains (`tart run --net-fd`), so the guest gets no address and nothing
  on this Mac or the shared NAT network can connect to it. The build needs no network: the tree and
  the verified NTFS-3G tarball are sent over `tart exec`;
- turns Remote Login, Screen Sharing, Remote Management and the Kerberos KDC off in that clone and
  checks, before the build and again before copying the result, that no TCP socket in the guest
  listens beyond loopback (any port), that the host cannot connect to TCP 22, 5900 or 3283, and that
  the guest has no address and no default route over a real interface
  (`vm/macos/guest-login-check.sh --close --isolated`); otherwise it stops with no package;
- computes `SHA256SUMS` on the host from the copied files and requires the guest's `SHA256SUMS` to
  agree. The checksum proves the copy, not the build: the build is trusted because the guest was
  closed and isolated, and the host signs only after these checks;
- accepts only plain files from the guest (no links, directories or dot files), and only those its
  `SHA256SUMS` lists plus `BUILD-INFO`; the published `SHA256SUMS` is the host's: the label line, the
  guest-listed files and `BUILD-INFO`. A guest command that fails or prints nothing is an error,
  never a pass.

The verify clone keeps the shared network (it is a test VM: it only installs the package that was
already checksummed on the host; nothing it does reaches `dist/`). The golden VM is never changed
here; provisioning a new one turns the logins off (`vm/macos/provision-golden.sh`, docs/VM_SETUP.md).

## Source release archive (T-M6-05)

The GPL requires the corresponding source with every binary. `scripts/release-local.sh` therefore
runs `scripts/make-source-release.sh` on the host after the package build and puts
`ntfs-macos-<label>-source.tar.gz` into `dist/<label>/` next to the package, with its line in
`SHA256SUMS`. Publish the two together (ADR-015).

```sh
scripts/make-source-release.sh [--label L] [--out DIR] [--rev COMMIT] [--tree TREE] [--allow-dirty] [--worktree]
```

- The archive is the corresponding source of what was built: one git tree. `release-local.sh` makes
  the tree before the build (`scripts/lib/tree.sh`: the commit's tree, or with `--allow-dirty` and for
  the host build the file set of `git ls-files --cached --others --exclude-standard` with the
  working-tree contents, force-added ignored files included, no line-ending conversion, an untracked
  nested repository refused), gives it to the build (sent to the VM, or extracted and built on the host,
  so no cached CMake state of the working tree and no later edit reaches the build), and passes the same
  id as `--tree`. Standalone, the script uses the commit's tree, or with `--allow-dirty` or `--worktree`
  the working-tree set. Plus the pinned NTFS-3G tarball from `third_party/cache` and `SOURCES.txt`
  (licence, corresponding-source statement, base commit, tree id, dirty flag and changed paths, git and
  git version and the built-in gzip, the macFUSE prerequisite), under `ntfs-macos-<label>-source/`.
- A tree that differs from the commit is dirty: the label gets `.dirty` (also for untracked files on
  the host), and `BUILD-INFO` and `SOURCES.txt` agree.
- Standalone it refuses uncommitted changes to tracked files unless `--allow-dirty`, and an untracked
  `*.patch` in the patch directory unless the working-tree set is archived. `--rev` is the commit
  that was built; the script refuses if `HEAD` is another commit. `release-local.sh` passes it.
- It verifies the tarball against `third_party/deps.lock` and refuses on a mismatch. It never
  downloads: if the tarball is missing it prints `scripts/fetch-deps.sh ntfs-3g` and exits 1. It also
  checks that every patch the series README lists as applied is in the archive.
- Same tree and same git version give the same bytes: the commit time on every entry, owner 0/0,
  modes with umask 022, compressed by git's built-in gzip (`tar.tar.gz.command=git archive gzip`, no
  name, no time, not the system gzip).
- `--rev` is strict on purpose: if `HEAD` is not the commit that was built, the script refuses, even when
  only a later commit was added.
- If it fails in `release-local.sh`, the package is removed from `dist/<label>/`.
- `sign-and-notarize.sh` requires the archive and `SHA256SUMS` next to the unsigned package, checks the
  archive, like the rest of its input set, against its line (`shasum -a 256 -c`), and copies it, with
  its line, into the signed output.
- The label logic is `scripts/lib/label.sh`, shared with `release-local.sh`; `--label` overrides it.
  A default label has the current date; pass `--label` for a reproducible name.
- Test: U-PKG-06 (`ctest -R packaging.source_release`).

## Reproducibility (T-M6-04, criterion 6.2)

```sh
scripts/repro-check.sh                       # builds HEAD twice; the tree must be clean
scripts/repro-check.sh --allow-dirty         # the working tree instead (label ends in .dirty)
scripts/repro-check.sh --compare DIR_A DIR_B # only compare two outputs of build-pkg.sh (host, no VM)
```

The check packs the commit once on the host as `release-local.sh` packs it (`git archive` of the
commit's tree, or with `--allow-dirty` of the `scripts/lib/tree.sh` file set, with `tar.umask=022`,
`core.autocrlf=false`, `core.eol=lf`, plus the pinned NTFS-3G tarball; nothing is downloaded) and
builds that tar twice with `build-pkg.sh`, each time in a FRESH clone of the golden VM, as
`release-local.sh` does: same guest paths (`~/ntfsmac/tree`, `~/ntfsmac/work`),
same label `<version>-repro.g<commit>`, same `NTFSMAC_SOURCE_REV` and `SOURCE_DATE_EPOCH`. The two
builds run one after the other in one VM slot; each clone is deleted after its build. It then
compares, on the host, the `.pkg` files, the members of the product archive (`pkgutil --expand`)
and its xar table of contents, every payload file (`pkgutil --expand-full`: type, mode, sha256; a
Mach-O file that differs is compared again without its code signature, with `LC_UUID` zeroed, by its
debug-map entries together with every segment but `__LINKEDIT`, and by its strings, to name the cause;
another differing non-text file is `binary-content`), the Bom with and without times, the
package scripts, and `BUILD-INFO`, `setup.sh`, `uninstall.sh`, `manifest.txt` and `SHA256SUMS`. It prints one
row per item and exits 0 only when every difference has a cause of the allow-list in the script
(each rule has a comment there). Unit test: U-PKG-07 (`ctest -R packaging.repro_check`); the check
itself is I-PKG-07 in [docs/TEST_STRATEGY.md](../docs/TEST_STRATEGY.md).

What the build does for it (`build-pkg.sh`, `build-ntfs3g.sh`):

| Choice | Why |
|---|---|
| `SOURCE_DATE_EPOCH` = commit time of the built commit. `release-local.sh` (VM and host build) and `repro-check.sh` pass it with `NTFSMAC_SOURCE_REV`, since the extracted trees have no `.git`. Otherwise `build-pkg.sh` takes both from git only when the tree is the top of its own repository (an archive extracted inside another repository never borrows its commit), else from the `NTFSMAC_SOURCE_REV=` and `SOURCE_DATE_EPOCH=` lines of a source archive's `SOURCES.txt`, else the revision is `unknown` and the date is the current time, which `BUILD-INFO` then calls the build time. `--source-info` prints what it would use | one date for everything below; the compilers use it for `__DATE__`/`__TIME__` (not used by the product or NTFS-3G today) |
| `BUILD-INFO` line `source-date` (the commit time) instead of `built` (the build time) | the build time made `BUILD-INFO`, its Bom entry and the Payload differ |
| every payload file and both scripts get the time `SOURCE_DATE_EPOCH` (`touch -h -t`) before `pkgbuild` | `pkgbuild` copies modification times into the Bom and the cpio headers of Payload and Scripts (it writes 0 for device and inode numbers itself) |
| `ZERO_AR_DATE=1` (exported by both scripts; part of the `build-ntfs3g.sh` stamp, not of `--print-key`) | NTFS-3G builds with `-g`; ld writes the modification time of each object into the debug map (`N_OSO` stabs) of `ntfs-3g`, the ntfsprogs, the probe and volmark (these link libntfs-3g objects). Those dates changed the binary, so its `LC_UUID`, its signing identifier (derived from the UUID) and its cdhash |
| no linker option for the UUID | ld already makes `LC_UUID` a hash of the output; with equal input it is equal |
| no `-ffile-prefix-map`/`-fdebug-prefix-map`, no `-oso_prefix` | the build directory is the same in every clone; for NTFS-3G a `CFLAGS` value would replace its default `-g -O2` and change the deps key (`--print-key`) of `run-inputs.sh` |
| no sorting of the payload | `pkgbuild` has no option for the order; equal trees give the same order |

Gate result, 2026-11-27, clean commit 811c186 (no `--allow-dirty`): 28 identical, 3 differ, all allowed
(`xar-toc-times`, `sums-follow-pkg`), exit 0; log `tests/results/evidence/pkg-release/2026-11-27-811c186/i-pkg-07.txt`.

Earlier result, 2026-11-26, commit d64f32d with these changes (`--allow-dirty`, not recorded), golden VM macOS 27.2 with
macFUSE 5.5.0 (libfuse 2.9.9): 28 items identical, 3 differ, all allowed, exit 0. Identical: every
payload file (`ntfsmacd`, `ntfsmac`, `ntfsmac-worker`, `ntfsmac-probe`, `ntfsmac-volmark`, `mkntfs`,
`ntfsfix`, `ntfsinfo`, `ntfslabel`, the sandbox profiles, the plist, `cli-requirement`,
`BUILD-INFO`, `COPYING`, `README.md`, `manifest.txt`, `uninstall.sh`), so every `LC_UUID` and cdhash;
the Bom, PackageInfo, Payload and Scripts archives, `Distribution`, and `BUILD-INFO`,
`uninstall.sh` and `manifest.txt` of the output directory. The differences:

| Item | Cause (rule) |
|---|---|
| xar table of contents of the `.pkg` | `xar-toc-times`: productbuild records the archive creation time and, per member, the inode, device, atime, mtime, ctime and Finder creation time of its own scratch files; there is no option to fix them. It also records the uid, user, gid and group that ran the build (the same in every clone; a build by another user differs there too). Every member is byte-identical and the tables are equal without these fields |
| the `.pkg` file | the same (`xar-toc-times`); the table of contents is compressed and checksummed at the start of the file |
| `SHA256SUMS` | `sums-follow-pkg`: only the line of the `.pkg` |

Before these changes (same check, run at e7fc055, whose build-pkg.sh and build-ntfs3g.sh are those of
d64f32d; T-M6-05 changed only how release-local.sh packs the tree): 17 identical, 14 differ, none
allowed. The four ntfsprogs, the worker, the probe and volmark differed in 26 to 31 debug-map
timestamps each, and with them in `LC_UUID`, signing identifier and cdhash (`macho-oso-mtime`);
`BUILD-INFO` in the payload and in the output directory differed in the `built` line
(`buildinfo-date`); so did the Bom, the Payload, the xar table of contents, the `.pkg` and
`SHA256SUMS`. `ntfsmacd` and `ntfsmac` were already identical (no `-g` objects).

Limits: the absolute build directory (`/Users/admin/ntfsmac/work/...`) is in the debug map of the
programs that link NTFS-3G objects, so a build with another `--work` or user (or `--host`) differs
there. The toolchain is an input: equal results need the same golden VM (Xcode tools, SDK, macFUSE
headers). `release-local.sh` puts the UTC date into its label (`-dev.<date>.`), so two of its runs on
different days differ in the file name, `Distribution` and `BUILD-INFO`; `repro-check.sh` uses a
label without a date.

## Install

Prerequisite: macFUSE 5.5.0 or newer, installed and turned on in System Settings.

```sh
sudo installer -pkg dist/<label>/ntfs-macos-<label>.pkg -target /
```

The package is not signed with a Developer ID or notarized, so Gatekeeper blocks a double-click
in Finder; use `installer` as above (see "Unsigned packages" below).

The package installs exactly the `dir` and `file` entries of [manifest.txt](manifest.txt), the same
set as `dev-install.sh`, with the manifest's modes and root:wheel. Everything root runs or reads is
in root-only directories; nothing goes into a directory that may belong to a user (a Homebrew
`/usr/local/bin` or `/usr/local/share`):

| Path | Content | Mode |
|---|---|---|
| `/usr/local/libexec/ntfs-macos/` | `ntfsmacd` (daemon), `ntfsmac` (the CLI, ad-hoc signed with the hardened runtime), `ntfsmac-worker` (NTFS-3G with the patch series), `ntfsmac-probe`, `ntfsmac-volmark`, `mkntfs`, `ntfsfix`, `ntfsinfo`, `ntfslabel`, `uninstall.sh` (0755); `manifest.txt` (0644) | dir 0755 |
| `/Library/Application Support/ntfs-macos/` | `cli-requirement` (written by postinstall), `sandbox/probe.sb`, `sandbox/volmark.sb`, `sandbox/worker.sb`, `doc/COPYING`, `doc/Unicode-3.0.txt`, `doc/README.md`, `doc/BUILD-INFO` (0644) | dirs 0755 (`.`, `sandbox`, `doc`) |
| `/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist` | the launchd job | 0644 |
| `/usr/local/bin/ntfsmac` | optional symbolic link to `/usr/local/libexec/ntfs-macos/ntfsmac`, made by postinstall (see below) | link |

The documents are in `/Library/Application Support/ntfs-macos/doc` rather than in
`/usr/local/libexec/ntfs-macos/doc`: `/Library` and `/Library/Application Support` are the system's
own root-owned directories on every Mac, Homebrew never changes them, and the project already owns
`/Library/Application Support/ntfs-macos` (the profiles and the requirement), while `libexec` is for
programs. There is no `LICENSES/` directory in the package: `COPYING` is the licence of all the
code it ships, and `Unicode-3.0.txt` is the notice that the Unicode License v3 asks for, because
the probe, the daemon and the worker contain tables generated from Unicode data. The daemon
makes `/var/db/ntfs-macos` (journal) and launchd writes `/var/log/ntfsmacd.log`; both are state
that `uninstall.sh` keeps unless `--purge-state` is given.

The package scripts run as root and log to `/var/log/install.log` (lines `ntfs-macos preinstall:`
and `ntfs-macos postinstall:`):

- `scripts/preinstall` refuses the install, with the reason, on another volume than `/`, on macOS
  older than 27 or not arm64, without macFUSE, with macFUSE older than 5.5.0 (its
  `CFBundleShortVersionString`, else `CFBundleVersion`) or without its `libfuse.2.dylib`, when a
  path of the manifest exists although no install of ours is recorded (no receipt
  `org.ntfs-macos.pkg.v2` or `org.ntfs-macos.pkg`, no developer install), when such a path is a
  symbolic link, and when a directory above an installed path is a symbolic link or is not
  root-only (those are `/usr/local/libexec`, `/usr/local`, `/usr`, `/Library` and their parents;
  a user-owned `/usr/local/bin` or `/usr/local/share` does not stop the install). The path is
  walked from `/` down and no link is followed, so a link at `/usr/local/libexec` is refused even
  when it points to a root-only directory, and so is a user-owned `/usr/local` that holds it
  (audit M6-F01). A refusal names the directory, quoted for reading only, and says in words what
  to change; it never suggests a command built from a path (audit M6-F06).
  **Owner decision 2026-11-26:** it also refuses when another NTFS driver is installed:
  `ufsd_NTFS.fs` of Paragon, `tuxera_ntfs.fs` of Tuxera, any other `*ntfs*.fs` in
  `/Library/Filesystems` except Apple's `ntfs.fs` and our own `ntfsmac*` names (the same rule as
  the daemon's conflict detection), or an `*ntfs*.kext` in `/Library/Extensions`. The earlier design
  warned, installed and set passive mode (ARCHITECTURE.md section 8.4); the daemon still goes
  passive when such a bundle is installed later (not for a kext-only driver: a known gap, ARCHITECTURE.md
  section 8.4).
  **Owner decision 2026-11-26 (issue #10):** it also refuses a downgrade: when this package's
  version (`packaging/build-pkg.sh` writes it into the `new_version` line of the script) is older
  than the installed one. The installed files, not the receipt alone, are compared (owner decision
  2026-12-10, T-M7-48): preinstall reads both the receipt `org.ntfs-macos.pkg.v2` (`pkgutil
  --pkg-info`) and the installed `BUILD-INFO` (of a package or of a developer install, which leaves
  the receipt as it is), and the newer readable one decides; the refusal and the log line name both
  sources when both are there, and a source whose version cannot be read is named and the other one
  decides. The check runs before
  the daemon is stopped, so a refusal changes nothing; the same version installs again. An older
  daemon does not read the format-2 session journal (ADR-006 amendment), so after a downgrade a
  volume left open could be mounted read/write (ADR-011 amendment). The same root-safety rules
  apply: `BUILD-INFO` is read only when it is a regular root-owned file in a root-only directory
  chain, and only a version that is 1 to 4 numbers is compared or shown. The project version is
  0.2.0 from this change on, so every later package orders above every earlier one. A package
  built before this change (0.1.0, the published pre-release included) has no such check in its
  own preinstall, so installing it over a newer ntfs-macos cannot be refused; the on-disk dirty
  flag set for every read/write session still makes a volume left open mount read-only until
  Windows checks it.
- An install of ours is upgraded. The launchd plist is a payload file, so the upgrade replaces it.
  The read-only automount setting therefore lives in the root-only file
  `/var/db/ntfs-macos/automount-mode` (content `ro` or `auto`), which is not payload: set it with
  `echo ro | sudo tee /var/db/ntfs-macos/automount-mode` and restart the daemon with no NTFS volume
  attached (`sudo launchctl kickstart -k system/org.ntfs-macos.ntfsmacd`); upgrades keep it,
  `uninstall.sh` keeps it and `uninstall.sh --purge-state` removes it (ARCHITECTURE.md section
  3.6, owner decision 2026-12-02, T-M7-22). Before the daemon is stopped, preinstall reads the
  installed plist once, only when it is a regular file owned by root in a root-only directory:
  when the last automount entry of `ProgramArguments` after the program path is exactly
  `--automount-mode=ro` (the earlier way to set it; the last one counts, as in the daemon), it
  writes the fixed text `ro` into that file when the file is not there yet and the directory is
  root-only, checked and written at its real path `/private/var/db/ntfs-macos` (a new file made by
  `mktemp` in that directory, mode 0644, renamed into place; the log line is "kept the read-only
  automount setting of the earlier plist in /var/db/ntfs-macos/automount-mode"). A last
  `--automount-mode=auto` and every other entry are named in the log and not kept. This is the
  only file that preinstall writes; it may already be written when the upgrade is then refused
  for a volume in use.
- Then preinstall unmounts the NTFS volumes that the running
  daemon's workers serve, each by a plain unmount (never a forced one), with up to 3 tries 2 s
  apart (T-M7-26). An idle volume is unmounted cleanly and the new daemon mounts it again. After
  each unmount preinstall waits, up to 15 s, until the running daemon has ended the session: the
  volume's worker has exited and, for a read/write mount, the session journal entry of its device
  is gone, which the daemon removes only at a clean end. The entry is found before the unmount in
  `/var/db/ntfs-macos/journal`: a regular file with an entry name whose `mount` line holds the hex
  of the device path, and of several such files the newest (largest `created`). An unclean session
  keeps its entry, so an older entry may name the same device for another volume, or for this
  volume while it is mounted read-only; those are not waited for. A read-only mount, or one
  without an entry, waits only for the worker. The session counts as clean
  only when the Disk Arbitration report of the unmount reaches the daemon before it is told to
  stop (ARCHITECTURE.md section 7); stopping it earlier made the idle volume mount read-only after
  the upgrade (`dirty_flag_journal`). A volume in use
  (a program has a file open there, or a copy runs) cannot be unmounted, and the upgrade is
  refused: the log names the volume and the error of each failed `umount`, nothing is installed or
  removed, and the daemon keeps running (volumes that this check unmounted before it met the busy
  one are named too; attach them again or run `ntfsmac mount`). Quit the program or wait for the
  copy to end, eject the volume in Finder, then run the installer again. A session that has not
  ended within 15 s refuses the upgrade the same way. `dev-install.sh` reads the journal through
  `sudo`; if it cannot, it says so and waits for the worker only. The volumes are found from the `ps` lines of
  the installed worker (`/usr/local/libexec/ntfs-macos/ntfsmac-worker /dev/fd/N /Volumes/LEAF -o
  OPTIONS`), only for processes that descend from the running daemon (the pid that `launchctl
  print` gives for the job; a look-alike process of a user is ignored), only below `/Volumes` and
  only while the mount table lists them as macfuse mounts; if `ps` or `mount` fails the upgrade is
  refused. `ps` runs with `LC_ALL=en_US.UTF-8`, so a non-ASCII name such as `/Volumes/Café`
  appears as the mount table prints it (in the C locale `ps` would show `/Volumes/CafM-CM-)`), and
  a name with `..` inside it (`/Volumes/Backup..2024`) counts like any other. The check fails
  closed (T-M7-63): while the daemon runs, a worker of the daemon whose volume the mount table
  does not list exactly as a macfuse mount (a name that `ps` still shows otherwise, a mount not
  made yet, or, for `dev-install.sh`, a worker of another user whose arguments `ps` does not show)
  is taken as in use: nothing is unmounted and the upgrade is refused with the mount point or the
  worker's pid named. Even under `en_US.UTF-8`, `ps` escapes the code points that the macOS C
  library does not count as printable (for example some that Unicode 17 added); a volume whose
  name holds one is refused this way until it is ejected. Eject it in Finder, then run the
  installer again. A macfuse mount that no worker of the daemon serves (an sshfs or another
  macFUSE file system) is left alone. The output of the installed CLI is not read. `uninstall.sh` and `dev-install.sh` run the
  same check (the same block of text in the three scripts, U-PKG-12). Then preinstall stops the running daemon (on
  SIGTERM it unmounts what is still mounted), and removes the files an earlier install of ours had and this package does not ship (the earlier
  `/usr/local/bin/ntfsmac` file and `/usr/local/share/doc/ntfs-macos` included), but only where
  every directory from `/` down to the file's directory is a real directory (no symbolic link) and
  root-only; anything else is left and named in the log. It then forgets the receipt
  `org.ntfs-macos.pkg` of the earlier layout when none of its files that this package does not
  ship is left; otherwise that receipt stays, and the log says to run
  `uninstall.sh --old-receipt` after fixing the directory (see "Package identifier" below). If the daemon does not stop within 70 s the install stops before any file is copied;
  unmount the NTFS volumes and run the installer again, or start the earlier daemon again with
  `sudo launchctl bootstrap system /Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist`. If an
  upgrade fails later (in postinstall), see the failed postinstall below; running the installer
  again repeats every step.
- `scripts/postinstall` installs the authorization right `org.ntfs-macos.journal-modify`, records
  the cdhash of the installed CLI in `cli-requirement` (ADR-019 check 3; recorded at install so a
  re-signed payload stays valid), makes the link `/usr/local/bin/ntfsmac`, loads the job and waits
  until the daemon serves its socket. The link is made only when `/usr/local/bin` exists, is
  reached without a symbolic link, and it and every directory above it are owned by root and not
  writable by group or others, and only when nothing else is at that path. Otherwise it is skipped,
  and the log says to run `/usr/local/libexec/ntfs-macos/ntfsmac` by its full path or to add
  `/usr/local/libexec/ntfs-macos` to `PATH`. If something other than our link is at
  `/usr/local/bin/ntfsmac` (for example the CLI file of the earlier layout, which preinstall leaves
  when `/usr/local/bin` is not root-only), the last line of postinstall is a WARNING that says so,
  with the remedy: remove it by hand, or run the CLI by its full path.
- **A failed postinstall (T-M7-49).** When a step of postinstall fails after its check of the
  target volume (the right cannot be installed or read back, the CLI is missing, unsigned or has no
  hardened runtime, the requirement or the link cannot be written, the job does not load, or the
  daemon does not serve its socket within 30 s; or any command ends the script under `set -e`,
  for which the EXIT trap runs the same undo, U-PKG-15 case 8), the Installer reports "The
  installation failed", and postinstall first undoes the launchd part: if the job `system/org.ntfs-macos.ntfsmacd` is
  loaded it is booted out (with a wait of up to 70 s), and the plist
  `/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist` is removed when it is a regular file and
  `/Library/LaunchDaemons` is root-only. Without that the job would stay loaded (`KeepAlive`
  restarts the daemon every 10 s) or would load at the next start of the Mac, and a root daemon
  that mounts NTFS volumes read/write would run in an install reported as failed. A first install
  and an upgrade are the same here: preinstall has already stopped the earlier daemon. What is
  left: the other files of the payload (the programs, `uninstall.sh`, the manifest, the documents
  and profiles), and the authorization right and `cli-requirement` when their steps had run. No
  job runs and none loads at the next start. The log has the `FAILED:` line and then
  "the launchd job was unloaded and its plist removed, so the daemon does not run; run the
  installer again, or remove the rest with /usr/local/libexec/ntfs-macos/uninstall.sh". If the
  plist could not be removed, that line says so and names the file and the reason (remove it by
  hand); if the job could not be booted out, it says that the daemon may run now and to run
  `uninstall.sh`, which boots it out. The two remedies:
  fix the cause and run the installer again (it puts the plist back and repeats every step), or
  `sudo /usr/local/libexec/ntfs-macos/uninstall.sh`, which works from the installed manifest and
  skips the missing plist. A failure of the target check itself (`$3` is not `/`) changes
  nothing. `launchctl disable` is not used and the plist is not renamed: a disabled state would
  outlive the files, and a renamed file would be a path the manifest does not list. On macOS 27 the
  Installer writes no receipt `org.ntfs-macos.pkg.v2` when postinstall fails (I-PKG-10,
  2026-12-10). Running the installer again works in that state: the installed `manifest.txt` (a
  regular file of root) makes preinstall take the files as a developer install, and the installed
  `BUILD-INFO` gives the version, so the same or a newer package is not refused (I-PKG-10 installs
  the package again and the daemon runs). `uninstall.sh` removes the install with or without a
  receipt (it forgets one when there is one).

Only the macFUSE checks (missing, too old) and the named drivers (Paragon, Tuxera) are also in the
installation check of `distribution.xml`, so only those reasons show in the Installer window and in
the output of `installer`. Every other refusal shows there as a failed install; the reason is in
`/var/log/install.log`.

## Unsigned packages (ADR-011)

Until Developer ID credentials exist (H8, `docs/IMPLEMENTATION_PLAN.md`), every package from
`build-pkg.sh` is unsigned. That is the documented unsigned path of ADR-011 (last row of its
table): ship the unsigned `.pkg` with build-from-source instructions, say that Gatekeeper blocks a
double-click install, and mark M6 as "complete, unsigned" (criterion 6.4 is then recorded as
unsigned). The supported install is `sudo installer -pkg FILE -target /`, as in
[docs/INSTALL.md](../docs/INSTALL.md); the release notes must say that the package is unsigned.

## Signed release (T-M6-02, not run yet)

`sign-and-notarize.sh` turns the unsigned package into a signed, notarized and stapled one. It
needs Xcode or its command line tools (`notarytool`, `stapler`), a Developer ID Application and a Developer ID
Installer certificate in the keychain of the Mac that runs it, and a `notarytool` keychain profile
made once with `xcrun notarytool store-credentials NAME` (H8). The names are arguments; nothing is
stored in the repository, in a file or in the environment, and the script never reads or changes a
keychain itself.

```sh
packaging/sign-and-notarize.sh --pkg dist/<label>/ntfs-macos-<label>.pkg \
    --profile NAME \
    --app-identity "Developer ID Application: ..." \
    --installer-identity "Developer ID Installer: ..." [--out-dir DIR] [--dry-run]
```

| Step | Command |
|---|---|
| check the input | the package, `setup.sh`, `uninstall.sh`, `manifest.txt`, `BUILD-INFO`, the source archive, `SHA256SUMS` and (if there) `SHA256SUMS.sig` are copied once into the scratch directory; the checks and every later step (expand, output) read only these copies, so a change of the input directory after the check, for example during the notarization wait, changes nothing. Before any tool that signs or submits: `SHA256SUMS` lists exactly these six files, one line each, and each copy matches its line (`shasum -a 256 -c`); its `# release` line names the label of the package (required for a signed input; an unsigned one may have none); if the input has `SHA256SUMS.sig`, `scripts/sign-release.sh --verify` must pass on the copies (an unsigned input is allowed and the script says so; a `release-signers` without a key is reported as a setup error, not as a bad signature). Otherwise exit 1, naming the cause |
| unpack | `pkgutil --expand-full` |
| sign each Mach-O file of the payload | `codesign --force --timestamp --options runtime --sign <Application identity>`; a file whose `otool -L` lists `/usr/local/lib/libfuse*` (the worker) also gets `--entitlements packaging/entitlements-libfuse.plist` (`com.apple.security.cs.disable-library-validation`), because with library validation the signed worker refuses macFUSE's libfuse |
| rebuild | `pkgbuild --ownership recommended` and `productbuild` from the signed payload, with the original scripts, identifier, version and Distribution. `pkgutil --flatten-full` is not used: run as a normal user it writes the user's uid into the bill of materials and adds `._` files |
| check | `lsbom -p MUGf` of the new component must equal the original; otherwise the script stops |
| sign the package | `productsign --sign <Installer identity>` |
| notarize | `xcrun notarytool submit --keychain-profile NAME --wait`; on a status other than Accepted it prints `notarytool log` for the submission and stops |
| staple | `xcrun stapler staple`, then `stapler validate` |
| Gatekeeper check | `spctl -a -t install -vv` (criterion 6.4) |
| output | `ntfs-macos-<label>.pkg`, `setup.sh`, `uninstall.sh`, `manifest.txt`, `BUILD-INFO` (signature line changed), the source archive `ntfs-macos-<label>-source.tar.gz` (the checked copies, unchanged) and a new `SHA256SUMS` that lists all six, `BUILD-INFO` included, in `--out-dir` (default `signed/` next to the input) |

`--dry-run` prints these commands and runs none. Without a profile or an identity (or without the
tools) the script exits 3 and points to the unsigned path above; exit 2 is a usage error and exit 1
a failed step. The input directory is not changed. Unit test:
`tests/unit/packaging/sign_and_notarize_test.sh` (U-PKG-05, ctest `packaging.sign_and_notarize`)
checks the argument handling, the dry run, and the input check in a real run with stand-in tools
(nothing is signed). Checked on the host without signing: the
rebuild gives root:wheel for every entry (`--ownership recommended`), whereas `pkgutil
--flatten-full` as a normal user gave the user's uid and `._` files. A host where the expanded files
carry `com.apple.provenance` (it cannot be removed with `xattr`) still gets `._` files from
`pkgbuild`; the bill-of-materials check then stops the script, so run it where the files carry no
such attribute. Not yet checked against a real account: that the signed worker starts with the
entitlement, and that the signed CLI agrees with the code requirement that postinstall records
(`cli-requirement`, ADR-019 check 3). Do both in the first real run, in a disposable guest, before
anything is published.

## Package identifier (owner decision 2026-11-26, audit M6-F02)

The package identifier is `org.ntfs-macos.pkg.v2`. The earlier layout used `org.ntfs-macos.pkg`:
the published pre-release `v0.1.0-dev.20261116` (tools in `/usr/local/libexec/ntfs-macos`,
documents and `LICENSES` in `/usr/local/share/doc/ntfs-macos`) and the earlier developer packages.
With one identifier the macOS Installer treats a new package as an upgrade of the old receipt and
deletes, as root and outside every check of preinstall, the old receipt's files that the new
package does not ship. Those lie in `/usr/local/share/doc`, which a user may own (Homebrew from an
Intel Mac), and a link planted there would point that deletion at another directory. With another
identifier the Installer has no old receipt to compare and deletes nothing. The old files are
removed by preinstall and by `uninstall.sh` instead, each only below a root-only directory chain
with no link on the way. preinstall and `uninstall.sh` recognise both receipts as ours; the unit
test U-PKG-03 (`packaging.payload`) keeps the names in step. Options the owner did not choose:
`pkgutil --forget` of the old receipt in preinstall (it relies on the order in which the Installer
reads receipts), and refusing such an upgrade. Whether to withdraw the pre-release is the owner's
separate decision; its own `uninstall.sh` follows links and should not be used.

Note for later releases: an upgrade from one `org.ntfs-macos.pkg.v2` package to the next is again
an upgrade of the same identifier, so the Installer again deletes, itself and outside preinstall's
checks, the files of the old receipt that the new package does not ship. Today every such file lies
in a root-only directory of the project. A release that drops a directory, or moves a path into a
directory a user may own, needs a preinstall refusal (or its own clean-up under root_only_dir)
for leftover `.v2` files there before it is published, or another identifier.

## Guided setup (T-M7-182, T-M7-184, ADR-032)

[setup.sh](setup.sh) is a file of the release, next to the package, and is not installed. It checks the Mac with the
`ntfsmac setup-check` of the package, leads through macFUSE's extension, the installation and Full Disk Access, and
can be started again at any time. `--check` changes nothing, `--uninstall` runs the `uninstall.sh` next to it. For
people: [docs/INSTALL.md](../docs/INSTALL.md), "Guided setup". Unit test: U-PKG-17 (`ctest -R packaging.setup$`).

- It runs as the user. What runs as root are four texts at the top of the script (`root_own`, `root_install`,
  `root_restart`, `root_uninstall`). Each file that root uses is copied to a root-only folder first and its checksum is
  compared there.
- It downloads and installs macFUSE when it is missing and the person says yes (ADR-013, amendment). An older one it
  leaves alone. For another version change the `macfuse` lines of `third_party/deps.lock` and the `macfuse_` values at the top of
  the script together. Take the size and the SHA-256 of `Install macFUSE.pkg` from the checked image. The unit test
  compares both files, and the version with the oldest one that the package accepts. It does not open the image, so try
  a new version in a VM.
- A fork that is sold, or shipped with commercial software, needs the written permission of the macFUSE developer for
  this, or has to remove it (ADR-013, amendment, point 4).
- To try it with a build of your own: `packaging/build-pkg.sh`, then `sh dist/<label>/setup.sh --check`.

## Uninstall

Run the `uninstall.sh` of the release that you downloaded and checked against its `SHA256SUMS`
(it is next to the package in `dist/<label>/` and in the release assets):

```sh
shasum -a 256 -c SHA256SUMS
sudo sh ./uninstall.sh
```

The installed copy, `sudo /usr/local/libexec/ntfs-macos/uninstall.sh`, is a convenience. If a
directory above it is not root-only, a user could have replaced it, and its own checks cannot help
then (issue #6).

Before it changes anything, it checks every directory from `/` down to each path of the manifest
(`dir`, `file`, `statedir`, `statefile`) without following a symbolic link. When one is a link or
is not owned by root and protected from group and others, it names it and stops: nothing is
removed, also with `--dry-run`. `--allow-unsafe-ancestors` goes on, but a path is still removed only
when every directory from `/` down to it passes that check; every other path is kept and named,
its receipt is kept, and the exit status is 1 (audit M6-F05). Then it stops the daemon, removes the
right, the files of the package receipts `org.ntfs-macos.pkg.v2` and `org.ntfs-macos.pkg` (each
must lie below a `dir` of the manifest or be exactly a `file` or `link` path of the manifest; for
the earlier receipt also one of the exact files that the pre-release put in
`/usr/local/share/doc/ntfs-macos`; anything else refuses the whole run) and every path of the
manifest, removes `/usr/local/bin/ntfsmac` only when it is a symbolic link to exactly
`/usr/local/libexec/ntfs-macos/ntfsmac` and `/usr/local/bin` is root-only (the same rule when a
receipt names that path; anything else there, such as the CLI file of the earlier layout, is kept
and named in the output), then forgets each receipt of which no file was kept by the directory
check. A path kept by the rule of the link (a file or a foreign link at `/usr/local/bin/ntfsmac`,
or our link in a `/usr/local/bin` that is not root-only) does not keep the receipt: it is named,
and it is not a file that a later run of this script would remove. With `--purge-state` the state
directory itself must pass the same check before its tree is removed. It never removes a
shared directory (`/usr/local/bin`, `/usr/local/share/doc`, `/Library/LaunchDaemons`), even an
empty one. `--dry-run` lists what it would remove.

`--old-receipt` removes only the earlier layout (audit M6-F04): the files of the receipt
`org.ntfs-macos.pkg` that the current install does not use, under the same rules, and then that
receipt; the current install stays. It replaces the pre-release's own uninstaller. It does not go
with `--allow-unsafe-ancestors` (refused as a usage error): it removes no path of the manifest, so
the check that option relaxes does not run, and each path of the earlier layout is checked by
itself in any case.

## Developer install from source

To build and install the same set from a checkout instead of the package:

```sh
packaging/dev-install.sh        # as your own user; it calls sudo for the install steps
/usr/local/libexec/ntfs-macos/ntfsmac doctor
sudo /usr/local/libexec/ntfs-macos/uninstall.sh
```

`dev-install.sh` refuses to install unless every directory above an installed path is a real
directory (no symbolic link on the way, also not one to a root-only directory) owned by root and
not writable by group or others (a user-owned `/usr/local/libexec` would let a user plant a program
that runs as root); the uninstaller refuses in the same case (see "Uninstall"). The check is the
same text in `preinstall`, `postinstall`, `uninstall.sh` and `dev-install.sh` (a package script
cannot source a repository file), and the unit test U-PKG-08 (`packaging.root_only`) keeps the four
copies equal. It
needs macOS 27 on arm64, macFUSE 5.5.0 or newer and cmake, and checks this before it builds or changes
anything (the macFUSE check is the one of `preinstall`, T-M7-127). Another NTFS driver in
`/Library/Filesystems` gives a warning with its name, not the refusal of the package: the daemon stays
passive while it is there. The running daemon of an earlier install is stopped by the rule of the
package: the job must be gone within 70 s, whatever `launchctl bootout` reports, or nothing is
installed and the message names the command that starts the earlier daemon again. The script builds NTFS-3G (into
`build/deps`) and the product with the CMake preset `product` (no test seams; check 4 of ADR-019 is
the root-peer fallback, so `journal-clear` and `repair` are run with `sudo`), then installs every
path of [manifest.txt](manifest.txt) with the owner and mode the manifest gives (root:wheel; the
sandbox profiles 0644), signs the installed CLI ad hoc with the hardened runtime and records its
cdhash in `/Library/Application Support/ntfs-macos/cli-requirement` (ADR-019 check 3), makes the
link `/usr/local/bin/ntfsmac` under the same rule as postinstall, installs the authorization right
`org.ntfs-macos.journal-modify`, and loads the job
`org.ntfs-macos.ntfsmacd`. Running it again installs over the earlier install. Options: `--deps`,
`--build-dir`, `--jobs`, `--no-build`, `--no-load`, `--job-arg ARG` (a daemon argument in the installed
plist, for example `--automount-mode=ro`; an argument wins over the file `/var/db/ntfs-macos/automount-mode`)
and, for the VM test drivers only, `--allow-seams` (accept a build with
test seams, which the default refuses).

`dev-install.sh` refuses a downgrade as the package's preinstall does (owner decision 2026-12-10,
T-M7-48): before it builds or changes anything, it compares the version of the checkout
(`CMakeLists.txt`) with the receipt `org.ntfs-macos.pkg.v2` and the installed `BUILD-INFO`, the
newer readable one deciding, and stops when the checkout is older, because an older daemon does
not read the session journal that a newer one wrote. `--allow-downgrade` installs it anyway; check
every NTFS volume that was left open with Windows chkdsk before you attach it then. The script
leaves the receipt as it is and writes a new `BUILD-INFO` with the checkout's version. So when the
newer version came from the receipt, the receipt still decides after such an install (on purpose:
the session journal may hold entries that the newer version wrote): every later `dev-install.sh`
of that checkout needs `--allow-downgrade` again, and a package of the version now on disk is
refused, until you uninstall (`uninstall.sh`) or install a package of the newer version or later.
When the newer version came from `BUILD-INFO` (no receipt, or an older or unreadable one), it is
no longer recorded after the install: then the receipt decides if it is readable and newer than
the checkout, else the checkout's version, and a later install of a version between them and the
newer one is not refused (T-M7-71). The WARNING line of `--allow-downgrade` says which case
applies. With `--no-build` the version compared is still the one in the checkout's `CMakeLists.txt`,
not that of the binaries already in the build tree (the `BUILD-INFO` it writes says the same
version). The comparison is the same text as in preinstall (`ver_older`, `installed_pick`;
U-PKG-14 keeps the copies equal).

`uninstall.sh` removes exactly the paths of the manifest, boots out the job and removes the right.
It checks the whole manifest first and refuses (removing nothing) a path that is not one of the
project's own; it removes a directory of the manifest only when it is empty (never one that is a
symbolic link) and touches nothing in `/usr/local/bin` other than its own link `ntfsmac`. Only `--purge-state`
deletes recursively, and only `/var/db/ntfs-macos`. The journal (`/var/db/ntfs-macos`) and the daemon
log stay unless `--purge-state` is given; `--dry-run` lists what would go. The same script removes
a package installed with `installer` (it then removes the receipt's files, each of which must lie
below a `dir` of the manifest or be exactly a `file` or `link` path of the manifest).

Run the installer and the uninstaller only on a Mac you mean to change. The tests run them in a
disposable guest: `tests/integration/packaging/pkg_vm.sh` (I-PKG-01..02, developer install), and for
the package `tests/integration/packaging/pkg_release_vm.sh --pkg-dir dist/<label> --fixtures DIR`
(I-PKG-03, I-PKG-08 and I-PKG-04), `pkg_preflight_vm.sh --pkg-dir dist/<label>` (I-PKG-05),
`pkg_preflight_vm.sh --pkg-dir dist/<label> --case userlocal` (I-PKG-06) and
`pkg_preflight_vm.sh --pkg-dir dist/<label> --case oldrel --old-pkg FILE` (I-PKG-06, the published
pre-release first; FILE is a local copy, refused unless its sha256 is the published one). Each
starts one VM; run them through the VM slot protocol when other runs use the VMs. Host-side
checks: `ctest -R packaging` (U-PKG-01..09; U-PKG-09 `packaging.bom_check` tests
`packaging/bom-check.sh`, which `build-pkg.sh` runs on the owners and modes of the component's
bill of materials after `pkgbuild`, audit M6-F07).
