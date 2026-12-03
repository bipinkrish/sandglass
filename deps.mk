# Compression libraries, fetched at build time and linked statically.
#
# The first build downloads four pinned source tarballs into deps/download,
# checks their SHA-256 and builds them for the compiler's target into
# deps/<target>.  Nothing here is committed; `make distclean` removes it.
# Every platform gets the same library versions, so a binary never depends
# on what happens to be installed, and archives come out the same.
#
# Cross-compiling: make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar

ZLIB_V  = 1.3.1
BZIP2_V = 1.0.8
XZ_V    = 5.8.1
ZSTD_V  = 1.5.7

ZLIB_URL  = https://github.com/madler/zlib/releases/download/v$(ZLIB_V)/zlib-$(ZLIB_V).tar.gz
BZIP2_URL = https://sourceware.org/pub/bzip2/bzip2-$(BZIP2_V).tar.gz
XZ_URL    = https://github.com/tukaani-project/xz/releases/download/v$(XZ_V)/xz-$(XZ_V).tar.gz
ZSTD_URL  = https://github.com/facebook/zstd/releases/download/v$(ZSTD_V)/zstd-$(ZSTD_V).tar.gz

ZLIB_SHA  = 9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
BZIP2_SHA = ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269
XZ_SHA    = 507825b599356c10dca1cd720c9d0d0c9d5400b9de300af00e4d1ea150795543
ZSTD_SHA  = eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3

AR      ?= ar
TRIPLE  := $(shell $(CC) -dumpmachine)
NATIVE  := $(shell cc -dumpmachine 2>/dev/null)
DL      = deps/download
BLD     = deps/build/$(TRIPLE)
DEP     = deps/$(TRIPLE)
DEP_ABS = $(CURDIR)/$(DEP)

# flags for the libraries (same target settings as the program)
DEP_CFLAGS = -O2 $(TARGET_FLAGS)

DEP_LIBS = $(DEP)/lib/libzstd.a $(DEP)/lib/liblzma.a $(DEP)/lib/libbz2.a \
           $(DEP)/lib/libz.a

deps: $(DEP_LIBS)

# --- download and verify ----------------------------------------------------

SHA256 = sh -c '(sha256sum "$$0" 2>/dev/null || shasum -a 256 "$$0") | cut -d" " -f1'

define fetch
	@mkdir -p $(DL)
	curl -fsSL -o $@.part $(1)
	@got=$$($(SHA256) $@.part); if [ "$$got" != "$(2)" ]; then \
	  echo "checksum mismatch for $@: $$got" >&2; rm -f $@.part; exit 1; fi
	mv $@.part $@
endef

$(DL)/zlib-$(ZLIB_V).tar.gz:   ; $(call fetch,$(ZLIB_URL),$(ZLIB_SHA))
$(DL)/bzip2-$(BZIP2_V).tar.gz: ; $(call fetch,$(BZIP2_URL),$(BZIP2_SHA))
$(DL)/xz-$(XZ_V).tar.gz:       ; $(call fetch,$(XZ_URL),$(XZ_SHA))
$(DL)/zstd-$(ZSTD_V).tar.gz:   ; $(call fetch,$(ZSTD_URL),$(ZSTD_SHA))

fetch: $(DL)/zlib-$(ZLIB_V).tar.gz $(DL)/bzip2-$(BZIP2_V).tar.gz \
       $(DL)/xz-$(XZ_V).tar.gz $(DL)/zstd-$(ZSTD_V).tar.gz

# --- build ------------------------------------------------------------------
# zlib, bzip2 and zstd are plain C: compiled directly, which cross-compiles
# without their build systems.  xz needs its configure script.

ZLIB_SRC  = adler32 compress crc32 deflate inffast inflate inftrees trees \
            uncompr zutil
BZIP2_SRC = blocksort huffman crctable randtable compress decompress bzlib

$(DEP)/lib/libz.a: $(DL)/zlib-$(ZLIB_V).tar.gz
	rm -rf $(BLD)/zlib && mkdir -p $(BLD)/zlib $(DEP)/lib $(DEP)/include
	tar -xzf $< -C $(BLD)/zlib --strip-components=1
	cd $(BLD)/zlib && for f in $(ZLIB_SRC); do \
	  $(CC) $(DEP_CFLAGS) -c $$f.c -o $$f.o || exit 1; done && \
	  $(AR) rcs libz.a $(addsuffix .o,$(ZLIB_SRC))
	cp $(BLD)/zlib/zlib.h $(BLD)/zlib/zconf.h $(DEP)/include/
	cp $(BLD)/zlib/libz.a $@

$(DEP)/lib/libbz2.a: $(DL)/bzip2-$(BZIP2_V).tar.gz
	rm -rf $(BLD)/bzip2 && mkdir -p $(BLD)/bzip2 $(DEP)/lib $(DEP)/include
	tar -xzf $< -C $(BLD)/bzip2 --strip-components=1
	cd $(BLD)/bzip2 && for f in $(BZIP2_SRC); do \
	  $(CC) $(DEP_CFLAGS) -D_FILE_OFFSET_BITS=64 -c $$f.c -o $$f.o \
	    || exit 1; done && \
	  $(AR) rcs libbz2.a $(addsuffix .o,$(BZIP2_SRC))
	cp $(BLD)/bzip2/bzlib.h $(DEP)/include/
	cp $(BLD)/bzip2/libbz2.a $@

$(DEP)/lib/libzstd.a: $(DL)/zstd-$(ZSTD_V).tar.gz
	rm -rf $(BLD)/zstd && mkdir -p $(BLD)/zstd $(DEP)/lib $(DEP)/include
	tar -xzf $< -C $(BLD)/zstd --strip-components=1
	cd $(BLD)/zstd/lib && for f in common/*.c compress/*.c decompress/*.c; do \
	  $(CC) $(DEP_CFLAGS) -DZSTD_DISABLE_ASM -DXXH_NAMESPACE=ZSTD_ \
	    -Icommon -c $$f -o $${f%.c}.o || exit 1; done && \
	  $(AR) rcs libzstd.a common/*.o compress/*.o decompress/*.o
	cp $(BLD)/zstd/lib/zstd.h $(BLD)/zstd/lib/zstd_errors.h $(DEP)/include/
	cp $(BLD)/zstd/lib/libzstd.a $@

XZ_HOST = $(if $(filter $(TRIPLE),$(NATIVE)),,--host=$(TRIPLE))

$(DEP)/lib/liblzma.a: $(DL)/xz-$(XZ_V).tar.gz
	rm -rf $(BLD)/xz && mkdir -p $(BLD)/xz $(DEP)/lib $(DEP)/include
	tar -xzf $< -C $(BLD)/xz --strip-components=1
	cd $(BLD)/xz && ./configure $(XZ_HOST) --prefix=$(DEP_ABS) \
	  CC="$(CC)" AR="$(AR)" CFLAGS="$(DEP_CFLAGS)" \
	  --disable-shared --enable-static --enable-threads=no \
	  --disable-xz --disable-xzdec --disable-lzmadec --disable-lzmainfo \
	  --disable-lzma-links --disable-scripts --disable-doc --disable-nls \
	  --disable-microlzma --disable-lzip-decoder --disable-ifunc \
	  --disable-dependency-tracking >configure.log 2>&1 \
	  || { tail -20 configure.log; exit 1; }
	$(MAKE) -C $(BLD)/xz/src/liblzma >/dev/null
	$(MAKE) -C $(BLD)/xz/src/liblzma install >/dev/null
	touch $@

.PHONY: deps fetch
