/*
 * Test suite for the C implementation.  No Python needed.
 *
 *   make test          quick: everything but the large peak-disk tests
 *   make test-full     adds peak-disk tests (a few hundred MiB of data)
 *   make test-asan     quick suite under AddressSanitizer + UBSan
 *
 * Runs the library in-process (simulated crashes unwind at probe points,
 * like the Python suite's exception) and the sandglass-test binary as a
 * separate process (crashes are a real SIGKILL).
 *
 *   tests/run [quick|full] [BINARY]
 */
#define _GNU_SOURCE
#include "../src/sg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#ifdef __APPLE__
#define MTIME_NS(st) ((int64_t)(st).st_mtimespec.tv_sec * 1000000000 + \
                      (st).st_mtimespec.tv_nsec)
#else
#define MTIME_NS(st) ((int64_t)(st).st_mtim.tv_sec * 1000000000 + \
                      (st).st_mtim.tv_nsec)
#endif

#define T0 ((int64_t)1600000000 * 1000000000)

static int failures;
static char BIN[PATH_MAX];
static char TMP[PATH_MAX];

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "  FAIL %s:%d: ", __FILE__, __LINE__);          \
            fprintf(stderr, __VA_ARGS__);                                   \
            fprintf(stderr, "\n");                                          \
            return;                                                         \
        }                                                                   \
    } while (0)

/* CHECK for helpers that return int */
#define CHECKR(cond, ...)                                                   \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "  FAIL %s:%d: ", __FILE__, __LINE__);          \
            fprintf(stderr, __VA_ARGS__);                                   \
            fprintf(stderr, "\n");                                          \
            return -1;                                                      \
        }                                                                   \
    } while (0)

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static char *fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
static char *fmt(const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    char *s = NULL;
    if (vasprintf(&s, f, ap) < 0)
        abort();
    va_end(ap);
    return s;
}

/* ---- random ------------------------------------------------------------ */

typedef struct { uint64_t s; } rng;

static uint64_t rnext(rng *r)
{
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static uint64_t rbelow(rng *r, uint64_t n) { return n ? rnext(r) % n : 0; }

static const char *WORDS[] = {
    "sand", "glass", "grain", "dune", "river", "stone", "copper", "violet",
    "marble", "lantern", "harbor", "meadow", "winter", "signal", "thread",
    "orbit", "velvet", "ember", "quartz"};

/* n bytes of text (compressible) or random bytes */
static uint8_t *gen(rng *r, size_t n, int text)
{
    uint8_t *out = malloc(n ? n : 1);
    if (!text) {
        for (size_t i = 0; i < n; i += 8) {
            uint64_t v = rnext(r);
            memcpy(out + i, &v, n - i < 8 ? n - i : 8);
        }
        return out;
    }
    char lines[64][160];
    size_t lens[64];
    for (int l = 0; l < 64; l++) {
        size_t k = 0;
        for (int w = 0; w < 12; w++) {
            const char *s = WORDS[rbelow(r, 19)];
            size_t sl = strlen(s);
            memcpy(lines[l] + k, s, sl);
            k += sl;
            lines[l][k++] = w == 11 ? '\n' : ' ';
        }
        lens[l] = k;
    }
    size_t pos = 0;
    while (pos < n) {
        int l = (int)rbelow(r, 64);
        size_t k = lens[l] < n - pos ? lens[l] : n - pos;
        memcpy(out + pos, lines[l], k);
        pos += k;
    }
    return out;
}

/* ---- file system helpers ----------------------------------------------- */

static int exists(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0;
}

static uint64_t fsize(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 ? (uint64_t)st.st_size : 0;
}

static void mkdir_p(const char *p)
{
    char buf[PATH_MAX];
    snprintf(buf, sizeof buf, "%s", p);
    for (char *s = buf + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(buf, 0755);
            *s = '/';
        }
    mkdir(buf, 0755);
}

static void rm_rf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode)) {
        chmod(p, (st.st_mode & 07777) | 0700);
        DIR *d = opendir(p);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                    continue;
                char *c = sg_join(p, de->d_name);
                rm_rf(c);
                free(c);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

static int put(const char *root, const char *rel, const void *data, size_t n,
               mode_t mode)
{
    char *p = sg_join(root, rel);
    char *d = sg_dirname(p);
    mkdir_p(d);
    free(d);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        free(p);
        return -1;
    }
    if (n && write(fd, data, n) != (ssize_t)n)
        abort();
    close(fd);
    chmod(p, mode);
    free(p);
    return 0;
}

static uint8_t *slurp(const char *p, size_t *n)
{
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return NULL;
    struct stat st;
    fstat(fd, &st);
    uint8_t *b = malloc((size_t)st.st_size + 1);
    size_t got = 0;
    sg_read_at(fd, 0, b, (size_t)st.st_size, &got);
    close(fd);
    *n = got;
    return b;
}

static void flip(const char *p, uint64_t pos)
{
    int fd = open(p, O_RDWR);
    uint8_t b;
    if (pread(fd, &b, 1, (off_t)pos) != 1)
        abort();
    b ^= 0x40;
    if (pwrite(fd, &b, 1, (off_t)pos) != 1)
        abort();
    close(fd);
}

static uint64_t fnv(const uint8_t *p, size_t n, uint64_t h)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/* ---- the test tree ----------------------------------------------------- */

static void set_times(const char *dir, int *k)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    char **names = NULL;
    size_t nn = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        names = realloc(names, (nn + 1) * sizeof *names);
        names[nn++] = sg_strdup(de->d_name);
    }
    closedir(d);
    for (size_t i = 0; i < nn; i++)
        for (size_t j = i + 1; j < nn; j++)
            if (strcmp(names[i], names[j]) > 0) {
                char *t = names[i];
                names[i] = names[j];
                names[j] = t;
            }
    for (size_t i = 0; i < nn; i++) {
        char *p = sg_join(dir, names[i]);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
            set_times(p, k);
        free(p);
    }
    for (size_t i = 0; i < nn; i++) {
        char *p = sg_join(dir, names[i]);
        ++*k;
        int64_t t = T0 + (int64_t)*k * 1000000007;
        struct timespec ts[2] = {{t / 1000000000, t % 1000000000},
                                 {t / 1000000000, t % 1000000000}};
        utimensat(AT_FDCWD, p, ts, AT_SYMLINK_NOFOLLOW);
        free(p);
        free(names[i]);
    }
    free(names);
}

/* A deliberately awkward tree.  Deterministic for a given seed. */
static void build_tree(const char *root, uint64_t block, uint64_t seed,
                       int small, int hardlinks, int big)
{
    rng r = {seed * 7919 + 1};
    mkdir_p(root);
    static const size_t sizes[] = {0, 1, 17, 900, 5000, 40000};
    static const mode_t modes[] = {0644, 0600, 0755, 0444};
    for (int i = 0; i < small; i++) {
        char rel[64];
        if (i % 4)
            snprintf(rel, sizeof rel, "d%d/sub%d/f%03d.txt", i % 5, i % 3, i);
        else
            snprintf(rel, sizeof rel, "d%d/f%03d.txt", i % 5, i);
        size_t n = sizes[rbelow(&r, 6)];
        uint8_t *d = gen(&r, n, rbelow(&r, 3) != 2);
        put(root, rel, d, n, modes[rbelow(&r, 4)]);
        free(d);
    }
    put(root, "empty.bin", "", 0, 0644);
    put(root, "name with spaces/and \xc3\xbcn\xc3\xaf" "c\xc3\xb6\x64\xc3\xa9/file "
              "\xe2\x98\x83.txt", "snowman\n", 8, 0644);
    put(root, "odd/bytes-\xff\xfe-name", "not utf-8\n", 10, 0644); /* may fail */
    put(root, "odd/new\nline", "newline in name\n", 16, 0644);
    if (big) {
        struct { const char *name; uint64_t n; int text; mode_t mode; } b[] = {
            {"big/text.log", 3 * block + 12345, 1, 0644},
            {"big/random.bin", 2 * block + block / 2, 0, 0600},
            {"big/exact2.bin", 2 * block, 1, 0644},
            {"big/exact1.bin", block, 0, 0444},
            {"big/almost.bin", block - 1, 1, 0644},
        };
        for (size_t i = 0; i < 5; i++) {
            uint8_t *d = gen(&r, b[i].n, b[i].text);
            put(root, b[i].name, d, b[i].n, b[i].mode);
            free(d);
        }
    }
    char *p = sg_join(root, "empty-dir/nested-empty");
    mkdir_p(p);
    free(p);
    p = sg_join(root, "link-to-dir");
    symlink("d0", p);
    free(p);
    p = sg_join(root, "link-to-file");
    symlink("empty.bin", p);
    free(p);
    p = sg_join(root, "dangling");
    symlink("/nonexistent/target", p);
    free(p);
    if (hardlinks) {
        uint8_t *d = gen(&r, 3000, 1);
        put(root, "hl/small-a", d, 3000, 0644);
        free(d);
        char *a = sg_join(root, "hl/small-a"), *b2 = sg_join(root, "hl/small-b");
        link(a, b2);
        free(a);
        free(b2);
        if (big) {
            uint64_t n = block + block / 3;
            d = gen(&r, n, 1);
            put(root, "hl/big-a", d, n, 0644);
            free(d);
            a = sg_join(root, "hl/big-a");
            b2 = sg_join(root, "hl/big-b");
            link(a, b2);
            free(a);
            free(b2);
        }
    }
    int k = 0;
    set_times(root, &k);
    struct timespec ts[2] = {{T0 / 1000000000, 0}, {T0 / 1000000000, 0}};
    utimensat(AT_FDCWD, root, ts, AT_SYMLINK_NOFOLLOW);
}

/* ---- snapshots --------------------------------------------------------- */

typedef struct {
    char *rel;
    char kind;
    uint32_t mode;
    int64_t mtime;
    uint64_t size, hash;
    char *target;
} rec;

typedef struct {
    rec *v;
    size_t n;
} snap;

static int rec_cmp(const void *a, const void *b)
{
    return strcmp(((const rec *)a)->rel, ((const rec *)b)->rel);
}

static void note(snap *s, const char *path, const char *rel)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    rec r = {.rel = sg_strdup(rel), .mtime = MTIME_NS(st)};
    if (S_ISLNK(st.st_mode)) {
        char t[4096];
        ssize_t n = readlink(path, t, sizeof t - 1);
        t[n < 0 ? 0 : n] = 0;
        r.kind = 'L';
        r.target = sg_strdup(t);
    } else if (S_ISDIR(st.st_mode)) {
        r.kind = 'D';
        r.mode = st.st_mode & 07777;
    } else {
        r.kind = 'F';
        r.mode = st.st_mode & 07777;
        r.size = (uint64_t)st.st_size;
        r.hash = 0xcbf29ce484222325ull;
        int fd = open(path, O_RDONLY);
        if (fd >= 0) {
            uint8_t buf[1 << 16];
            ssize_t k;
            while ((k = read(fd, buf, sizeof buf)) > 0)
                r.hash = fnv(buf, (size_t)k, r.hash);
            close(fd);
        } else {
            r.hash = 1;     /* unreadable */
        }
    }
    s->v = realloc(s->v, (s->n + 1) * sizeof *s->v);
    s->v[s->n++] = r;
}

static void walk(snap *s, const char *path, const char *rel)
{
    note(s, path, rel);
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode))
        return;
    DIR *d = opendir(path);
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char *p = sg_join(path, de->d_name);
        char *r = strcmp(rel, ".") ? sg_join(rel, de->d_name)
                                   : sg_strdup(de->d_name);
        walk(s, p, r);
        free(p);
        free(r);
    }
    closedir(d);
}

static snap snapshot(const char *root)
{
    snap s = {0};
    walk(&s, root, ".");
    qsort(s.v, s.n, sizeof *s.v, rec_cmp);
    return s;
}

static void snap_free(snap *s)
{
    for (size_t i = 0; i < s->n; i++) {
        free(s->v[i].rel);
        free(s->v[i].target);
    }
    free(s->v);
    s->v = NULL;
    s->n = 0;
}

