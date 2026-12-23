#!/usr/bin/perl
# SPDX-License-Identifier: GPL-2.0-or-later
#
# supervise.pl - run a command under a time limit on the host. Used by the runners that start a guest
# (tests/stress/kill/run.sh, tests/stress/leaks/run.sh, tests/perf/run.sh).
#
# Usage: perl scripts/lib/supervise.pl SECONDS CMD [ARG...]
# CMD runs in a process group of its own and keeps the stdin, stdout and stderr of this program. At the limit, or when
# this program gets INT, TERM or HUP, the group gets SIGTERM once, so that the trap of a driver can delete its guest (a
# second one would break off that clean-up). A `tee` in the group gets it too: one that writes a log must ignore TERM, or the
# last lines are lost (tests/integration/daemon/dmn_vm.sh). SIGKILL follows when the command has not ended NTFSMAC_KILL_WAIT seconds
# later (default 180). A HUP that was ignored at the start (nohup) stays ignored, here and in CMD.
# Exit: the status of CMD (128 + N when signal N ended it), 124 at the limit, 130 on a signal to this program, 127 when CMD
# could not be started, 2 usage error.
use strict;
use warnings;

my ($limit, @cmd) = @ARGV;
my $grace = $ENV{NTFSMAC_KILL_WAIT} || 180;
if (!@cmd || grep { !/^[0-9]{1,7}$/ || $_ == 0 } $limit, $grace) {
	print STDERR "usage: supervise.pl SECONDS CMD [ARG...] (NTFSMAC_KILL_WAIT: seconds)\n";
	exit 2;
}
my ($pid, $why) = (0, 0);
sub stop {
	return if $why;
	$why = shift;
	alarm $grace;
	kill "TERM", -$pid if $pid;
}
# the handlers and the alarm come before the fork: a signal that arrives in between is seen below, when $pid is known
$SIG{ALRM} = sub { if ($why) { kill "KILL", -$pid if $pid } else { stop(124) } };
my @stop = ("INT", "TERM", ($SIG{HUP} || "") eq "IGNORE" ? () : "HUP");
$SIG{$_} = sub { stop(130) } for @stop;
alarm $limit;
$pid = fork();
defined $pid or exit 127;
if (!$pid) {
	$SIG{$_} = "DEFAULT" for "ALRM", @stop;
	setpgrp(0, 0);
	{ exec { $cmd[0] } @cmd } # perl itself prints the reason when it fails
	exit 127;
}
setpgrp($pid, $pid); # here too: the group must exist before the first kill; it fails once the child has done its exec
kill "TERM", -$pid if $why;
my $r;
do { $r = waitpid($pid, 0) } while ($r == -1 && $!{EINTR});
exit $why if $why;
exit($? >> 8) if ($? & 127) == 0;
exit(128 + ($? & 127));
