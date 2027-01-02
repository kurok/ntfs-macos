#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-PKG-05 (T-M6-02): argument handling and dry run of packaging/sign-and-notarize.sh. It never
# signs, notarizes or reads a keychain: a real run is refused here (no credentials are given) or
# is a dry run, which executes nothing. The tests use fake identity names.
# T-M7-51: the input check before any signing step, in real mode against a copy of the script whose
# PATH starts with stand-in tools (each records its call and exits 0; nothing is signed, no keychain
# is read), and the output list with BUILD-INFO. The signed-input cases use throw-away ssh keys made
# here (SSH_AUTH_SOCK unset). Where a case needs what only macOS has (BSD sed -i '' in the full run)
# or ssh-keygen is missing (the Linux container), it prints SKIP: <reason> and the others still run.
#
# Usage: sign_and_notarize_test.sh SCRIPT
# Exit: 0 all passed, 1 a check failed, 2 usage error.
set -u

script=${1:?usage: sign_and_notarize_test.sh SCRIPT}
[ -f "$script" ] || { echo "no script: $script"; exit 2; }
fail=0
pass=0

APP='Developer ID Application: Test Name (TEST000000)'
INST='Developer ID Installer: Test Name (TEST000000)'
unset SSH_AUTH_SOCK
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sign-test.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# check NAME WANT_EXIT PATTERN COMMAND...: the exit status must equal WANT_EXIT and the combined
# output must match the grep pattern (use . for any).
check() {
	name=$1 want=$2 pat=$3
	shift 3
	"$@" >"$tmp/out" 2>&1
	rc=$?
	if [ "$rc" != "$want" ]; then
		echo "FAIL: $name: exit $rc, want $want"
		sed 's/^/    /' "$tmp/out"
		fail=$((fail + 1))
	elif ! grep -q -- "$pat" "$tmp/out"; then
		echo "FAIL: $name: output lacks '$pat'"
		sed 's/^/    /' "$tmp/out"
		fail=$((fail + 1))
	else
		pass=$((pass + 1))
	fi
}
# absent NAME PATTERN: the last output must not match.
absent() {
	if grep -q -- "$2" "$tmp/out"; then
		echo "FAIL: $1: output has '$2'"
		fail=$((fail + 1))
	else
		pass=$((pass + 1))
	fi
}

check no-args 2 'usage:' sh "$script"
check unknown-arg 2 'unknown argument' sh "$script" --bogus
check not-a-pkg 2 'must be named ntfs-macos' sh "$script" --pkg x.txt --profile p --app-identity "$APP" --installer-identity "$INST"
check wrong-name 2 'must be named ntfs-macos' sh "$script" --pkg other.pkg --profile p --app-identity "$APP" --installer-identity "$INST"
check value-missing 2 'needs a value' sh "$script" --pkg
check value-is-option 2 'needs a value' sh "$script" --pkg --profile
check help 0 'usage:' sh "$script" --help

# Missing credentials: exit 3, names the missing arguments, points to the unsigned path.
check no-credentials 3 'missing credentials' sh "$script" --pkg ntfs-macos-x.pkg
check no-credentials-names 3 '--profile --app-identity --installer-identity' sh "$script" --pkg ntfs-macos-x.pkg
check no-credentials-hint 3 'ADR-011' sh "$script" --pkg ntfs-macos-x.pkg
check no-credentials-gatekeeper 3 'Gatekeeper blocks' sh "$script" --pkg ntfs-macos-x.pkg
check no-profile 3 '--profile' sh "$script" --pkg ntfs-macos-x.pkg --app-identity "$APP" --installer-identity "$INST"
check no-installer 3 '--installer-identity' sh "$script" --pkg ntfs-macos-x.pkg --profile p --app-identity "$APP"
# A dry run does not excuse a missing credential.
check dry-no-credentials 3 'missing credentials' sh "$script" --dry-run --pkg ntfs-macos-x.pkg