static rec *find(const snap *s, const char *rel)
{
    rec key = {.rel = (char *)rel};
    return bsearch(&key, s->v, s->n, sizeof *s->v, rec_cmp);
}

static int rec_eq(const rec *a, const rec *b)
{
    if (!a || !b)
        return a == b;
    return a->kind == b->kind && a->mode == b->mode && a->mtime == b->mtime &&
           a->size == b->size && a->hash == b->hash &&
           !strcmp(a->target ? a->target : "", b->target ? b->target : "");
}

static void show_rec(const char *tag, const rec *r)
{
    if (!r) {
        fprintf(stderr, "        %s missing\n", tag);
        return;
    }
    char *s = sg_show(r->rel);
    fprintf(stderr, "        %s %c %s mode %o mtime %lld size %llu hash %016llx%s%s\n",
            tag, r->kind, s, r->mode, (long long)r->mtime,
            (unsigned long long)r->size, (unsigned long long)r->hash,
            r->target ? " -> " : "", r->target ? r->target : "");
    free(s);
}

/* number of differences; prints the first few */
static int diff(const snap *a, const snap *b)
{
    size_t i = 0, j = 0;
    int n = 0;
    while (i < a->n || j < b->n) {
        int c = i == a->n ? 1 : j == b->n ? -1 : strcmp(a->v[i].rel, b->v[j].rel);
        const rec *x = c <= 0 ? &a->v[i] : NULL, *y = c >= 0 ? &b->v[j] : NULL;
        if (!rec_eq(x, y)) {
            if (n++ < 6) {
                show_rec("want", x);
                show_rec("got ", y);
            }
        }
        if (c <= 0)
            i++;
        if (c >= 0)
            j++;
    }
    return n;
}

static int same_as(const snap *want, const char *root)
{
    snap got = snapshot(root);
    int d = diff(want, &got);
    snap_free(&got);
    return d == 0;
}

/* ---- running sandglass ------------------------------------------------- */

static void quiet_warn(const char *m) { (void)m; }

static sg_pack_opts popts(int level, int threads)
{
    return (sg_pack_opts){.level = level, .codec = -1, .sync = 0, .verify = 1,
                          .threads = threads, .warn = quiet_warn};
}

static int pack1(const char *src, const char *arc, int level, int threads)
{
    sg_pack_opts o = popts(level, threads);
    sg_pack_result r;
    return sg_pack(&src, 1, arc, &o, &r);
}

static int unpack1(const char *arc, int threads, int skip,
                   sg_unpack_result *out)
{
    sg_unpack_opts o = {.sync = 0, .skip_damaged = skip, .threads = threads};
    sg_unpack_result r;
    int rc = sg_unpack(arc, &o, &r);
    if (out)
        *out = r;
    else
        sg_unpack_result_free(&r);
    return rc;
}

typedef struct {
    const char *src, *arc;
    int level, threads, skip;
} job;

static int do_pack(job *j) { return pack1(j->src, j->arc, j->level, j->threads); }
static int do_unpack(job *j) { return unpack1(j->arc, j->threads, j->skip, NULL); }

/* run fn, simulating a crash at the n-th probe `point`; 1 if it crashed */
static int crash_at(int (*fn)(job *), job *j, const char *point, long n)
{
    sg_testhook_crash_at(point, n);
    int rc = fn(j);
    sg_testhook_reset();
    return rc == SG_ECRASH;
}

typedef struct { long pushed, freed, entry, applied, popped, salvaged; } counts;

static void count_cb(const char *name, void *ctx)
{
    counts *c = ctx;
    if (!strcmp(name, "pushed")) c->pushed++;
    else if (!strcmp(name, "freed")) c->freed++;
    else if (!strcmp(name, "entry")) c->entry++;
    else if (!strcmp(name, "applied")) c->applied++;
    else if (!strcmp(name, "popped")) c->popped++;
    else if (!strcmp(name, "salvaged")) c->salvaged++;
}

static counts count_probes(int (*fn)(job *), job *j)
{
    counts c = {0};
    sg_testhook_observe(count_cb, &c);
    fn(j);
    sg_testhook_reset();
    return c;
}

static long count_of(const counts *c, const char *name)
{
    return !strcmp(name, "pushed") ? c->pushed : !strcmp(name, "freed") ? c->freed
         : !strcmp(name, "entry") ? c->entry : !strcmp(name, "applied") ? c->applied
         : !strcmp(name, "popped") ? c->popped : c->salvaged;
}

/* Run the binary.  Returns the exit code, or -signal.  out: file for
 * stdout+stderr (or NULL). env: "NAME=value" or NULL. */
/* Runs sandglass with args; output (both streams) to `out`.  pack and
 * unpack get --delete unless the args choose already (run_raw: as given). */
static int run_args(const char *out, const char *env, const char *const *args,
                    int raw)
{
    const char *argv[32];
    int n = 0, chose = 0;
    argv[n++] = BIN;
    int pk = args[0] && (!strcmp(args[0], "pack") || !strcmp(args[0], "unpack"));
    for (; *args; args++) {
        chose |= !strcmp(*args, "--keep") || !strcmp(*args, "--delete");
        argv[n++] = *args;
    }
    if (pk && !chose && !raw)
        argv[n++] = "--delete";
    argv[n] = NULL;
    size_t ne = 0;
    while (environ[ne])
        ne++;
    char **envp = calloc(ne + 2, sizeof *envp);
    memcpy(envp, environ, ne * sizeof *envp);
    if (env)
        envp[ne++] = (char *)env;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    const char *o = out ? out : "/dev/null";
    posix_spawn_file_actions_addopen(&fa, 1, o, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int rc = posix_spawn(&pid, BIN, &fa, NULL, (char *const *)argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    free(envp);
    if (rc)
        return -1000;
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st);
}

static int run(const char *out, const char *env, const char *const *args)
{
    return run_args(out, env, args, 0);
}

static int run_raw(const char *out, const char *env, const char *const *args)
{
    return run_args(out, env, args, 1);
}

/* does a name in folder `dir` contain `part`? */
static int grep_dir(const char *dir, const char *part)
{
    DIR *d = opendir(dir);
    int hit = 0;
    struct dirent *de;
    while (d && (de = readdir(d)))
        hit |= strstr(de->d_name, part) != NULL;
    if (d)
        closedir(d);
    return hit;
}

static uint64_t file_hash(const char *p)
{
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return 0;
    uint64_t h = 0xcbf29ce484222325ull;
    uint8_t buf[1 << 16];
    ssize_t k;
    while ((k = read(fd, buf, sizeof buf)) > 0)
        h = fnv(buf, (size_t)k, h);
    close(fd);
    return h;
}

/* ---- archive inspection ------------------------------------------------ */

typedef struct {
    uint64_t start, end;
    sg_entries e;
} frame_info;

typedef struct {
    frame_info *v;
    size_t n;
} frames;

static frames list_frames(const char *arc)
{
    frames f = {0};
    sg_archive ar;
    if (sg_ar_open(&ar, arc, 0, 0, SG_LOCK_NONE))
        return f;
    uint64_t end = ar.size;
    while (end > SG_SIG_LEN) {
        sg_frame fr;
        if (sg_ar_frame_at(&ar, end, SG_FRAME_MANIFEST, &fr))
            break;
        f.v = realloc(f.v, (f.n + 1) * sizeof *f.v);
        f.v[f.n++] = (frame_info){fr.start, end, fr.entries};
        end = fr.start;
    }
    sg_ar_close(&ar);
    for (size_t i = 0; i < f.n / 2; i++) {     /* oldest first */
        frame_info t = f.v[i];
        f.v[i] = f.v[f.n - 1 - i];
        f.v[f.n - 1 - i] = t;
    }
    return f;
}

static void frames_free(frames *f)
{
    for (size_t i = 0; i < f->n; i++)
        sg_entries_free(&f->v[i].e);
    free(f->v);
}

/* work dir with a fresh tree: sets src and arc */
static char *fresh(const char *name, uint64_t block, uint64_t seed,
                   char **src, char **arc)
{
    char *work = sg_join(TMP, name);
    rm_rf(work);
    mkdir_p(work);
    *src = sg_join(work, "tree");
    *arc = fmt("%s.sand", *src);
    build_tree(*src, block, seed, 60, 1, 1);
    return work;
}

static void free3(char *a, char *b, char *c)
{
    free(a);
    free(b);
    free(c);
}

/* ======================================================================== */
/* unit tests                                                               */
/* ======================================================================== */

static void test_manifest(void)
{
    rng r = {42};
    for (int round = 0; round < 200; round++) {
        sg_entries es = {0};
        int n = (int)rbelow(&r, 40);
        for (int i = 0; i < n; i++) {
            char path[300], target[100];
            size_t pl = 1 + rbelow(&r, 200);
            for (size_t k = 0; k < pl; k++)
                path[k] = (char)(1 + rbelow(&r, 255));     /* any byte but NUL */
            path[pl] = 0;
            static const char kinds[] = "FSDL";
            sg_entry e = {.kind = kinds[rbelow(&r, 4)], .mode = (uint32_t)rnext(&r),
                          .mtime = (int64_t)rnext(&r), .size = rbelow(&r, 1 << 30),
                          .path = path, .plen = pl};
            if (e.kind == 'S') {
                e.offset = rnext(&r) >> 4;
                e.total = rnext(&r) >> 4;
            }
            if (e.kind == 'L') {
                size_t tl = 1 + rbelow(&r, 90);
                for (size_t k = 0; k < tl; k++)
                    target[k] = (char)(1 + rbelow(&r, 255));
                target[tl] = 0;
                e.size = tl;
                e.target = target;
            }
            sg_entries_add(&es, &e);
        }
        sg_buf b = {0};
        CHECK(sg_manifest_encode(&es, &b) == SG_OK, "encode: %s", sg_errmsg());
        sg_entries back = {0};
        CHECK(sg_manifest_decode(b.p, b.n, &back) == SG_OK, "decode: %s", sg_errmsg());
        CHECK(back.n == es.n, "entry count");
        for (size_t i = 0; i < es.n; i++) {
            sg_entry *x = &es.v[i], *y = &back.v[i];
            CHECK(x->kind == y->kind && x->mode == y->mode && x->mtime == y->mtime &&
                  x->size == y->size && x->plen == y->plen &&
                  !memcmp(x->path, y->path, x->plen), "entry %zu differs", i);
            if (x->kind == 'S')
                CHECK(x->offset == y->offset && x->total == y->total, "segment");
            if (x->kind == 'L')
                CHECK(!strcmp(x->target, y->target), "link target");
        }
        /* every truncation must be refused, never read past the end */
        for (size_t cut = 0; cut < b.n; cut += 1 + b.n / 50) {
            uint8_t *t = malloc(cut ? cut : 1);
            memcpy(t, b.p, cut);
            sg_entries bad = {0};
            int rc = sg_manifest_decode(t, cut, &bad);
            CHECK(rc != SG_OK || es.n == 0, "truncated manifest (%zu of %zu) accepted",
                  cut, b.n);
            sg_entries_free(&bad);
            free(t);
        }
        /* random corruption: any answer, but no crash (ASan watches) */
        for (int k = 0; k < 20 && b.n; k++) {
            uint8_t *t = malloc(b.n);
            memcpy(t, b.p, b.n);
            for (int f = 0; f < 1 + (int)rbelow(&r, 4); f++)
                t[rbelow(&r, b.n)] ^= (uint8_t)(1 + rbelow(&r, 255));
            sg_entries bad = {0};
            sg_manifest_decode(t, b.n, &bad);
            sg_entries_free(&bad);
            free(t);
        }
        sg_buf_free(&b);
        sg_entries_free(&es);
        sg_entries_free(&back);
    }
    /* entirely random input */
    for (int k = 0; k < 5000; k++) {
        size_t n = rbelow(&r, 200);
        uint8_t *t = gen(&r, n, 0);
        if (n >= 4 && k % 2)
            t[0] = (uint8_t)rbelow(&r, 4), t[1] = t[2] = t[3] = 0;
        sg_entries bad = {0};
        sg_manifest_decode(t, n, &bad);
        sg_entries_free(&bad);
        free(t);
    }
    /* a path with NUL cannot be written */
    sg_entries es = {0};
    sg_entry e = {.kind = 'F', .path = "a\0b", .plen = 3};
    sg_entries_add(&es, &e);
    sg_buf b = {0};
    sg_entries back = {0};
    if (sg_manifest_encode(&es, &b) == SG_OK)
        CHECK(sg_manifest_decode(b.p, b.n, &back) != SG_OK, "NUL in path accepted");
    sg_entries_free(&back);
    sg_buf_free(&b);
    sg_entries_free(&es);
    printf("  manifest: round trips, truncation and garbage handled\n");
}

static void test_codecs(void)
{
    rng r = {7};
    size_t sizes[] = {0, 1, 100, 70000, 3 * 1000 * 1000};
    for (int codec = 0; codec < SG_NCODECS; codec++) {
        for (size_t si = 0; si < 5; si++) {
            for (int text = 0; text < 2; text++) {
                size_t n = sizes[si];
                uint8_t *in = gen(&r, n, text);
                int cid;
                uint8_t *out;
                size_t on;
                uint32_t setting = sg_default_setting(codec);
                CHECK(sg_compress_block(codec, setting, in, n, 1, &cid, &out, &on) ==
                      SG_OK, "compress %s: %s", sg_codec_label(codec), sg_errmsg());
                const uint8_t *c = out ? out : in;
                size_t cn = out ? on : n;
                if (!text && n > 1000)
                    CHECK(cid == SG_STORE, "random data should be stored (%s)",
                          sg_codec_label(codec));
                if (text && n > 1000 && codec != SG_STORE)
                    CHECK(cid == codec && cn < n / 2, "text should compress (%s)",
                          sg_codec_label(codec));
                uint8_t *back = malloc(n ? n : 1);
                CHECK(sg_decompress(cid, c, cn, back, n) == SG_OK,
                      "decompress %s: %s", sg_codec_label(cid), sg_errmsg());
                CHECK(!memcmp(back, in, n), "round trip %s", sg_codec_label(codec));
                if (cid != SG_STORE && n) {
                    /* wrong length and damaged input are errors, not crashes */
                    uint8_t *big = malloc(n + 10);
                    CHECK(sg_decompress(cid, c, cn, big, n + 10) != SG_OK,
                          "%s: short output not noticed", sg_codec_label(cid));
                    if (n > 1)
                        CHECK(sg_decompress(cid, c, cn, big, n - 1) != SG_OK,
                              "%s: long output not noticed", sg_codec_label(cid));
                    for (int k = 0; k < 30; k++) {
                        uint8_t *bad = malloc(cn);
                        memcpy(bad, c, cn);
                        bad[rbelow(&r, cn)] ^= (uint8_t)(1 + rbelow(&r, 255));
                        int rc = sg_decompress(cid, bad, cn, big, n);
                        (void)rc;   /* zlib/bz2 may not notice every flip:
                                       the frame CRC does */
                        free(bad);
                    }
                    free(big);
                }
                free(back);
                free(out);
                free(in);
            }
        }
    }
    CHECK(sg_codec_by_name("zstd") == SG_ZSTD && sg_codec_by_name("store") == SG_STORE &&
          sg_codec_by_name("nope") < 0, "codec names");
    printf("  codecs: store/zlib/lzma/bz2/zstd round trips, random data stored\n");
}

/* Hand-made archive with hostile paths: unpack must refuse them. */
static void test_path_safety(void)
{
    const char *bad[] = {"../evil", "/abs/evil", "a/../../evil", "a/./b", "",
                         "a//b", ".", "..", "a/"};
    char *work = sg_join(TMP, "paths");
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        rm_rf(work);
        mkdir_p(work);
        char *arc = sg_join(work, "x.sand");
        sg_archive ar;
        CHECK(sg_ar_open(&ar, arc, 1, 0, SG_LOCK_EX) == SG_OK, "create");
        sg_entries es = {0};
        sg_entry e = {.kind = 'F', .mode = 0100644, .size = 4,
                      .path = (char *)bad[i], .plen = strlen(bad[i])};
        sg_entries_add(&es, &e);
        CHECK(sg_ar_push(&ar, &es, SG_STORE, (const uint8_t *)"evil", 4, 4) == SG_OK,
              "push");
        sg_ar_close(&ar);
        sg_entries_free(&es);
        char *dest = sg_join(work, "out");
        mkdir_p(dest);
        sg_unpack_opts o = {.dest = dest};
        sg_unpack_result r;
        int rc = sg_unpack(arc, &o, &r);
        sg_unpack_result_free(&r);
        char *evil = sg_join(TMP, "evil");
        CHECK(rc != SG_OK, "path %s accepted", bad[i]);
        CHECK(!exists(evil) && !exists("/abs/evil"), "wrote outside: %s", bad[i]);
        CHECK(exists(arc), "archive with bad path must be kept");
        free(evil);
        free(dest);
        free(arc);
    }
    rm_rf(work);
    free(work);
    printf("  hostile paths (.., absolute, empty, //) refused\n");
}

