"""Shared by the bench scripts: where the sandglass binary is, its level
table, and a folder snapshot to check that a round trip changed nothing."""
import hashlib
import os
import stat
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RESULTS = os.path.join(HERE, "results")
MiB = 1 << 20

# the binary under test: $SANDGLASS, else the one `make` builds
SG_BIN = os.environ.get("SANDGLASS") or os.path.join(HERE, "..", "sandglass")
SG_BIN = os.path.abspath(SG_BIN)
if not os.access(SG_BIN, os.X_OK):
    sys.exit("no sandglass binary at %s: run `make` first, or set SANDGLASS"
             % SG_BIN)
SG = [SG_BIN]

# level: (codec, block size).  Same as SG_LEVELS in src/format.c.
LEVELS = {
    1: ("zstd", 1 * MiB), 2: ("zstd", 2 * MiB), 3: ("zstd", 4 * MiB),
    4: ("zstd", 4 * MiB), 5: ("zstd", 8 * MiB), 6: ("LZMA2", 16 * MiB),
    7: ("LZMA2", 16 * MiB), 8: ("LZMA2", 32 * MiB), 9: ("LZMA2", 64 * MiB),
}


def size_of(path):
    """Bytes in all files below path (links counted by their own size)."""
    return sum(os.lstat(os.path.join(d, f)).st_size
               for d, _, fs in os.walk(path) for f in fs)


def snapshot(root):
    """{relative path: (kind, mode, mtime_ns, size, sha256 or link target)}
    for root and everything below it."""
    out = {}
    for d, dirs, files in os.walk(root):
        for name in [""] + dirs + files:
            p = os.path.join(d, name) if name else d
            if name == "" and d != root:
                continue                      # each folder once, as an entry
            st = os.lstat(p)
            rel = os.path.relpath(p, root)
            if stat.S_ISLNK(st.st_mode):
                out[rel] = ("L", 0, st.st_mtime_ns, 0, os.readlink(p))
            elif stat.S_ISDIR(st.st_mode):
                out[rel] = ("D", st.st_mode & 0o7777, st.st_mtime_ns, 0, "")
            else:
                h = hashlib.sha256()
                with open(p, "rb") as f:
                    for chunk in iter(lambda: f.read(1 << 20), b""):
                        h.update(chunk)
                out[rel] = ("F", st.st_mode & 0o7777, st.st_mtime_ns,
                            st.st_size, h.hexdigest())
    return out


def diff(want, got):
    """List of (path, wanted, got) for every entry that differs."""
    return [(k, want.get(k), got.get(k))
            for k in sorted(set(want) | set(got)) if want.get(k) != got.get(k)]
