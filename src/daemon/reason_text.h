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
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The fixed text of a volume reason token (report.h makes most of them), "" if it has none. It is a
 * part of a sentence, without a capital letter at the start and without a full stop at the end,
 * because a notification puts words before it; the CLI makes a sentence of it.
 */
const char *ntfsmac_report_reason_text(const char *token);

/* The same for the words of ntfsmac_eject_why_name(): why a disk was not ejected. No command prints these. */
const char *ntfsmac_report_eject_text(const char *token);

/* The token of row `i` of the table, NULL after the last one: for the test that compares docs/REASONS.md. */
const char *ntfsmac_report_reason_word(size_t i);

/*
 * True when `list` prints the text under its table: the user has only to wait and must know what happens
 * next, or ntfsmac itself can repair the volume (T-M7-141: mirror_split, marker_interrupted). For every
 * other token `list` shows the token alone.
 */
bool ntfsmac_report_reason_noted(const char *token);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_REASON_TEXT_H */
