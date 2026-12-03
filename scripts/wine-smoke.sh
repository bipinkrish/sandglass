#!/bin/sh
# Smoke test of the Windows binary under Wine (x86_64 container).  From the project folder:
#
#   docker run --rm --platform linux/amd64 -v "$PWD":/src:ro debian:trixie-slim \
#       sh /src/scripts/wine-smoke.sh
#
# Wine is not Windows (locks, deletion and links differ), so this only shows
# that the program runs and round-trips; it does not replace a Windows run.
set -e
apt-get update -qq >/dev/null
apt-get install -y -qq --no-install-recommends wine wine64 unzip >/dev/null 2>&1
export WINEDEBUG=-all WINEPREFIX=/tmp/wp LANG=C.UTF-8 LC_ALL=C.UTF-8
mkdir -p /t && cd /t
unzip -q /src/dist/sandglass-*-windows-x86_64.zip
SG="wine ./sandglass.exe"
$SG --version
# a tree: nested folders, unicode and spaces, empty file, big files
mkdir -p tree/a/b tree/empty "tree/ünï cødé"
for i in $(seq 1 60); do seq 1 $((i * 50)) > tree/a/f$i.txt; done
head -c 3000000 /dev/urandom > tree/a/b/random.bin
seq 1 400000 > tree/big.txt
: > tree/a/empty.bin
echo snow > "tree/ünï cødé/☃.txt"
chmod 444 tree/a/f7.txt
cp -a tree want
$SG pack tree --delete -l 1 -q
test ! -e tree && echo "pack: folder consumed"
$SG list tree.sand | head -3
$SG test tree.sand
mkdir x && $SG extract tree.sand tree/a/b -C x -q && cmp x/tree/a/b/random.bin want/a/b/random.bin && echo "extract ok"
$SG unpack tree.sand --delete -q
test ! -e tree.sand && echo "unpack: archive consumed"
diff -r want tree && echo "round trip: identical contents"
[ "$(stat -c %Y want/big.txt)" = "$(stat -c %Y tree/big.txt)" ] && echo "mtime kept"
# (the container runs as root, for whom -w is always true: look at the mode)
stat -c %A tree/a/f7.txt | grep -q '^-r-.r..r..' && echo "read-only kept"
for l in 5 8; do $SG pack tree --delete -l $l -T 4 -q && $SG unpack tree.sand --delete -T 3 -q; done
diff -r want tree && echo "levels 5 and 8 with threads: identical"
$SG pack tree --keep -q && test -d tree && test ! -e tree.sand.part && echo "pack --keep: folder kept"
mkdir k && $SG unpack tree.sand --keep -C k -q && test -e tree.sand && diff -r want k/tree && echo "unpack --keep: identical, archive kept"
# register: the .sand type for this user, its icon inside sandglass.exe
$SG register
wine reg query 'HKCU\Software\Classes\.sand' | tr -d '\r' | grep -q sandglass.archive && echo "register: .sand -> sandglass.archive"
wine reg query 'HKCU\Software\Classes\sandglass.archive\DefaultIcon' | tr -d '\r' | grep -q 'sandglass.exe,-2' && echo "register: icon sandglass.exe,-2"
$SG unregister
! wine reg query 'HKCU\Software\Classes\.sand' >/dev/null 2>&1 && echo "unregister: removed"
printf '\377' | dd of=tree.sand bs=1 seek=$(( $(stat -c %s tree.sand) / 2 )) conv=notrunc 2>/dev/null
set +e
$SG test tree.sand >/dev/null 2>&1; echo "damaged: test exit $? (want 3)"
$SG unpack tree.sand --delete --skip-damaged -q 2>&1 | head -2
echo "skip-damaged exit $?"