# Swapped identities are refused.
check swapped-app 2 'Developer ID Application' sh "$script" --pkg ntfs-macos-x.pkg --profile p --app-identity "$INST" --installer-identity "$INST"
check swapped-inst 2 'Developer ID Installer' sh "$script" --pkg ntfs-macos-x.pkg --profile p --app-identity "$APP" --installer-identity "$APP"

# Real mode with a missing package or missing tools must run nothing: exit 1 (no package) or 3
# (a tool such as notarytool is not installed here), and nothing is written.
sh "$script" --pkg "$tmp/in/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/o" >"$tmp/out" 2>&1
rc=$?
case $rc in
1 | 3) pass=$((pass + 1)) ;;
*) echo "FAIL: real run without the package: exit $rc, want 1 or 3"; fail=$((fail + 1)) ;;
esac
if [ -e "$tmp/o" ]; then
	echo "FAIL: real run wrote $tmp/o"
	fail=$((fail + 1))
else
	pass=$((pass + 1))
fi

# A real run needs the source archive in the input directory (GPL, T-M6-05): without it exit 1 and
# nothing written (3 where the signing tools are not installed).
mkdir -p "$tmp/in2"
for f in ntfs-macos-x.pkg setup.sh uninstall.sh manifest.txt BUILD-INFO SHA256SUMS; do : >"$tmp/in2/$f"; done
sh "$script" --pkg "$tmp/in2/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/in2/signed" >"$tmp/out" 2>&1
rc=$?
case $rc in
1) if grep -q 'lacks ntfs-macos-x-source.tar.gz' "$tmp/out"; then pass=$((pass + 1)); else echo "FAIL: missing source archive: wrong message"; cat "$tmp/out"; fail=$((fail + 1)); fi ;;
3) pass=$((pass + 1)) ;;
*) echo "FAIL: missing source archive: exit $rc, want 1 or 3"; fail=$((fail + 1)) ;;
esac
if [ -e "$tmp/in2/signed" ]; then echo "FAIL: a refused run wrote the output directory"; fail=$((fail + 1)); else pass=$((pass + 1)); fi
# The source archive must match its SHA256SUMS line: a wrong digest is refused (exit 1; 3 without the tools),
# a missing line is refused, a right digest passes this check (the run then stops later or at the tools).
# The other four files have right lines, so the source archive is the one refused.
printf 'source\n' >"$tmp/in2/ntfs-macos-x-source.tar.gz"
(cd "$tmp/in2" && shasum -a 256 ntfs-macos-x.pkg setup.sh uninstall.sh manifest.txt BUILD-INFO) >"$tmp/five.sums"
{ cat "$tmp/five.sums"; printf '%s  ntfs-macos-x-source.tar.gz\n' 0000000000000000000000000000000000000000000000000000000000000000; } >"$tmp/in2/SHA256SUMS"
sh "$script" --pkg "$tmp/in2/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/in2/signed" >"$tmp/out" 2>&1
rc=$?
case $rc in
1) if grep -q 'ntfs-macos-x-source.tar.gz does not match its line' "$tmp/out"; then pass=$((pass + 1)); else echo "FAIL: wrong source digest: wrong message"; cat "$tmp/out"; fail=$((fail + 1)); fi ;;
3) pass=$((pass + 1)) ;;
*) echo "FAIL: wrong source digest: exit $rc, want 1 or 3"; fail=$((fail + 1)) ;;
esac
cp "$tmp/five.sums" "$tmp/in2/SHA256SUMS"
sh "$script" --pkg "$tmp/in2/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/in2/signed" >"$tmp/out" 2>&1
rc=$?
case $rc in
1) if grep -q 'has no line for ntfs-macos-x-source.tar.gz' "$tmp/out"; then pass=$((pass + 1)); else echo "FAIL: no digest line: wrong message"; cat "$tmp/out"; fail=$((fail + 1)); fi ;;
3) pass=$((pass + 1)) ;;
*) echo "FAIL: no digest line: exit $rc, want 1 or 3"; fail=$((fail + 1)) ;;
esac