/* A pack killed between creating the archive and its signature reaching
 * the disk leaves 0-7 bytes: an empty archive, not a foreign file. */
static void test_partial_signature(void)
{
    char *src, *arc;
    char *work = fresh("partial", MiB, 7, &src, &arc);
    snap want = snapshot(src);
    for (int k = 0; k < SG_SIG_LEN; k++) {
        int fd = open(arc, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (k && write(fd, SG_SIG, (size_t)k) != k)
            abort();
        close(fd);
        uint64_t b = 9, raw, sz;
        CHECK(sg_test(arc, &b, &raw, &sz) == SG_OK && b == 0, "test, %d bytes: %s",
              k, sg_errmsg());
        sg_entries es;
        CHECK(sg_list(arc, &es) == SG_OK && es.n == 0, "list, %d bytes", k);
        sg_entries_free(&es);
        CHECK(fsize(arc) == (uint64_t)k, "readers must not write");
        if (k % 2) {
            CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "unpack, %d bytes: %s", k,
                  sg_errmsg());
            CHECK(!exists(arc), "unpack should remove the empty archive");
        } else {
            CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack resume, %d bytes: %s", k,
                  sg_errmsg());
            CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "unpack after resume");
            CHECK(same_as(&want, src), "partial signature %d, pack resumed", k);
        }
    }
    int fd = open(arc, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (write(fd, "SANDGLX", 7) != 7)
        abort();
    close(fd);
    CHECK(unpack1(arc, 0, 0, NULL) == SG_EUSAGE && fsize(arc) == 7,
          "a foreign 7-byte file must be refused and kept");
    CHECK(pack1(src, arc, 1, 0) == SG_EUSAGE && exists(src),
          "pack must not write into a foreign file");
    snap_free(&want);
    rm_rf(work);
    free3(work, src, arc);
    printf("  archive cut short before its signature: read as empty, pack "
           "resumes, foreign files refused\n");
}

/* Random damage and truncation of a real archive: every command answers
 * "ok" or "damaged", never crashes; unpack never writes outside. */
static void test_fuzz_archive(void)
{
    char *src, *arc;
    char *work = fresh("fuzz", MiB, 3, &src, &arc);
    build_tree(src, MiB, 3, 0, 0, 0);
    CHECK(pack1(src, arc, 1, 1) == SG_OK, "pack: %s", sg_errmsg());
    size_t n;
    uint8_t *orig = slurp(arc, &n);
    char *copy = sg_join(work, "c.sand"), *dest = sg_join(work, "out");
    rng r = {11};
    int ok = 0, damaged = 0;
    for (int k = 0; k < 400; k++) {
        size_t len = n;
        uint8_t *d = malloc(n);
        memcpy(d, orig, n);
        if (k % 3 == 0)
            len = rbelow(&r, n + 1);
        else
            for (int f = 0; f < 1 + (int)rbelow(&r, 3); f++)
                d[rbelow(&r, n)] ^= (uint8_t)(1 + rbelow(&r, 255));
        int fd = open(copy, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (write(fd, d, len) != (ssize_t)len)
            abort();
        close(fd);
        free(d);
        uint64_t b, raw, size;
        int rc = sg_test(copy, &b, &raw, &size);
        CHECK(rc == SG_OK || rc == SG_ECORRUPT || rc == SG_EUSAGE,
              "test gave %d: %s", rc, sg_errmsg());
        sg_entries es;
        if (sg_list(copy, &es) == SG_OK)
            sg_entries_free(&es);
        rm_rf(dest);
        mkdir_p(dest);
        sg_unpack_opts o = {.dest = dest, .skip_damaged = k % 2,
                            .discard_damaged_tail = k % 5 == 0, .threads = 1 + k % 3};
        sg_unpack_result ur;
        rc = sg_unpack(copy, &o, &ur);
        sg_unpack_result_free(&ur);
        CHECK(rc == SG_OK || rc == SG_ECORRUPT || rc == SG_EUSAGE || rc == SG_EIO,
              "unpack gave %d: %s", rc, sg_errmsg());
        if (rc == SG_OK)
            ok++;
        else
            damaged++;
        /* nothing may appear next to work/out except what unpack saves */
        DIR *dir = opendir(work);
        struct dirent *de;
        while ((de = readdir(dir))) {
            const char *x = de->d_name;
            CHECK(!strcmp(x, ".") || !strcmp(x, "..") || !strcmp(x, "out") ||
                  !strcmp(x, "tree.sand") || !strncmp(x, "c.sand", 6),
                  "unexpected file %s", x);
        }
        closedir(dir);
        for (int i = 0; i < 1; i++) {   /* remove saved damaged blocks */
            dir = opendir(work);
            while ((de = readdir(dir)))
                if (!strncmp(de->d_name, "c.sand.damaged-", 15)) {
                    char *p = sg_join(work, de->d_name);
                    unlink(p);
                    free(p);
                }
            closedir(dir);
        }
    }
    free(orig);
    free(copy);
    free(dest);
    rm_rf(work);
    free3(work, src, arc);
    printf("  fuzzed archives: 400 runs (%d unpacked, %d refused), no crash\n",
           ok, damaged);
}

/* ======================================================================== */
/* round trips                                                              */
/* ======================================================================== */

static void test_roundtrip_levels(void)
{
    for (int level = 1; level <= 9; level++) {
        uint64_t block = SG_LEVELS[level].block;
        char *work = fmt("%s/lv%d", TMP, level);
        mkdir_p(work);
        char *src = sg_join(work, "tree"), *arc = fmt("%s.sand", src);
        build_tree(src, block, 7, 120, 1, block <= 4 * MiB);
        snap want = snapshot(src);
        double t = now();
        sg_pack_opts o = popts(level, 0);
        o.sync = 1;
        sg_pack_result pr;
        const char *s = src;
        CHECK(sg_pack(&s, 1, arc, &o, &pr) == SG_OK, "pack: %s", sg_errmsg());
        CHECK(!exists(src), "source folder should be gone");
        uint64_t b, raw, size;
        CHECK(sg_test(arc, &b, &raw, &size) == SG_OK, "test: %s", sg_errmsg());
        sg_entries es;
        CHECK(sg_list(arc, &es) == SG_OK, "list");
        int seen = 0;
        for (size_t i = 0; i < es.n; i++)
            seen |= !strcmp(es.v[i].path, "tree/empty.bin");
        sg_entries_free(&es);
        CHECK(seen, "list is missing entries");
        sg_unpack_opts uo = {.sync = 1};
        sg_unpack_result ur;
        CHECK(sg_unpack(arc, &uo, &ur) == SG_OK, "unpack: %s", sg_errmsg());
        sg_unpack_result_free(&ur);
        CHECK(!exists(arc), "archive should be gone");
        CHECK(same_as(&want, src), "level %d differs", level);
        printf("  level %d ok  (%5.1f%% of original, %.1fs)\n", level,
               100.0 * (double)pr.archive / (double)(pr.raw ? pr.raw : 1), now() - t);
        snap_free(&want);
        rm_rf(work);
        free3(work, src, arc);
    }
    const char *methods[] = {"store", "zlib", "bz2", "lzma", "zstd"};
    for (int m = 0; m < 5; m++) {
        char *work = fmt("%s/m_%s", TMP, methods[m]);
        mkdir_p(work);
        char *src = sg_join(work, "tree"), *arc = fmt("%s.sand", src);
        build_tree(src, MiB, 7, 120, 1, 1);
        snap want = snapshot(src);
        sg_pack_opts o = popts(1, 0);
        o.codec = sg_codec_by_name(methods[m]);
        sg_pack_result pr;
        const char *s = src;
        CHECK(sg_pack(&s, 1, arc, &o, &pr) == SG_OK, "pack %s", methods[m]);
        CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "unpack %s", methods[m]);
        CHECK(same_as(&want, src), "method %s differs", methods[m]);
        snap_free(&want);
        rm_rf(work);
        free3(work, src, arc);
    }
    printf("  methods store/zlib/bz2/lzma/zstd ok\n");
}

