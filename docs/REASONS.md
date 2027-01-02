<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# The reason words of ntfsmac

`ntfsmac` and the daemon give a reason as one fixed word, for example `dirty_flag`. The words are part of
the replies on the control socket ([ARCHITECTURE.md](ARCHITECTURE.md), section 3.4), so a script can
compare them. The sentence that `ntfsmac` prints after a word is for people and can change.

- `ntfsmac list` shows the word in the column `REASON`. A line under the table explains it when you only
  have to wait, and for `mirror_split` and `marker_interrupted`.
- `ntfsmac status <bsd>` shows the word and its sentence, and the codes of the last check with a sentence
  each.
- A failed `mount` prints the sentence and then the word in brackets.

`U-CTL-CLI-11` compares the first column of both tables with the words that the code has a text for, the table of
the words in `status` with the list in the code, the table of the `doctor` findings with the names and codes that the
daemon sends, and the table of their causes with the words, `ok` and the numbers in `value`. `U-CTL-SET-06` compares the
table of the setup conditions with the answers of the code.

## Back to read/write

A volume that is mounted read-only because of an unclean end is safest checked by Windows:

1. Run `chkdsk X: /f` on Windows, with the letter of this volume for `X`. Without `/f` it only looks and
   repairs nothing. Then shut Windows down fully and attach the disk to the Mac.
2. `ntfsmac list` can now show `unclean_session`. This Mac still has an entry for the volume in its session
   journal, and it does not find out by itself that the volume was checked. Run
   `sudo ntfsmac journal-clear <bsd>`. It works only when a new check finds the volume clean. That check is
   much smaller than `chkdsk` and cannot tell whether you ran it, so do not leave out step 1.
3. The mount that is there stays read-only. Unmount the volume, then run `ntfsmac mount <bsd>`.

`chkdsk` in the tables below means these steps.

## Reasons of a volume

`list`, `status` and `mount` give these. "ro" in the second column: the volume is mounted read-only.
"Not mounted": its state is `Failed`, and `ntfsmac mount <bsd>` tries again.

