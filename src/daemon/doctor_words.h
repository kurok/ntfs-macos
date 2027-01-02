/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The fixed names of the `doctor` findings and the words of their causes (doctor_words.c), for the daemon and for
 * `ntfsmac`. report.h includes this file.
 */
#ifndef NTFSMAC_DAEMON_DOCTOR_WORDS_H
#define NTFSMAC_DAEMON_DOCTOR_WORDS_H

#include "internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The fixed name of a finding (ntfsmac_doctor_code), "unknown" for any other number. Never NULL. */
const char *ntfsmac_report_doctor_name(int code);

/*
 * The fixed word for what is behind a finding (T-M7-178, point a of ADR-030), or NULL when its name and `ok`
 * say all. Without `ok` each of the six findings that can have a cause has one: "unknown" when `value` is none
 * that this version knows. The words are in docs/REASONS.md, "Causes of a finding".
 */
const char *ntfsmac_report_doctor_cause(const ntfsmac_doctor_finding *f);

#ifdef __cplusplus
}
#endif

#endif
