#!/bin/sh
# Build a fully static Linux binary and run the whole test suite, in a
# throwaway Alpine container (musl).  From the project folder:
#
#   docker run --rm -v "$PWD":/src:ro -v "$PWD/dist":/out alpine:3.22 \
#       sh /src/scripts/docker-linux.sh
#
# Result: dist/sandglass-VERSION-linux-CPU.tar.gz
set -e
apk add -q build-base curl linux-headers
cp -r /src /work
cd /work
rm -rf sandglass sandglass-test tests/run dist *.dSYM tests/*.dSYM
# reuse tarballs already downloaded on the host, never its built libraries
find deps -mindepth 1 -maxdepth 1 ! -name download -exec rm -rf {} + 2>/dev/null || true
make -s > build.log 2>&1 || { tail -30 build.log; exit 1; }
grep -iE "warning|error:" build.log || true
ls -l sandglass | awk '{print "binary:", $5, "bytes"}'
file_type=$(ldd sandglass 2>&1 || true); echo "ldd: $file_type"
./sandglass --version
# as an ordinary user, so the permission tests run
adduser -D tester
chown -R tester /work
su tester -c "cd /work && make -s tests/run && SG_TMP=/tmp tests/run full ./sandglass-test"
make -s dist
mkdir -p /out && cp dist/*.tar.gz /out/