| Word | Volume | Meaning | What to do |
|---|---|---|---|
| `probe_failed` | not mounted | The safety check of the volume could not be made. | Attach the disk again. If it stays, see the log of the daemon. |
| `policy_refused` | not mounted | The check was made, but the daemon could not decide from it. This is an internal failure; a damaged volume has the word `refused`. | Try `ntfsmac mount` again. If it stays, see the log of the daemon. |
| `refused` | not mounted | The volume is damaged, or is a kind of NTFS that is not supported. | See the codes in `ntfsmac status`. Run `chkdsk` when the volume is damaged. |
| `mirror_split` | not mounted | An update of the volume's file table was interrupted, for example because the disk was unplugged. The data region was not touched. | Run `sudo ntfsmac repair --sync-mirror <bsd>`, or run `chkdsk`. |
| `binding` | not mounted | The disk was not the same any more after the check. | Attach the disk again. |
| `mount_point` | not mounted | The folder in `/Volumes` could not be made, or another mount is there, or macOS was still busy with an unmount of the same name. | Wait a minute and try `ntfsmac mount` again. If it stays, look in `/Volumes` for folders with the name of the volume. Before you delete one, see [LIMITATIONS.md](LIMITATIONS.md): it can be another mounted volume. |
| `argv_rejected` | not mounted | A last safety check refused the options of the mount. This is an internal failure. | Run `ntfsmac doctor`; see the log of the daemon. |
| `spawn` | not mounted | The program that serves the volume was not started, or it did not give a working mount. | Try `ntfsmac mount` again. If it stays, attach the disk again and run `ntfsmac doctor`. When a repair program that could not be ended still holds the disk, only attaching the disk again helps. |
| `mount_timeout` | not mounted | The mount did not appear in 30 seconds. | Try `ntfsmac mount` again. If it stays, run `ntfsmac doctor`. |
| `mode_mismatch` | not mounted | The volume had to be read-only, but the mount was writable, so it was removed. | See the log of the daemon; do not use the volume on this Mac until the cause is known. |
| `unmount` | not mounted | The mount of the last session is not gone yet. | Close the programs that use the volume and try again in a minute. If it stays, eject the disk and attach it again. |
| `stray_mount` | not mounted | The program that serves the volume had mounted another file system. It was stopped. | See the log of the daemon. This does not happen in normal use. |
| `mounts_unchecked` | not mounted | The daemon could not check the mounts on this Mac: the list could not be read, or it was too long. It could not tell whether the program that serves the volume had mounted another file system, so the volume was detached and its session counts as not clean, also when you had just unmounted it. | See the log of the daemon for the cause, then try `ntfsmac mount`. A volume that was open for writing is then `unclean_session`: see the steps above. |
| `not_ntfs` | not mounted | The volume is not NTFS. | Nothing: the system handles it. |
| `disk_access` | not mounted | macOS refused the daemon the disk: its privacy protection lets only a program with Full Disk Access read an external disk. macOS may have mounted the volume itself, read-only. | Give `ntfsmacd` Full Disk Access: [INSTALL.md](INSTALL.md), "First use", step 2. |
| `macfuse` | not mounted | macFUSE is missing or too old, or its file system extension is turned off or not known to macOS. | Run `ntfsmac doctor`; see [INSTALL.md](INSTALL.md). |
| `no_console_user` | not mounted | Nobody is logged in at the Mac. | Log in: the volume is then attached. |
| `passive_mode` | not mounted | Another NTFS driver is installed, so `ntfsmac` mounts nothing. | `ntfsmac doctor` names the driver. Use that one, or remove it. |
| `stopping` | not mounted | The daemon is stopping. | Wait until it runs again. |
| `unmount_running` | being unmounted | The volume is being unmounted, and its data may still be being written. | Do not unplug the disk while `list` shows any volume on it as `Unmounting` or with a mount point, or while another volume on it is mounted. After a read/write mount, also look for the notification that all data was written; macOS may not show it. |
| `ro_requested` | ro | You asked for read-only: `mount --ro`, or read-only automount. | For read/write: unmount, then `ntfsmac mount <bsd>`. |
| `external_check` | ro | The last session on this Mac did not end cleanly, and another system has checked the volume since. The rule that finds this out is switched off in this version, so the word does not occur. | Attach the disk again, or unmount it and run `ntfsmac mount <bsd>`. |
| `same_serial` | ro | Another attached volume has the same serial number, for example a clone. | Detach one of them, or give one a new serial number on Windows. See [LIMITATIONS.md](LIMITATIONS.md). |
| `unclean_session` | ro | The last session on this Mac did not end cleanly. Also after a `chkdsk`, until the entry in the session journal is cleared. | `chkdsk`, then `journal-clear`: the steps above. |
| `dirty_flag` | ro | The volume is marked dirty: a system, perhaps another one than this Mac, did not finish its work on it. | Run `chkdsk`. `sudo ntfsmac repair --clear-dirty <bsd>` only takes the mark away. It does not check or repair the volume, so damage can stay and get worse with new writes. |
| `dirty_flag_journal` | ro | The volume is marked dirty because this Mac left it open. Writes of that session may be incomplete. | `chkdsk`, then `journal-clear`: the steps above. |
| `unclean_log` | ro | The NTFS journal shows an unclean shutdown. | Run `chkdsk`. |
| `hibernated` | ro | Windows is hibernated on the volume, or fast startup is on. | Start Windows, run `powercfg /h off`, shut down fully. |
| `unknown` | ro | The safety check could not finish. | See the codes in `ntfsmac status`. `NAMES_TIMED_OUT`: the volume has too many folders for the check, see N23 in [LIMITATIONS.md](LIMITATIONS.md). Any other: attach the disk again, or run `chkdsk`. |
| `names_not_nfc` | ro | The volume holds names that this Mac cannot handle safely. | `ntfsmac status` lists some of them. Rename them on Windows or Linux. |
| `other_driver` | ro, or not mounted | Another driver has the volume mounted. | Eject the volume, then attach the disk again. |
| `journal` | ro | The session journal of the daemon could not be written. | Look for a full startup disk; see the log of the daemon. |
| `session_binding` | ro | The disk was not the same any more when it was opened for writing, or it could not be opened for writing, for example because it is write-protected. Nothing was written. | A write-protected disk stays read-only: remove the protection first. Attach the disk again. It is then `unclean_session`: see the steps above. |
| `marker_failed` | ro | The volume could not be marked as in use, so it is not written to. | Attach the disk again. It is then `unclean_session` or `dirty_flag_journal`: see the steps above. |
| `marker_interrupted` | ro | As `marker_failed`, and one record of the volume may be partly written. Your data was not changed. | Copy what you need, then run `chkdsk` and the steps above. If the volume does not mount again: `sudo ntfsmac repair --sync-mirror <bsd>`, or `chkdsk`. |
| `binding_after_mark` | ro | The disk was not the same any more after it was marked. The mark may be on the disk. | Attach the disk again. It is then `dirty_flag_journal` or `unclean_session`: see the steps above. |
| `engine_ro` | ro | Read/write was decided, but the file system program mounted the volume read-only. | See the log of the daemon. The disk is `dirty_flag_journal` when you attach it again: see the steps above. |