static void test_single_file_and_append(void)
{
    char *work = sg_join(TMP, "single");
    mkdir_p(work);
    rng r = {1};
    char *a = sg_join(work, "movie.bin");
    size_t n = 5 * MiB + 77;
    uint8_t *d = gen(&r, n, 1);
    put(work, "movie.bin", d, n, 0644);
    free(d);
    char *b = sg_join(work, "notes");
    build_tree(b, MiB, 3, 20, 1, 0);
    snap wa = snapshot(a), wb = snapshot(b);
    char *arc = sg_join(work, "both.sand");
    CHECK(pack1(a, arc, 1, 0) == SG_OK, "pack file: %s", sg_errmsg());
    CHECK(pack1(b, arc, 2, 0) == SG_OK, "append folder: %s", sg_errmsg());
    CHECK(!exists(a) && !exists(b), "sources should be gone");
    CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "unpack: %s", sg_errmsg());
    CHECK(same_as(&wa, a), "single file");
    CHECK(same_as(&wb, b), "appended folder");
    snap_free(&wa);
    snap_free(&wb);
    rm_rf(work);
    free(work);
    free3(a, b, arc);
    printf("  single file + append ok\n");
}

static int grep_file(const char *path, const char *needle)
{
    size_t n;
    uint8_t *d = slurp(path, &n);
    if (!d)
        return 0;
    d[n] = 0;
    int found = memmem(d, n, needle, strlen(needle)) != NULL;
    free(d);
    return found;
}

/* register / unregister: the freedesktop files, in a folder of our own */
static void test_register(void)
{
    char *home = sg_join(TMP, "xdg"), *out = sg_join(TMP, "register.txt");
    char *mime = fmt("%s/mime/packages/sandglass.xml", home);
    char *icon = fmt("%s/icons/hicolor/scalable/mimetypes/application-x-sandglass.svg", home);
#ifdef __APPLE__
    /* the real thing is Sandglass.app's; SANDGLASS_XDG_TEST tries the Linux code */
    char *env = fmt("SANDGLASS_XDG_TEST=%s", home);
    CHECK(run(out, NULL, (const char *[]){"register", NULL}) == 1 &&
          grep_file(out, "Sandglass.app"), "register on macOS points to the app");
#else
    char *env = fmt("XDG_DATA_HOME=%s", home);
#endif
    for (int i = 0; i < 2; i++) {    /* twice: the same result */
        CHECK(run(out, env, (const char *[]){"register", NULL}) == 0 &&
              grep_file(out, "registered "), "register %d", i);
        CHECK(grep_file(mime, "<glob pattern=\"*.sand\"/>") &&
              grep_file(mime, "application/x-sandglass"), "mime type %d", i);
        CHECK(grep_file(icon, "<svg ") && grep_file(icon, "</svg>"), "icon %d", i);
        CHECK(!exists(fmt("%s.tmp", mime)) && !exists(fmt("%s.tmp", icon)), "no temp files");
    }
    CHECK(run(out, env, (const char *[]){"unregister", NULL}) == 0 &&
          grep_file(out, "removed the type"), "unregister");
    CHECK(!exists(mime) && !exists(icon), "unregister removes both files");
    CHECK(run(out, env, (const char *[]){"unregister", NULL}) == 0 &&
          grep_file(out, "removed nothing"), "unregister again");
    CHECK(run(out, env, (const char *[]){"register", "x", NULL}) == 2, "register x");
    CHECK(run(out, NULL, (const char *[]){"register", "--help", NULL}) == 0 &&
          grep_file(out, "Usage: sandglass register"), "register --help");
    rm_rf(home);
}

static void test_cli(void)
{
    char *work = sg_join(TMP, "cli");
    mkdir_p(work);
    char *src = sg_join(work, "photos"), *arc = fmt("%s.sand", src);
    char *out = sg_join(work, "out.txt");
    build_tree(src, MiB, 5, 25, 1, 1);
    snap want = snapshot(src);
    CHECK(run(out, NULL, (const char *[]){"pack", src, "-l", "2", NULL}) == 0,
          "pack");
    CHECK(grep_file(out, "packed ") && grep_file(out, "archive: "), "pack output");
    CHECK(run(out, NULL, (const char *[]){"list", arc, NULL}) == 0, "list");
    CHECK(grep_file(out, "photos/big/text.log") && grep_file(out, "-> d0"),
          "list output");
    CHECK(run(out, NULL, (const char *[]){"test", arc, NULL}) == 0, "test");
    CHECK(grep_file(out, "ok: "), "test output");
    char *x = sg_join(work, "x");
    CHECK(run(out, NULL, (const char *[]){"extract", arc, "photos/d1", "-C", x,
                                          NULL}) == 0, "extract");
    CHECK(grep_file(out, "the archive is unchanged"), "extract output");
    CHECK(run(out, NULL, (const char *[]){"extract", arc, "photos/nope", "-C", x,
                                          NULL}) == 1, "extract missing path");
    /* usage errors: 2 */
    CHECK(run(out, NULL, (const char *[]){"frob", NULL}) == 2, "unknown command");
    CHECK(run(out, NULL, (const char *[]){"pack", src, "-l", "0", NULL}) == 2, "level");
    CHECK(run(out, NULL, (const char *[]){"pack", src, "-m", "rar", NULL}) == 2,
          "method");
    CHECK(run(out, NULL, (const char *[]){"unpack", arc, "-o", "x", NULL}) == 2,
          "pack-only option on unpack");
    CHECK(run(out, NULL, (const char *[]){"list", NULL}) == 2, "list needs archive");
    CHECK(grep_file(out, "sandglass list --help"), "usage points to the help");
    /* help: stdout, exit 0, for every command, three ways */
    const char *cmds[] = {"pack", "unpack", "extract", "list", "test"};
    for (size_t i = 0; i < 5; i++) {
        char *head = fmt("Usage: sandglass %s ", cmds[i]);
        CHECK(run(out, NULL, (const char *[]){"help", cmds[i], NULL}) == 0 &&
              grep_file(out, head), "help %s", cmds[i]);
        CHECK(run(out, NULL, (const char *[]){cmds[i], "--help", NULL}) == 0 &&
              grep_file(out, head), "%s --help", cmds[i]);
        CHECK(run(out, NULL, (const char *[]){cmds[i], "-h", NULL}) == 0 &&
              grep_file(out, head), "%s -h", cmds[i]);
        free(head);
    }
    CHECK(run(out, NULL, (const char *[]){"pack", src, "-l", "3", "--help", NULL}) == 0 &&
          grep_file(out, "--no-sync") && !grep_file(out, "packed "),
          "--help after options does nothing else");
    CHECK(run(out, NULL, (const char *[]){"--help", NULL}) == 0 &&
          grep_file(out, "Commands:") && grep_file(out, "Exit status"), "main help");
    CHECK(run(out, NULL, (const char *[]){"help", NULL}) == 0 &&
          grep_file(out, "Commands:"), "help");
    CHECK(run(out, NULL, (const char *[]){"help", "frob", NULL}) == 2, "help frob");
    CHECK(run(out, NULL, (const char *[]){NULL}) == 2 && grep_file(out, "Commands:"),
          "no command shows the help");
    CHECK(run(out, NULL, (const char *[]){"extract", arc, "x", "--no-sync", NULL}) == 2 &&
          grep_file(out, "--no-sync is not an option of 'extract'"), "names the option");
    CHECK(run(out, NULL, (const char *[]){"--version", NULL}) == 0 &&
          grep_file(out, SG_VERSION), "--version");
    /* missing things: 1 */
    CHECK(run(out, NULL, (const char *[]){"unpack", "/nonexistent.sand", NULL}) == 1,
          "missing archive");
    CHECK(grep_file(out, "no such archive"), "missing archive message");
    CHECK(run(out, NULL, (const char *[]){"unpack", arc, "-q", NULL}) == 0, "unpack");
    CHECK(same_as(&want, src), "cli round trip");
    /* the default archive name drops a trailing slash */
    char *slash = fmt("%s/", src);
    CHECK(run(out, NULL, (const char *[]){"pack", slash, "-q", "-l", "1", NULL}) == 0,
          "pack with slash");
    CHECK(exists(arc), "archive name from SRC/");
    /* damaged archive: 3 */
    frames f = list_frames(arc);
    flip(arc, (f.v[f.n / 2].start + f.v[f.n / 2].end) / 2);
    frames_free(&f);
    CHECK(run(out, NULL, (const char *[]){"test", arc, NULL}) == 3, "test damaged");
    CHECK(run(out, NULL, (const char *[]){"unpack", arc, "-q", NULL}) == 3,
          "unpack damaged");
    /* locked: 4 */
    sg_archive ar;
    CHECK(sg_ar_open(&ar, arc, 0, 0, SG_LOCK_EX) == SG_OK, "lock");
    CHECK(run(out, NULL, (const char *[]){"list", arc, NULL}) == 4, "locked list");
    sg_ar_close(&ar);
    snap_free(&want);
    rm_rf(work);
    free3(work, src, arc);
    free3(out, x, slash);
    printf("  command line ok (exit codes 0/1/2/3/4)\n");
}

/* ======================================================================== */
/* permissions                                                              */
/* ======================================================================== */

static void perm_unlock(const char *src, int on)
{
    char *a = sg_join(src, "locked"), *b = sg_join(src, "locked/inner");
    if (on) {
        chmod(a, 0755);
        chmod(b, 0755);
    } else {
        chmod(b, 0500);
        chmod(a, 0555);
    }
    free(a);
    free(b);
}

static snap perm_snap(const char *src)
{
    perm_unlock(src, 1);
    const char *names[] = {"locked/inner/b.txt", "locked/big-none.bin"};
    uint32_t modes[2];
    for (int i = 0; i < 2; i++) {
        char *p = sg_join(src, names[i]);
        struct stat st;
        lstat(p, &st);
        modes[i] = st.st_mode & 07777;
        chmod(p, 0400);
        free(p);
    }
    snap s = snapshot(src);
    for (int i = 0; i < 2; i++) {
        char *p = sg_join(src, names[i]);
        chmod(p, modes[i]);
        free(p);
        rec *r = find(&s, names[i]);
        if (r)
            r->mode = modes[i];
    }
    perm_unlock(src, 0);
    rec *r = find(&s, "locked");
    if (r)
        r->mode = 0555, r->mtime = 0;
    r = find(&s, "locked/inner");
    if (r)
        r->mode = 0500, r->mtime = 0;
    return s;
}

