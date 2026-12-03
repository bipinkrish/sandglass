/* The archive: a stack of frames in one file.
 *
 *   archive := SIG frame*
 *   frame   := HEADER manifest data TRAILER
 *
 * HEADER and TRAILER both carry the frame length, so the archive can be
 * walked backwards from its end (normal use) and forwards from its start (to
 * find a half-written last frame after a crash). */
#define _GNU_SOURCE
#include "sg.h"

#include <zlib.h>

typedef struct {
    int cid;
    uint32_t mcl, mrl, dcl, drl;
} hdr_t;

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}
static void wr32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static int parse_hdr(const uint8_t *b, hdr_t *h)
{
    if (memcmp(b, SG_HMAGIC, 4) != 0)
        return 0;
    h->cid = b[4];
    h->mcl = rd32(b + 8);
    h->mrl = rd32(b + 12);
    h->dcl = rd32(b + 16);
    h->drl = rd32(b + 20);
    return 1;
}

static uint64_t hdr_flen(const hdr_t *h)
{
    return SG_OVERHEAD + (uint64_t)h->mcl + h->dcl;
}

typedef struct {
    uint32_t crc, flen;
    int ok;
} trl_t;

static int read_trl(sg_archive *ar, uint64_t end, trl_t *t)
{
    uint8_t b[SG_TRL_SIZE];
    size_t got = 0;
    t->ok = 0;
    if (end < SG_TRL_SIZE)
        return SG_OK;
    int rc = sg_read_at(ar->fd, end - SG_TRL_SIZE, b, SG_TRL_SIZE, &got);
    if (rc)
        return rc;
    if (got != SG_TRL_SIZE)
        return SG_OK;
    t->crc = rd32(b);
    t->flen = rd32(b + 4);
    t->ok = memcmp(b + 8, SG_TMAGIC, 4) == 0;
    return SG_OK;
}

/* ---- open / close ------------------------------------------------------ */

int sg_ar_open(sg_archive *ar, const char *path, int create, int sync,
               int lock)
{
    memset(ar, 0, sizeof *ar);
    ar->fd = -1;
    ar->sync = sync;
    ar->path = sg_strdup(path);
    if (!ar->path)
        return sg_fail(SG_ENOMEM, "out of memory");
    int flags = O_RDWR;
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (!create) {
            sg_ar_close(ar);
            return sg_fail(SG_EUSAGE, "no such archive: %s", path);
        }
        ar->fd = open(path, flags | O_CREAT | O_EXCL, 0644);
        if (ar->fd < 0 && errno == EEXIST)   /* another run created it */
            ar->fd = open(path, flags);
    } else {
        ar->fd = open(path, flags);
    }
    if (ar->fd < 0) {
        int rc = sg_fail_errno("cannot open the archive", path);
        sg_ar_close(ar);
        return rc;
    }
    if (lock) {
        char what[64 + 4096];
        snprintf(what, sizeof what, "the archive %s", path);
        int rc = sg_lock(ar->fd, lock == SG_LOCK_EX, what);
        if (rc) {
            sg_ar_close(ar);
            return rc;
        }
    }
    if (fstat(ar->fd, &st) != 0) {
        int rc = sg_fail_errno("stat", path);
        sg_ar_close(ar);
        return rc;
    }
    ar->size = (uint64_t)st.st_size;
    uint8_t sig[SG_SIG_LEN];
    size_t got = 0;
    int rc = sg_read_at(ar->fd, 0, sig, ar->size < SG_SIG_LEN ? ar->size
                                                              : SG_SIG_LEN, &got);
    if (rc) {
        sg_ar_close(ar);
        return rc;
    }
    if (ar->size < SG_SIG_LEN) {
        /* brand new, or a pack was killed before the signature was on
         * disk: nothing was packed yet, so it is an empty archive.  Pack
         * completes the signature; readers and unpack see no blocks. */
        if (memcmp(sig, SG_SIG, got) != 0) {
            sg_ar_close(ar);
            return sg_fail(SG_EUSAGE, "not a sandglass archive: %s", path);
        }
        if (!create)
            return SG_OK;
        if (lseek(ar->fd, 0, SEEK_SET) < 0 ||
            (rc = sg_write_all(ar->fd, SG_SIG, SG_SIG_LEN)) != 0) {
            if (!rc)
                rc = sg_fail_errno("write", path);
            sg_ar_close(ar);
            return rc;
        }
        ar->size = SG_SIG_LEN;
        if (sync) {
            sg_fsync_full(ar->fd);
            char *d = sg_dirname(path);
            if (d)
                sg_fsync_dir(d, 1);
            free(d);
        }
    } else if (memcmp(sig, SG_SIG, SG_SIG_LEN) != 0) {
        sg_ar_close(ar);
        return sg_fail(SG_EUSAGE, "not a sandglass archive: %s", path);
    }
    return SG_OK;
}

