# Benchmarks

These were measured with sandglass 0.4, then written in Python. The C
version writes byte-identical archives and runs at the same speed, since
nearly all the time is spent in the compression libraries and in `fsync`
(below). The scripts and raw output are in `bench/` (see
`bench/README.md`); they now run the C binary.

## Two 5 GB tests on nearly full disks

Each ran on its own ext4 disk with only 40 MiB free, at the default level 5
(8 MiB block), and was killed with `kill -9` three times while packing and
once while unpacking, then simply run again.

| | mixed folder | single file |
|---|---|---|
| contents | 78,974 items: real system files from 0 bytes to over 100 MiB, files exactly at, one below and one above the block size, plus a 922 MiB incompressible file | one 4.97 GiB file |
| archive | 2.20 GiB (44 %) | 2.19 GiB (44 %) |
| most extra disk while packing | 8.0 MiB | 8.0 MiB |
| most extra disk while unpacking | 12.1 MiB (4.1 MiB of it is the filesystem storing the restored folders slightly differently) | 8.0 MiB |
| least free space seen | 27.9 MiB | 32.0 MiB |
| result after 4 kills | identical: contents, modes, timestamps | identical |
| time (two tests sharing 2 cores) | pack 15 min, unpack 1 min | pack 15 min, unpack 1 min |

## Side by side with zip, tar, zstd and 7-Zip

`bench/compare.py` on macOS, Apple M5 (10 cores), APFS SSD. Same 498 MiB folder for
every tool (`bench/make_sample.py`): 9,142 real files (Python standard library,
man pages, Homebrew binaries and data) plus 100 MiB of incompressible data.
Real 7-Zip 26.03 and zstd 1.5.7. Single-threaded except where noted;
sandglass with full `F_FULLFSYNC` durability on.

| tool | archive | pack | unpack | extra disk needed |
|------|--------:|-----:|-------:|------------------:|
| zip -6 | 228.5 MiB (45.9 %) | 10.0 s | 3.1 s | 228.5 MiB |
| tar + gzip -6 | 223.5 MiB (44.9 %) | 10.8 s | 2.9 s | 223.5 MiB |
| tar + zstd -3 | 214.5 MiB (43.1 %) | 3.9 s | 2.8 s | 214.5 MiB |
| tar + zstd -19 | 189.7 MiB (38.1 %) | 77.2 s | 3.0 s | 189.7 MiB |
| tar + xz -6 | 180.9 MiB (36.3 %) | 82.2 s | 5.1 s | 180.9 MiB |
| 7z -mx5 | 180.5 MiB (36.2 %) | 81.5 s | 2.6 s | 180.5 MiB |
| 7z -mx7 | 175.0 MiB (35.1 %) | 104.8 s | 2.5 s | 175.0 MiB |
| 7z -mx5, 10 threads | 180.8 MiB (36.3 %) | 19.4 s | 1.7 s | 180.8 MiB |
| sandglass -l 1 | 228.4 MiB (45.8 %) | 5.0 s | 3.9 s | 1 MiB |
| sandglass -l 3 | 206.1 MiB (41.4 %) | 4.4 s | 1.9 s | 4 MiB |
| sandglass -l 5 | 201.4 MiB (40.4 %) | 7.6 s | 1.5 s | 8 MiB |
| sandglass -l 6 | 194.2 MiB (39.0 %) | 12.9 s | 3.7 s | 16 MiB |
| sandglass -l 8 | 179.7 MiB (36.1 %) | 64.1 s | 3.3 s | 32 MiB |

"Extra disk needed" for the ordinary tools is the archive itself, which has
to sit next to the folder until one of them is deleted.

These are all single-threaded runs. With its own threads ([how-it-works.md](how-it-works.md#several-cores)) sandglass
level 8 packs in 25.9 s and unpacks in 1.4 s, against 19.4 s and 1.7 s for
7z -mx5 on 10 threads at the same size.

Read this way: level 8 matches 7z -mx5 and xz -6 in size, single-threaded,
and is faster than both (it skips the incompressible data). The default
level 5 is smaller than zip, gzip and tar+zstd -3 and unpacks fastest of all.
7z -mx7 is still about 3 % smaller than anything sandglass makes, because
it compresses solid across the whole folder. Multithreaded 7z still packs
somewhat faster than multithreaded sandglass at the same size.

Level 1 packs slower than level 3: its 1 MiB blocks mean about 430
drive-cache flushes. With `--no-sync` level 1 takes 2.4 s to pack and 1.0 s to
unpack, so honest durability costs about 6 ms per block on this SSD.

The old Linux-VM results (zip/gzip/xz only, 0.1 level table) are kept in
`bench/results/linux-vm/`.

## SSD wear: bytes actually written

Read from the drive's own counters (`bench/diskwear.py`) over a full round trip:
pack, delete the original, unpack, delete the archive. Median of 3 runs,
background writes subtracted. "Least possible" is the archive plus the
folder, which any tool has to write once each.

| tool | archive | written to the SSD | least possible | overhead |
|------|--------:|-------------------:|---------------:|---------:|
| zip -6 | 228.5 MiB | 757 MiB | 727 MiB | +30 MiB (4 %) |
| 7z -mx5 | 180.5 MiB | 715 MiB | 679 MiB | +36 MiB (5 %) |
| tar + zstd -3 | 214.5 MiB | 825 MiB | 713 MiB | +112 MiB (16 %) |
| sandglass -l 1 | 228.4 MiB | 964 MiB | 727 MiB | +238 MiB (33 %) |
| sandglass -l 5 | 201.4 MiB | 766 MiB | 700 MiB | +66 MiB (9 %) |
| sandglass -l 5 --no-sync | 201.4 MiB | 730 MiB | 700 MiB | +30 MiB (4 %) |
| sandglass -l 8 | 179.7 MiB | 714 MiB | 678 MiB | +36 MiB (5 %) |

So the data itself costs the same as with any archiver; deleting and
truncating write nothing. The difference is the flush after every block:
each one makes APFS commit its metadata, about 0.3-0.5 MiB of writes per
flush. At the default level that is +9 MiB over zip for the whole round trip
(1 %); at level 8 it matches 7z. Level 1, with its 1 MiB blocks, flushes
about 430 times and writes 27 % more than zip. Fewer, bigger blocks wear the
drive less. (The flush is what makes a crash safe; zip and 7z do none.)

## Where the time goes (0.1's level 5, LZMA2, on the Linux VM)

| | share of pack time |
|---|---:|
| inside the LZMA library (C code) | 90.6 % |
| test-decompressing each block before deleting | 5.8 % |
| fsync | 1.4 % |
| Python and file I/O | 2.2 % |

So a faster language by itself gains only a few percent, which the C
version confirmed. The real levers were compressing several blocks at once
on separate cores (blocks are independent; this costs RAM, not disk) and a
faster codec (Zstandard, see [how-it-works.md](how-it-works.md#levels-effort-versus-wiggle-room)).
