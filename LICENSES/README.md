# Licences and SPDX policy

This directory follows the [REUSE](https://reuse.software/) layout: one file per
licence, named by its SPDX identifier.

| File | Purpose |
|------|---------|
| `GPL-2.0-or-later.txt` | Licence of all code in this repository (ADR-010). Same text as `/COPYING`. |
| `LGPL-2.1.txt` | Reference text for macFUSE's libfuse, which is not shipped here. |
| `LicenseRef-macFUSE-notice.txt` | Notice that macFUSE is a user-installed prerequisite, not bundled (ADR-013), plus its licence text. |
| `Unicode-3.0.txt` | Unicode License v3, the terms of the Unicode Character Database. The generated tables `src/probe/nfc_data.h`, `src/common/label_cp_data.h` and `tests/unit/sanitize/oracle_data.h` (test only) are derived from Unicode 17.0.0 data (through Python's `unicodedata`), so they carry `GPL-2.0-or-later AND Unicode-3.0`. The probe, the daemon and the worker contain the first two, so the package installs this notice as `doc/Unicode-3.0.txt`. Text copied unchanged from <https://www.unicode.org/license.txt>. |

## SPDX policy

- Every new source file starts with the identifier on its first comment line (after a shebang, if any):

  ```
  SPDX-License-Identifier: GPL-2.0-or-later
  ```

  Use the comment syntax of the language (`//`, `#`, `/* ... */`).
- Third-party code under `third_party/` keeps its own licence. Each vendored
  component carries its original licence file and headers unmodified, and its
  licence text is added here under its SPDX identifier (or `LicenseRef-<name>`
  if it has none). Do not add the project identifier to third-party files, and
  do not strip their notices. Patches we apply to them (for example NTFS-3G)
  are kept as patch files under their own upstream licence.
- A file generated from third-party data carries the licence of that data as
  well, for example `SPDX-License-Identifier: GPL-2.0-or-later AND Unicode-3.0`
  for tables made from the Unicode Character Database. The generator writes
  that line, so a regenerated file keeps it.
- Only components whose licence is compatible with GPL-2.0-or-later may be
  linked into a binary. macFUSE is never bundled or linked at build time from
  a vendored copy; it is detected at run time.