## Reasons of a refused command

A command that was refused or failed gives one of these, with a sentence. Some words are also in the first
table; here they are about the command.

| Word | Command | Meaning |
|---|---|---|
| `no_volume` | all with a volume | The daemon does not know this volume. `ntfsmac list` shows the names. |
| `wrong_state` | `mount`, `unmount` | `mount`: the volume is already mounted, or is being mounted, or the disk went away during the request. `unmount`: `ntfsmac` has not mounted it. |
| `unmount_running` | `mount`, `unmount` | An unmount of the volume is still running. Do not unplug the disk; when it has to stay connected is in the table above. |
| `disk_changed` | `mount`, `unmount` | The request named a disk by its serial number, and the disk that has this name now is another one, or the daemon does not know its number. Nothing was mounted or unmounted. `ntfsmac` itself does not send the number. |
| `busy` | `unmount` | The volume is in use. This word is in the member `status` of the reply, with one process that holds it in `busy_pid`, or 0 when none is known. |
| `not_ntfs` | `mount` | The volume is not NTFS. |
| `passive_mode` | `mount` | Another NTFS driver is installed. |
| `stopping` | `mount`, `unmount` | The daemon is stopping. It unmounts every volume itself. |
| `journal_busy` | `status` | The daemon is busy with the session journal. Try again in a moment. |
| `device_busy` | `repair` | The disk may still be in use after an earlier session or repair. |
| `probe_failed` | `mount`, `journal-clear`, `repair` | The volume could not be checked just now, for example because another driver has it mounted. |
| `invalid_input` | `journal-clear`, `repair` | The request was not valid. |
| `no_entry` | `journal-clear` | The journal has no entry for this volume. |
| `probe_not_clean` | `journal-clear` | A fresh check does not find the volume clean. Run `chkdsk`. |
| `mounted_rw` | `journal-clear` | The volume is mounted read/write. Unmount it first. |
| `live_session` | `journal-clear`, `repair --clear-dirty` | A mounted volume with the same serial number, which can be this volume itself, owns the entry. Unmount it first. |
| `entry_changed` | `journal-clear` | The entry changed while the request was handled. |
| `journal` | `journal-clear` | The entry could not be moved, or the Mac could not confirm that the move was saved. Try again: `no_entry` then means that it was moved. |
| `probe_not_dirty_flag` | `repair --clear-dirty` | The volume does not show only the dirty flag. Run `chkdsk`. |
| `probe_not_mirror_split` | `repair --sync-mirror` | The volume does not show only the interrupted update that this repair is for. |
| `earlier_finding` | `repair` | An earlier check found a problem that cannot be repaired here, and the check just now ran out of time. Run `chkdsk`. |
| `log_not_clean` | `repair` | The NTFS journal of the volume is not clean. Run `chkdsk`. |
| `hiberfile` | `repair` | The volume holds an active Windows hibernation file. Shut Windows down fully. |
| `flags` | `repair --clear-dirty` | The volume has other flags that this tool does not clear. Run `chkdsk`. |
| `mounted` | `repair` | The volume is mounted, or is being mounted. Unmount it first. |
| `confirmation` | `journal-clear`, `repair` | The label or the serial number that you typed is not that of the volume. |
| `peer` | `journal-clear`, `repair` | The request did not pass the checks for who may send it. |
| `binding` | `repair` | The device is not the volume that was checked, or another driver has it mounted. |
| `volmark_refused` | `repair` | The repair tool wrote nothing. |
| `volmark_failed` | `repair` | The repair tool failed after it was allowed to write. Run `chkdsk` before you use the volume again. |
| `peer_not_allowed` | `journal-clear`, `repair` | Only the user at the Mac or an administrator may use `ntfsmac`. For every other command the daemon closes the connection without an answer. |
| `not_admin` | `journal-clear`, `repair` | An administrator account is needed. |
| `spawned_process` | `journal-clear`, `repair` | The request came from a process that the daemon had started. |
| `client_not_signed` | `journal-clear`, `repair` | The program is not the signed, installed `ntfsmac`. |
| `no_authorization` | `journal-clear`, `repair` | The request had no administrator authorization. |
| `authorization_replayed` | `journal-clear`, `repair` | The authorization was used before. |
| `authorization_denied` | `journal-clear`, `repair` | The authorization was not accepted. |
| `authorization_right_invalid` | `journal-clear`, `repair` | The administrator right of `ntfsmac` is missing or changed. Install the package again. |
| `check_unavailable` | `journal-clear`, `repair` | The daemon could not verify who sent the request, so it refused it. |
| `wrong_channel` | `journal-clear`, `repair` | The request was sent to the wrong connection. Use the `ntfsmac` command. |