# --out-dir: the parent must exist, and it must not be the input's directory.
check outdir-no-parent 2 'parent of --out-dir' sh "$script" --dry-run --pkg "$tmp/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/no/such/dir"
check outdir-is-input 2 'must not be the directory' sh "$script" --dry-run --pkg "$tmp/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp"

# Dry run: every step is printed in order, nothing is executed, the package need not exist.
check dry-run 0 'dry run done' sh "$script" --dry-run --pkg "$tmp/ntfs-macos-x.pkg" --profile myprofile --app-identity "$APP" --installer-identity "$INST"
cp "$tmp/out" "$tmp/dry.txt"
# has TEXT DESCRIPTION: the dry-run output must hold the fixed string TEXT.
has() {
	if grep -qF -- "$1" "$tmp/dry.txt"; then
		pass=$((pass + 1))
	else
		echo "FAIL: dry run lacks $2 ($1)"
		fail=$((fail + 1))
	fi
}
has "'--expand-full'" 'expand'
has "--options runtime" 'hardened runtime'
has "--entitlements" 'entitlements for libfuse programs'
has "entitlements-libfuse.plist" 'entitlements file'
has "/usr/local/lib/libfuse" 'libfuse rule'
has "'--ownership' 'recommended'" 'pkgbuild ownership'
has "'productbuild'" 'productbuild'
has "lsbom -p MUGf" 'bill of materials check'
has "'productsign' '--sign' '$INST'" 'productsign identity'
has "'--keychain-profile' 'myprofile' '--wait'" 'notarytool submit'
has "'notarytool' 'log'" 'notarytool log on failure'
has "'stapler' 'staple'" 'staple'
has "'stapler' 'validate'" 'stapler validate'
has "'-a' '-t' 'install' '-vv'" 'spctl'
has "$tmp/signed/ntfs-macos-x.pkg" 'output name ntfs-macos-<label>.pkg in signed/'
has "SHA256SUMS" 'SHA256SUMS'
has "$tmp/ntfs-macos-x-source.tar.gz" 'copy of the source archive of the input directory'
has "$tmp/signed/" 'output directory of the copy'
# the output list: the dry-run command that writes the new SHA256SUMS names the source archive and
# BUILD-INFO (T-M7-51: the signature of SHA256SUMS covers BUILD-INFO too, as docs/INSTALL.md says)
grep '^+ (cd' "$tmp/dry.txt" | grep -F 'shasum -a 256' | grep -F '> SHA256SUMS)' >"$tmp/outlist"
if grep -qF ' ntfs-macos-x-source.tar.gz ' "$tmp/outlist"; then pass=$((pass + 1)); else echo "FAIL: SHA256SUMS command lacks the source archive"; fail=$((fail + 1)); fi
if grep -qF ' BUILD-INFO ' "$tmp/outlist"; then pass=$((pass + 1)); else echo "FAIL: SHA256SUMS command lacks BUILD-INFO"; cat "$tmp/outlist"; fail=$((fail + 1)); fi
has "BUILD-INFO" 'BUILD-INFO'
# the input check (T-M7-51) is printed before the package is expanded: shasum -c of the lines of the
# whole input set, and sign-release.sh --verify of the input directory
xn=$(grep -nF -- "'--expand-full'" "$tmp/dry.txt" | sed -n '1s/:.*//p')
for w in 'shasum -a 256 -c' "/scripts/sign-release.sh' '--verify' '<scratch dir>/in'" "'cp' '--' '$tmp/ntfs-macos-x.pkg'"; do
	n=$(grep -nF -- "$w" "$tmp/dry.txt" | sed -n '1s/:.*//p')
	if [ -n "$n" ] && [ -n "$xn" ] && [ "$n" -lt "$xn" ]; then
		pass=$((pass + 1))
	else
		echo "FAIL: dry run lacks the input check '$w' before --expand-full (line ${n:-none}, expand ${xn:-none})"
		fail=$((fail + 1))
	fi
