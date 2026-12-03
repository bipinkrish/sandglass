# Building and testing

## Build

Needs a C compiler, `make`, `curl` and `tar`; nothing else. The first
`make` downloads four pinned source tarballs (zlib 1.3.1, bzip2 1.0.8,
xz 5.8.1, zstd 1.5.7, about 7 MB), checks their SHA-256, builds them into
`deps/` and links them in statically. Later builds reuse them; nothing in
`deps/` is part of the project (`make distclean` removes it).

```
make                 # ./sandglass and ./sandglass-test (with test hooks)
make app             # macOS: Sandglass.app, the tool plus a launcher
make dist            # dist/sandglass-VERSION-TARGET.tar.gz (and on macOS the app, zipped)
make SYSTEM_LIBS=1   # link the installed libraries instead (PREFIX=/opt/homebrew)
```

Every platform gets the same library versions, so a binary never depends
on what is installed where it runs, and archives come out the same.

| target | how | result |
|---|---|---|
| macOS (this machine) | `make` | 672 KiB, needs only macOS 11+ (`MACOS_MIN=11.0`) |
| macOS, Intel + Apple silicon | `make ARCH="-arch arm64 -arch x86_64"` | one universal binary |
| Linux, any distribution | `make CC=musl-gcc`, or `make` inside an Alpine container | fully static, no glibc needed |
| Linux, other CPU | `make CC=aarch64-linux-musl-gcc AR=aarch64-linux-musl-ar` | cross-compiled |
| Windows | `make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar` | `sandglass.exe`, static |

Built so far: macOS arm64 (672 KiB, all tests), Linux arm64 and x86_64 in
Alpine (901 / 957 KiB, fully static, all tests including peak disk, as a
normal user; x86_64 under Rosetta in Colima, `colima start --vz-rosetta`,
since QEMU emulation crashed the compiler), Windows x86_64 cross-compiled
with mingw-w64 (1008 KiB with its icons, needs only KERNEL32, msvcrt,
SHELL32 and ADVAPI32, which every Windows has). Scripts, run from the project folder with Docker:

```
docker run --rm -v "$PWD":/src:ro -v "$PWD/dist":/out alpine:3.22 sh /src/scripts/docker-linux.sh
docker run --rm --platform linux/amd64 -v "$PWD":/src:ro -v "$PWD/dist":/out alpine:3.22 sh /src/scripts/docker-linux.sh
docker run --rm -v "$PWD":/src:ro -v "$PWD/dist":/out debian:trixie-slim sh /src/scripts/docker-windows.sh
docker run --rm --platform linux/amd64 -v "$PWD":/src:ro debian:trixie-slim sh /src/scripts/wine-smoke.sh
```

**Making a release:** bump `SG_VERSION` in `src/sg.h`, run `make test-full`
and `make dist` here, then the Docker lines above (the two Linux builds run
the full test suite before packaging; the Windows build is checked with the
Wine smoke test), then attach the files in `dist/` to a release. `dist/` is not tracked by git.

### Sandglass.app (macOS)