## Words in `status` of a failed reply

When a request fails and no word of the tables above says why, the failed reply has the member `status` with one of
these. `ntfsmac` prints `The request failed.` and the word. Some words are also in a table above; here they say only
what kind of failure it was. The log of the daemon has more.

| Word | Meaning | What to do |
|---|---|---|
| `not_implemented` | This daemon cannot do this. The member `error` has the same word. | Install the current version. |
| `invalid_argument` | The daemon gave itself a wrong value. This is an internal failure. | See the log of the daemon. |
| `wrong_state` | The volume or the daemon was in a state that does not allow this. | See `ntfsmac list`, then try again. |
| `busy` | Something is still in use. For `unmount`: the volume, and `busy_pid` names a process. | Close the programs that use the volume, or wait a minute, then try again. |
| `io_error` | A call to the system failed, there was no memory for the request, or the answer was too long. | Try again. If it stays, see the log of the daemon. |
| `timeout` | A step did not end in its time. It can still be running. | See `ntfsmac list` before you try again. |
| `denied` | macOS, or a check of the daemon, refused it. | See the log of the daemon. |
| `over_limit` | There is more of something than the daemon can handle, for example mounts. | See the log of the daemon. |
| `unknown` | The daemon has no word for the failure. This is an internal failure. | See the log of the daemon. |

## Findings of `ntfsmac doctor`

`ntfsmac doctor` prints a sentence for each finding. In the reply on the control socket a finding is
`{"code":N,"ok":bool,"value":N,"name":"<name>"}`, for some with a `cause` (next section). `ok` is false when there is a problem. A reply has only the
findings that apply. A code that the daemon has no name for has the name `unknown`.