done
if grep -F 'shasum -a 256 -c' "$tmp/dry.txt" | grep -F 'ntfs-macos-x.pkg setup.sh uninstall.sh manifest.txt BUILD-INFO ntfs-macos-x-source.tar.gz' >/dev/null; then
	pass=$((pass + 1))
else
	echo "FAIL: the dry-run input check does not name the six input files"
	fail=$((fail + 1))
fi
# The flatten that writes the user's uid must not be used.
if grep -q -- 'flatten-full' "$tmp/dry.txt"; then
	echo "FAIL: dry run uses flatten-full"
	fail=$((fail + 1))
else
	pass=$((pass + 1))
fi
# Order of the main steps by line number.
prev=0
ok=1
for w in "'--expand-full'" "options runtime" "'pkgbuild'" "'productbuild'" "lsbom" "'productsign'" "'notarytool' 'submit'" "'staple'" "'spctl'" "> SHA256SUMS)"; do
	n=$(grep -nF -- "$w" "$tmp/dry.txt" | sed -n '1s/:.*//p')
	if [ -z "$n" ] || [ "$n" -le "$prev" ]; then
		ok=0
		echo "FAIL: dry run step '$w' out of order (line ${n:-none})"
	fi
	prev=${n:-$prev}
done
if [ "$ok" = 1 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi
# The dry run never calls the keychain tool.
if grep -q '^+.*security' "$tmp/dry.txt"; then
	echo "FAIL: dry run uses security"
	fail=$((fail + 1))
else
	pass=$((pass + 1))
fi
# --out-dir is honoured.
check dry-outdir 0 "$tmp/custom/ntfs-macos-x.pkg" sh "$script" --dry-run --pkg "$tmp/ntfs-macos-x.pkg" --profile p --app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/custom"

# ---- T-M7-51: the input check in real mode, with stand-in tools ----
# A copy of the script whose PATH starts with stand-ins for every tool it checks for and every tool
# that signs, submits or reads a keychain. Each stand-in appends its name and arguments to calls.log
# and exits 0. Only `xcrun --find ...` (the availability check) may be called before the input check
# ends; after it, the stand-in pkgutil is the first call (the run then stops: the stand-in find lists
# no Mach-O file).
sim=$tmp/sim
bin=$tmp/bin
mkdir -p "$sim/packaging" "$sim/scripts" "$bin"
sed "s|^PATH=/usr/bin:/bin:/usr/sbin:/sbin\$|PATH=$bin:/usr/bin:/bin:/usr/sbin:/sbin|" "$script" >"$sim/packaging/sign-and-notarize.sh"
if grep -qx "PATH=$bin:/usr/bin:/bin:/usr/sbin:/sbin" "$sim/packaging/sign-and-notarize.sh"; then
	pass=$((pass + 1))
else
	echo "FAIL: the copy of the script does not put the stand-ins first on PATH"
	fail=$((fail + 1))
fi
cp "$(dirname -- "$script")/entitlements-libfuse.plist" "$sim/packaging/"
cp "$(dirname -- "$script")/../scripts/sign-release.sh" "$sim/scripts/"
# the payload of the stand-ins has no app
# shellcheck disable=SC2016 # for the script that is written
printf '#!/bin/sh\nprintf "%%s %%s\\n" component-plist "$*" >>"%s/calls.log"\n: >"$2"\n' "$tmp" >"$sim/packaging/component-plist.sh"
# In "full" mode (the file $tmp/full holds the input directory) the stand-ins act enough like the
# real tools for a run to end: pkgutil --expand-full makes a payload with one "Mach-O" file that
# links libfuse and then CHANGES the six files of the input directory (a change after the check),
# productbuild and productsign write their output file, notarytool reports Accepted.
cat >"$tmp/stand-in" <<STANDIN
#!/bin/sh
t=\${0##*/}
printf '%s %s\\n' "\$t" "\$*" >>"$tmp/calls.log"
[ -s "$tmp/full" ] || exit 0
for a in "\$@"; do last=\$a; done
case \$t in
pkgutil)
	case \$1 in
	--expand-full)
		c=\$3/component.pkg
		mkdir -p "\$c/Payload/Library/Application Support/ntfs-macos/doc" "\$c/Scripts"
		printf 'signature    none\\n' >"\$c/Payload/Library/Application Support/ntfs-macos/doc/BUILD-INFO"
		printf 'bin\\n' >"\$c/Payload/prog"
		printf '<pkg-info identifier="org.test" version="1.0">\\n' >"\$c/PackageInfo"
		: >"\$c/Bom"
		: >"\$3/Distribution"
		d=\$(cat "$tmp/full")
		for f in ntfs-macos-x.pkg setup.sh uninstall.sh manifest.txt BUILD-INFO ntfs-macos-x-source.tar.gz; do
			printf 'changed after the check\\n' >>"\$d/\$f"
		done
		;;
	--expand) mkdir -p "\$3/component.pkg" && : >"\$3/component.pkg/Bom" ;;
	esac
	;;
