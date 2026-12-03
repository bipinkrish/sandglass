#!/bin/sh
# Cross-compile the static Windows binary in a throwaway Debian container
# (mingw-w64, posix threads).  From the project folder:
#
#   docker run --rm -v "$PWD":/src:ro -v "$PWD/dist":/out debian:trixie-slim \
#       sh /src/scripts/docker-windows.sh
#
# Result: dist/sandglass-VERSION-windows-x86_64.zip.  Not tested here: run
# it on Windows (the test suite is POSIX-only so far).
set -e
apt-get update -qq >/dev/null
apt-get install -y -qq --no-install-recommends gcc-mingw-w64-x86-64-posix \
    make curl ca-certificates zip >/dev/null 2>&1
cp -r /src /work
cd /work
rm -rf sandglass sandglass-test tests/run dist *.dSYM tests/*.dSYM
find deps -mindepth 1 -maxdepth 1 ! -name download -exec rm -rf {} + 2>/dev/null || true
X=x86_64-w64-mingw32
make CC=$X-gcc-posix AR=$X-ar STRIP=$X-strip sandglass.exe sandglass-test.exe "$@"
ls -l sandglass.exe | awk '{print "binary:", $5, "bytes"}'
$X-objdump -p sandglass.exe | grep "DLL Name" || true
$X-objdump -h sandglass.exe | grep -q '\.rsrc' && echo "icons: built in (.rsrc)"
V=$(grep SG_VERSION src/sg.h | head -1 | cut -d'"' -f2)
mkdir -p /out && zip -qj /out/sandglass-$V-windows-x86_64.zip sandglass.exe README.md LICENSE THIRD-PARTY-LICENSES