| Name | Code | Meaning (when `ok` is true, if it can be) | `value` |
|---|---|---|---|
| `macfuse_installed` | 1 | macFUSE is installed. | not used |
| `macfuse_version` | 2 | The version of macFUSE is supported. | major * 10000 + minor * 100 + patch; 0: it could not be read |
| `macfuse_extension` | 3 | The file system extension of macFUSE is on. | 1 on; not `ok`: 0 it could not be determined, 2 turned off, 3 not known to macOS |
| `conflict_none` | 4 | No other NTFS driver is installed. | not used |
| `conflict_paragon` | 5 | Paragon NTFS is installed. Never `ok`. | not used |
| `conflict_tuxera` | 6 | Tuxera NTFS is installed. Never `ok`. | not used |
| `conflict_other` | 7 | Another NTFS driver is installed. Never `ok`. | not used |
| `conflict_unreadable` | 8 | The folder of file system drivers could not be read. Never `ok`. | not used |
| `journal_entries` | 9 | No volume was left open by this Mac. | the number of volumes that were left open; only the listed entries count when the journal has more than one listing holds (then `journal_large` is sent too) |
| `journal_corrupt` | 10 | Every entry of the session journal could be read. | the number of entries that could not be read; of the listed ones, as for `journal_entries` |
| `journal_cleared` | 11 | Cleared journal entries that are kept. Always `ok`. | their number |
| `journal_unreadable` | 12 | The session journal could not be opened. Never `ok`. | not used |
| `notify_delivery` | 13 | The last notification was shown, none was sent yet, or the user turned them off. | state * 1000 + exit status of the helper; the state is 0 none yet, 1 shown, 2 helper not started, 3 refused by `sudo`, 4 timed out, 5 helper failed |
| `journal_large` | 14 | The session journal has more entries than expected. Never `ok`. | the number of entries |
| `reconcile_left_mounted` | 15 | No read/write volume was left mounted at the last start of the daemon. | the number of volumes that were |
| `libfuse_root_only` | 16 | Only root can replace the library of macFUSE. | 0 when `ok`, else the first thing that is wrong, in the next section |
| `reconcile_incomplete` | 17 | The last start of the daemon read the session journal and the list of mounts. | the number of entries that were skipped; 0 and not `ok`: the whole check failed |
| `disk_access` | 18 | The daemon has Full Disk Access, or it is not known. | 0 yes, 1 no, 2 macOS refused the last disk, 3 not known |

## Causes of a finding

For six findings the name and `ok` do not say all. The finding then has one more member, `cause`, with one of the words
below: `{"code":18,"ok":false,"value":1,"name":"disk_access","cause":"no_access"}`. Without a `cause` there is nothing to
add: these six never come with `ok` false and without it. A program compares `cause` and not `value`.

The word `unknown` is for a `value` that the daemon has no cause for. This is an internal failure. `not_determined` is
something else: the check ran, but had no clear answer. A newer daemon can
have more words.

For `libfuse_root_only` the cause is the first thing that is wrong with `/usr/local/lib/libfuse.2.dylib`, the folders on
its path or, when it is a link, the file that it names.

