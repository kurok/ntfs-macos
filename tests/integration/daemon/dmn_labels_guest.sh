#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-11, I-DMN-18 at daemon level: every hostile-label image of docs/TEST_STRATEGY.md section 3.3
# (tests/fixtures/gen/labels.sh, 28 images) is attached to the real daemon. Pass: the mount point
# is /Volumes/<expected leaf> (the expected leaf comes from the generator, written from ADR-016,
# not from the code under test), `ps -o args` of the worker shows no option beyond the allow-list
# and nothing of the raw label (`volname` is exactly the leaf), the system shows the volume under the
# name of the leaf (T-M7-164), and nothing is created outside /Volumes. The pair label-dup-a/-b is attached together:
# `DATA`, then `DATA 2`.
#
# I-DMN-33 (T-M7-32): the daemon's descriptor of a mount point directory must not outlive the
# volume record when the directory cannot be removed (it failed before the fix: one descriptor more
# per cycle whose file was placed). 20 cycles of
# attach, a file placed in the new mount point directory before the mount covers it (a watcher
# enters the directory the moment it appears and creates the file there, so the file lies in the
# directory under the mount), unmount, detach. Assert: the number of /Volumes/* directory
# descriptors of ntfsmacd (lsof -p) does not grow over the cycles, and the daemon still attaches a
# volume afterwards. The counts, the leftover directories and each cycle go to
# `EVIDENCE I-DMN-33:` lines. The leftover directories hold only the planted file and are removed at
# the end. Usage: dmn_labels_guest.sh DIR.
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
. "$d/tests/integration/daemon/dmn_lib.sh"
prepare

# the options the daemon may give the worker (ARCHITECTURE.md section 3.3 and mount-options.json)
# keys of the -o list (the daemon builds it: ARCHITECTURE.md section 3.3; the observed vector of a rw mount is
# backend=fskit,local,norecover,noatime,windows_names,nocompression,no_detach,streams_interface=openxattr,uid,gid,fmask,dmask,volname; ro adds ro)
ALLOWED='backend local norecover noatime windows_names nocompression no_detach streams_interface uid gid fmask dmask ro volname'
BANNED='recover remove_hiberfile allow_other fsname rdonly default_permissions'

args_ok() { # args_ok LINE: every -o key is on the allow-list, none is banned, no label bytes
	# every -o group of the line, not only the last
	# volname=LEAF ends the line and may hold a space: its value is compared by the caller
	opts=$(printf '%s\n' "${1%,volname=*},volname=" | grep -oE -- ' -o [^ ]+' | sed 's/^ -o //')
	[ -n "$opts" ] || return 1
	for kv in $(printf '%s\n' "$opts" | tr ',' ' '); do
		k=${kv%%=*}
		case " $BANNED " in *" $k "*) echo "the banned option '$k' is present"; return 1 ;; esac
		case " $ALLOWED " in *" $k "*) ;; *) echo "option '$k' is not on the allow-list"; return 1 ;; esac
	done
	return 0
}

before_root=$(ls -A / | tr '\n' ' ')
echo "== start the job"
start_daemon

check_one() { # check_one NAME BSD EXPECTED_LEAF
	n=$1 bsd=$2 leaf=$3
	st=$(sget "$bsd" state); mp=$(sget "$bsd" mountpoint); mo=$(sget "$bsd" mount)
	eq "I-DMN-18 $n: state" "$st $mo" "Mounted rw"
	eq "I-DMN-18 $n: mount point" "$mp" "/Volumes/$leaf"
	check "I-DMN-18 $n: the directory exists and is the mount" sh -c "[ -d '/Volumes/$leaf' ]"
	line=$(ps -axww -o args= | grep -F "$INSTALL/ntfsmac-worker" | grep -v grep | head -1)
	if [ -n "$line" ]; then
		check "I-DMN-18 $n: the worker's options are all on the allow-list, none is banned" args_ok "$line"
		case $line in *"$INSTALL/ntfsmac-worker /dev/fd/"*" /Volumes/"*) pass "I-DMN-18 $n: the worker is started with a descriptor and the mount point only" ;; *) failf "I-DMN-18 $n: unexpected worker arguments: $line" ;; esac
		# compared with the mount point of the same line: ps may show non-ASCII bytes in vis(3) form
		if printf '%s\n' "$line" | LC_ALL=C grep -q ' /Volumes/\(.*\) -o [^ ]*,volname=\1$'; then pass "I-DMN-18 $n: volname is the leaf"; else failf "I-DMN-18 $n: volname is not the leaf: $line"; fi
	else
		failf "I-DMN-18 $n: no worker process found"
	fi
	# T-M7-164: the name Finder shows is the leaf, passed as volname. Finder itself is not
	# scriptable unattended (Automation permission); the display name the system gives the path is
	# what Finder asks for (NSFileManager displayNameAtPath), and needs no permission.
	vn=$(tmo 20 osascript -l JavaScript -e "ObjC.import('Foundation'); \$.NSFileManager.defaultManager.displayNameAtPath('/Volumes/$leaf').js" 2>/dev/null)
	if [ "$vn" = "$leaf" ]; then
		pass "I-DMN-18 $n: the name that the system shows for the volume is the leaf (T-M7-164)"
	else
		failf "I-DMN-18 $n: the system shows the volume as '$vn', not as the leaf '$leaf'"
	fi
}