void sg_ar_close(sg_archive *ar)
{
    if (ar->fd >= 0)
        close(ar->fd);
    ar->fd = -1;
    free(ar->path);
    ar->path = NULL;
}

/* ---- push -------------------------------------------------------------- */

int sg_ar_push(sg_archive *ar, const sg_entries *es, int cid,
               const uint8_t *dc, size_t dcn, uint64_t raw_len)
{
    sg_buf man = {0};
    int rc = sg_manifest_encode(es, &man);
    if (rc) {
        sg_buf_free(&man);
        return rc;
    }
    uLongf mcn = compressBound((uLong)man.n);
    uint8_t *mc = malloc(mcn);
    if (!mc) {
        sg_buf_free(&man);
        return sg_fail(SG_ENOMEM, "out of memory");
    }
    if (compress2(mc, &mcn, man.p, (uLong)man.n, 6) != Z_OK) {
        free(mc);
        sg_buf_free(&man);
        return sg_fail(SG_EIO, "zlib compression failed");
    }
    uint64_t flen = SG_OVERHEAD + (uint64_t)mcn + dcn;
    if (flen > SG_MAX_FRAME || raw_len > UINT32_MAX || man.n > UINT32_MAX) {
        free(mc);
        sg_buf_free(&man);
        return sg_fail(SG_EUSAGE, "block too large");
    }
    uint8_t hdr[SG_HDR_SIZE] = {0};
    memcpy(hdr, SG_HMAGIC, 4);
    hdr[4] = (uint8_t)cid;
    wr32(hdr + 8, (uint32_t)mcn);
    wr32(hdr + 12, (uint32_t)man.n);
    wr32(hdr + 16, (uint32_t)dcn);
    wr32(hdr + 20, (uint32_t)raw_len);
    uLong crc = crc32(0, hdr, SG_HDR_SIZE);
    crc = crc32(crc, mc, (uInt)mcn);
    if (dcn) /* crc32 of a NULL buffer returns 0, not crc */
        crc = crc32_z(crc, dc, dcn);
    uint8_t trl[SG_TRL_SIZE];
    wr32(trl, (uint32_t)crc);
    wr32(trl + 4, (uint32_t)flen);
    memcpy(trl + 8, SG_TMAGIC, 4);

    if (lseek(ar->fd, (off_t)ar->size, SEEK_SET) < 0)
        rc = sg_fail_errno("seek", ar->path);
    if (!rc)
        rc = sg_write_all(ar->fd, hdr, SG_HDR_SIZE);
    if (!rc)
        rc = sg_write_all(ar->fd, mc, mcn);
    if (!rc)
        rc = sg_write_all(ar->fd, dc, dcn);
    if (!rc)
        rc = sg_write_all(ar->fd, trl, SG_TRL_SIZE);
    if (!rc && ar->sync)
        rc = sg_fsync_full(ar->fd);
    free(mc);
    sg_buf_free(&man);
    if (rc) {
        /* e.g. disk full: take the partial frame back off */
        int e = errno;
        if (ftruncate(ar->fd, (off_t)ar->size) != 0) { /* nothing to do */ }
        errno = e;
        return rc;
    }
    ar->size += flen;
    return SG_OK;
}

/* ---- read -------------------------------------------------------------- */

void sg_frame_free(sg_frame *fr)
{
    sg_entries_free(&fr->entries);
    free(fr->data);
    fr->data = NULL;
}