| Finding | `cause` | `ok` | `value` | Meaning | What to do |
|---|---|---|---|---|---|
| `macfuse_version` | `unreadable` | false | 0 | The version could not be read. | Reinstall macFUSE. |
| `macfuse_version` | `too_old` | false | the version | The version is older than the oldest supported one. | Update macFUSE. |
| `macfuse_extension` | `not_determined` | false | 0 | It could not be found out if the extension is on. | If volumes do not mount, look at macFUSE (local) in System Settings. |
| `macfuse_extension` | `turned_off` | false | 2 | The switch in System Settings is off. | Turn on macFUSE and macFUSE (local). |
| `macfuse_extension` | `not_found` | false | 3 | macOS gives no extension of that name: it does not know it, or the part of macOS that runs such extensions (FSKit) has an error. | Restart the Mac, then turn on macFUSE and macFUSE (local). If they are not there, see [INSTALL.md](INSTALL.md), "Problems". |
| `notify_delivery` | `none_sent` | true | 0 | No notification was sent since the daemon started, so nothing is known. | Nothing. |
| `notify_delivery` | `helper_not_started` | false | 2000 | The helper that shows the notification could not be started. | See the log of the daemon. |
| `notify_delivery` | `sudo_refused` | false | 3000 + exit status | `sudo` refused to run the helper as the logged-in user. | Check that sudoers lets root run commands as that user. |
| `notify_delivery` | `timed_out` | false | 4000 | The helper did not end in its time. | Nothing, if it does not happen again. |
| `notify_delivery` | `helper_failed` | false | 5000 + exit status | The helper ended with an error. 5013: macOS did not confirm the notification, and it may have been shown. | See the log of the daemon. |
| `notify_delivery` | `turned_off` | true | 5011 | The user turned the notifications of ntfs-macos off. | Nothing. To get them, turn them on in System Settings > Notifications. |
| `libfuse_root_only` | `bad_path` | false | 1 | A path is not a plain absolute path, or is too long. | Replace the link by the real folder or file, or reinstall macFUSE. |
| `libfuse_root_only` | `unreadable` | false | 2 | A part of the path could not be read. | The same. |
| `libfuse_root_only` | `folder_is_link` | false | 3 | A folder on the path is a symbolic link. | The same. |
| `libfuse_root_only` | `not_a_folder` | false | 4 | A part of the path that should be a folder is not one. | Reinstall macFUSE. |
| `libfuse_root_only` | `folder_not_protected` | false | 5 | A folder on the path has another owner than root, or its group or others may write to it. | Give it to root and remove the write permission; see [INSTALL.md](INSTALL.md), "If the installer refuses". |
| `libfuse_root_only` | `relative_link` | false | 6 | The library is a relative link that is not just a name in its own folder. | Replace the link by the real file, or reinstall macFUSE. |
| `libfuse_root_only` | `link_to_link` | false | 7 | The library is a link to another link. | The same. |
| `libfuse_root_only` | `no_file` | false | 8 | The library is missing, or is not a regular file. | Reinstall macFUSE. |
| `libfuse_root_only` | `file_not_protected` | false | 9 | The library has another owner than root, or its group or others may write to it. | As for `folder_not_protected`. |
| `reconcile_incomplete` | `check_failed` | false | 0 | A look at the session journal or at the list of mounts failed, so volumes may not have been checked. | Eject any NTFS volume that you did not mount before you unplug its disk. |
| `reconcile_incomplete` | `entries_skipped` | false | their number | Some entries of the journal could not be read, so their volumes were not checked. A later look can have failed too. | The same. |
| `disk_access` | `no_access` | false | 1 | The daemon has no Full Disk Access. | Give it Full Disk Access; see [INSTALL.md](INSTALL.md), "First use". |
| `disk_access` | `disk_refused` | false | 2 | macOS refused the daemon the last disk that it opened. | The same. |
| `disk_access` | `not_determined` | true | 3 | It could not be found out if the daemon has Full Disk Access. | Nothing, if volumes mount. |

## Setup conditions

What must hold on a Mac before an NTFS disk can be used. `ntfsmac setup-check` prints one line for each condition, always
all ten and in this order, so that a script can read them: `<condition> <answer>`, and a cause after it when there is one,
for example `disk_access unknown no_service`. It exits 0 when every answer is `yes`, 1 when one is not, and 2 for a wrong
command line. It works before ntfs-macos is installed, needs no root and changes nothing.

`yes`: the condition holds. `no`: something must be done. `unknown`: it could not be found out; this is not a good answer
and always has a cause.

A condition with the name of a `doctor` finding is the same fact, and its causes have the same words. When the daemon
answers, its finding counts; for all other conditions, and without the daemon, `ntfsmac` looks itself. Two things differ
from the findings. All other drivers are one condition, `conflict_none`, and the name of the finding is the cause. And
`disk_access` with the cause `not_determined` is `unknown` here, where the finding has `ok` true.

`-` means that there is no cause. Two things are not in the table: the cause `unknown`, an internal failure as in the
section before, and a word of a newer daemon, which is passed on. So treat an unknown cause by the answer before it.

