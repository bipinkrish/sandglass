/* Manifest encoding and the codecs.  Byte layout as in README "Format". */
#include "sg.h"

#include <bzlib.h>
#include <lzma.h>
#include <zlib.h>
#include <zstd.h>

/* level -> (codec, setting, block).  Chosen from the codec grid
 * (results/codec-grid-macos.out): zstd for the fast levels, LZMA2 for the
 * small ones; every row is on the size/speed frontier. */
const sg_level SG_LEVELS[10] = {
    {0, 0, 0},
    {SG_ZSTD, 1, 1 * MiB},
    {SG_ZSTD, 3, 2 * MiB},
    {SG_ZSTD, 6, 4 * MiB},
    {SG_ZSTD, 9, 4 * MiB},
    {SG_ZSTD, 12, 8 * MiB},
    {SG_LZMA, 1, 16 * MiB},
    {SG_LZMA, 3, 16 * MiB},
    {SG_LZMA, 6, 32 * MiB},
    {SG_LZMA, 9 | SG_LZMA_EXTREME, 64 * MiB},
};

/* ---- little-endian ----------------------------------------------------- */

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static void put64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}
static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

/* ---- manifest ---------------------------------------------------------- */
/*
 * manifest = count:u32 entry*
 * entry    = kind:u8 mode:u32 mtime_ns:i64 size:u64 path_len:u16 path
 *            'S' adds offset:u64 total:u64;  'L' adds target (size bytes)
 */

int sg_manifest_encode(const sg_entries *es, sg_buf *out)
{
    uint8_t h[SG_ENT_SIZE];
    put32(h, (uint32_t)es->n);
    int rc = sg_buf_put(out, h, 4);
    for (size_t i = 0; !rc && i < es->n; i++) {
        const sg_entry *e = &es->v[i];
        if (e->plen > 0xFFFF)
            return sg_fail(SG_EUSAGE, "path too long for the format: %s",
                           e->path);
        h[0] = (uint8_t)e->kind;
        put32(h + 1, e->mode);
        put64(h + 5, (uint64_t)e->mtime);
        put64(h + 13, e->size);
        put16(h + 21, (uint16_t)e->plen);
        rc = sg_buf_put(out, h, SG_ENT_SIZE);
        if (!rc)
            rc = sg_buf_put(out, e->path, e->plen);
        if (!rc && e->kind == 'S') {
            uint8_t x[16];
            put64(x, e->offset);
            put64(x + 8, e->total);
            rc = sg_buf_put(out, x, 16);
        } else if (!rc && e->kind == 'L') {
            rc = sg_buf_put(out, e->target, e->size);
        }
    }
    return rc;
}

int sg_manifest_decode(const uint8_t *p, size_t n, sg_entries *out)
{
    out->n = 0;
    if (n < 4)
        return sg_fail(SG_ECORRUPT, "manifest is cut short");
    uint32_t count = get32(p);
    size_t pos = 4;
    for (uint32_t i = 0; i < count; i++) {
        if (n - pos < SG_ENT_SIZE)
            goto short_;
        sg_entry e = {0};
        e.kind = (char)p[pos];
        e.mode = get32(p + pos + 1);
        e.mtime = (int64_t)get64(p + pos + 5);
        e.size = get64(p + pos + 13);
        e.plen = get16(p + pos + 21);
        pos += SG_ENT_SIZE;
        if (n - pos < e.plen)
            goto short_;
        e.path = (char *)(p + pos);
        pos += e.plen;
        if (memchr(e.path, 0, e.plen)) {
            sg_entries_free(out);
            return sg_fail(SG_ECORRUPT, "manifest holds a path with a NUL");
        }
        if (e.kind == 'S') {
            if (n - pos < 16)
                goto short_;
            e.offset = get64(p + pos);
            e.total = get64(p + pos + 8);
            pos += 16;
        } else if (e.kind == 'L') {
            if (n - pos < e.size)
                goto short_;
            e.target = (char *)(p + pos);
            pos += (size_t)e.size;
        } else if (e.kind != 'F' && e.kind != 'D') {
            sg_entries_free(out);
            return sg_fail(SG_ECORRUPT, "manifest has an unknown entry type");
        }
        int rc = sg_entries_add(out, &e);
        if (rc) {
            sg_entries_free(out);
            return rc;
        }
    }
    if (pos != n) {
        sg_entries_free(out);
        return sg_fail(SG_ECORRUPT, "manifest has trailing bytes");
    }
    return SG_OK;
short_:
    sg_entries_free(out);
    return sg_fail(SG_ECORRUPT, "manifest is cut short");
}

/* ---- codecs ------------------------------------------------------------ */

