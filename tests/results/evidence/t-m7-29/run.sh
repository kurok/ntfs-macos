#!/bin/sh
set -u
G=${G:?directory with mp.c and guest.sh; measure.txt is written here}
T=vm/macos/tart.sh
name=ntfsmac-mp-$$
trap '"$T" delete "$name"' EXIT
"$T" clone "$name" --from golden && "$T" run "$name" || exit 2
(cd $G && tar -cf - mp.c guest.sh) | tart exec -i "$name" /bin/sh -c 'rm -rf ~/m && mkdir -p ~/m && tar -xf - -C ~/m'
tart exec "$name" /bin/sh -c 'sh ~/m/guest.sh' > $G/measure.txt 2>&1
echo "exit $?" >> $G/measure.txt
