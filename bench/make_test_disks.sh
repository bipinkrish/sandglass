#!/bin/sh
# Recreates the two nearly-full test disks used for the 5 GB tests.
# Needs root, Linux, loop devices, and about 12 GB free in $WORK.
#
#   sudo WORK=/var/tmp sh make_test_disks.sh
#   python3 bigtest.py mixed  /mnt/sg  /mnt/sg/mydata      5 "45 160 330" "20 70"  &
#   python3 bigtest.py single /mnt/sg2 /mnt/sg2/backup.img 5 "60 200 400" "15 60"  &
#
# WORK holds the two 5.9 GB disk images.  bigtest.py writes
# bigtest-NAME.{log,json} to the current folder (or $OUT).
set -e
WORK=${WORK:?set WORK to a folder with about 12 GB free}
FREE_MIB=${FREE_MIB:-40}

for n in sg sg2; do
  truncate -s 5900M "$WORK/$n.img"
  mkfs.ext4 -q -m 0 -J size=16 -F "$WORK/$n.img"
  mkdir -p /mnt/$n
  mount -o loop "$WORK/$n.img" /mnt/$n
done

# --- disk 1: a mixed folder of real files, padded to exactly 5 GiB ---
mkdir /mnt/sg/mydata
cd /mnt/sg/mydata
cp -a /usr/lib /usr/share /usr/bin . 2>/dev/null || true
SRC=$(mktemp)
cat /usr/lib/x86_64-linux-gnu/*.so* 2>/dev/null | head -c $((40*1024*1024)) > "$SRC"
mkdir edge
B=$((8*1024*1024))                       # block size of the default level
: > edge/empty.dat
head -c 1 "$SRC" > edge/one-byte.dat
head -c $((B-1)) "$SRC" > edge/block-minus-1.dat
head -c $B "$SRC" > edge/block-exact.dat
head -c $((B+1)) "$SRC" > edge/block-plus-1.dat
head -c $((3*B)) "$SRC" > edge/three-blocks-exact.dat
head -c $((4*B+12345)) "$SRC" > edge/four-and-a-bit.dat
rm "$SRC"
cur=$(du -sb . | cut -f1)
# incompressible, and first in sort order, so the worst case comes first
head -c $((5*1024*1024*1024 - cur)) /dev/urandom > 00-video.mkv

# --- disk 2: one single file that fills the disk ---
( tar cf - -C /usr lib share bin 2>/dev/null ; head -c 966746706 /dev/urandom ) \
  > /mnt/sg2/backup.img
sync

# --- leave only FREE_MIB free on each disk ---
for m in /mnt/sg /mnt/sg2; do
  avail=$(df -B1 --output=avail $m | tail -1)
  fallocate -l $((avail - FREE_MIB*1024*1024)) $m/ballast
done
sync
df -m /mnt/sg /mnt/sg2

# cleanup afterwards:
#   umount /mnt/sg /mnt/sg2 && rm "$WORK/sg.img" "$WORK/sg2.img"
