# How sandglass works

The design, the format and the rules the code keeps. For the numbers see
[benchmarks.md](benchmarks.md); for building and testing,
[building.md](building.md).

## The idea (`--delete`)

Think of an hourglass. The folder is the top bulb, the archive is the bottom
bulb, and data runs through one block at a time.

- **Pack:** read a block from the folder, compress it, append it to the
  archive, make sure it is on disk, then delete that block from the folder.
- **Unpack:** read the *last* block of the archive, write its files, make sure
  they are on disk, then cut that block off the end of the archive.

The archive is therefore a **stack**. Pack pushes, unpack pops. Because the
most that ever exists twice is one block, the extra space is one block.

Large files are the hard part: you cannot delete half a file from the front.
But every filesystem can cut a file off at the **end**. So a large file is
packed from its tail towards its head, truncating as it goes. Popping the
stack then yields the head first, and the file is rebuilt by plain appending.

Only two operations are ever applied to the big files: *append* and
*truncate at the end*. No sparse-file or hole-punching features are needed.

## Compression: existing algorithms, reused

Nothing new is invented inside a block. Each block is compressed with a
standard algorithm, and the block header says which one, so others can be
added without changing the format:

| id | algorithm | also used by |
|---:|-----------|--------------|
| 0 | none (stored; automatic when data will not shrink) | |
| 1 | Deflate (zlib) | zip, gzip, png |
| 2 | LZMA2 (xz) | 7z, xz |
| 3 | bzip2 | bz2 |
| 4 | Zstandard (one zstd frame) | zstd, 7-Zip forks, Linux kernel, many package formats |

Brotli and the like would just be further ids. Archives written by 0.1 use
ids 0-3 only and stay readable; 0.3, 0.4 and 0.4.1 change nothing in the
format.

Before a block is compressed, eight small samples of it are tried with the
fastest Deflate setting. If none shrinks by even 2 % (video, photos, zip
files, encrypted data) the block is stored as is, so the slow compressor is
never run on data it cannot help.

## Levels: effort versus wiggle room

Bigger blocks compress better but are the amount of extra space you need.

| level | algorithm | block = max extra disk | ratio* | pack* | unpack* |
|------:|-----------|-----------------------:|------:|------:|------:|
| 1 | zstd -1 | 1 MiB | 45.8 % | 1030 MiB/s | 2270 MiB/s |
| 2 | zstd -3 | 2 MiB | ~43 % | 740 MiB/s | 2070 MiB/s |
| 3 | zstd -6 | 4 MiB | 41.3 % | 250 MiB/s | 2120 MiB/s |
| 4 | zstd -9 | 4 MiB | 40.9 % | 174 MiB/s | 2210 MiB/s |
| **5** (default) | zstd -12 | 8 MiB | 40.4 % | 88 MiB/s | 2160 MiB/s |
| 6 | LZMA2 -1 | 16 MiB | 39.0 % | 57 MiB/s | 192 MiB/s |
| 7 | LZMA2 -3 | 16 MiB | 38.1 % | 30 MiB/s | 207 MiB/s |
| 8 | LZMA2 -6 | 32 MiB | 36.1 % | 8.6 MiB/s | 218 MiB/s |
| 9 | LZMA2 -9e | 64 MiB | ≤35.9 % | ~8 MiB/s | 220 MiB/s |

\* Codec alone, one core of an Apple M5, on the 498 MiB comparison folder
(`bench/results/codec-grid-macos.out`); whole-tool timings are in [benchmarks.md](benchmarks.md).

Why this split: Zstandard beats Deflate at every setting on both size and
speed (zstd -1 is smaller than zlib -6 and 15 times faster), and unpacks
ten times faster than LZMA2. But zstd never reaches LZMA2's sizes cheaply:
zstd -15 and -17 are bigger *and* slower than LZMA2 -1, and zstd -19 is
bigger than LZMA2 -6 at the same speed. So zstd covers the fast levels and
LZMA2 the small ones. Above 16 MiB a bigger block gains under 0.5 %, so the
top levels now need half the wiggle room they did in 0.1.

For a 5 GB folder the default needs 5 GB + 8 MiB, i.e. 0.16 % over.
`-m zstd|zlib|lzma|bz2|store` overrides the algorithm of a level.

### Several cores

`pack` compresses several blocks at once (`-T N`; default: one thread per
core, at most 8, within about 1 GiB of RAM). The blocks are still written,
synced and freed strictly one at a time and in order, so the disk never holds
more than one extra block, and the archive is byte-identical to a
single-threaded one.

