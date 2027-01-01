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

`U-CTL-CLI-11` compares the first column of both tables with the words that the code has a text for.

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
| `unmount_running` | being unmounted | The volume is being unmounted, and its data may still be being written. | Do not unplug the disk. Wait until `list` no longer shows `Unmounting`. |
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
| `wrong_state` | `mount`, `unmount` | `mount`: the volume is already mounted, or is being mounted. `unmount`: `ntfsmac` has not mounted it. |
| `unmount_running` | `mount`, `unmount` | An unmount of the volume is still running. Do not unplug the disk. |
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