`make app` puts the `sandglass` binary, unchanged, in
`Sandglass.app/Contents/MacOS/`, next to a small Cocoa launcher
(`macos/app.m`, the app's executable). macOS hands a file to an app as an
event, not as an argument, so the launcher receives what is opened or
dropped and runs the tool on it:

- a `.sand` file is unpacked next to the archive (`unpack --keep`) into a
  new folder first, since unpack replaces what has the same name; then it
  is moved up, as `photos`, or `photos 2` if that is taken;
- a folder or file is packed into `NAME.sand` next to it (`pack --keep`),
  `NAME 2.sand` if that is taken;
- the results are shown in Finder; a failure shows what the tool said,
  and Cancel interrupts the tool cleanly.

`macos/Info.plist` declares the `.sand` type (UTI `APP_ID.archive`,
`application/x-sandglass`) with its icon, so Finder shows `.sand` files
with it once the app has been seen (copied to Applications or opened).
Opened with nothing, the app shows the command that links the tool into
`/usr/local/bin` for Terminal.

`APP_ID` (default `io.github.bipinkrish.sandglass`) is the bundle
identifier; the `.sand` type is `APP_ID.archive`.
The app is only ad-hoc signed (`codesign --sign -`), so a copy downloaded
from the web is stopped by Gatekeeper the first time: allow it in System
Settings, Privacy & Security, "Open Anyway". Signing with a Developer ID
and notarizing (`codesign --options runtime --sign "Developer ID
Application: ..."`, then `xcrun notarytool submit` and `xcrun stapler
staple`) removes that, and needs an Apple developer account.

### File icons

`sandglass register` (Linux, Windows) and `unregister` set the `.sand` type
up for the current user only; see `sandglass help register`. On Linux it
writes `mime/packages/sandglass.xml` and the icon
`icons/hicolor/scalable/mimetypes/application-x-sandglass.svg` (the
Makefile builds `assets/sand-file.svg` into the binary) under
`$XDG_DATA_HOME`, then runs `update-mime-database`. On Windows it writes
`HKEY_CURRENT_USER\Software\Classes\.sand` and `sandglass.archive`, whose
icon is resource 2 of `sandglass.exe` (`src/sandglass.rc`, compiled by
`windres`).

The `.icns` and `.ico` files in `assets/icons/` are made from the SVGs by
`node assets/icons/make.mjs` (headless Chrome, and `iconutil` on macOS) and
kept in git, so a build does not need them remade.

### Windows

`src/os_win32.c` maps the POSIX calls onto Win32 (`src/os.h` lists them):
UTF-8 paths through the wide API, long paths with `\\?\`, files opened
with delete sharing and removed with POSIX semantics (so unpack can delete
the archive it still holds), `LockFileEx` for archives and a named mutex
for folders being packed, `FlushFileBuffers` for fsync. What differs:

- Modes: only the owner-write bit survives, as the read-only attribute.
- Symbolic links need Developer Mode or administrator rights. A link to a
  folder that does not exist yet when it is restored becomes a file link
  (Windows must know which), unless its target ends in `/`.
- Names Windows cannot hold (`a:b`, `CON`, `aux.txt`, a trailing dot or
  space, `\`, `<>|?*"`) make unpack stop with "unsafe path", like `..`.
- Compiles without a warning; under Wine it packs, lists, tests,
  extracts and unpacks (Unicode names, mtimes, the read-only attribute,
  threads, damage exit 3, `--skip-damaged`), and `register` and
  `unregister` write and remove the registry keys. Wine is not Windows: locks, POSIX-semantics delete
  and links still need a real Windows run. The test suite (`tests/test.c`)
  is POSIX-only; a Windows run needs it ported (no `fork`; `CreateProcess`
  instead of `posix_spawn`).

## Tests

```
make test            # about 30 s: everything below except peak disk use
make test-full       # adds the peak-disk tests (about 1 minute)
make test-asan       # quick suite under AddressSanitizer + UBSan
tests/run rkill ./sandglass-test 200   # only the random kill -9 test, 200 rounds
```

`tests/test.c` needs nothing but the build. It covers:

- unit: manifest encode/decode round trips, every truncation refused,
  random and corrupted manifests never crash; every codec round-trips,
  random data is stored, wrong lengths and damaged input are errors;
  hand-made archives with `..`, absolute, empty or `//` paths are refused;
  a file holding only part of the signature reads as empty; 400 randomly
  damaged or truncated archives through test, list and unpack.
- round trips at levels 1-9 (real fsync) and every method; a single file
  plus a folder appended to the same archive; the command line and its
  exit codes; read-only and unreadable files and folders.
- damage: bit flips anywhere are reported and never trimmed; a torn last
  block is; `--skip-damaged` with damage in data, contents list, header or
  trailer, with a crash in the middle of salvaging, with threads, including
  the zero-filled segment of a large file; `extract` reads only the blocks
  it needs and leaves the archive unchanged.
- threads: same result, and 5 threads write the same bytes as 1.
- `--keep`: sources and archive unchanged (contents, modes, times, even
  with an unreadable file and a read-only folder), the same archive bytes
  as `--delete`, a refused existing archive, a stale `.part`, `kill -9`
  while packing (no archive left behind) and unpacking, damage and a torn
  last block (reported or skipped, the archive still unchanged), the
  choice required.
- locks: writers exclusive, readers shared, a killed holder releases the
  lock, the same folder cannot be packed twice at once.
- `register`: the freedesktop type and icon written, the same twice,
  removed, and nothing to remove (on macOS through `SANDGLASS_XDG_TEST`,
  since there the command points to Sandglass.app instead).
- crashes: in-process at sampled probe points ("pushed", "freed", "entry",
  "applied", "popped", "salvaged") with 1 and 3 threads, then resume, roll
  back, or both after a torn write; several crashes in a row; the
  `sandglass-test` binary killed with a real SIGKILL at probe points
  (`SANDGLASS_CRASH=point:n`) and at random moments with real fsync. Every
  recovered folder is compared with the original: contents, sizes, modes,
  mtimes, folders and link targets.
- peak disk use (full only): measured at every "pushed" and "applied",
  never more than one block above the data, including incompressible data.

Leak check on macOS (LeakSanitizer is not available there):

```
MallocStackLogging=1 leaks --atExit -- tests/run quick ./sandglass-test
```

## Videos

The two explainer videos in `assets/video/` are drawn by code: each frame
is an SVG computed from the time (`lib.js`, `part1.js`, `part2.js`). The
sound effects are synthesised too (`sound.mjs`), from the cue list next to
each part's drawing. `node assets/video/render.mjs 1` (or `2`) renders one
to MP4 with headless Chrome and ffmpeg, plus a half-size poster image; `--audio` redoes only the sound, in a second. The MP4s and posters
are not kept in git: upload the MP4s into the README through GitHub's
editor (see the comment at the top of README.md). To watch one while
editing (silent), open `assets/video/player.html?part=1` in a browser.
