/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The stop order of the daemon (stop_order.h, T-M7-28). Disk Arbitration is stopped only after
 * the volumes are settled: an attach that runs during the stop still describes its disk and
 * releases its dissent through it, and the Disk Arbitration callbacks still report the disks
 * that go away while the volumes settle.
 */
#include "stop_order.h"

#include <stddef.h>

void ntfsmac_daemon_stop_order(const ntfsmac_stop_ops *ops)
{
	bool settled;

	if (ops == NULL)
		return;
	ops->set_stopping(ops->ctx);
	ops->stop_listeners(ops->ctx);
	settled = ops->settle_volumes(ops->ctx);
	ops->stop_da(ops->ctx, settled);
	ops->close_journal(ops->ctx, settled);
}

ntfsmac_stop_journal_end ntfsmac_stop_journal(bool settled, const ntfsmac_stop_journal_ops *ops)
{
	if (!settled)
		return NTFSMAC_STOP_JOURNAL_KEPT_UNSETTLED;
	if (!ops->drain(ops->ctx))
		return NTFSMAC_STOP_JOURNAL_KEPT_DRAIN;
	ops->close(ops->ctx);
	return NTFSMAC_STOP_JOURNAL_CLOSED;
}
