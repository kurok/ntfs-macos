# SPDX-License-Identifier: GPL-2.0-or-later
# shellcheck shell=sh
#
# The processes below a process, for the scripts that stop a stage or a driver (T-M7-128).

# proc_list: one line "PID PARENT-PID COMMAND" for every process
proc_list() { ps -axww -o pid= -o ppid= -o comm=; }

# proc_tree WHICH ID...: reads such a list and prints the ID of each process named and of all their descendants, one per line,
# the top first. An ID is a PID, or PID@TEXT when the first column of the list is so (run-suite.sh: PID@START-TIME); a process
# that is not in the list with that ID is left out. No ID: nothing.
# Below 0 and 1 are all processes of the user, so neither is ever in a tree, and a call with an ID that is 0, 1, empty or no
# number is refused: an error, no list and exit 1, also when the other IDs are good. A caller must not signal anything then.
# WHICH is `all`, or `stop`: the processes that may get TERM. That leaves out the output filters of the pipelines: a stage that
# is stopped writes the output of its clean-up through them, and a filter that is ended with it turns that into a SIGPIPE that
# cuts the clean-up short. A filter ends by itself when the last process that writes to it has ended.
proc_tree() {
	_pt_which=$1
	shift
	for _pt_id in "$@"; do
		case ${_pt_id%%@*} in
		'' | *[!0-9]* | 0* | 1)
			echo "proc_tree: refused: '$_pt_id' is not a process to start from" >&2
			return 1
			;;
		esac
	done
	awk -v which="$_pt_which" -v want="$*" '
		BEGIN { n = split("tee sed awk cat tail head grep tr cut sort", f, " "); for (i = 1; i <= n; i++) filter[f[i]] = 1 }
		{
			p = $1; sub(/@.*/, "", p)
			if (p + 0 <= 1) next
			id[p] = $1; kids[$2] = kids[$2] " " p
			c = $3; sub(/.*\//, "", c); name[p] = c
		}
		END {
			n = split(want, w, " "); m = 0
			for (i = 1; i <= n; i++) {
				p = w[i]; sub(/@.*/, "", p)
				if ((p in id) && id[p] == w[i] && !(p in seen)) { seen[p] = 1; q[++m] = p }
			}
			for (i = 1; i <= m; i++) {
				if (!(which == "stop" && (name[q[i]] in filter))) print id[q[i]]
				n = split(kids[q[i]], k, " ")
				for (j = 1; j <= n; j++) if (!(k[j] in seen)) { seen[k[j]] = 1; q[++m] = k[j] }
			}
		}'
}
