# sandglass build.
#
#   make                 static ./sandglass (and ./sandglass-test with test
#                        hooks); the first run downloads and builds zlib,
#                        bzip2, xz and zstd (see deps.mk)
#   make test            test suite, about 30 s
#   make SYSTEM_LIBS=1   link the installed libraries instead (dynamic)
#
# Other targets, cross-compiling (needs the cross compiler, nothing else):
#   Linux, fully static: make CC=musl-gcc            (or inside Alpine: make)
#   Linux, other arch:   make CC=aarch64-linux-musl-gcc AR=aarch64-linux-musl-ar
#   Windows (mingw-w64): make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar
#   macOS universal:     make ARCH="-arch arm64 -arch x86_64"
#
#   make app             (macOS) Sandglass.app: the tool plus a launcher, so
#                        .sand files show their icon and open with a click

CC         ?= cc
MACOS_MIN  ?= 11.0
SYSTEM_LIBS ?= 0
PREFIX     ?= /opt/homebrew

.DEFAULT_GOAL := all

include deps.mk

ifneq ($(findstring mingw,$(TRIPLE)),)
  OS = windows
else ifneq ($(findstring darwin,$(TRIPLE)),)
  OS = macos
else
  OS = linux
endif

ifeq ($(OS),macos)
  TARGET_FLAGS = -mmacosx-version-min=$(MACOS_MIN) $(ARCH)
  STATIC_LD    = -Wl,-dead_strip
else ifeq ($(OS),windows)
  EXE          = .exe
  TARGET_FLAGS = -D_WIN32_WINNT=0x0A00 -D__USE_MINGW_ANSI_STDIO=1
  STATIC_LD    = -static -lshell32 -ladvapi32
  STD          = -std=gnu11
  RES          = sandglass-res.o
  # (the icons, built into sandglass.exe)
else
  STATIC_LD    = -static -Wl,--gc-sections
endif

WARN    = -Wall -Wextra -Wno-unused-parameter
DEFS    = -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -D_FILE_OFFSET_BITS=64 \
          -DLZMA_API_STATIC
CFLAGS  ?= -O2
STD     ?= -std=c11
CFLAGS  += $(STD) $(WARN) $(DEFS) $(TARGET_FLAGS) -ffunction-sections -fdata-sections

ifeq ($(SYSTEM_LIBS),1)
  CFLAGS += -I$(PREFIX)/include
  LIBS    = -L$(PREFIX)/lib -lzstd -llzma -lz -lbz2 -lpthread
  LIBDEPS =
else
  CFLAGS += -I$(DEP)/include
  LIBS    = $(DEP_LIBS) -lpthread $(STATIC_LD)
  LIBDEPS = $(DEP_LIBS)
endif

STRIP ?= strip

SRC  = src/util.c src/format.c src/archive.c src/pack.c src/unpack.c src/register.c \
       src/os_win32.c
HDR  = src/sg.h src/os.h src/icon_svg.h

all: sandglass$(EXE) sandglass-test$(EXE)

sandglass$(EXE): $(SRC) src/main.c $(HDR) $(LIBDEPS) $(RES)
	$(CC) $(CFLAGS) -o $@ $(SRC) src/main.c $(RES) $(LIBS)
	$(STRIP) $@

sandglass-test$(EXE): $(SRC) src/main.c $(HDR) $(LIBDEPS) $(RES)
	$(CC) $(CFLAGS) -g -DSG_TESTHOOKS -o $@ $(SRC) src/main.c $(RES) $(LIBS)

# the .sand icon as a C string, for 'sandglass register' on Linux
src/icon_svg.h: assets/sand-file.svg
	sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' $< > $@

WINDRES ?= $(TRIPLE)-windres
sandglass-res.o: src/sandglass.rc assets/icons/sandglass.ico assets/icons/sand-file.ico
	$(WINDRES) -I. $< -O coff -o $@

# Sandglass.app: the sandglass binary, a small Cocoa launcher (macOS hands an
# opened file to an app as an event, not as an argument), the icons, and the
# file type.  Ad-hoc signed only: see docs/building.md.
APP_ID ?= io.github.bipinkrish.sandglass
app: Sandglass.app
Sandglass.app: sandglass macos/app.m macos/Info.plist assets/icons/sandglass.icns assets/icons/sand-file.icns
	rm -rf $@
	mkdir -p $@/Contents/MacOS $@/Contents/Resources
	$(CC) -fobjc-arc -O2 -Wall -mmacosx-version-min=$(MACOS_MIN) $(ARCH) -framework Cocoa \
	  -o $@/Contents/MacOS/sandglass-app macos/app.m
	cp sandglass $@/Contents/MacOS/sandglass
	cp assets/icons/sandglass.icns assets/icons/sand-file.icns $@/Contents/Resources/
	sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@APP_ID@/$(APP_ID)/g' macos/Info.plist > $@/Contents/Info.plist
	codesign --force --sign - $@/Contents/MacOS/sandglass
	codesign --force --sign - $@

# sanitizers need the system's dynamic runtime: never fully static
ASAN = -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -DSG_TESTHOOKS
ASAN_LIBS = $(if $(LIBDEPS),$(DEP_LIBS) -lpthread,$(LIBS))

sandglass-asan: $(SRC) src/main.c $(HDR) $(LIBDEPS)
	$(CC) $(filter-out -O2,$(CFLAGS)) $(ASAN) -o $@ $(SRC) src/main.c $(ASAN_LIBS)

tests/run$(EXE): tests/test.c $(SRC) $(HDR) $(LIBDEPS)
	$(CC) $(CFLAGS) -g -DSG_TESTHOOKS -o $@ tests/test.c $(SRC) $(LIBS)

tests/run-asan: tests/test.c $(SRC) $(HDR) $(LIBDEPS)
	$(CC) $(filter-out -O2,$(CFLAGS)) $(ASAN) -o $@ tests/test.c $(SRC) $(ASAN_LIBS)

test: sandglass-test tests/run
	tests/run quick ./sandglass-test

test-full: sandglass-test tests/run
	tests/run full ./sandglass-test

test-asan: sandglass-asan tests/run-asan
	ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  tests/run-asan quick ./sandglass-asan

# release archive for this target: dist/sandglass-VERSION-OS-CPU.tar.gz
VERSION = $(shell grep SG_VERSION src/sg.h | head -1 | cut -d'"' -f2)
DOCS = README.md LICENSE THIRD-PARTY-LICENSES   # in every release archive
CPU = $(firstword $(subst -, ,$(TRIPLE)))
dist: sandglass$(EXE) $(if $(filter macos,$(OS)),Sandglass.app)
	mkdir -p dist
	tar -czf dist/sandglass-$(VERSION)-$(OS)-$(CPU).tar.gz sandglass$(EXE) $(DOCS)
ifeq ($(OS),macos)
	rm -rf dist/app && mkdir dist/app && cp -R Sandglass.app $(DOCS) dist/app/
	ditto -c -k --norsrc --noextattr dist/app dist/Sandglass-$(VERSION)-macos-$(CPU).zip
	rm -rf dist/app
endif

clean:
	rm -rf sandglass sandglass-test sandglass-asan tests/run tests/run-asan \
	  *.exe tests/*.exe *.dSYM tests/*.dSYM Sandglass.app sandglass-res.o src/icon_svg.h

# also forget the downloaded and built libraries
distclean: clean
	rm -rf deps dist

# Sandglass.app is always rebuilt (about a second), so APP_ID=... takes effect
.PHONY: all app Sandglass.app clean distclean dist test test-full test-asan
