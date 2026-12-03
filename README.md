<p align="center"><img src="assets/sandglass.svg" width="140" alt="sandglass logo"></p>

<h1 align="center">sandglass</h1>

<p align="center">An archiver that can work <b>in place</b>.<br>
Packing a X GB folder, or unpacking it again, needs X GB plus one block of disk, not twice that.</p>

<!-- Videos: make them with `node assets/video/render.mjs 1` and `2`, then drag
     assets/video/what-it-does.mp4 and how-it-works.mp4 into GitHub's editor
     for this file, each in place of its comment below. GitHub uploads them
     (not into git) and shows each https://github.com/user-attachments/... link
     on its own line as a player. -->

**What it does** (1 min)

https://github.com/user-attachments/assets/51bc3e65-f18d-44e9-aa49-879317fac69c

**How it works**, for developers (1½ min)

https://github.com/user-attachments/assets/776dbd5f-9917-4a80-88af-ce6a014d8c23


## Use

```
sandglass pack   photos --delete       # photos/ -> photos.sand   (folder is consumed)
sandglass unpack photos.sand --delete  # photos.sand -> photos/   (archive is consumed)
sandglass pack   photos --keep         # make photos.sand, keep photos/ (like zip)
sandglass unpack photos.sand --keep    # restore photos/, keep photos.sand (like unzip)
sandglass list   photos.sand           # look inside
sandglass test   photos.sand           # verify every block
sandglass extract photos.sand photos/2024/beach.jpg   # copy one file out
```

`pack` and `unpack` must be told `--keep` or `--delete`; nothing is deleted
by default. `--delete` is what sandglass is for: data moves from one side to
the other a block at a time, so the extra disk is one block (8 MiB at the
default level). `sandglass help pack` explains every option.

## How it compares

A 498 MiB folder (9,142 real files plus 100 MiB of incompressible data),
one thread, Apple M5:

| tool | archive | pack | unpack | extra disk needed |
|------|--------:|-----:|-------:|------------------:|
| zip -6 | 228.5 MiB | 10.0 s | 3.1 s | 228.5 MiB |
| tar + zstd -3 | 214.5 MiB | 3.9 s | 2.8 s | 214.5 MiB |
| tar + xz -6 | 180.9 MiB | 82.2 s | 5.1 s | 180.9 MiB |
| 7z -mx5 | 180.5 MiB | 81.5 s | 2.6 s | 180.5 MiB |
| **sandglass** (default, `-l 5`) | 201.4 MiB | 7.6 s | 1.5 s | **8 MiB** |
| sandglass `-l 8` | 179.7 MiB | 64.1 s | 3.3 s | **32 MiB** |

Two 5 GB folders were packed and unpacked on disks with 40 MiB free, each
killed with `kill -9` four times along the way: packing never used more
than one block (8 MiB) of extra disk, and both came back identical. More in
[docs/benchmarks.md](docs/benchmarks.md).

## If it is interrupted

Nothing is lost: data leaves one side only after it is safely on disk
(`fsync`) on the other. To finish, run the same command again; to undo,
run the opposite one.

## Limits

- With `--delete` there is no moment when you have both the folder and the
  archive. Back up anything irreplaceable first, or use `--keep`.
- Real power cuts were not tested, only `kill -9`. Safety on a power cut
  depends on the drive honouring `fsync`.
- There is no redundancy: damage to a block loses the files in it
  (`unpack --skip-damaged` recovers the rest).
- Owner, group, extended attributes and ACLs are not stored.
- Windows is built but so far only tested under Wine.

## Get it

One static binary, nothing to install: macOS 11+, Linux (any distribution,
x86_64 or arm64), Windows 10+, from [Releases](https://github.com/bipinkrish/sandglass/releases/latest). Or build it: `make`,
then `make test` ([docs/building.md](docs/building.md)).

On macOS there is also **Sandglass.app**, with the same tool inside: open a
`.sand` file to unpack it, or drop a folder on the app to pack it (both keep
the original), and `.sand` files get their icon. On Linux and Windows,
`sandglass register` gives them the icon.

## More

- [How it works](docs/how-it-works.md): the idea, format, levels, threads,
  recovery, the rules the code keeps
- [Benchmarks](docs/benchmarks.md): every measurement
- [Building and testing](docs/building.md): each platform, Windows, the Mac app, file icons, tests,
  releases
- [Changes](CHANGELOG.md)

## License

[MIT](LICENSE). The binaries also contain zstd (BSD), xz/liblzma (0BSD),
zlib (zlib license) and bzip2 (bzip2 license), all permissive.