static void test_permissions(void)
{
    if (geteuid() == 0) {
        printf("  permissions: skipped as root\n");
        return;
    }
    char *work = sg_join(TMP, "perm");
    rm_rf(work);
    mkdir_p(work);
    char *src = sg_join(work, "tree"), *arc = fmt("%s.sand", src);
    build_tree(src, MiB, 7, 30, 1, 1);
    char *p = sg_join(src, "locked/inner");
    mkdir_p(p);
    free(p);
    rng r = {5};
    struct { const char *name; mode_t mode; size_t n; } f[] = {
        {"locked/a.txt", 0400, 500}, {"locked/inner/b.txt", 0000, 700},
        {"locked/big-ro.bin", 0400, 2 * MiB + 5},
        {"locked/big-none.bin", 0000, MiB + 9}};
    for (int i = 0; i < 4; i++) {
        uint8_t *d = gen(&r, f[i].n, 1);
        put(src, f[i].name, d, f[i].n, f[i].mode);
        free(d);
    }
    perm_unlock(src, 0);
    snap want = perm_snap(src);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack: %s", sg_errmsg());
    CHECK(!exists(src), "source should be gone");
    job j = {.src = src, .arc = arc, .threads = 1};
    CHECK(crash_at(do_unpack, &j, "applied", 3), "expected a crash");
    CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "unpack: %s", sg_errmsg());
    snap got = perm_snap(src);
    CHECK(diff(&want, &got) == 0, "permissions differ");
    snap_free(&want);
    snap_free(&got);
    perm_unlock(src, 1);
    rm_rf(work);
    free3(work, src, arc);
    printf("  read-only / unreadable files and folders ok (uid %d)\n", (int)geteuid());
}

/* ======================================================================== */
/* damage                                                                   */
/* ======================================================================== */

static void test_damage_is_detected(void)
{
    char *src, *arc;
    char *work = fresh("damage", MiB, 7, &src, &arc);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
    uint64_t size = fsize(arc);
    frames f = list_frames(arc);
    flip(arc, (f.v[f.n - 1].start + size) / 2);      /* newest block */
    frames_free(&f);
    CHECK(unpack1(arc, 0, 0, NULL) == SG_ECORRUPT, "corruption was not noticed");
    CHECK(fsize(arc) == size, "a damaged archive must be left alone");
    CHECK(!exists(src), "nothing should have been unpacked");
    free3(work, src, arc);

    work = fresh("damage", MiB, 7, &src, &arc);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
    size = fsize(arc);
    flip(arc, size / 2);
    uint64_t b, raw, sz;
    CHECK(sg_test(arc, &b, &raw, &sz) == SG_ECORRUPT, "'test' missed it");
    CHECK(unpack1(arc, 0, 0, NULL) == SG_ECORRUPT, "corruption was not noticed");
    CHECK(fsize(arc) > size / 2, "the damaged block must be kept");
    rm_rf(work);
    free3(work, src, arc);

    /* a flipped bit in the newest header / trailer is not a torn block */
    for (int where = 0; where < 2; where++) {
        work = fresh("hdr", MiB, 7, &src, &arc);
        CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
        f = list_frames(arc);
        flip(arc, where ? f.v[f.n - 1].end - 2 : f.v[f.n - 1].start + 1);
        frames_free(&f);
        size = fsize(arc);
        for (int k = 0; k < 2; k++) {
            CHECK(unpack1(arc, 0, 0, NULL) == SG_ECORRUPT, "damaged %s not reported",
                  where ? "trailer" : "header");
            CHECK(fsize(arc) == size, "archive must be left untouched");
        }
        rm_rf(work);
        free3(work, src, arc);
    }
    /* torn last block (crash while writing it) is trimmed */
    work = fresh("torn", MiB, 7, &src, &arc);
    snap want = snapshot(src);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
    f = list_frames(arc);
    uint64_t start = f.v[f.n - 1].start;
    frames_free(&f);
    CHECK(truncate(arc, (off_t)(fsize(arc) - 7)) == 0, "truncate");
    sg_unpack_result ur;
    CHECK(unpack1(arc, 0, 0, &ur) == SG_OK, "torn tail should be trimmed: %s",
          sg_errmsg());
    CHECK(ur.repaired == fsize(arc) || ur.repaired > 0, "repair reported");
    sg_unpack_result_free(&ur);
    (void)start;
    (void)want;
    snap_free(&want);
    rm_rf(work);
    free3(work, src, arc);
    printf("  bit-flips detected; damaged blocks never thrown away; torn tail "
           "trimmed\n");
}

static void test_extract(void)
{
    char *src, *arc;
    char *work = fresh("extract", MiB, 7, &src, &arc);
    snap want = snapshot(src);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
    size_t bn;
    uint8_t *before = slurp(arc, &bn);
    char *out = sg_join(work, "out");
    const char *paths[] = {"tree/big/text.log", "tree/d1", "tree/link-to-file",
                           "tree/name with spaces/and \xc3\xbcn\xc3\xaf" "c\xc3\xb6\x64"
                           "\xc3\xa9/file \xe2\x98\x83.txt"};
    uint64_t files, blocks;
    CHECK(sg_extract(arc, paths, 4, out, &files, &blocks) == SG_OK, "extract: %s",
          sg_errmsg());
    size_t an;
    uint8_t *after = slurp(arc, &an);
    CHECK(an == bn && !memcmp(before, after, bn), "extract changed the archive");
    free(before);
    free(after);
    char *ot = sg_join(out, "tree");
    snap got = snapshot(ot);
    for (size_t i = 0; i < got.n; i++) {
        const char *rel = got.v[i].rel;
        int asked = 0;
        for (int q = 0; q < 4; q++) {
            const char *a = paths[q] + 5;
            size_t al = strlen(a);
            asked |= !strcmp(rel, a) || (!strncmp(rel, a, al) && rel[al] == '/');
        }
        if (asked)
            CHECK(rec_eq(find(&want, rel), &got.v[i]), "extract: %s differs", rel);
        else
            CHECK(got.v[i].kind == 'D', "extract: %s was not asked for", rel);
    }
    for (int q = 0; q < 4; q++)
        CHECK(find(&got, paths[q] + 5), "extract: %s missing", paths[q]);
    frames f = list_frames(arc);
    CHECK(blocks < f.n, "extract should read only some blocks (%llu of %zu)",
          (unsigned long long)blocks, f.n);
    const char *nope[] = {"tree/nope"};
    uint64_t f2, b2;
    CHECK(sg_extract(arc, nope, 1, out, &f2, &b2) != SG_OK,
          "missing path not reported");
    CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "unpack after extract");
    CHECK(same_as(&want, src), "unpack after extract differs");
    printf("  extract: %llu of %zu blocks read, archive unchanged\n",
           (unsigned long long)blocks, f.n);
    frames_free(&f);
    snap_free(&want);
    snap_free(&got);
    rm_rf(work);
    free3(work, src, arc);
    free(out);
    free(ot);
}

enum { W_DATA, W_MANIFEST, W_HEADER, W_TRAILER };
static const char *WHERE[] = {"data", "manifest", "header", "trailer"};

static int pick_bundle(const frames *f, const char *unused)
{
    (void)unused;
    int c[4096], nc = 0;
    for (size_t i = 1; i + 1 < f->n; i++) {
        int nf = 0;
        for (size_t k = 0; k < f->v[i].e.n; k++)
            nf += f->v[i].e.v[k].kind == 'F';
        if (nf > 3)
            c[nc++] = (int)i;
    }
    return nc ? c[nc / 2] : -1;
}

static int pick_segment(const frames *f, const char *path)
{
    int c[4096], nc = 0;
    for (size_t i = 1; i + 1 < f->n; i++)
        if (f->v[i].e.n && f->v[i].e.v[0].kind == 'S' &&
            !strcmp(f->v[i].e.v[0].path, path))
            c[nc++] = (int)i;
    return nc ? c[nc / 2] : -1;
}

typedef struct {
    snap want, got;
    sg_unpack_result r;
    sg_entries ents;
    uint8_t *orig;      /* tree/big/text.log before packing */
    size_t orig_n;
} damage_case;

static void damage_case_free(damage_case *d)
{
    snap_free(&d->want);
    snap_free(&d->got);
    sg_unpack_result_free(&d->r);
    sg_entries_free(&d->ents);
    free(d->orig);
}

static int run_damage_case(int where, int (*choose)(const frames *, const char *),
                           const char *arg, int crash, int threads, damage_case *dc)
{
    memset(dc, 0, sizeof *dc);
    char *src, *arc;
    char *work = fresh("skip", MiB, 7, &src, &arc);
    dc->want = snapshot(src);
    char *big = sg_join(src, "big/text.log");
    dc->orig = slurp(big, &dc->orig_n);
    free(big);
    CHECKR(pack1(src, arc, 1, 0) == SG_OK, "pack");
    frames f = list_frames(arc);
    int idx = choose(&f, arg);
    CHECKR(idx > 0 && (size_t)idx < f.n - 1, "pick a block in the middle (%d)", idx);
    uint64_t st = f.v[idx].start, en = f.v[idx].end;
    for (size_t i = 0; i < f.v[idx].e.n; i++)
        sg_entries_add(&dc->ents, &f.v[idx].e.v[i]);
    frames_free(&f);
    uint64_t pos = where == W_DATA ? (st + en) / 2 : where == W_HEADER ? st + 1
                 : where == W_TRAILER ? en - 2 : st + SG_HDR_SIZE + 2;
    flip(arc, pos);
    CHECKR(unpack1(arc, threads, 0, NULL) == SG_ECORRUPT,
           "damage not noticed without skip");
    if (crash) {
        job j = {.arc = arc, .threads = threads, .skip = 1};
        CHECKR(crash_at(do_unpack, &j, "salvaged", 1), "expected a crash");
    }
    CHECKR(unpack1(arc, threads, 1, &dc->r) == SG_OK, "skip-damaged: %s", sg_errmsg());
    CHECKR(!exists(arc), "archive should be gone");
    CHECKR(dc->r.ndamaged == 1, "exactly one block skipped (%zu)", dc->r.ndamaged);
    sg_damage *d = &dc->r.damaged[0];
    CHECKR(fsize(d->saved_as) == en - st, "damaged block saved whole");
    CHECKR(d->offset == st, "damaged block located exactly");
    dc->got = snapshot(src);
    unlink(d->saved_as);
    rm_rf(work);
    free3(work, src, arc);
    return 0;
}

static int in_set(char **set, size_t n, const char *s)
{
    for (size_t i = 0; i < n; i++)
        if (!strcmp(set[i], s))
            return 1;
    return 0;
}

static void test_skip_damaged(void)
{
    int n = 0;
    for (int where = 0; where < 4; where++) {
        for (int crash = 0; crash < 2; crash++) {
            damage_case dc;
            if (run_damage_case(where, pick_bundle, NULL, crash, crash ? 3 : 1, &dc)) {
                damage_case_free(&dc);
                return;
            }
            sg_damage *d = &dc.r.damaged[0];
            char *lost[4096], *meta[4096];
            size_t nl = 0, nm = 0;
            for (size_t i = 0; i < dc.ents.n; i++) {
                sg_entry *e = &dc.ents.v[i];
                const char *rel = strchr(e->path, '/') + 1;
                if (e->kind == 'F')
                    lost[nl++] = (char *)rel;
                else if (!d->readable && (e->kind == 'D' || e->kind == 'L'))
                    meta[nm++] = (char *)rel;
            }
            if (d->readable) {
                CHECK(d->lost.n == nl, "%s: lost list has %zu, block has %zu",
                      WHERE[where], d->lost.n, nl);
                for (size_t i = 0; i < d->lost.n; i++)
                    CHECK(in_set(lost, nl, strchr(d->lost.v[i].path, '/') + 1),
                          "lost list names %s", d->lost.v[i].path);
            }
            for (int side = 0; side < 2; side++) {
                snap *s = side ? &dc.got : &dc.want;
                for (size_t i = 0; i < s->n; i++) {
                    const char *k = s->v[i].rel;
                    if (in_set(lost, nl, k))
                        CHECK(!find(&dc.got, k), "%s: %s should be missing",
                              WHERE[where], k);
                    else if (!in_set(meta, nm, k))
                        CHECK(rec_eq(find(&dc.want, k), find(&dc.got, k)),
                              "%s: %s differs", WHERE[where], k);
                }
            }
            damage_case_free(&dc);
            n++;
        }
    }
    for (int w = 0; w < 2; w++) {
        int where = w ? W_HEADER : W_DATA;
        damage_case dc;
        if (run_damage_case(where, pick_segment, "tree/big/text.log", 0, 1, &dc)) {
            damage_case_free(&dc);
            return;
        }
        sg_entry *e = &dc.ents.v[0];
        memset(dc.orig + e->offset, 0, e->size);
        rec *g = find(&dc.got, "big/text.log");
        CHECK(g && g->size == dc.orig_n, "file size kept");
        CHECK(g->hash == fnv(dc.orig, dc.orig_n, 0xcbf29ce484222325ull),
              "%s: segment should be zero-filled, rest intact", WHERE[where]);
        if (where == W_HEADER) {
            CHECK(dc.r.nholes >= 1 && dc.r.holes[0].offset == e->offset &&
                  dc.r.holes[0].length == e->size, "hole reported");
        } else {
            sg_damage *d = &dc.r.damaged[0];
            CHECK(d->zeroed.n == 1 && !strcmp(d->zeroed.v[0].path, e->path) &&
                  d->zeroed.v[0].offset == e->offset && d->zeroed.v[0].size == e->size,
                  "zeroed range reported");
        }
        for (size_t i = 0; i < dc.want.n; i++)
            if (strcmp(dc.want.v[i].rel, "big/text.log"))
                CHECK(rec_eq(&dc.want.v[i], find(&dc.got, dc.want.v[i].rel)),
                      "segment case: %s differs", dc.want.v[i].rel);
        damage_case_free(&dc);
        n++;
    }
    printf("  skip-damaged: %d cases (data / list / header / trailer, with crashes "
           "and threads) recover everything else\n", n);
}