int sg_codec_by_name(const char *name)
{
    static const char *names[] = {"store", "zlib", "lzma", "bz2", "zstd"};
    for (int i = 0; i < SG_NCODECS; i++)
        if (!strcmp(name, names[i]))
            return i;
    return -1;
}

const char *sg_codec_label(int codec)
{
    static const char *labels[] = {"store", "Deflate", "LZMA2", "bzip2",
                                   "Zstandard"};
    return codec >= 0 && codec < SG_NCODECS ? labels[codec] : "?";
}

uint32_t sg_default_setting(int codec)
{
    static const uint32_t d[] = {0, 6, 6, 9, 3};
    return codec >= 0 && codec < SG_NCODECS ? d[codec] : 0;
}

/* Cheap test for data that is already compressed or encrypted: eight 32 KiB
 * samples spread over the block are tried with the fastest Deflate; if none
 * shrinks by even 2 %, the block is stored.  Same rule as the reference. */
int sg_looks_incompressible(const uint8_t *data, size_t n)
{
    const size_t piece = 32 * 1024;
    if (n < 8 * piece)
        return 0;
    size_t step = (n - piece) / 7;
    uLongf cap = compressBound(piece);
    uint8_t *tmp = malloc(cap);
    if (!tmp)
        return 0;
    int result = 1;
    for (int i = 0; i < 8 && result; i++) {
        uLongf outn = cap;
        if (compress2(tmp, &outn, data + i * step, piece, 1) != Z_OK ||
            (double)outn < 0.98 * (double)piece)
            result = 0;
    }
    free(tmp);
    return result;
}

static int raw_compress(int codec, uint32_t setting, const uint8_t *in,
                        size_t n, uint8_t **out, size_t *outn)
{
    *out = NULL;
    switch (codec) {
    case SG_ZLIB: {
        uLongf cap = compressBound((uLong)n);
        uint8_t *o = malloc(cap);
        if (!o)
            return sg_fail(SG_ENOMEM, "out of memory");
        if (compress2(o, &cap, in, (uLong)n, (int)setting) != Z_OK) {
            free(o);
            return sg_fail(SG_EIO, "zlib compression failed");
        }
        *out = o;
        *outn = cap;
        return SG_OK;
    }
    case SG_LZMA: {
        size_t cap = lzma_stream_buffer_bound(n), pos = 0;
        uint8_t *o = malloc(cap);
        if (!o)
            return sg_fail(SG_ENOMEM, "out of memory");
        /* Streaming encoder, like Python's lzma.compress: the buffer
         * encoder also stores sizes in the block header, which gives
         * different (equally valid) bytes. */
        lzma_stream s = LZMA_STREAM_INIT;
        lzma_ret r = lzma_easy_encoder(&s, setting, LZMA_CHECK_NONE);
        if (r == LZMA_OK) {
            s.next_in = in;
            s.avail_in = n;
            s.next_out = o;
            s.avail_out = cap;
            r = lzma_code(&s, LZMA_FINISH);
            pos = cap - s.avail_out;
            r = r == LZMA_STREAM_END ? LZMA_OK : (r == LZMA_OK ? LZMA_BUF_ERROR : r);
        }
        lzma_end(&s);
        if (r != LZMA_OK) {
            free(o);
            return sg_fail(r == LZMA_MEM_ERROR ? SG_ENOMEM : SG_EIO,
                           "LZMA compression failed (%d)", (int)r);
        }
        *out = o;
        *outn = pos;
        return SG_OK;
    }
    case SG_BZ2: {
        unsigned cap = (unsigned)(n + n / 100 + 600);
        uint8_t *o = malloc(cap);
        if (!o)
            return sg_fail(SG_ENOMEM, "out of memory");
        if (BZ2_bzBuffToBuffCompress((char *)o, &cap, (char *)in, (unsigned)n,
                                     9, 0, 0) != BZ_OK) {
            free(o);
            return sg_fail(SG_EIO, "bzip2 compression failed");
        }
        *out = o;
        *outn = cap;
        return SG_OK;
    }
    case SG_ZSTD: {
        size_t cap = ZSTD_compressBound(n);
        uint8_t *o = malloc(cap);
        if (!o)
            return sg_fail(SG_ENOMEM, "out of memory");
        size_t r = ZSTD_compress(o, cap, in, n, (int)setting);
        if (ZSTD_isError(r)) {
            free(o);
            return sg_fail(SG_EIO, "zstd compression failed: %s",
                           ZSTD_getErrorName(r));
        }
        *out = o;
        *outn = r;
        return SG_OK;
    }
    }
    return sg_fail(SG_EUSAGE, "unknown codec %d", codec);
}