find) printf '%s/prog\\n' "\$1" ;;
file) echo 'Mach-O 64-bit executable arm64' ;;
otool) printf '\\t/usr/local/lib/libfuse.2.dylib (compatibility version 12.0.0)\\n' ;;
lsbom) echo '100755	0	0	./prog' ;;
productbuild | productsign) printf 'package from %s\\n' "\$t" >"\$last" ;;
xcrun) [ "\$1 \$2" != "notarytool submit" ] || printf '  id: 0000-test\\n  status: Accepted\\n' ;;
esac
exit 0
STANDIN
for t in pkgutil pkgbuild productbuild productsign codesign lsbom otool spctl file find xattr xcrun security; do
	cp "$tmp/stand-in" "$bin/$t"
	chmod 755 "$bin/$t"
done
: >"$tmp/full"
# mkin DIR: an input directory as release-local.sh leaves it (label line, six files, each listed once)
mkin() {
	rm -rf "$1"
	mkdir -p "$1"
	printf 'package bytes\n' >"$1/ntfs-macos-x.pkg"
	printf '#!/bin/sh\n' >"$1/setup.sh"
	printf '#!/bin/sh\n' >"$1/uninstall.sh"
	printf 'file x\n' >"$1/manifest.txt"
	printf 'signature    none\n' >"$1/BUILD-INFO"
	printf 'source\n' >"$1/ntfs-macos-x-source.tar.gz"
	(cd "$1" && { echo '# release x'; shasum -a 256 ntfs-macos-x.pkg setup.sh uninstall.sh manifest.txt BUILD-INFO ntfs-macos-x-source.tar.gz; } >SHA256SUMS)
}
# simrun NAME WANT_EXIT PATTERN INDIR: a real run of the copy; exit and message as check does
simrun() {
	: >"$tmp/calls.log"
	rm -rf "$tmp/simout"
	check "$1" "$2" "$3" sh "$sim/packaging/sign-and-notarize.sh" --pkg "$4/ntfs-macos-x.pkg" --profile p \
		--app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/simout"
	if [ -e "$tmp/simout" ]; then echo "FAIL: $1: wrote the output directory"; fail=$((fail + 1)); else pass=$((pass + 1)); fi
}
# refused NAME: nothing but the availability checks was called
refused() {
	if grep -v '^xcrun --find ' "$tmp/calls.log" | grep -q .; then
		echo "FAIL: $1: a tool was called before the input check refused:"
		sed 's/^/    /' "$tmp/calls.log"
		fail=$((fail + 1))
	else
		pass=$((pass + 1))
	fi
}
# reached NAME: the run passed the input check (the stand-in pkgutil was called first)
reached() {
	if [ "$(grep -v '^xcrun --find ' "$tmp/calls.log" | head -n 1 | cut -d' ' -f1-2)" = "pkgutil --expand-full" ]; then
		pass=$((pass + 1))
	else
		echo "FAIL: $1: the run did not get past the input check to pkgutil:"
		sed 's/^/    /' "$tmp/calls.log" "$tmp/out"
		fail=$((fail + 1))
	fi
}
si=$tmp/simin
# control: a complete unsigned input passes the check, says it is unsigned, and reaches pkgutil
mkin "$si"
simrun sim-good-unsigned 1 'SHA256SUMS.sig not found: the input is unsigned' "$si"
reached sim-good-unsigned
# the package differs from its line
mkin "$si"
printf 'x' >>"$si/ntfs-macos-x.pkg"
simrun sim-changed-pkg 1 'ntfs-macos-x.pkg does not match its line' "$si"
refused sim-changed-pkg
# a changed uninstall.sh
mkin "$si"
printf 'rm -rf /\n' >>"$si/uninstall.sh"
simrun sim-changed-uninstall 1 'uninstall.sh does not match its line' "$si"
refused sim-changed-uninstall
# no BUILD-INFO line
mkin "$si"
grep -v '  BUILD-INFO$' "$si/SHA256SUMS" >"$tmp/sums" && cp "$tmp/sums" "$si/SHA256SUMS"
simrun sim-no-buildinfo-line 1 'has no line for BUILD-INFO' "$si"
refused sim-no-buildinfo-line
# a repeated line
mkin "$si"
grep '  manifest.txt$' "$si/SHA256SUMS" >"$tmp/sums" && cat "$tmp/sums" >>"$si/SHA256SUMS"
simrun sim-repeated-line 1 'more than one line for manifest.txt' "$si"
refused sim-repeated-line
# a signed input: a SHA256SUMS.sig that verifies (throw-away key; the copy's release-signers holds it)
# passes; one by a key that is not in release-signers is refused before any tool runs
if command -v ssh-keygen >/dev/null 2>&1; then
	ssh-keygen -q -t ed25519 -N '' -C throwaway-test -f "$tmp/key"
	ssh-keygen -q -t ed25519 -N '' -C throwaway-other -f "$tmp/other"
	printf 'ntfs-macos-release namespaces="ntfs-macos-release" %s\n' "$(cut -d' ' -f1,2 "$tmp/key.pub")" >"$sim/packaging/release-signers"
	mkin "$si"
	sh "$sim/scripts/sign-release.sh" --key "$tmp/key" "$si" >"$tmp/out" 2>&1 || { echo "FAIL: signing the sample input"; cat "$tmp/out"; fail=$((fail + 1)); }
	simrun sim-good-signed 1 'no Mach-O' "$si"
	absent sim-good-signed 'the input is unsigned'
	reached sim-good-signed
	rm -f "$si/SHA256SUMS.sig"
	ssh-keygen -q -Y sign -f "$tmp/other" -n ntfs-macos-release "$si/SHA256SUMS"
	simrun sim-bad-signature 1 'SHA256SUMS.sig does not verify' "$si"
	refused sim-bad-signature
	# a signed input whose release line names another label than the package (signed directly, so
	# only this check can refuse it)
	mkin "$si"
	sed 's/^# release x$/# release y/' "$si/SHA256SUMS" >"$tmp/sums" && cp "$tmp/sums" "$si/SHA256SUMS"
	ssh-keygen -q -Y sign -f "$tmp/key" -n ntfs-macos-release "$si/SHA256SUMS"
	simrun sim-signed-label-mismatch 1 "is for release 'y', not 'x'" "$si"
	refused sim-signed-label-mismatch
	# a signed input without a release line
	mkin "$si"
	grep -v '^# release ' "$si/SHA256SUMS" >"$tmp/sums" && cp "$tmp/sums" "$si/SHA256SUMS"
	ssh-keygen -q -Y sign -f "$tmp/key" -n ntfs-macos-release "$si/SHA256SUMS"
	simrun sim-signed-no-release-line 1 "exactly one '# release <label>' line" "$si"
	refused sim-signed-no-release-line
	# release-signers without a key: a setup error, reported as such, not as a bad signature
	mkin "$si"
	sh "$sim/scripts/sign-release.sh" --key "$tmp/key" "$si" >"$tmp/out" 2>&1 || { echo "FAIL: signing the sample input"; cat "$tmp/out"; fail=$((fail + 1)); }
	cp "$sim/packaging/release-signers" "$tmp/signers.keep"
	printf '# no key yet\n' >"$sim/packaging/release-signers"
	simrun sim-no-release-key 1 'has no release key yet' "$si"
	absent sim-no-release-key 'does not verify'
	refused sim-no-release-key
	cp "$tmp/signers.keep" "$sim/packaging/release-signers"
	# a file in the input directory that SHA256SUMS does not list is not part of the input set: it is
	# not copied, not checked and not published, so a signed input with one is still accepted
	mkin "$si"
	sh "$sim/scripts/sign-release.sh" --key "$tmp/key" "$si" >"$tmp/out" 2>&1 || { echo "FAIL: signing the sample input"; cat "$tmp/out"; fail=$((fail + 1)); }
	printf 'extra\n' >"$si/NOTES.txt"
	simrun sim-signed-extra-file 1 'no Mach-O' "$si"
	reached sim-signed-extra-file