/* ======================================================================== */
/* threads                                                                  */
/* ======================================================================== */

static void test_threads(void)
{
    int levels[] = {1, 5, 6};
    for (int i = 0; i < 3; i++) {
        uint64_t block = SG_LEVELS[levels[i]].block;
        char *work = fmt("%s/thr%d", TMP, levels[i]);
        mkdir_p(work);
        char *src = sg_join(work, "tree"), *arc = fmt("%s.sand", src);
        build_tree(src, block, 7, 200, 1, block <= 8 * MiB);
        snap want = snapshot(src);
        CHECK(pack1(src, arc, levels[i], 4) == SG_OK, "pack");
        CHECK(unpack1(arc, 4, 0, NULL) == SG_OK, "unpack");
        CHECK(same_as(&want, src), "threads level %d", levels[i]);
        snap_free(&want);
        rm_rf(work);
        free3(work, src, arc);
    }
    uint8_t *arcs[2];
    size_t lens[2];
    int ts[] = {1, 5};
    for (int i = 0; i < 2; i++) {
        char *work = fmt("%s/thr-same", TMP);
        rm_rf(work);
        mkdir_p(work);
        char *src = sg_join(work, "tree"), *arc = fmt("%s.sand", src);
        build_tree(src, MiB, 7, 200, 0, 1);
        CHECK(pack1(src, arc, 1, ts[i]) == SG_OK, "pack");
        arcs[i] = slurp(arc, &lens[i]);
        rm_rf(work);
        free3(work, src, arc);
    }
    CHECK(lens[0] == lens[1] && !memcmp(arcs[0], arcs[1], lens[0]),
          "threaded archive differs from single-threaded");
    free(arcs[0]);
    free(arcs[1]);
    printf("  4 threads at levels 1/5/6 ok; 5 threads byte-identical to 1\n");
}

static long *sample_points(rng *r, long n, int k, size_t *out_n)
{
    long *v = malloc(sizeof(long) * (size_t)(k + 4));
    size_t m = 0;
    if (n <= k) {
        for (long i = 1; i <= n; i++)
            v[m++] = i;
    } else {
        long fixed[] = {1, 2, n - 1, n};
        for (int i = 0; i < 4; i++)
            v[m++] = fixed[i];
        for (int i = 0; i < k; i++)
            v[m++] = 1 + (long)rbelow(r, (uint64_t)n);
    }
    for (size_t i = 0; i < m; i++)          /* sort, unique */
        for (size_t j = i + 1; j < m; j++)
            if (v[j] < v[i]) {
                long t = v[i];
                v[i] = v[j];
                v[j] = t;
            }
    size_t u = 0;
    for (size_t i = 0; i < m; i++)
        if (!u || v[u - 1] != v[i])
            v[u++] = v[i];
    *out_n = u;
    return v;
}

/* ======================================================================== */
/* crashes                                                                  */
/* ======================================================================== */

/* crash while packing / unpacking at sampled probe points, then recover */
static void crash_matrix(const char *label, int threads, int sample, int torn)
{
    char *src, *arc;
    char *work = fresh("crash", MiB, 7, &src, &arc);
    job j = {.src = src, .arc = arc, .level = 1, .threads = threads};
    snap want = snapshot(src);
    counts pc = count_probes(do_pack, &j);
    j.threads = threads ? threads : 1;
    counts uc = count_probes(do_unpack, &j);
    j.threads = threads;
    CHECK(same_as(&want, src), "baseline");
    free3(work, src, arc);
    rng r = {99};
    int runs = 0;
    const char *ppoints[] = {"pushed", "freed"};
    for (int pi = 0; pi < 2; pi++) {
        size_t np;
        long *pts = sample_points(&r, count_of(&pc, ppoints[pi]), sample, &np);
        for (size_t k = 0; k < np; k++) {
            for (int rec = 0; rec < 4; rec++) {
                int is_torn = rec >= 2, resume = rec % 2 == 0;
                if (is_torn && (!torn || pi != 0))
                    continue;
                work = fresh("crash", MiB, 7, &src, &arc);
                j.src = src;
                j.arc = arc;
                int crashed = crash_at(do_pack, &j, ppoints[pi], pts[k]);
                /* with threads, hard-link counts can change the number of
                 * "freed" points by a few */
                CHECK(crashed || (threads != 1 && pts[k] > count_of(&pc, ppoints[pi]) - 3),
                      "%s: expected a crash at %s#%ld", label, ppoints[pi], pts[k]);
                if (is_torn && exists(arc)) {
                    sg_archive ar;
                    uint64_t size = fsize(arc), start;
                    CHECK(sg_ar_open(&ar, arc, 0, 0, SG_LOCK_NONE) == SG_OK, "open");
                    CHECK(sg_ar_frame_start(&ar, size, &start) == SG_OK, "frame");
                    sg_ar_close(&ar);
                    CHECK(truncate(arc, (off_t)(size - 1 - rbelow(&r, size - start)))
                          == 0, "truncate");
                }
                if (resume && exists(src))
                    CHECK(do_pack(&j) == SG_OK, "%s resume: %s", label, sg_errmsg());
                if (resume)
                    CHECK(!exists(src), "source should be gone");
                CHECK(do_unpack(&j) == SG_OK, "%s unpack after pack crash %s#%ld: %s",
                      label, ppoints[pi], pts[k], sg_errmsg());
                CHECK(same_as(&want, src), "%s: pack crash %s#%ld then %s%s", label,
                      ppoints[pi], pts[k], is_torn ? "torn+" : "",
                      resume ? "resume" : "rollback");
                rm_rf(work);
                free3(work, src, arc);
                runs++;
            }
        }
        free(pts);
    }
    const char *upoints[] = {"entry", "applied", "popped"};
    for (int pi = 0; pi < 3; pi++) {
        size_t np;
        long *pts = sample_points(&r, count_of(&uc, upoints[pi]), sample, &np);
        for (size_t k = 0; k < np; k++) {
            for (int flip_back = 0; flip_back < 2; flip_back++) {
                work = fresh("crash", MiB, 7, &src, &arc);
                j.src = src;
                j.arc = arc;
                CHECK(do_pack(&j) == SG_OK, "pack");
                CHECK(crash_at(do_unpack, &j, upoints[pi], pts[k]),
                      "%s: expected a crash at %s#%ld", label, upoints[pi], pts[k]);
                if (flip_back) {
                    CHECK(do_pack(&j) == SG_OK, "%s: pack again: %s", label,
                          sg_errmsg());
                    CHECK(!exists(src), "source should be gone");
                }
                CHECK(do_unpack(&j) == SG_OK, "unpack: %s", sg_errmsg());
                CHECK(same_as(&want, src), "%s: unpack crash %s#%ld then %s", label,
                      upoints[pi], pts[k], flip_back ? "pack again" : "resume");
                rm_rf(work);
                free3(work, src, arc);
                runs++;
            }
        }
        free(pts);
    }
    /* several crashes in a row */
    for (int k = 0; k < (threads == 1 ? 12 : 4); k++) {
        work = fresh("crash", MiB, 7, &src, &arc);
        j.src = src;
        j.arc = arc;
        crash_at(do_pack, &j, "pushed", 1 + (long)rbelow(&r, (uint64_t)pc.pushed - 1));
        crash_at(do_pack, &j, "freed", 1 + (long)rbelow(&r, 40));
        crash_at(do_unpack, &j, "entry", 1 + (long)rbelow(&r, 60));
        crash_at(do_pack, &j, "pushed", 1 + (long)rbelow(&r, 6));
        if (exists(src))
            CHECK(do_pack(&j) == SG_OK, "pack");
        crash_at(do_unpack, &j, "applied", 1 + (long)rbelow(&r, 8));
        CHECK(do_unpack(&j) == SG_OK, "unpack: %s", sg_errmsg());
        CHECK(same_as(&want, src), "%s: multi-crash", label);
        rm_rf(work);
        free3(work, src, arc);
        runs++;
    }
    snap_free(&want);
    printf("  %s: %d crash-and-recover scenarios ok (probes: pack %ld/%ld, unpack "
           "%ld/%ld/%ld)\n", label, runs, pc.pushed, pc.freed, uc.entry, uc.applied,
           uc.popped);
}

static void test_unpack_threads_damage(void)
{
    char *src, *arc;
    char *work = fresh("uthr", MiB, 7, &src, &arc);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
    frames f = list_frames(arc);
    uint64_t st = f.v[f.n / 2].start, en = f.v[f.n / 2].end;
    frames_free(&f);
    flip(arc, (st + en) / 2);
    CHECK(unpack1(arc, 4, 0, NULL) == SG_ECORRUPT, "threaded unpack missed damage");
    CHECK(fsize(arc) == en, "must stop exactly at the damaged block");
    sg_unpack_result r;
    CHECK(unpack1(arc, 4, 1, &r) == SG_OK, "skip: %s", sg_errmsg());
    CHECK(r.ndamaged == 1 && r.damaged[0].offset == st, "threaded skip-damaged");
    sg_unpack_result_free(&r);
    rm_rf(work);
    free3(work, src, arc);
    printf("  threaded unpack stops at / skips damage exactly\n");
}