static int decode_manifest(const uint8_t *mc, uint32_t mcl, uint32_t mrl,
                           sg_entries *out)
{
    uint8_t *raw = malloc(mrl ? mrl : 1);
    if (!raw)
        return sg_fail(SG_ENOMEM, "out of memory");
    int rc = sg_decompress(SG_ZLIB, mc, mcl, raw, mrl);
    if (!rc)
        rc = sg_manifest_decode(raw, mrl, out);
    free(raw);
    return rc;
}

int sg_ar_frame_at(sg_archive *ar, uint64_t end, int mode, sg_frame *fr)
{
    memset(fr, 0, sizeof *fr);
    if (end < SG_SIG_LEN + SG_OVERHEAD)
        return sg_fail(SG_ECORRUPT, "archive is cut short");
    trl_t t;
    int rc = read_trl(ar, end, &t);
    if (rc)
        return rc;
    uint64_t start = end - t.flen;
    if (!t.ok || t.flen < SG_OVERHEAD || t.flen > end ||
        start < SG_SIG_LEN)
        return sg_fail(SG_ECORRUPT, "the end of the archive is not a valid block");
    if (t.flen > SG_MAX_FRAME)
        return sg_fail(SG_ECORRUPT, "the end of the archive is not a valid block");
    uint8_t hb[SG_HDR_SIZE];
    size_t got = 0;
    rc = sg_read_at(ar->fd, start, hb, SG_HDR_SIZE, &got);
    if (rc)
        return rc;
    hdr_t h;
    if (got != SG_HDR_SIZE)
        return sg_fail(SG_ECORRUPT, "archive is cut short");
    if (!parse_hdr(hb, &h) || hdr_flen(&h) != t.flen)
        return sg_fail(SG_ECORRUPT, "block header and trailer disagree");
    fr->start = start;
    fr->raw_len = h.drl;
    if (mode == SG_FRAME_MANIFEST) {
        uint8_t *mc = malloc(h.mcl ? h.mcl : 1);
        if (!mc)
            return sg_fail(SG_ENOMEM, "out of memory");
        rc = sg_read_at(ar->fd, start + SG_HDR_SIZE, mc, h.mcl, &got);
        if (!rc && got != h.mcl)
            rc = sg_fail(SG_ECORRUPT, "archive is cut short");
        if (!rc)
            rc = decode_manifest(mc, h.mcl, h.mrl, &fr->entries);
        free(mc);
        return rc;
    }
    size_t body = (size_t)t.flen - SG_TRL_SIZE;
    uint8_t *buf = malloc(body);
    if (!buf)
        return sg_fail(SG_ENOMEM, "out of memory");
    rc = sg_read_at(ar->fd, start, buf, body, &got);
    if (!rc && got != body)
        rc = sg_fail(SG_ECORRUPT, "archive is cut short");
    if (!rc && (uint32_t)crc32_z(0, buf, body) != t.crc)
        rc = sg_fail(SG_ECORRUPT, "block fails its checksum");
    if (rc || mode == SG_FRAME_CHECK) {
        free(buf);
        return rc;
    }
    rc = decode_manifest(buf + SG_HDR_SIZE, h.mcl, h.mrl, &fr->entries);
    if (!rc) {
        fr->data = malloc(h.drl ? h.drl : 1);
        if (!fr->data)
            rc = sg_fail(SG_ENOMEM, "out of memory");
    }
    if (!rc)
        rc = sg_decompress(h.cid, buf + SG_HDR_SIZE + h.mcl, h.dcl, fr->data,
                           h.drl);
    free(buf);
    if (rc)
        sg_frame_free(fr);
    return rc;
}

int sg_ar_frame_start(sg_archive *ar, uint64_t end, uint64_t *start)
{
    if (end < SG_SIG_LEN + SG_OVERHEAD)
        return sg_fail(SG_ECORRUPT, "archive is cut short");
    trl_t t;
    int rc = read_trl(ar, end, &t);
    if (rc)
        return rc;
    if (!t.ok || t.flen < SG_OVERHEAD || t.flen > end ||
        end - t.flen < SG_SIG_LEN)
        return sg_fail(SG_ECORRUPT, "the end of the archive is not a valid block");
    *start = end - t.flen;
    return SG_OK;
}

int sg_ar_pop_to(sg_archive *ar, uint64_t start)
{
    if (!ar->readonly && ftruncate(ar->fd, (off_t)start) != 0)
        return sg_fail_errno("truncate", ar->path);
    ar->size = start;
    return SG_OK;
}

