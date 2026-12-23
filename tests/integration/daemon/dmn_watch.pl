#!/usr/bin/perl
# SPDX-License-Identifier: GPL-2.0-or-later
#
# What was late while a VM case waited for a state of a volume? In about half of its runs I-DMN-38 e got an answer
# 50 s after the event, although the daemon had the state after 3 s. This program runs beside the wait and prints,
# each line with the ms since T0 (epoch, ms):
#   - the new lines of the daemon's log, which have no time of their own;
#   - the lines that the case writes to ASK: "question", then "answer ...", and "end" after the wait;
#   - once, when ASK has nothing new for LATE seconds: LATE, the processes of the case (pid, parent, state, age,
#     program; U is a wait in the kernel that no signal ends), `ntfsmac list` and `status` asked again, and the
#     stacks of the case, of the daemon and of what they wait for (spindump, which needs root).
# It is one process, started right after the event, so its times do not depend on the start of a program that may
# hang too; its first line says when it began. What it starts for LATE runs beside it. It ends by itself and sends
# no signal.
#
# Usage: dmn_watch.pl T0 ASK LOG CLI BSD PGID     (PGID: the process group of the case)
use strict;
use warnings;
use POSIX qw(:sys_wait_h);
use Time::HiRes qw(time sleep);

my ($t0, $ask, $log, $cli, $bsd, $pgid) = @ARGV;
die "usage: dmn_watch.pl T0 ASK LOG CLI BSD PGID\n" unless defined $pgid;
my $LATE = 3;      # s; there is 1 s between two questions
my $LIMIT = 150;   # s, for all
my $LOOK_S = 60;   # s after "end" for what LATE has started
my $watcher = $$;
$ENV{PATH} = ($ENV{PATH} || "") . ":/usr/sbin:/usr/bin:/bin";
$| = 1;

sub out { printf "%6d ms: %s\n", 1000 * time - $t0, $_[0] }

# run JOB in a process of its own
sub beside {
	my ($job) = @_;
	my $pid = fork;
	return if !defined $pid || $pid;
	$job->();
	POSIX::_exit(0);
}

sub ask_again {
	my $s = time;
	my $r = `"$cli" @_ 2>&1`;
	$r =~ s/\s*\n\s*/ | /g;
	out(sprintf "asked again: %s: after %d ms: %.300s", "@_", 1000 * (time - $s), $r);
}

# the processes of the case, then their stacks. ucomm: ps does not look at the arguments, which could wait as well
sub look {
	my (@todo, %own);
	$own{$watcher} = 1;
	for (sort { $a->[1] <=> $b->[1] }
		map { /^\s*(\d+)\s+(\d+)\s+(\d+)\s+(.*?)\s*$/ ? [$1, $2, $3, $4] : () }
		`ps -axo pgid=,pid=,ppid=,stat=,etime=,ucomm=`) {
		my ($g, $pid, $ppid, $rest) = @$_;
		$own{$pid} = 1 if $own{$ppid}; # what the watcher has started
		next if $own{$pid} || ($g != $pgid && $rest !~ /\bntfsmacd$/);
		out("process: $pid $ppid $rest");
		push @todo, $pid;
	}
	my $file = "$ask.stacks";
	system("spindump -notarget 1 50 -noBinary -o '$file' >/dev/null 2>&1");
	my (%text, $pid);
	if (open my $f, "<", $file) {
		while (<$f>) {
			$pid = $1 if /^Process:\s.*\[(\d+)\]\s*$/;
			push @{ $text{$pid} }, $_ if defined $pid && /^Process:|^\s+Thread |^\s+\*?\d+\s/;
		}
	}
	out("stacks: none (spindump: status $?)") unless %text;
	my %seen;
	while (defined(my $p = shift @todo)) {
		next if $seen{$p}++ || !$text{$p} || keys %seen > 20;
		my @l = @{ $text{$p} };
		push @todo, map { /(?:waiting for|blocked by)\b.*\[(\d+)\]/ ? $1 : () } @l;
		$#l = 99 if @l > 100;
		print map { "  stack: $_" } @l;
	}
	out("stacks: end");
}

open my $q, "<", $ask or die "$ask: $!\n";
out("watch: begin");
my $l;
if (open $l, "<", $log) { seek $l, 0, 2 } else { out("no log: $!"); undef $l }
my ($start, $new, $asked, $late, $n, $max, $end) = (time, time, undef, 0, 0, 0, 0);
until ($end || time - $start > $LIMIT) {
	if ($l) {
		while (<$l>) { chomp; out("log: $_") }
		seek $l, 0, 1;
	}
	while (<$q>) {
		chomp;
		$new = time;
		if ($_ eq "end") { $end = 1; last }
		if ($_ eq "question") { $asked = $new; next }
		my $ms = defined $asked ? 1000 * ($new - $asked) : 0;
		$n++;
		$max = $ms if $ms > $max;
		out(sprintf "%s, after %d ms", $_, $ms);
	}
	seek $q, 0, 1;
	if (!$end && !$late && time - $new > $LATE) {
		$late = 1;
		out("LATE: nothing new from the case for $LATE s");
		beside(\&look);
		beside(sub { ask_again("list") });
		beside(sub { ask_again("status", $bsd) });
	}
	sleep 0.1 unless $end;
}
if ($late) {
	my $until = time + $LOOK_S;
	sleep 0.1 while time < $until && waitpid(-1, WNOHANG) >= 0;
}
out(sprintf "%d questions, the longest %d ms", $n, $max);
print "watch: end\n";