int sg_decompress(int cid, const uint8_t *in, size_t n, uint8_t *out,
                  size_t raw_len)
{
    switch (cid) {
    case SG_STORE:
        if (n != raw_len)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        if (n)
            memcpy(out, in, n);
        return SG_OK;
    case SG_ZLIB: {
        /* one byte of slack: a longer stream must not pass as exact */
        uLongf got = (uLongf)raw_len;
        uint8_t dummy;
        int r = uncompress(raw_len ? out : &dummy, &got, in, (uLong)n);
        if (r == Z_BUF_ERROR && raw_len)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        if (r != Z_OK)
            return sg_fail(SG_ECORRUPT, "block does not decompress: zlib %d", r);
        if (got != raw_len)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        return SG_OK;
    }
    case SG_LZMA: {
        uint64_t memlimit = UINT64_MAX;
        size_t inpos = 0, outpos = 0;
        lzma_ret r = lzma_stream_buffer_decode(&memlimit, 0, NULL, in, &inpos,
                                               n, out, &outpos, raw_len);
        if (r == LZMA_BUF_ERROR && outpos == raw_len)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        if (r != LZMA_OK)
            return sg_fail(SG_ECORRUPT, "block does not decompress: lzma %d",
                           (int)r);
        if (outpos != raw_len || inpos != n)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        return SG_OK;
    }
    case SG_BZ2: {
        unsigned got = (unsigned)raw_len;
        char dummy;
        int r = BZ2_bzBuffToBuffDecompress(raw_len ? (char *)out : &dummy, &got,
                                           (char *)in, (unsigned)n, 0, 0);
        if (r == BZ_OUTBUFF_FULL)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        if (r != BZ_OK)
            return sg_fail(SG_ECORRUPT, "block does not decompress: bzip2 %d", r);
        if (got != raw_len)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        return SG_OK;
    }
    case SG_ZSTD: {
        size_t r = ZSTD_decompress(out, raw_len, in, n);
        if (ZSTD_isError(r)) {
            if (ZSTD_getErrorCode(r) == ZSTD_error_dstSize_tooSmall)
                return sg_fail(SG_ECORRUPT,
                               "block decompressed to the wrong length");
            return sg_fail(SG_ECORRUPT, "block does not decompress: %s",
                           ZSTD_getErrorName(r));
        }
        if (r != raw_len)
            return sg_fail(SG_ECORRUPT, "block decompressed to the wrong length");
        return SG_OK;
    }
    }
    return sg_fail(SG_ECORRUPT, "block uses an unknown codec (%d)", cid);
}

int sg_compress_block(int codec, uint32_t setting, const uint8_t *in,
                      size_t n, int verify, int *cid, uint8_t **out,
                      size_t *outn)
{
    *out = NULL;
    *outn = n;
    *cid = SG_STORE;
    if (!n || codec == SG_STORE || sg_looks_incompressible(in, n))
        return SG_OK;
    int rc = raw_compress(codec, setting, in, n, out, outn);
    if (rc)
        return rc;
    if (*outn >= n) {                   /* incompressible: store as is */
        free(*out);
        *out = NULL;
        *outn = n;
        return SG_OK;
    }
    *cid = codec;
    if (verify) {
        uint8_t *chk = malloc(n);
        if (!chk) {
            free(*out);
            *out = NULL;
            return sg_fail(SG_ENOMEM, "out of memory");
        }
        rc = sg_decompress(codec, *out, *outn, chk, n);
        int same = rc == SG_OK && memcmp(chk, in, n) == 0;
        free(chk);
        if (!same) {
            free(*out);
            *out = NULL;
            return sg_fail(SG_EIO, "compressor self-check failed; nothing was "
                                   "deleted");
        }
    }
    return SG_OK;
}

/* Rough memory one compressing thread needs besides the block buffers. */
int sg_auto_pack_threads(int codec, uint32_t setting, uint64_t block)
{
    uint64_t mem = 32 * MiB;
    if (codec == SG_LZMA) {
        switch (setting & 0x1F) {
        case 1: mem = 10 * MiB; break;
        case 3: mem = 32 * MiB; break;
        case 9: mem = 674 * MiB; break;
        default: mem = 94 * MiB;
        }
    } else if (codec == SG_ZSTD) {
        mem = 24 * MiB;
    } else if (codec == SG_ZLIB) {
        mem = 1 * MiB;
    } else if (codec == SG_BZ2) {
        mem = 8 * MiB;
    } else if (codec == SG_STORE) {
        mem = 0;
    }
    uint64_t per = mem + 3 * block, budget = 1024 * MiB;
    long cpus = sg_cpus();
    long t = (long)(budget / per);
    if (t > cpus)
        t = cpus;
    if (t > 8)
        t = 8;
    return t < 1 ? 1 : (int)t;
}