else
	echo "SKIP: the signed-input cases (sim-good-signed and the others): ssh-keygen not found"
fi
# the release line of an unsigned input: another label is refused, no line is allowed
mkin "$si"
sed 's/^# release x$/# release y/' "$si/SHA256SUMS" >"$tmp/sums" && cp "$tmp/sums" "$si/SHA256SUMS"
simrun sim-unsigned-label-mismatch 1 "is for release 'y', not 'x'" "$si"
refused sim-unsigned-label-mismatch
mkin "$si"
grep -v '^# release ' "$si/SHA256SUMS" >"$tmp/sums" && cp "$tmp/sums" "$si/SHA256SUMS"
simrun sim-unsigned-no-release-line 1 'the input is unsigned' "$si"
reached sim-unsigned-no-release-line
# SHA256SUMS that lists a sixth file
mkin "$si"
printf 'notes\n' >"$si/NOTES.txt"
(cd "$si" && shasum -a 256 NOTES.txt) >>"$si/SHA256SUMS"
simrun sim-sixth-file 1 "lists 'NOTES.txt'" "$si"
refused sim-sixth-file

# A full run with the stand-ins: the input directory is changed after the check (by the stand-in
# pkgutil), and the output is still made of the checked copies: the package is expanded from the
# scratch copy, the published files equal the originals, and the output SHA256SUMS (with BUILD-INFO)
# describes them. The script edits BUILD-INFO with BSD sed (`sed -i ''`, macOS only; GNU sed reads
# '' as the script): where the sed of the script's PATH does not take that form, the case is skipped.
printf 'a\n' >"$tmp/sedprobe"
if (PATH=/usr/bin:/bin:/usr/sbin:/sbin && sed -i '' 's/a/b/' "$tmp/sedprobe") >/dev/null 2>&1 &&
	[ "$(cat "$tmp/sedprobe")" = b ]; then
	bsdsed=1