`unpack` reads and decompresses the next blocks down the stack on other
threads (`-T N`; default up to 4, sized by the archive's real block size)
while the current one is written. Blocks below the top never change until
they reach the top, so reading them early is safe; writing, syncing and
cutting the archive stay in order on one thread.

Extra threads cost RAM, never disk.

| level | pack, 1 thread | pack, auto | unpack, 1 thread | unpack, auto |
|------:|---------:|-----:|------:|------:|
| 1 | 5.1 s | 3.7 s (8) | 4.0 s | 3.6 s (4) |
| 5 | 7.8 s | 2.4 s (8) | 1.7 s | 1.3 s (4) |
| 6 | 13.1 s | 4.1 s (8) | 3.9 s | 1.6 s (4) |
| 8 | 62.6 s | 25.9 s (5) | 3.4 s | 1.4 s (4) |
| 9 | 101.8 s | – (1) | 3.2 s | |

The 498 MiB comparison folder (`bench/bench_threads.py`,
`bench/results/threads-macos.out`); threads used in brackets. Level 1 is held back
by its per-block disk flushes; level 9 stays on one pack thread because
LZMA2 -9e needs about 674 MiB per thread.

## If it is interrupted

Power cut, Ctrl-C, full disk: nothing is lost, because data is deleted from
one side only after it is durable (`fsync`) on the other.

- **Run the same command again** to carry on.
- **Or run the opposite command** to go back. `unpack --delete` on a
  half-made archive puts the folder back as it was; `pack --delete` after a
  half-finished unpack re-packs.
- With `--keep` nothing was deleted: run it again. An interrupted
  `pack --keep` leaves only `ARCHIVE.part`, which the next run starts
  afresh; an interrupted `unpack --keep` is simply repeated over what it
  already wrote.

No journal or state file is needed. Every block is self-describing (path,
offset, size, mode, time), and applying a block twice gives the same result
as applying it once. If a crash leaves a block applied but not yet removed,
it is simply applied again. If a crash leaves a file both in the folder and in
the archive, it may be stored twice (at most one block's worth); on unpack the
older copy is restored last and wins. A half-written final block is detected
by its missing trailer and dropped; its data is still in the folder.

Every block carries a CRC-32. By default each block is also test-decompressed
and compared with the original before anything is deleted.

## Is it foolproof? No. What is and is not covered

Covered and tested:

- Killed or crashed at any step, in either direction (ordering plus
  replayable blocks, see above).
- Disk full while writing a block: the partial block is taken back off and
  nothing is deleted.
- A compressor bug: each block is decompressed and compared before its
  source is deleted.
- Later damage to the archive: detected by CRC; unpack stops at the damaged
  block and never throws it away. `unpack --skip-damaged` then recovers
  everything else (below).
- Damage to the newest block's header or trailer is reported, not mistaken
  for a half-written block and trimmed (fixed in 0.3; 0.1-0.2 trimmed a
  block with a damaged trailer on the next run).
- Hostile archives: paths that try to escape the destination are refused.

Not covered:

- **Real power cuts were not tested**, only `kill -9` and simulated crashes.
  Safety there depends on the drive honouring `fsync`; some USB sticks and
  cheap SSDs do not. On macOS `F_FULLFSYNC` is used, which also flushes the
  drive's own cache.
- **There is no redundancy.** Once the folder is packed, the archive is the
  only copy. A bad sector later costs you the files in that block (but only
  those, with `--skip-damaged`).
- **Two sandglass runs cannot collide** (since 0.4): pack and unpack lock the
  archive exclusively, list/test/extract share it, and pack also locks each
  source folder, so the same folder cannot be packed into two archives at
  once. The locks are `flock` locks: the system drops them when a run dies,
  so a crash never leaves a stale lock, and there is no lock file. They are
  advisory: other programs are not stopped, and **a program changing the
  folder while it is being packed is still not detected**. Some network
  filesystems ignore them.
- **Windows is built but only smoke-tested under Wine**, not on real
  Windows (see [building.md](building.md#windows)).

### Recovering from a damaged archive

```
sandglass unpack photos.sand --delete --skip-damaged
```

Each damaged block is located exactly (by its trailer, its header, or a
forward walk, each confirmed by the intact block below it), its raw bytes are
saved as `photos.sand.damaged-OFFSET`, and unpacking goes on. If the block's
contents list is still readable (it is compressed separately with its own
check) you get the names of the lost small files, its folders and links are
restored, and lost parts of large files are filled with zeros at the right
offsets and reported by byte range. If the list is unreadable too, later
segments of a large file still land at the right offsets (the gap is zero
and reported), but small files in that block are lost without a name. A
crash in the middle of this is handled like any other: run it again.

## Format

```
archive  = "SANDGLS\x01"  frame*
frame    = header(24)  manifest  data  trailer(12)

header   = "SGb1"  codec:u8  flags:u8  reserved:u16
           manifest_packed_len:u32  manifest_len:u32
           data_packed_len:u32      data_len:u32
trailer  = crc32(header+manifest+data):u32  frame_len:u32  "1eGS"

manifest = zlib( count:u32  entry* )
entry    = kind:u8  mode:u32  mtime_ns:i64  size:u64  path_len:u16  path
           kind 'S' adds  offset:u64  total:u64
           kind 'L' adds  the link target (size bytes)
data     = codec( contents of all 'F' and 'S' entries, in manifest order )
```

All integers little-endian. Entry kinds: `F` whole small file, `S` segment of
a large file, `D` directory, `L` symlink. Small files are bundled into one
block (solid compression); a large file gets one block per segment.

The frame length is in both header and trailer, so the file can be walked
backwards (normal use) and forwards (to find a torn last frame). `list` only
reads manifests, so it is fast.

## Limits, stated plainly

- **With `--delete`, pack consumes the folder and unpack the archive.**
  That is the whole point, but it means there is no moment when you have
  both. Back up anything irreplaceable first, or use `--keep` when there is
  room.
- **Unpack replaces** files and folders of the same name in the
  destination, in both modes.
- **The guarantee is about this tool's files.** If the filesystem keeps
  snapshots (Time Machine local snapshots, btrfs/ZFS snapshots, Windows
  shadow copies), deleted blocks are not really freed and the disk can still
  fill up.
- **Compression is a little behind 7-Zip "solid" mode**, because blocks are
  independent. Higher levels (bigger blocks) close most of the gap.
- **Not stored:** owner/group, extended attributes, ACLs. Hard links are
  stored as separate copies (and such a large file is copied, not drained, so
  it temporarily costs space). Sockets, devices and pipes are skipped.
- **Taking one file out *in place* is not possible**: a stack can only shrink
  at its end. *Copying* one out is (`extract`): only the contents lists are
  walked, then just the blocks holding that file are read, so it is about as
  quick as unzip; it needs free space for that file, and the archive keeps
  its copy.
- **Speed.** At the default level about 210 MiB/s packing and 380 MiB/s
  unpacking on an Apple M5, durability on.
- **Filenames on macOS** must be valid UTF-8 (APFS refuses others), so an
  archive made on Linux with such names cannot be unpacked there. Windows
  refuses more names (see [building.md](building.md#windows)).

## Rules the code must keep

1. **Durable before delete.** Source data is removed only after the block
   holding it is written and fsynced (pack), and an archive block is cut off
   only after its files are written and synced (unpack).
2. **Every block is self-describing and idempotent.** Applying a block twice,
   or applying it to a partly restored file, must give the same final bytes.
   Recovery relies on this instead of a journal; there is no state file.
3. **Later pushes pop first, earlier pushes pop last and win.** Duplicates
   left by a crash are harmless because the original copy is restored last.
4. **Only append and truncate-at-end** on the archive and on large files.
5. **Extra disk is bounded by one block's archive size.** Parallelism may
   cost RAM but must push and free strictly in order: pack threads only
   compress, pushing, syncing and freeing stay on the main thread; unpack
   threads only read and decompress blocks below the top, with `pread`.
6. **A damaged block is never discarded silently.** Only a structurally
   incomplete final frame may be trimmed automatically.
7. **Format changes need a new signature byte** (`SANDGLS\x01`) or a new
   codec id; existing archives must stay readable.

Every crash-relevant point calls a probe ("pushed", "freed", "entry",
"applied", "popped", "salvaged", and "written" before `--keep` renames its
archive); the tests crash there. A change to the
order of pack or unpack needs the crash tests to pass, and a new crash
window needs a new probe and test. Source files include only `sg.h` (and
the compression headers); system headers live in `os.h`, and a new POSIX
call needs a Windows version in `os_win32.c`.

## Layout

| file | what |
|---|---|
| `src/sg.h` | constants, format, the whole internal API |
| `src/os.h`, `src/os_win32.c` | system headers; the POSIX layer on Windows |
| `src/util.c` | errors, buffers, entries, I/O, fsync, locks, paths, probe hooks |
| `src/format.c` | level table, manifest encode/decode, codecs |
| `src/archive.c` | frames: push, read, pop, torn-tail repair, damage location |
| `src/pack.c` | packing, with a compression thread pool |
| `src/unpack.c` | unpack with read-ahead threads, salvage, extract, list, test |
| `src/main.c` | command line |
| `src/register.c`, `src/sandglass.rc` | `register`: the `.sand` file type and icon on Linux and Windows |
| `macos/` | Sandglass.app: the launcher (`app.m`) and `Info.plist` |
| `tests/test.c` | test suite |
| `Makefile`, `deps.mk` | build; fetches and builds the compression libraries |
| `scripts/` | Linux and Windows builds in Docker, Wine smoke test |
| `bench/` | comparisons with other tools, disk wear, big kill tests, results |
| `assets/` | logo (`sandglass.svg`), its 16/32 px version (`sandglass-small.svg`), `.sand` file icon (`sand-file.svg`); `icons/`: those made into `.icns` and `.ico` (`make.mjs`); `video/`: the code that draws the two explainer videos and makes their sound (the videos themselves are uploaded, not in git) |
| `docs/` | this file, benchmarks, building and testing |
| `dist/` | release archives from `make dist` (not in git; attached to releases) |
