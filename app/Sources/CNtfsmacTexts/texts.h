/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The sentences that `ntfsmac` shows, for the app: the functions of src/cli/cli.h, from the same library. */
#ifndef NTFSMAC_APP_TEXTS_H
#define NTFSMAC_APP_TEXTS_H
#include <stdbool.h>
#include <stddef.h>
#include "../../../src/cli/setup_check.h"
const char *ntfsmac_cli_vreason_text(const char *token, char *buf, size_t cap);
const char *ntfsmac_cli_mount_failed_text(const char *token, char *buf, size_t cap);
const char *ntfsmac_cli_doctor_text(int code, bool ok, long value, char *buf, size_t cap);
const char *ntfsmac_cli_error_text(const char *code);
const char *ntfsmac_cli_setup_text(ntfsmac_setup_cond c, const ntfsmac_setup_result *r, char *buf, size_t cap);
#endif
