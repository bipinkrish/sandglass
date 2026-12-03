/*
 * sandglass - an in-place archiver (C implementation).
 *
 * Packing a folder drains it into the archive block by block; unpacking
 * takes blocks off the END of the archive and the archive shrinks as the
 * folder grows back.  Disk use never exceeds the data plus one block.
 *
 * The on-disk format is the one of the Python reference implementation
 * (../sandglass.py, README.md "Format"); archives are interchangeable.
 */
#ifndef SANDGLASS_H
#define SANDGLASS_H

#include <stddef.h>
#include "os.h"

#define SG_VERSION "0.4.1"

#define MiB ((uint64_t)1 << 20)

/* ---- format ------------------------------------------------------------ */

#define SG_SIG        "SANDGLS\x01"
#define SG_SIG_LEN    8
#define SG_HMAGIC     "SGb1"
#define SG_TMAGIC     "1eGS"
#define SG_HDR_SIZE   24   /* magic4 codec1 flags1 res2 mcl4 mrl4 dcl4 drl4 */
#define SG_TRL_SIZE   12   /* crc4 flen4 magic4 */
#define SG_OVERHEAD   (SG_HDR_SIZE + SG_TRL_SIZE)
#define SG_MAX_FRAME  (160 * MiB)
#define SG_ENT_SIZE   23   /* kind1 mode4 mtime8 size8 plen2 */
#define SG_MAX_ENTRIES 20000

enum { SG_STORE = 0, SG_ZLIB = 1, SG_LZMA = 2, SG_BZ2 = 3, SG_ZSTD = 4,
       SG_NCODECS = 5 };

#define SG_LZMA_EXTREME 0x80000000u

typedef struct {
    int codec;
    uint32_t setting;
    uint64_t block;
} sg_level;

extern const sg_level SG_LEVELS[10];     /* index 1..9 */
#define SG_DEFAULT_LEVEL 5

/* ---- errors ------------------------------------------------------------ */

enum {
    SG_OK = 0,
    SG_EIO = -1,        /* an operating system call failed */
    SG_ECORRUPT = -2,   /* the archive is damaged */
    SG_ELOCKED = -3,    /* another run holds the lock */
    SG_EUSAGE = -4,     /* bad arguments / refused request */
    SG_ENOMEM = -5,
    SG_ECRASH = -6,     /* test hook: simulated crash (in-process) */
};

