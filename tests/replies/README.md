<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Recorded replies of the control protocol

Each file holds one reply of `ntfsmacd` on its socket, as the daemon sends it: one JSON object on one line, in
UTF-8, with the line end. Both sides of the protocol test against the same files, so neither can change the form
alone: the daemon, `ntfsmac` and the Swift client of the Mac app (`app/`, `U-APP-01`, `U-APP-02`). A reader needs only the files, not the C code. The contract
is ADR-030 in [TECHNICAL_DECISIONS.md](../../docs/TECHNICAL_DECISIONS.md).

| Directory | What | Who checks it |
|---|---|---|
| `daemon/` | What the daemon of this version sends | The daemon must make each file byte for byte (`U-CTL-REC-01`); each client must read each file (`U-CTL-REC-02`) |
| `newer/` | What a newer daemon with the same `protocol` could send: members, words, states and findings that do not exist today, and another order | Each client must accept them as rule 2 of ADR-030 says (`U-CTL-REC-03`). The daemon never sends them |

The name of a file starts with its request: `list-`, `status-`, `mount-`, `unmount-`, `doctor-`, `version`. A file
`error-` can be the answer to any request. The rest says what is special about the reply.

- The values are made up. One file can have words together that do not occur together in real life:
  `list-reasons.json` has each reason of a volume, `status-all_members.json` each member, code and flag at once,
  `doctor-causes.json` each cause of a finding, so some findings are in it more than once.
- `list-labels.json` has labels with characters that the cleaning of the daemon never lets through, such as control
  characters (ADR-016). The file is there because a client has to read every escape of JSON all the same.
- With `result` `started` the state of the volume can still be that of the attempt before, as in
  `mount-started-earlier_failed.json`. It is not the result of this request: ask `list`.
- `Gone` is only in replies of `mount` (`mount-started-gone.json`, `mount-failed-gone.json`): the disk went away during
  the request. `list` does not have the volume then.
- The product version in `version.json` is always `1.2.3`. It is not part of the form, so a release does not change
  the file.
- `journal_clear` and `repair` are not here: the contract does not cover them. `U-CTL-WIRE-02` guards their replies.

## When a test fails

The test is `ctl.replies` (`tests/unit/ctl/ctl_replies.c`). It prints the line that the daemon made and the line in
the file. Nothing writes the files: change them by hand, and only after this question of ADR-030:

**Is the change an addition or a break?**

- An addition (a new member, word or finding) keeps the number of the protocol. Change the file or add one, and the
  table of the members in section 3.4 of [ARCHITECTURE.md](../../docs/ARCHITECTURE.md): `U-CTL-REC-04` compares both.
- Anything else (another name, type, meaning or word, or a member that is gone) is a break. It needs a new number,
  `NTFSMAC_CTL_PROTOCOL`, and a decision. Another order is no break for a client, but no reason to change it either.

A new reply needs a file, and a file that no test makes is a failure.