/* --keep: sources, or the archive, are left exactly as they were */
static void test_keep(void)
{
    char *src, *arc;
    char *work = fresh("keep", MiB, 11, &src, &arc);
    /* something keep must open up to read, and then close again */
    char *locked = sg_join(src, "d1/locked.txt");
    char *ro_dir = sg_join(src, "d2");
    FILE *f = fopen(locked, "w");
    fputs("secret", f);
    fclose(f);
    chmod(locked, 0);
    chmod(ro_dir, 0500);
    snap want = snapshot(src);
    char *out = sg_join(work, "out.txt");
    char *arc2 = sg_join(work, "copy.sand");
    char *part = fmt("%s.part", arc);
    char *stale = fmt("%s.part", arc2);
    char *got_d2;

    /* pack --keep: same archive as --delete, sources untouched */
    CHECK(run(out, NULL, (const char *[]){"pack", src, "-l", "1", "--keep", NULL}) == 0,
          "pack --keep");
    CHECK(grep_file(out, "sources left as they are"), "pack --keep output");
    CHECK(same_as(&want, src), "pack --keep changed the source");
    CHECK(!exists(part), "no .part left");
    uint64_t h = file_hash(arc), size = fsize(arc);
    CHECK(run(NULL, NULL, (const char *[]){"pack", src, "-o", arc2, "-l", "1",
                                           "--keep", "-T", "3", NULL}) == 0, "pack 2");
    CHECK(file_hash(arc2) == h && fsize(arc2) == size,
          "--keep with 3 threads wrote other bytes");
    unlink(arc2);
    /* refuses an existing archive; leaves it alone */
    CHECK(run(out, NULL, (const char *[]){"pack", src, "--keep", NULL}) == 1 &&
          grep_file(out, "already exists"), "pack --keep onto an archive");
    CHECK(file_hash(arc) == h, "refused pack changed the archive");
    /* a stale .part from an interrupted run is started afresh */
    f = fopen(stale, "w");
    fputs("half an archive", f);
    fclose(f);
    CHECK(run(NULL, NULL, (const char *[]){"pack", src, "-o", arc2, "-l", "1",
                                           "--keep", NULL}) == 0 &&
          file_hash(arc2) == h && !exists(stale), "stale .part");
    unlink(arc2);

    /* unpack --keep: archive untouched, run twice over itself */
    char *dest = sg_join(work, "restored");
    char *got = sg_join(dest, "tree");
    got_d2 = sg_join(got, "d2");
    for (int k = 0; k < 2; k++) {
        CHECK(run(out, NULL, (const char *[]){"unpack", arc, "-C", dest, "--keep",
                                              "-T", k ? "1" : "3", NULL}) == 0,
              "unpack --keep #%d", k);
        CHECK(grep_file(out, "the archive is kept"), "unpack --keep output");
        CHECK(file_hash(arc) == h && fsize(arc) == size, "unpack --keep changed the archive");
        CHECK(same_as(&want, got), "unpack --keep #%d result", k);
    }
    chmod(got_d2, 0700);
    rm_rf(dest);

    /* kill -9 while packing --keep: sources untouched, no archive yet */
    const char *points[] = {"pushed:2", "pushed:9", "written:1"};
    for (int k = 0; k < 3; k++) {
        char *env = fmt("SANDGLASS_CRASH=%s", points[k]);
        CHECK(run(NULL, env, (const char *[]){"pack", src, "-o", arc2, "-l", "1",
                                              "--keep", NULL}) == -SIGKILL,
              "killed at %s", points[k]);
        CHECK(same_as(&want, src), "source after kill at %s", points[k]);
        CHECK(!exists(arc2), "a killed --keep pack must not leave %s", "the archive");
        CHECK(run(NULL, NULL, (const char *[]){"pack", src, "-o", arc2, "-l", "1",
                                               "--keep", "-q", NULL}) == 0 &&
              file_hash(arc2) == h, "pack --keep again after kill at %s", points[k]);
        unlink(arc2);
        free(env);
    }
    /* kill -9 while unpacking --keep: run it again */
    CHECK(run(NULL, "SANDGLASS_CRASH=applied:3",
              (const char *[]){"unpack", arc, "-C", dest, "--keep", NULL}) == -SIGKILL,
          "unpack --keep killed");
    CHECK(file_hash(arc) == h, "killed unpack --keep changed the archive");
    CHECK(run(NULL, NULL, (const char *[]){"unpack", arc, "-C", dest, "--keep",
                                           "-q", NULL}) == 0 && same_as(&want, got),
          "unpack --keep after kill");
    chmod(got_d2, 0700);
    rm_rf(dest);

    /* damage: reported, the archive is still never changed */
    char *bad = sg_join(work, "bad.sand");
    char *cmd = fmt("cp '%s' '%s'", arc, bad);
    CHECK(system(cmd) == 0, "copy");
    free(cmd);
    flip(bad, fsize(bad) / 2);
    uint64_t hb = file_hash(bad);
    CHECK(run(NULL, NULL, (const char *[]){"unpack", bad, "-C", dest, "--keep",
                                           NULL}) == 3 && file_hash(bad) == hb,
          "damaged: unpack --keep exit 3, archive unchanged");
    CHECK(run(out, NULL, (const char *[]){"unpack", bad, "-C", dest, "--keep",
                                          "--skip-damaged", NULL}) == 0 &&
          grep_file(out, "it stays in the archive") && file_hash(bad) == hb,
          "unpack --keep --skip-damaged");
    CHECK(!grep_dir(work, "bad.sand.damaged-"), "nothing saved with --keep");
    chmod(got_d2, 0700);
    rm_rf(dest);
    /* a torn newest block (killed --delete pack) is skipped, not cut off */
    uint64_t start;
    sg_archive ar;
    CHECK(sg_ar_open(&ar, bad, 0, 0, SG_LOCK_NONE) == SG_OK, "open");
    CHECK(sg_ar_frame_start(&ar, fsize(bad), &start) == SG_OK, "frame");
    sg_ar_close(&ar);
    cmd = fmt("cp '%s' '%s' && truncate -s %llu '%s' 2>/dev/null || "
              "(cp '%s' '%s' && dd if=/dev/null of='%s' bs=1 seek=%llu 2>/dev/null)",
              arc, bad, (unsigned long long)(fsize(arc) - 5), bad, arc, bad, bad,
              (unsigned long long)(fsize(arc) - 5));
    CHECK(system(cmd) == 0, "torn copy");
    free(cmd);
    hb = file_hash(bad);
    CHECK(run(out, NULL, (const char *[]){"unpack", bad, "-C", dest, "--keep",
                                          NULL}) == 0 &&
          grep_file(out, "skipped an unfinished block") && file_hash(bad) == hb,
          "unpack --keep over a torn last block");
    chmod(got_d2, 0700);
    rm_rf(dest);

    /* the choice is required, and only for pack and unpack */
    CHECK(run_raw(out, NULL, (const char *[]){"pack", src, NULL}) == 2 &&
          grep_file(out, "choose --keep"), "pack needs --keep or --delete");
    CHECK(run_raw(out, NULL, (const char *[]){"unpack", arc, NULL}) == 2 &&
          grep_file(out, "choose --keep"), "unpack needs --keep or --delete");
    CHECK(run_raw(out, NULL, (const char *[]){"pack", src, "--keep", "--delete",
                                              NULL}) == 2 &&
          grep_file(out, "exclude each other"), "both");
    CHECK(run_raw(NULL, NULL, (const char *[]){"extract", arc, "tree", "--keep",
                                               NULL}) == 2, "extract --keep");
    CHECK(same_as(&want, src) && file_hash(arc) == h, "refused runs changed nothing");

    /* --delete packs the very same bytes (and then the source is gone) */
    CHECK(run(NULL, NULL, (const char *[]){"pack", src, "-o", arc2, "-l", "1",
                                           "--delete", NULL}) == 0 &&
          file_hash(arc2) == h && !exists(src), "--delete wrote other bytes than --keep");

    snap_free(&want);
    rm_rf(work);
    free3(work, src, arc);
    free3(locked, ro_dir, out);
    free3(arc2, part, dest);
    free3(got, bad, stale);
    free(got_d2);
    printf("  --keep: sources and archive untouched, same bytes as --delete, "
           "kill -9, damage, torn tail\n");
}

/* A real process killed with SIGKILL at probe points, then recovered. */
static void test_sigkill_probes(void)
{
    struct { const char *cmd, *point; long n; int threads; } cases[] = {
        {"pack", "pushed", 1, 1}, {"pack", "pushed", 9, 1}, {"pack", "freed", 1, 1},
        {"pack", "freed", 50, 1}, {"pack", "pushed", 5, 4}, {"pack", "freed", 30, 4},
        {"unpack", "entry", 1, 1}, {"unpack", "entry", 60, 1},
        {"unpack", "applied", 3, 1}, {"unpack", "popped", 1, 1},
        {"unpack", "popped", 10, 4}, {"unpack", "applied", 5, 4},
    };
    int runs = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        for (int rec = 0; rec < 2; rec++) {
            char *src, *arc;
            char *work = fresh("kill", MiB, 7, &src, &arc);
            snap want = snapshot(src);
            char *env = fmt("SANDGLASS_CRASH=%s:%ld", cases[i].point, cases[i].n);
            char *t = fmt("%d", cases[i].threads);
            int is_pack = !strcmp(cases[i].cmd, "pack");
            if (!is_pack)
                CHECK(pack1(src, arc, 1, 1) == SG_OK, "pack");
            int rc = is_pack
                ? run(NULL, env, (const char *[]){"pack", src, "-o", arc, "-l", "1",
                                                  "-T", t, "-q", NULL})
                : run(NULL, env, (const char *[]){"unpack", arc, "-T", t, "-q", NULL});
            CHECK(rc == -SIGKILL, "%s should be killed at %s#%ld (rc %d)",
                  cases[i].cmd, cases[i].point, cases[i].n, rc);
            /* rec 0: finish what was started; rec 1: change of mind */
            int pack_next = is_pack ? rec == 0 : rec == 1;
            if (pack_next && exists(src))
                CHECK(run(NULL, NULL, (const char *[]){"pack", src, "-o", arc,
                                                       "-l", "1", "-q", NULL}) == 0,
                      "pack after kill");
            CHECK(run(NULL, NULL, (const char *[]){"unpack", arc, "-q", NULL}) == 0,
                  "unpack after kill");
            CHECK(same_as(&want, src), "kill -9 in %s at %s#%ld then %s",
                  cases[i].cmd, cases[i].point, cases[i].n,
                  pack_next ? "pack" : "unpack");
            snap_free(&want);
            rm_rf(work);
            free3(work, src, arc);
            free(env);
            free(t);
            runs++;
        }
    }
    printf("  kill -9 at probe points: %d scenarios ok\n", runs);
}

/* kill -9 at random moments, with real fsync, many times */
static void test_sigkill_random(int rounds)
{
    rng r = {2024};
    int runs = 0, killed = 0;
    char *work = sg_join(TMP, "rkill");
    for (int k = 0; k < rounds; k++) {
        rm_rf(work);
        mkdir_p(work);
        char *src = sg_join(work, "tree"), *arc = fmt("%s.sand", src);
        build_tree(src, MiB, 100 + (uint64_t)k, 150, 1, 1);
        snap want = snapshot(src);
        for (int step = 0; step < 4; step++) {
            int packing = rbelow(&r, 2);
            if (!exists(src) && !exists(arc))
                break;
            if (packing && !exists(src))
                packing = 0;
            if (!packing && !exists(arc))
                packing = 1;
            char t[8];
            snprintf(t, sizeof t, "%d", 1 + (int)rbelow(&r, 4));
            const char *pa[] = {"pack", src, "-o", arc, "-l", "1", "-T", t, "-q",
                                "--delete", NULL};
            const char *ua[] = {"unpack", arc, "-T", t, "-q", "--delete", NULL};
            const char *const *args = packing ? pa : ua;
            const char *argv[16];
            int n = 0;
            argv[n++] = BIN;
            for (; *args; args++)
                argv[n++] = *args;
            argv[n] = NULL;
            pid_t pid;
            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            char *log = sg_join(TMP, "rkill.log");
            posix_spawn_file_actions_addopen(&fa, 1, log, O_WRONLY | O_CREAT | O_TRUNC,
                                             0644);
            posix_spawn_file_actions_adddup2(&fa, 1, 2);
            CHECK(posix_spawn(&pid, BIN, &fa, NULL, (char *const *)argv, environ) == 0,
                  "spawn");
            posix_spawn_file_actions_destroy(&fa);
            usleep((useconds_t)(1000 + rbelow(&r, 120000)));
            kill(pid, SIGKILL);
            int st;
            waitpid(pid, &st, 0);
            killed += WIFSIGNALED(st);
            if (!WIFSIGNALED(st) && WEXITSTATUS(st) != 0) {
                size_t ln;
                uint8_t *msg = slurp(log, &ln);
                fprintf(stderr, "  %s -T %s after %d kill(s) in round %d said: %.*s",
                        packing ? "pack" : "unpack", t, killed, k, (int)ln,
                        msg ? (char *)msg : "");
                free(msg);
            }
            free(log);
            CHECK(WIFSIGNALED(st) || WEXITSTATUS(st) == 0, "run failed (%d)",
                  WEXITSTATUS(st));
        }
        if (exists(src) && exists(arc) && rbelow(&r, 2))
            CHECK(run(NULL, NULL, (const char *[]){"pack", src, "-o", arc, "-l", "1",
                                                   "-q", NULL}) == 0, "finish pack");
        if (exists(arc))
            CHECK(run(NULL, NULL, (const char *[]){"unpack", arc, "-q", NULL}) == 0,
                  "finish unpack");
        CHECK(same_as(&want, src), "random kill -9 round %d", k);
        snap_free(&want);
        free(src);
        free(arc);
        runs++;
    }
    rm_rf(work);
    free(work);
    printf("  kill -9 at random moments (real fsync): %d rounds, %d kills, all "
           "recovered\n", runs, killed);
}