/* Message of the last error on this thread. */
const char *sg_errmsg(void);
int sg_fail(int code, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
/* errno-based failure: "<what>: <strerror>: <path>" */
int sg_fail_errno(const char *what, const char *path);

/* ---- small containers -------------------------------------------------- */

typedef struct {
    uint8_t *p;
    size_t n, cap;
} sg_buf;

int sg_buf_reserve(sg_buf *b, size_t extra);
int sg_buf_put(sg_buf *b, const void *data, size_t n);
void sg_buf_free(sg_buf *b);

typedef struct {
    char kind;          /* 'F' file, 'S' segment, 'D' dir, 'L' symlink */
    uint32_t mode;
    int64_t mtime;      /* ns */
    uint64_t size;      /* F/S: data bytes; L: target length */
    uint64_t offset;    /* S */
    uint64_t total;     /* S */
    char *path;         /* NUL-terminated copy; may hold any byte but NUL */
    size_t plen;
    char *target;       /* L */
} sg_entry;

typedef struct {
    sg_entry *v;
    size_t n, cap;
} sg_entries;

int sg_entries_add(sg_entries *es, const sg_entry *e);  /* deep copy */
void sg_entries_free(sg_entries *es);
void sg_entry_free(sg_entry *e);

/* ---- manifest ---------------------------------------------------------- */

int sg_manifest_encode(const sg_entries *es, sg_buf *out);
int sg_manifest_decode(const uint8_t *p, size_t n, sg_entries *out);

/* ---- codecs ------------------------------------------------------------ */

int sg_looks_incompressible(const uint8_t *data, size_t n);
/* Compress; may decide to store.  *out is malloc'ed (or NULL when stored:
 * then the caller uses the input).  verify: decompress and compare. */
int sg_compress_block(int codec, uint32_t setting, const uint8_t *in,
                      size_t n, int verify, int *cid, uint8_t **out,
                      size_t *outn);
/* Decompress exactly raw_len bytes into out (allocated by caller). */
int sg_decompress(int cid, const uint8_t *in, size_t n, uint8_t *out,
                  size_t raw_len);
int sg_codec_by_name(const char *name);
const char *sg_codec_label(int codec);
uint32_t sg_default_setting(int codec);

/* ---- system helpers ---------------------------------------------------- */

int sg_read_at(int fd, uint64_t pos, void *buf, size_t n, size_t *got);
int sg_write_all(int fd, const void *buf, size_t n);
int sg_fsync_full(int fd);              /* F_FULLFSYNC where available */
void sg_fsync_dir(const char *path, int full);
int sg_lock(int fd, int exclusive, const char *what);
char *sg_strdup(const char *s);
char *sg_join(const char *a, const char *b);         /* a "/" b */
char *sg_dirname(const char *p);
const char *sg_basename_ptr(const char *p);
char *sg_abspath(const char *p);
char *sg_show(const char *p);                         /* printable copy */
void sg_human(uint64_t n, char *out, size_t outn);
long sg_cpus(void);

/* ---- crash hooks (tests) ----------------------------------------------- */

/* Marks every point where a crash is interesting: "pushed", "freed",
 * "entry", "applied", "popped", "salvaged".  Returns SG_ECRASH when an
 * in-process test asks for a crash here (see sg_testhook_*). */
int sg_probe(const char *name);
void sg_testhook_crash_at(const char *name, long n); /* in-process */
void sg_testhook_reset(void);                         /* both hooks off */
/* In-process: fn(name, ctx) is called at every probe on this thread. */
void sg_testhook_observe(void (*fn)(const char *name, void *ctx), void *ctx);

/* ---- archive ----------------------------------------------------------- */

typedef struct {
    int fd;
    char *path;
    uint64_t size;
    int sync;
    int readonly;   /* unpack --keep: popping and repairs only move `size`,
                       the file itself is never changed */
} sg_archive;

enum { SG_LOCK_NONE = 0, SG_LOCK_SH = 1, SG_LOCK_EX = 2 };

int sg_ar_open(sg_archive *ar, const char *path, int create, int sync,
               int lock);
void sg_ar_close(sg_archive *ar);
static inline int sg_ar_empty(const sg_archive *ar)
{
    return ar->size <= SG_SIG_LEN;
}
int sg_ar_push(sg_archive *ar, const sg_entries *es, int cid,
               const uint8_t *dc, size_t dcn, uint64_t raw_len);

typedef struct {
    uint64_t start;
    sg_entries entries;
    uint8_t *data;      /* full mode: raw bytes (malloc) */
    uint64_t raw_len;
} sg_frame;

enum { SG_FRAME_FULL, SG_FRAME_CHECK, SG_FRAME_MANIFEST };
/* Thread-safe for reads (pread); fr->data/entries owned by caller. */
int sg_ar_frame_at(sg_archive *ar, uint64_t end, int mode, sg_frame *fr);
void sg_frame_free(sg_frame *fr);
int sg_ar_frame_start(sg_archive *ar, uint64_t end, uint64_t *start);
int sg_ar_pop_to(sg_archive *ar, uint64_t start);
int sg_ar_repair_tail(sg_archive *ar, int discard_damaged, uint64_t *dropped);
int sg_ar_damaged_start(sg_archive *ar, uint64_t *start);
/* 1 readable (entries filled), 0 unreadable, <0 error */
int sg_ar_manifest_between(sg_archive *ar, uint64_t start, uint64_t end,
                           sg_entries *out);

/* ---- operations -------------------------------------------------------- */

typedef void (*sg_warn_fn)(const char *msg);
typedef void (*sg_progress_fn)(uint64_t raw, uint64_t size);

typedef struct {
    int level;
    int codec;          /* -1: the level's */
    int sync;
    int verify;
    int discard_damaged_tail;
    int threads;        /* 0: auto */
    int keep;           /* leave the sources; write a new archive via .part */
    sg_warn_fn warn;
    sg_progress_fn progress;
} sg_pack_opts;

typedef struct {
    uint64_t files, raw, blocks, archive, skipped, repaired, block_size;
    int threads;
} sg_pack_result;

int sg_pack(const char *const *sources, size_t nsources, const char *archive,
            const sg_pack_opts *o, sg_pack_result *r);

typedef struct {
    uint64_t offset, length;
    char *path;
} sg_hole;

typedef struct {
    uint64_t offset, bytes;
    char *error;
    char *saved_as;     /* NULL with --keep: the bytes stay in the archive */
    int readable;
    sg_entries lost;    /* 'F' entries */
    sg_entries zeroed;  /* 'S' entries */
} sg_damage;

typedef struct {
    const char *dest;   /* NULL: next to the archive */
    int sync;
    int discard_damaged_tail;
    int skip_damaged;
    int threads;        /* 0: auto */
    int keep;           /* leave the archive as it is */
    sg_progress_fn progress;
} sg_unpack_opts;

typedef struct {
    uint64_t files, raw, blocks, repaired;
    sg_damage *damaged;
    size_t ndamaged;
    sg_hole *holes;
    size_t nholes;
    int threads;
} sg_unpack_result;

int sg_unpack(const char *archive, const sg_unpack_opts *o,
              sg_unpack_result *r);
void sg_unpack_result_free(sg_unpack_result *r);

int sg_extract(const char *archive, const char *const *paths, size_t npaths,
               const char *dest, uint64_t *files, uint64_t *blocks);

/* list: entries in packing order, a large file shown once */
int sg_list(const char *archive, sg_entries *out);
int sg_test(const char *archive, uint64_t *blocks, uint64_t *raw,
            uint64_t *size);

int sg_auto_pack_threads(int codec, uint32_t setting, uint64_t block);
int sg_auto_unpack_threads(uint64_t block);

/* register.c: show .sand files with their icon, for this user; note says
 * what was done */
int sg_register(int add, char *note, size_t n);

/* Internal: shared by unpack and extract (unpack.c). */
typedef struct sg_unpacker sg_unpacker;

#endif