for lf in "$d"/fixtures/label-*.leaf; do
	n=$(basename "$lf" .leaf)
	case $n in label-dup-a | label-dup-b) continue ;; esac
	[ -z "${DMN_ONLY:-}" ] || case " $DMN_ONLY " in *" $n "*) ;; *) continue ;; esac
	leaf=$(cat "$lf")
	img=$(fresh_image "$n") || { failf "$n: no image"; continue; }
	bsd=$(attach_image "$img")
	wait_settled 120 "$bsd" || true
	echo "-- $n ($bsd) expected leaf '$leaf': mount point '$(sget "$bsd" mountpoint)'"
	check_one "$n" "$bsd" "$leaf"
	"$CLI" unmount "$bsd" >/dev/null 2>&1
	wait_for 60 sh -c "[ \"\$('$CLI' status $bsd 2>&1 | sed -n 's/^  state: //p' | head -1)\" = Appeared ]" || note "$n: no return to Appeared"
	check "I-DMN-18 $n: the mount point directory is gone" sh -c "[ ! -e '/Volumes/$leaf' ]"
	detach_image "$bsd"
	rm -f "$img"
done

echo "== the pair with the same label: DATA, then DATA 2"
ia=$(fresh_image label-dup-a); ib=$(fresh_image label-dup-b)
ba=$(attach_image "$ia")
wait_for 120 settled_s "$ba" || true
bb=$(attach_image "$ib")
wait_settled 120 "$bb" || true
ma=$(sget "$ba" mountpoint); mb=$(sget "$bb" mountpoint)
echo "-- dup-a ($ba): '$ma'; dup-b ($bb): '$mb'"
eq "I-DMN-18 label-dup-a: mount point" "$ma" "/Volumes/DATA"
eq "I-DMN-18 label-dup-b: mount point gets a suffix" "$mb" "/Volumes/DATA 2"
"$CLI" unmount "$ba" >/dev/null 2>&1
"$CLI" unmount "$bb" >/dev/null 2>&1
wait_for 60 sh -c "[ ! -e '/Volumes/DATA' ] && [ ! -e '/Volumes/DATA 2' ]" || true
check "the two mount points are gone" sh -c "[ ! -e '/Volumes/DATA' ] && [ ! -e '/Volumes/DATA 2' ]"
detach_image "$ba"; detach_image "$bb"

after_root=$(ls -A / | tr '\n' ' ')
eq "I-DMN-18: nothing was created in / by the daemon" "$after_root" "$before_root"
note "entries left in /Volumes: $(ls -A /Volumes | tr '\n' '|')"

