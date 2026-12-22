/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_REASON_TEXT_H
#define NTFSMAC_DAEMON_REASON_TEXT_H

/*
 * The one table of texts for the reason tokens of a volume (docs/ARCHITECTURE.md section 3.4,
 * T-M7-77). The daemon uses it for the notifications and the CLI for `status`, a failed `mount`
 * and the notes under `list`. A file of its own without other dependencies, so that the CLI, which
 * links the daemon library, takes only this object.
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The fixed text of a volume reason token (report.h makes most of them), "" if it has none. It is a
 * part of a sentence, without a capital letter at the start and without a full stop at the end,
 * because a notification puts words before it; the CLI makes a sentence of it.
 */
const char *ntfsmac_report_reason_text(const char *token);

/*
 * True for a reason that needs no action, only a wait: the user must know what happens next, so
 * `list` prints the text under its table. For every other token `list` shows the token alone.
 */
bool ntfsmac_report_reason_waits(const char *token);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_REASON_TEXT_H */