/* ======================================================================== */
/* locks                                                                    */
/* ======================================================================== */

static pid_t hold_lock(const char *path, int exclusive, int pipefd[2])
{
    if (pipe(pipefd))
        abort();
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(path, O_RDONLY);
        flock(fd, exclusive ? LOCK_EX : LOCK_SH);
        if (write(pipefd[1], "L", 1) != 1)
            _exit(1);
        pause();
        _exit(0);
    }
    char c;
    if (read(pipefd[0], &c, 1) != 1)
        abort();
    return pid;
}

static void test_locks(void)
{
    char *src, *arc;
    char *work = fresh("lock", MiB, 7, &src, &arc);
    snap want = snapshot(src);
    CHECK(pack1(src, arc, 1, 0) == SG_OK, "pack");
    sg_archive holder;
    CHECK(sg_ar_open(&holder, arc, 0, 0, SG_LOCK_EX) == SG_OK, "lock");
    uint64_t b, raw, sz;
    sg_entries es;
    CHECK(unpack1(arc, 0, 0, NULL) == SG_ELOCKED, "unpack ignored lock");
    CHECK(sg_list(arc, &es) == SG_ELOCKED, "list ignored lock");
    CHECK(sg_test(arc, &b, &raw, &sz) == SG_ELOCKED, "test ignored lock");
    sg_ar_close(&holder);
    CHECK(sg_ar_open(&holder, arc, 0, 0, SG_LOCK_SH) == SG_OK, "shared");
    CHECK(sg_list(arc, &es) == SG_OK, "readers may share");
    sg_entries_free(&es);
    CHECK(unpack1(arc, 0, 0, NULL) == SG_ELOCKED, "unpack while being read");
    sg_ar_close(&holder);
    int pf[2];
    pid_t child = hold_lock(arc, 1, pf);
    CHECK(unpack1(arc, 0, 0, NULL) == SG_ELOCKED, "other process's lock ignored");
    CHECK(run(NULL, NULL, (const char *[]){"unpack", arc, "-q", NULL}) == 4,
          "binary: locked exit code");
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    close(pf[0]);
    close(pf[1]);
    CHECK(unpack1(arc, 0, 0, NULL) == SG_OK, "killed holder: lock gone: %s",
          sg_errmsg());
    CHECK(same_as(&want, src), "after lock tests");
    /* two packs of the same folder */
    child = hold_lock(src, 1, pf);
    char *other = sg_join(work, "other.sand");
    CHECK(pack1(src, other, 1, 0) == SG_ELOCKED, "second pack of folder not refused");
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    close(pf[0]);
    close(pf[1]);
    CHECK(exists(src) && same_as(&want, src), "refused pack touched the folder");
    CHECK(!exists(other), "refused pack left an archive behind");
    snap_free(&want);
    rm_rf(work);
    free3(work, src, arc);
    free(other);
    printf("  locks: writers exclusive, readers shared, freed when a process dies; "
           "same folder cannot be packed twice\n");
}

/* ======================================================================== */
/* peak disk use                                                            */
/* ======================================================================== */

typedef struct {
    const char *a, *b;
    uint64_t peak[2];
} peak_ctx;

static uint64_t used_walk(const char *p, ino_t *seen, size_t *ns)
{
    struct stat st;
    if (lstat(p, &st) != 0)
        return 0;
    if (S_ISREG(st.st_mode)) {
        if (st.st_nlink > 1) {
            for (size_t i = 0; i < *ns; i++)
                if (seen[i] == st.st_ino)
                    return 0;
            if (*ns < 4096)
                seen[(*ns)++] = st.st_ino;
        }
        return (uint64_t)st.st_size;
    }
    if (!S_ISDIR(st.st_mode))
        return 0;
    DIR *d = opendir(p);
    if (!d)
        return 0;
    uint64_t t = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char *c = sg_join(p, de->d_name);
        t += used_walk(c, seen, ns);
        free(c);
    }
    closedir(d);
    return t;
}

static uint64_t used(const char *a, const char *b)
{
    static ino_t seen[4096];
    size_t ns = 0;
    return used_walk(a, seen, &ns) + (b ? used_walk(b, seen, &ns) : 0);
}

static void peak_cb(const char *name, void *ctx)
{
    peak_ctx *p = ctx;
    int ph = !strcmp(name, "applied") ? 1 : !strcmp(name, "pushed") ? 0 : -1;
    if (ph < 0)
        return;
    uint64_t u = used(p->a, p->b);
    if (u > p->peak[ph])
        p->peak[ph] = u;
}

static void test_peak(int level, uint64_t total_mb, int threads, int worst)
{
    uint64_t block = SG_LEVELS[level].block;
    char *work = fmt("%s/peak%d", TMP, level);
    rm_rf(work);
    mkdir_p(work);
    char *src = sg_join(work, "data"), *arc = fmt("%s.sand", src);
    mkdir_p(src);
    rng r = {(uint64_t)level * 31 + (uint64_t)worst};
    int nfiles = 0;
    if (worst) {
        for (int i = 0; i < 6; i++) {
            uint8_t *d = gen(&r, 8 * MiB + 333, 0);
            char *p = sg_join(src, "a-encrypted.bin");
            int fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (write(fd, d, 8 * MiB + 333) < 0)
                abort();
            close(fd);
            free(p);
            free(d);
        }
        for (int i = 0; i < 300; i++) {
            static const size_t s[] = {2000, 60000, 300000};
            size_t n = s[rbelow(&r, 3)];
            char name[32];
            snprintf(name, sizeof name, "z%03d.jpg", i);
            uint8_t *d = gen(&r, n, 0);
            put(src, name, d, n, 0644);
            free(d);
        }
        nfiles = 301;
    } else {
        uint64_t big = total_mb * MiB * 3 / 4;
        struct { const char *name; double frac; int text; } f[] = {
            {"video.bin", 0.45, 0}, {"database.sql", 0.35, 1}, {"mixed.dat", 0.20, 1}};
        for (int i = 0; i < 3; i++) {
            char *p = sg_join(src, f[i].name);
            int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            uint64_t left = (uint64_t)((double)big * f[i].frac);
            while (left) {
                size_t n = left < 8 * MiB ? left : 8 * MiB;
                uint8_t *d = gen(&r, n, f[i].text);
                if (write(fd, d, n) < 0)
                    abort();
                free(d);
                left -= n;
            }
            close(fd);
            free(p);
        }
        uint64_t left = total_mb * MiB - big;
        for (int i = 0; left; i++) {
            static const size_t s[] = {300, 4000, 30000, 250000};
            size_t n = s[rbelow(&r, 4)];
            if (n > left)
                n = left;
            char rel[64];
            snprintf(rel, sizeof rel, "docs/set%02d/doc%05d.txt", i % 23, i);
            uint8_t *d = gen(&r, n, i % 3 != 0);
            put(src, rel, d, n, 0644);
            free(d);
            left -= n;
            nfiles = i + 4;
        }
    }
    sync();
    snap want = snapshot(src);
    uint64_t base = used(src, NULL);
    peak_ctx pc = {.a = src, .b = arc};
    sg_testhook_observe(peak_cb, &pc);
    double t = now();
    sg_pack_opts o = popts(level, threads);
    o.sync = 1;
    sg_pack_result pr;
    const char *s = src;
    int rc = sg_pack(&s, 1, arc, &o, &pr);
    double tp = now() - t;
    t = now();
    sg_unpack_opts uo = {.sync = 1, .threads = threads < 4 ? threads : 4};
    sg_unpack_result ur;
    int urc = rc ? rc : sg_unpack(arc, &uo, &ur);
    if (!rc)
        sg_unpack_result_free(&ur);
    double tu = now() - t;
    sg_testhook_reset();
    CHECK(rc == SG_OK && urc == SG_OK, "peak run failed: %s", sg_errmsg());
    CHECK(same_as(&want, src), "peak test level %d", level);
    printf("  %slevel %d, %d thread(s): %d files, %.1f MiB -> %.1f MiB (pack %.1fs, "
           "unpack %.1fs)\n", worst ? "worst case, " : "", level, threads, nfiles,
           (double)base / MiB, (double)pr.archive / MiB, tp, tu);
    for (int ph = 0; ph < 2; ph++) {
        double over = ((double)pc.peak[ph] - (double)base) / MiB;
        printf("    %-6s peak above original: %+.2f MiB (allowed: %llu MiB)\n",
               ph ? "unpack" : "pack", over, (unsigned long long)(block / MiB));
        CHECK(pc.peak[ph] <= base + block + 64 * 1024,
              "%s used more than one block of extra space",
              ph ? "unpack" : "pack");
    }
    snap_free(&want);
    rm_rf(work);
    free3(work, src, arc);
}

/* ======================================================================== */

int main(int argc, char **argv)
{
    int full = argc > 1 && !strcmp(argv[1], "full");
    int rkill_only = argc > 1 && !strcmp(argv[1], "rkill");
    const char *bin = argc > 2 ? argv[2] : "./sandglass-test";
    if (!realpath(bin, BIN)) {
        fprintf(stderr, "binary not found: %s (make sandglass-test)\n", bin);
        return 2;
    }
    const char *base = getenv("SG_TMP") ? getenv("SG_TMP") : "/tmp";
    char tmpl[PATH_MAX];
    snprintf(tmpl, sizeof tmpl, "%s/sgtest-XXXXXX", base);
    if (!mkdtemp(tmpl) || !realpath(tmpl, TMP)) {
        perror("mkdtemp");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);       /* keep FAIL lines in order */
    double t0 = now();
    if (rkill_only) {                       /* tests/run rkill BIN [ROUNDS] */
        test_sigkill_random(argc > 3 ? atoi(argv[3]) : 100);
        rm_rf(TMP);
        printf("%s\n", failures ? "FAILED" : "ok");
        return failures ? 1 : 0;
    }
    struct { const char *name; void (*fn)(void); } quick[] = {
        {"unit", test_manifest}, {NULL, test_codecs}, {NULL, test_path_safety},
        {NULL, test_partial_signature},
        {NULL, test_fuzz_archive},
        {"round trips", test_roundtrip_levels}, {NULL, test_single_file_and_append},
        {NULL, test_cli}, {NULL, test_register}, {NULL, test_keep},
        {"permissions", test_permissions},
        {"damage", test_damage_is_detected}, {NULL, test_skip_damaged},
        {"extract", test_extract},
        {"threads", test_threads}, {NULL, test_unpack_threads_damage},
        {"locks", test_locks},
    };
    for (size_t i = 0; i < sizeof quick / sizeof *quick; i++) {
        if (quick[i].name)
            printf("%s\n", quick[i].name);
        fflush(stdout);
        quick[i].fn();
    }
    printf("crashes\n");
    crash_matrix("1 thread", 1, full ? 14 : 8, 1);
    crash_matrix("3 threads", 3, full ? 8 : 4, 0);
    test_sigkill_probes();
    test_sigkill_random(full ? 40 : 10);
    if (full) {
        printf("peak disk use\n");
        test_peak(3, 0, 1, 1);
        test_peak(3, 160, 1, 0);
        test_peak(5, 240, 1, 0);
        test_peak(5, 240, 6, 0);
    }
    rm_rf(TMP);
    printf("%s (%.0fs)\n", failures ? "FAILED" : "ALL TESTS PASSED", now() - t0);
    if (failures)
        printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