/* ---- crash repair ------------------------------------------------------ */

static int check_frame(sg_archive *ar, uint64_t end)
{
    sg_frame fr;
    int rc = sg_ar_frame_at(ar, end, SG_FRAME_CHECK, &fr);
    sg_frame_free(&fr);
    return rc;
}

/* Remove a half-written last frame left behind by a crash.  A frame only
 * counts once it is completely on disk, and nothing is deleted from the
 * source before that, so dropping an incomplete last frame loses nothing.
 * A frame that is complete but damaged is never dropped without asking. */
int sg_ar_repair_tail(sg_archive *ar, int discard_damaged, uint64_t *dropped)
{
    *dropped = 0;
    if (sg_ar_empty(ar))
        return SG_OK;
    int rc = check_frame(ar, ar->size);
    if (rc == SG_OK)
        return SG_OK;
    if (rc != SG_ECORRUPT)
        return rc;
    uint64_t pos = SG_SIG_LEN, last = 0;
    int have_last = 0;
    while (pos + SG_OVERHEAD <= ar->size) {
        uint8_t hb[SG_HDR_SIZE];
        size_t got;
        if ((rc = sg_read_at(ar->fd, pos, hb, SG_HDR_SIZE, &got)))
            return rc;
        hdr_t h;
        if (got != SG_HDR_SIZE || !parse_hdr(hb, &h))
            break;
        uint64_t flen = hdr_flen(&h);
        if (pos + flen > ar->size)
            break;
        trl_t t;
        if ((rc = read_trl(ar, pos + flen, &t)))
            return rc;
        if (!t.ok || t.flen != flen)
            break;
        last = pos;
        have_last = 1;
        pos += flen;
    }
    int complete = pos == ar->size;
    if (!complete && pos + SG_HDR_SIZE <= ar->size) {
        /* An intact header saying its frame ends exactly at the end of the
         * file: written in full, trailer damaged later.  Not torn. */
        uint8_t hb[SG_HDR_SIZE];
        size_t got;
        hdr_t h;
        if ((rc = sg_read_at(ar->fd, pos, hb, SG_HDR_SIZE, &got)))
            return rc;
        if (got == SG_HDR_SIZE && parse_hdr(hb, &h) &&
            pos + hdr_flen(&h) == ar->size) {
            complete = 1;
            last = pos;
            have_last = 1;
            pos = ar->size;
        }
    }
    if (!complete && pos < ar->size) {
        /* A whole trailer at the end pointing exactly where the walk
         * stopped: complete frame with a damaged header.  Not torn. */
        trl_t t;
        if ((rc = read_trl(ar, ar->size, &t)))
            return rc;
        if (t.ok && ar->size - t.flen == pos) {
            complete = 1;
            last = pos;
            have_last = 1;
            pos = ar->size;
        }
    }
    if (complete) {
        if (!discard_damaged)
            return sg_fail(SG_ECORRUPT,
                "the newest block of the archive is damaged. If this follows "
                "a crash during 'pack', its data is still in the folder and "
                "it is safe to rerun with --discard-damaged-tail.");
        pos = have_last ? last : SG_SIG_LEN;
    }
    uint64_t drop = ar->size - pos;
    if (drop > SG_MAX_FRAME) {
        char h[32];
        sg_human(drop, h, sizeof h);
        return sg_fail(SG_ECORRUPT, "the archive is damaged well before its end "
                       "(%s from the end); refusing to touch it", h);
    }
    if (!ar->readonly) {
        if (ftruncate(ar->fd, (off_t)pos) != 0)
            return sg_fail_errno("truncate", ar->path);
        if (ar->sync)
            sg_fsync_full(ar->fd);
    }
    ar->size = pos;
    *dropped = drop;
    if (!sg_ar_empty(ar))
        return check_frame(ar, ar->size);
    return SG_OK;
}

/* ---- damage ------------------------------------------------------------ */

static int good_boundary(sg_archive *ar, uint64_t pos)
{
    return pos == SG_SIG_LEN || check_frame(ar, pos) == SG_OK;
}

static int cmp_desc(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? 1 : x > y ? -1 : 0;
}