# ---------------------------------------------------------------- I-DMN-33 (T-M7-32)
# dirfd_look: df_list gets the numbered descriptors of ntfsmacd that are directories under /Volumes, one FD=PATH per line;
# status 1: no daemon, or no list from lsof
dirfd_look() {
	df_pid=$(daemon_pid)
	[ -n "$df_pid" ] && df_all=$(lsof_list 60 -p "$df_pid" -F ftn) || return 1
	df_list=$(printf '%s\n' "$df_all" | awk '
		/^f/ { fd = substr($0, 2) } /^t/ { t = substr($0, 2) }
		/^n/ { if (fd ~ /^[0-9]+$/ && t == "DIR" && index(substr($0, 2), "/Volumes/") == 1) printf "%s=%s\n", fd, substr($0, 2) }')
}
# dirfds: their number, asked again for DIRFD_S seconds; -1: no daemon, or no list from lsof
DIRFD_S=30
dirfds() {
	wait_for "$DIRFD_S" dirfd_look || { echo -1; return; }
	printf '%s' "$df_list" | awk 'END { print NR }'
}
dirfd_names() { dirfd_look && printf '%s' "$df_list" | tr '\n' '|'; }
# plant_watch OUT: wait up to 90 s for a new entry in /Volumes, enter it at once and create the file
# I-DMN-33.planted there; OUT gets "under PATH" (the file lies in the directory itself, on the system
# volume), "late PATH" (the mount covered the directory first: the file went into the NTFS volume),
# or "none", "nochdir ..." or "nofile ...". The working directory is left again right after the create.
plant_watch() {
	perl -MTime::HiRes=sleep,time -e '
		my ($out) = @ARGV;
		my %old;
		opendir(my $d, "/Volumes") or die "opendir: $!";
		$old{$_} = 1 for readdir($d);
		closedir($d);
		my ($end, $new) = (time + 90, undef);
		while (!defined $new && time < $end) {
			opendir($d, "/Volumes") or die "opendir: $!";
			for (readdir($d)) { $new = $_ if !$old{$_} && !defined $new }
			closedir($d);
			sleep 0.002 unless defined $new;
		}
		open(my $o, ">", $out) or die "open $out: $!";
		if (!defined $new) { print $o "none\n"; exit 0 }
		my $p = "/Volumes/$new";
		my $vdev = (stat("/Volumes"))[0];
		if (!chdir($p)) { print $o "nochdir $! $p\n"; exit 0 }
		my $ok = open(my $f, ">", "I-DMN-33.planted");
		my $err = "$!";
		if ($ok) { print $f "placed by I-DMN-33\n"; close($f) }
		my $fdev = $ok ? (stat("I-DMN-33.planted"))[0] : -1;
		chdir("/");
		if (!$ok) { print $o "nofile $err $p\n"; exit 0 }
		print $o (($fdev == $vdev) ? "under" : "late"), " $p\n";
	' "$1"
}
if [ -z "${DMN_ONLY:-}" ] || contains " $DMN_ONLY " " I-DMN-33 "; then
	# The cycle counter has a name of its own: the wait_for of that time used `i`, so a loop on `i` restarted after every
	# wait (the 507caa8 run). Bounded by DMN33_CYCLES cycles, DMN33_MINUTES minutes in all and a floor of free space.
	DMN33_CYCLES=20 DMN33_MINUTES=20 DMN33_FREE_MB=2048
	echo "== I-DMN-33 (T-M7-32): a file in the mount point directory, $DMN33_CYCLES cycles; the daemon's directory descriptors must not grow"
	img33=$(fresh_image label-dup-a)
	vol0=$(ls -A /Volumes)
	n0=$(dirfds)
	echo "EVIDENCE I-DMN-33: before the cycles: $n0 /Volumes directory descriptor(s) of ntfsmacd: $(dirfd_names); free space $(free_mb) MiB"
	under=0 late=0 other=0 mounted=0 c33=1
	c33_end=$(($(date +%s) + DMN33_MINUTES * 60))
	while [ "$c33" -le "$DMN33_CYCLES" ]; do
		if [ "$(date +%s)" -ge "$c33_end" ]; then
			note "I-DMN-33: stopped before cycle $c33: the bound of $DMN33_MINUTES minutes is reached"
			break
		fi
		if [ "$(free_mb)" -lt "$DMN33_FREE_MB" ]; then
			note "I-DMN-33: stopped before cycle $c33: less than $DMN33_FREE_MB MiB free ($(free_mb) MiB)"
			break
		fi
		plant_watch "$work/plant.$c33" &
		wpid=$!
		sleep 1
		b=$(attach_image "$img33") || { failf "I-DMN-33 cycle $c33: attach_image"; kill "$wpid" 2>/dev/null; wait "$wpid" 2>/dev/null; break; }
		wait_for 120 settled_s "$b" || true
		st=$(sget "$b" state); mo=$(sget "$b" mount); mp=$(sget "$b" mountpoint)
		[ "$st $mo" != "Mounted rw" ] || mounted=$((mounted + 1))
		"$CLI" unmount "$b" >/dev/null 2>&1
		wait_for 60 has_state "$b" Appeared || note "I-DMN-33 cycle $c33: no return to Appeared (state '$(sget "$b" state)')"
		detach_image "$b"
		wait "$wpid" 2>/dev/null
		res=$(cat "$work/plant.$c33" 2>/dev/null || echo "no answer")
		case $res in under\ *) under=$((under + 1)) ;; late\ *) late=$((late + 1)) ;; *) other=$((other + 1)) ;; esac
		echo "EVIDENCE I-DMN-33: cycle $c33: '$st $mo' at '$mp'; file: $res; directory left: $([ -n "$mp" ] && [ -d "$mp" ] && echo yes || echo no); daemon /Volumes directory descriptors now $(dirfds)"
		c33=$((c33 + 1))
	done
	ncyc=$((c33 - 1))
	n1=$(dirfds)
	echo "EVIDENCE I-DMN-33: after $ncyc cycles: $n1 /Volumes directory descriptor(s) of ntfsmacd (before: $n0): $(dirfd_names); free space $(free_mb) MiB"
	echo "EVIDENCE I-DMN-33: cycles Mounted rw $mounted; file under the mount point $under, too late (inside the volume) $late, other $other"
	left=$(ls -A /Volumes | while IFS= read -r e; do printf '%s\n' "$vol0" | grep -qxF -- "$e" || printf '%s\n' "$e"; done)
	nleft=$(printf '%s' "$left" | grep -c . || true)
	echo "EVIDENCE I-DMN-33: leftover directories in /Volumes made during the cycles: $nleft: $(printf '%s' "$left" | tr '\n' '|')"
	check "I-DMN-33: all $DMN33_CYCLES cycles ran, no more ($ncyc)" [ "$ncyc" -eq "$DMN33_CYCLES" ]
	check "I-DMN-33: at least one cycle placed the file in the mount point directory itself ($under of $ncyc)" [ "$under" -ge 1 ]
	if [ "$n0" -ge 0 ] && [ "$n1" -ge 0 ]; then
		eq "I-DMN-33: growth of the daemon's /Volumes directory descriptors over $ncyc cycles" "$((n1 - n0))" 0
	else
		failf "I-DMN-33: could not look at the daemon's /Volumes directory descriptors: $n0 before, $n1 after the cycles (-1: no daemon, or lsof gave no list)"
	fi
	# the attach after the cycles; when it fails, the daemon's lines of that attach say why (recorded as evidence)
	lb=$(logcat | wc -l | tr -d ' ')
	b=$(attach_image "$img33")
	wait_for 120 settled_s "$b" || true
	fs=$(sget "$b" state) fm=$(sget "$b" mount) fr=$(sget "$b" reason) fp=$(sget "$b" mountpoint)
	eq "I-DMN-33: the daemon still attaches a volume afterwards" "$fs $fm" "Mounted rw"
	echo "EVIDENCE I-DMN-33: the attach after the cycles: '$fs $fm' reason '$fr' at '$fp' (leftover directories $nleft of the 99 names of a label; free space $(free_mb) MiB)"
	if [ "$fs $fm" != "Mounted rw" ]; then
		logcat | tail -n +"$((lb + 1))" | sed 's/^/EVIDENCE I-DMN-33: the attach after the cycles, daemon log: /'
		sudo -n tail -n 8 "$CLOG" 2>/dev/null | sed 's/^/EVIDENCE I-DMN-33: the attach after the cycles, children log: /'
	fi
	"$CLI" unmount "$b" >/dev/null 2>&1
	wait_for 60 has_state "$b" Appeared || true
	detach_image "$b"
	rm -f "$img33"
	# remove the leftovers: only a directory made during the cycles that holds nothing but the planted file
	printf '%s\n' "$left" | while IFS= read -r e; do
		[ -n "$e" ] || continue
		x="/Volumes/$e"
		if [ "$(sudo -n ls -A "$x" 2>/dev/null)" = I-DMN-33.planted ]; then
			if ! { sudo -n rm -f "$x/I-DMN-33.planted" && sudo -n rmdir "$x"; }; then
				note "I-DMN-33: could not remove '$x'"
			fi
		elif [ -d "$x" ]; then
			note "I-DMN-33: '$x' is left as it is (not only the planted file: $(sudo -n ls -A "$x" 2>/dev/null | tr '\n' '|'))"
		fi
	done
	# the guest as it was found: no image of the run attached, /Volumes as before, the journal empty
	for x in $(our_images); do tmo 60 hdiutil detach "$x" -force >/dev/null 2>&1 || true; done
	reset_journal
	check "I-DMN-33: the guest is left as found (no image of the run attached, /Volumes as before, journal empty)" \
		sh -c '[ -z "$1" ] && [ "$2" = "$3" ] && [ "$4" = 0 ]' _ "$(our_images)" "$vol0" "$(ls -A /Volumes)" "$(journal_count)"
fi
echo "-- daemon log (tail)"
logcat | tail -20
finish
