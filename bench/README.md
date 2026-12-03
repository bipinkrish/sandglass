# bench: measurements

Scripts behind the numbers in the main README, and their raw output in
`results/`. They run the `sandglass` binary that `make` builds in the
folder above; set `SANDGLASS=/path/to/sandglass` to test another one.
Python 3 is needed for the scripts only, not for sandglass. Keep the sample
and scratch folders outside the project (BASE below), and run nothing else
heavy meanwhile.

## 1. Make the sample (once)

```
python3 make_sample.py BASE          # BASE/sample, about 500 MiB
```

Real files (Python standard library, man pages, Homebrew binaries and data)
plus 100 MiB of random bytes standing in for photos and video. macOS with
Homebrew; on another system edit `SOURCES` at the top. Nothing personal is
copied.

## 2. The scripts

| script | measures | time | output |
|---|---|---|---|
| `compare.py BASE [LEVELS]` | size, pack and unpack time, extra disk against zip, tar+gzip/xz/zstd and 7-Zip (tools not installed are skipped); checks each round trip restores the folder exactly | ~10 min | table; `results/compare.json` |
| `bench_threads.py BASE [LEVELS]` | pack and unpack time with 1 thread and with the automatic thread counts | ~5 min | one line per run |
| `diskwear.py BASE [RUNS]` | bytes the SSD really writes over pack, delete, unpack, delete (macOS drive counters, background subtracted) | ~25 min, quiet machine | table; `results/diskwear-macos.json` |
| `bigtest.py ...` | 5 GB pack and unpack on a nearly full disk while killed with `kill -9`; peak disk use, exact restore | ~20 min | `bigtest-NAME.log/.json` in the current folder (or `$OUT`) |

`bigtest.py` needs Linux and root for its two loopback disks:

```
sudo WORK=/var/tmp sh make_test_disks.sh      # two 5.9 GB images, 40 MiB left free
python3 bigtest.py mixed  /mnt/sg  /mnt/sg/mydata      5 "45 160 330" "20 70"  &
python3 bigtest.py single /mnt/sg2 /mnt/sg2/backup.img 5 "60 200 400" "15 60"  &
```

The numbers are the seconds after which each run is killed; after the last
one it runs to the end. Clean up with
`umount /mnt/sg /mnt/sg2 && rm $WORK/sg.img $WORK/sg2.img`.

`common.py` holds what the scripts share: the binary's path, the level table
(keep it in step with `SG_LEVELS` in `src/format.c`) and the folder snapshot
used to check a round trip.

## 3. Results

| file | from | what |
|---|---|---|
| `compare-macos.out`, `compare.json` | `compare.py` | the side-by-side table |
| `threads-macos.out` | `bench_threads.py` | thread scaling |
| `diskwear-macos.out`, `.json` | `diskwear.py` | SSD writes |
| `codec-grid-macos.out`, `.json` | codec x setting x block size grid | why the level table is what it is |
| `linux-vm/bigtest-*.log`, `.json` | `bigtest.py` | the two 5 GB kill tests |
| `linux-vm/compare.*`, `profile.out` | 0.1 on a Linux VM | first comparison; where pack time goes |

All of these were measured with sandglass 0.4 written in Python, before the
C version replaced it (identical archives, same speed). The codec grid and
the time profile were made with scripts that used the Python internals and
are gone; their results still explain the level table.