/* The newest frame fails its checks: find where it starts.  Tried: the
 * length in its trailer, a header whose length ends exactly at the end of
 * the file, then a forward walk.  Every candidate must be confirmed by the
 * intact frame below it; the one closest to the end wins. */
int sg_ar_damaged_start(sg_archive *ar, uint64_t *start)
{
    uint64_t end = ar->size;
    uint64_t *cands = NULL;
    size_t nc = 0, cap = 0;
    int rc;
#define ADD(x) do { if (nc == cap) { cap = cap ? cap * 2 : 8; \
        uint64_t *nv = realloc(cands, cap * sizeof *cands); \
        if (!nv) { free(cands); return sg_fail(SG_ENOMEM, "out of memory"); } \
        cands = nv; } cands[nc++] = (x); } while (0)
    trl_t t;
    if ((rc = read_trl(ar, end, &t)))
        return rc;
    if (t.ok && t.flen >= SG_OVERHEAD && t.flen <= SG_MAX_FRAME &&
        t.flen <= end && end - t.flen >= SG_SIG_LEN)
        ADD(end - t.flen);
    uint64_t lo = end > SG_MAX_FRAME + SG_SIG_LEN ? end - SG_MAX_FRAME : SG_SIG_LEN;
    size_t wn = (size_t)(end - lo);
    uint8_t *w = malloc(wn ? wn : 1);
    if (!w) {
        free(cands);
        return sg_fail(SG_ENOMEM, "out of memory");
    }
    size_t got;
    if ((rc = sg_read_at(ar->fd, lo, w, wn, &got))) {
        free(w);
        free(cands);
        return rc;
    }
    for (size_t i = wn >= 4 ? wn - 4 + 1 : 0; i-- > 0;) {
        if (memcmp(w + i, SG_HMAGIC, 4) != 0 || i + SG_HDR_SIZE > wn)
            continue;
        hdr_t h;
        parse_hdr(w + i, &h);
        if (hdr_flen(&h) == end - (lo + i))
            ADD(lo + i);
    }
    free(w);
    qsort(cands, nc, sizeof *cands, cmp_desc);
    for (size_t i = 0; i < nc; i++) {
        if (good_boundary(ar, cands[i])) {
            *start = cands[i];
            free(cands);
            return SG_OK;
        }
    }
    free(cands);
#undef ADD
    uint64_t pos = SG_SIG_LEN, best = SG_SIG_LEN;
    while (pos + SG_OVERHEAD <= end) {
        uint8_t hb[SG_HDR_SIZE];
        hdr_t h;
        if ((rc = sg_read_at(ar->fd, pos, hb, SG_HDR_SIZE, &got)))
            return rc;
        if (got != SG_HDR_SIZE || !parse_hdr(hb, &h))
            break;
        uint64_t nxt = pos + hdr_flen(&h);
        if (nxt >= end)
            break;
        if (good_boundary(ar, nxt))
            best = nxt;
        pos = nxt;
    }
    *start = best;
    return SG_OK;
}

int sg_ar_manifest_between(sg_archive *ar, uint64_t start, uint64_t end,
                           sg_entries *out)
{
    uint8_t hb[SG_HDR_SIZE];
    size_t got;
    hdr_t h;
    int rc = sg_read_at(ar->fd, start, hb, SG_HDR_SIZE, &got);
    if (rc)
        return rc;
    if (got != SG_HDR_SIZE || !parse_hdr(hb, &h) || hdr_flen(&h) != end - start)
        return 0;
    uint8_t *mc = malloc(h.mcl ? h.mcl : 1);
    if (!mc)
        return sg_fail(SG_ENOMEM, "out of memory");
    rc = sg_read_at(ar->fd, start + SG_HDR_SIZE, mc, h.mcl, &got);
    if (rc) {
        free(mc);
        return rc;
    }
    int ok = got == h.mcl && decode_manifest(mc, h.mcl, h.mrl, out) == SG_OK;
    free(mc);
    if (!ok)
        return 0;
    uint64_t sum = 0;
    for (size_t i = 0; i < out->n; i++)
        if (out->v[i].kind == 'F' || out->v[i].kind == 'S')
            sum += out->v[i].size;
    if (sum != h.drl) {
        sg_entries_free(out);
        return 0;
    }
    return 1;
}