| Condition | Answer | Cause | Meaning | What to do |
|---|---|---|---|---|
| `macos_version` | yes | - | macOS is 27 or newer. | |
| `macos_version` | no | `too_old` | macOS is older than 27. | Update macOS. |
| `macos_version` | unknown | `unreadable` | The version could not be read. | Look in About This Mac. |
| `apple_silicon` | yes | - | The Mac has an Apple chip. | |
| `apple_silicon` | no | - | It has another chip. | This Mac is not supported. |
| `apple_silicon` | unknown | `unreadable` | The system did not answer. | Look in About This Mac. |
| `conflict_none` | yes | - | No other NTFS driver is installed. | |
| `conflict_none` | no | `conflict_paragon` | Paragon NTFS is installed. | Remove it with its own uninstaller. |
| `conflict_none` | no | `conflict_tuxera` | Tuxera NTFS is installed. | The same. |
| `conflict_none` | no | `conflict_other` | Another NTFS driver is installed. | The same. |
| `conflict_none` | no | `conflict_kext` | A kernel extension with `ntfs` in its name is in `/Library/Extensions`. The daemon does not look for one, so it is no finding. | The same. |
| `conflict_none` | unknown | `conflict_unreadable` | `/Library/Filesystems` or `/Library/Extensions` could not be read. | Look into the folder in Finder. |
| `macfuse_installed` | yes | - | macFUSE is installed. | |
| `macfuse_installed` | no | - | macFUSE is not installed. | Install macFUSE. |
| `macfuse_installed` | unknown | `unreadable` | It could not be found out. | Look for `macfuse.fs` in `/Library/Filesystems`. |
| `macfuse_version` | yes | - | The version of macFUSE is supported. | |
| `macfuse_version` | no | `too_old` | It is older than the oldest supported one. | Update macFUSE. |
| `macfuse_version` | unknown | `unreadable` | It could not be read. | Reinstall macFUSE. |
| `macfuse_version` | unknown | `not_installed` | There is no macFUSE. | Install macFUSE. |
| `libfuse_root_only` | yes | - | Only root can replace the library of macFUSE. | |
| `libfuse_root_only` | no | `bad_path` | For this cause and the next eight see "Causes of a finding". | See there. |
| `libfuse_root_only` | no | `folder_is_link` | | |
| `libfuse_root_only` | no | `not_a_folder` | | |
| `libfuse_root_only` | no | `folder_not_protected` | Also found before macFUSE is installed. | |
| `libfuse_root_only` | no | `relative_link` | | |
| `libfuse_root_only` | no | `link_to_link` | | |
| `libfuse_root_only` | no | `no_file` | | |
| `libfuse_root_only` | no | `file_not_protected` | | |
| `libfuse_root_only` | unknown | `unreadable` | | |
| `libfuse_root_only` | unknown | `not_installed` | There is no macFUSE, and nothing wrong was found in the folders for its library. | Install macFUSE. |
| `service_installed` | yes | - | The program of the service and its launchd file are there. This does not say which version they are. | |
| `service_installed` | no | - | Both are missing. | Install ntfs-macos. |
| `service_installed` | no | `incomplete` | One of the two is missing. | Install ntfs-macos again. |
| `service_installed` | unknown | `unreadable` | It could not be found out. | Install ntfs-macos again. |
| `service_running` | yes | - | The daemon answered. | |
| `service_running` | no | - | Its control socket is not there. After a start the daemon first looks after volumes that were left mounted, and has no socket yet. | Install ntfs-macos. If it is installed, wait a minute, then restart the Mac. |
| `service_running` | unknown | `no_answer` | The control socket is there, but no usable answer came: the daemon is busy, has ended, or does not accept this user (neither at the console nor an administrator). | Try again as the user at the console, then restart the Mac. |
| `macfuse_extension` | yes | - | The file system extension of macFUSE is on. | |
| `macfuse_extension` | no | `turned_off` | The switch in System Settings is off. | Turn on macFUSE and macFUSE (local). |
| `macfuse_extension` | no | `not_found` | macOS gives no extension of that name. | See "Causes of a finding". |
| `macfuse_extension` | unknown | `not_determined` | It could not be found out. Without the daemon only the user at the console can ask, in a window on the screen: not over ssh and not with `sudo`. | Run the check there. |
| `macfuse_extension` | unknown | `not_installed` | There is no macFUSE. | Install macFUSE. |
| `disk_access` | yes | - | The daemon has Full Disk Access. | |
| `disk_access` | no | `no_access` | It has not. | Give it Full Disk Access; see [INSTALL.md](INSTALL.md), "First use". |
| `disk_access` | no | `disk_refused` | macOS refused the daemon the last disk that it opened. | The same. |
| `disk_access` | unknown | `no_service` | The daemon did not answer, and only it can tell. | First see `service_running`. |
| `disk_access` | unknown | `not_determined` | The daemon could not find it out. | Nothing, if volumes mount. |
