set -u
cd "$HOME/m" || exit 2
sw_vers | tr '\n' ' '; echo
cc -std=c17 -Wall -Wextra -o mp mp.c -framework DiskArbitration -framework CoreFoundation -framework IOKit || exit 2
echo "== boot disks"; ./mp disk0 disk0s1 disk0s2 2>&1 | head
for kind in raw gpt; do
	img=/tmp/t-$kind.img
	if [ $kind = raw ]; then
		dd if=/dev/zero of=$img bs=1m count=64 2>/dev/null
		dev=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage $img | awk 'NR==1{print $1}')
	else
		hdiutil create -size 64m -layout GPTSPUD -fs MS-DOS -volname T -ov /tmp/t-gpt >/dev/null
		dev=$(hdiutil attach -nomount /tmp/t-gpt.dmg | awk 'NR==1{print $1}')
	fi
	b=${dev#/dev/}
	echo "== hot-attached $kind image $b"; diskutil list "$b" | sed -n 1,8p
	./mp "$b" "${b}s1" "${b}s2"
	hdiutil detach "$dev" -force >/dev/null
done
echo "== CRawDiskImage of an NTFS fixture-sized image with an MBR (same class the tests use)"
