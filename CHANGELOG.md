# Changes

- **Next**: Sandglass.app for macOS: the same tool inside, plus a launcher
  that unpacks a `.sand` file when it is opened and packs a folder dropped
  on it, and the `.sand` file type with its icon. `sandglass register` and
  `unregister` give `.sand` files their icon on Linux and Windows (for the
  current user; Windows also gets its icons built into `sandglass.exe`).
  Fix: unpack set a file's mode before its times; Wine (and possibly
  Windows) clears the read-only attribute when times are set, so read-only
  files came back writable there. Times are now set first.
- **0.4.1**: written in C, one static binary per system, Windows build.
  `pack` and `unpack` require `--keep` (like zip and unzip) or `--delete`
  (in place); `help` per command.
  Fixes a crash window found by the random `kill -9` test: a pack killed
  after creating the archive but before its 8-byte signature reached disk
  left a 0-7 byte file that unpack, list and test refused, so the run could
  only be resumed, not rolled back. Such a file now reads as an empty
  archive.
- **0.4 and earlier**: written in Python (0.4 added the locks; 0.3 stopped
  trimming a newest block with a damaged header or trailer).