else
	bsdsed=0
	echo "SKIP: sim-full-run and sim-full-run-sign-output: the sed of the script's PATH does not take BSD sed -i '' (not macOS)"
fi
if [ "$bsdsed" = 1 ]; then
	mkin "$si"
	mkdir -p "$tmp/orig"
	cp "$si"/* "$tmp/orig/"
	printf '%s\n' "$si" >"$tmp/full"
	: >"$tmp/calls.log"
	rm -rf "$tmp/fullout"
	check sim-full-run 0 'wrote' sh "$sim/packaging/sign-and-notarize.sh" --pkg "$si/ntfs-macos-x.pkg" --profile p \
		--app-identity "$APP" --installer-identity "$INST" --out-dir "$tmp/fullout"
	: >"$tmp/full"
	if grep -q 'changed after the check' "$si/uninstall.sh"; then pass=$((pass + 1)); else echo "FAIL: sim-full-run: the stand-in did not change the input"; fail=$((fail + 1)); fi
	if grep -q "^pkgutil --expand-full $si/" "$tmp/calls.log" || ! grep -q '^pkgutil --expand-full .*/in/ntfs-macos-x.pkg ' "$tmp/calls.log"; then
		echo "FAIL: sim-full-run: the package was not expanded from the checked copy"
		grep '^pkgutil' "$tmp/calls.log" | sed 's/^/    /'
		fail=$((fail + 1))
	else
		pass=$((pass + 1))
	fi
	for f in setup.sh uninstall.sh manifest.txt ntfs-macos-x-source.tar.gz; do
		if cmp -s "$tmp/orig/$f" "$tmp/fullout/$f"; then pass=$((pass + 1)); else echo "FAIL: sim-full-run: the output $f is not the checked copy"; fail=$((fail + 1)); fi
	done
	if grep -q 'changed after the check' "$tmp/fullout/BUILD-INFO" || ! grep -q '^signature    Developer ID, notarized' "$tmp/fullout/BUILD-INFO"; then
		echo "FAIL: sim-full-run: the output BUILD-INFO is not the checked copy with the signature line changed"
		fail=$((fail + 1))
	else
		pass=$((pass + 1))
	fi
	if (cd "$tmp/fullout" && shasum -a 256 -c SHA256SUMS >/dev/null 2>&1) &&
		[ "$(sed 's/^[0-9a-f]*  //' "$tmp/fullout/SHA256SUMS" | tr '\n' ' ')" = "ntfs-macos-x.pkg setup.sh uninstall.sh manifest.txt BUILD-INFO ntfs-macos-x-source.tar.gz " ]; then
		pass=$((pass + 1))
	else
		echo "FAIL: sim-full-run: the output SHA256SUMS does not list and match the six output files"
		sed 's/^/    /' "$tmp/fullout/SHA256SUMS"
		fail=$((fail + 1))
	fi
	# the output directory is accepted by sign-release.sh --label (every file listed, BUILD-INFO included)
	if command -v ssh-keygen >/dev/null 2>&1; then
		check sim-full-run-sign-output 0 'SHA256SUMS.sig verifies' sh "$sim/scripts/sign-release.sh" --key "$tmp/key" --label x "$tmp/fullout"
	else
		echo "SKIP: sim-full-run-sign-output: ssh-keygen not found"
	fi
fi

# The entitlements file is a valid plist with the one entitlement (plutil exists on macOS only).
ents=$(dirname -- "$script")/entitlements-libfuse.plist
if [ -f "$ents" ]; then
	pass=$((pass + 1))
else
	echo "FAIL: no $ents"
	fail=$((fail + 1))
fi
if grep -q 'com.apple.security.cs.disable-library-validation' "$ents"; then
	pass=$((pass + 1))
else
	echo "FAIL: entitlement missing in $ents"
	fail=$((fail + 1))
fi
if command -v plutil >/dev/null 2>&1; then
	if plutil -lint "$ents" >/dev/null 2>&1; then pass=$((pass + 1)); else echo "FAIL: plutil -lint $ents"; fail=$((fail + 1)); fi
fi

# The script file itself must not hold a credential-looking literal.
if grep -q 'TEST000000\|keychain-password' "$script"; then
	echo "FAIL: script holds a credential literal"
	fail=$((fail + 1))
else
	pass=$((pass + 1))
fi

echo "sign_and_notarize_test: $pass passed, $fail failed"
[ "$fail" = 0 ]
