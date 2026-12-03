/* Errors, buffers, entries, system helpers, crash hooks. */
#define _GNU_SOURCE
#include "sg.h"

/* ---- errors ------------------------------------------------------------ */

static _Thread_local char errmsg[1024];

const char *sg_errmsg(void) { return errmsg; }

int sg_fail(int code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(errmsg, sizeof errmsg, fmt, ap);
    va_end(ap);
    return code;
}

int sg_fail_errno(const char *what, const char *path)
{
    int e = errno;
    char *shown = path ? sg_show(path) : NULL;
    if (shown)
        snprintf(errmsg, sizeof errmsg, "%s: %s: %s", what, strerror(e), shown);
    else
        snprintf(errmsg, sizeof errmsg, "%s: %s", what, strerror(e));
    free(shown);
    errno = e;
    return e == ENOMEM ? SG_ENOMEM : SG_EIO;
}

/* ---- buffers ----------------------------------------------------------- */

int sg_buf_reserve(sg_buf *b, size_t extra)
{
    if (b->n + extra <= b->cap)
        return SG_OK;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->n + extra)
        cap *= 2;
    uint8_t *p = realloc(b->p, cap);
    if (!p)
        return sg_fail(SG_ENOMEM, "out of memory");
    b->p = p;
    b->cap = cap;
    return SG_OK;
}

int sg_buf_put(sg_buf *b, const void *data, size_t n)
{
    int rc = sg_buf_reserve(b, n);
    if (rc)
        return rc;
    if (n)
        memcpy(b->p + b->n, data, n);
    b->n += n;
    return SG_OK;
}

void sg_buf_free(sg_buf *b)
{
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

/* ---- entries ----------------------------------------------------------- */

void sg_entry_free(sg_entry *e)
{
    free(e->path);
    free(e->target);
    e->path = e->target = NULL;
}

int sg_entries_add(sg_entries *es, const sg_entry *e)
{
    if (es->n == es->cap) {
        size_t cap = es->cap ? es->cap * 2 : 16;
        sg_entry *v = realloc(es->v, cap * sizeof *v);
        if (!v)
            return sg_fail(SG_ENOMEM, "out of memory");
        es->v = v;
        es->cap = cap;
    }
    sg_entry c = *e;
    c.path = malloc(e->plen + 1);
    if (!c.path)
        return sg_fail(SG_ENOMEM, "out of memory");
    memcpy(c.path, e->path, e->plen);
    c.path[e->plen] = 0;
    c.target = NULL;
    if (e->kind == 'L') {
        c.target = malloc(e->size + 1);
        if (!c.target) {
            free(c.path);
            return sg_fail(SG_ENOMEM, "out of memory");
        }
        memcpy(c.target, e->target, e->size);
        c.target[e->size] = 0;
    }
    es->v[es->n++] = c;
    return SG_OK;
}

void sg_entries_free(sg_entries *es)
{
    for (size_t i = 0; i < es->n; i++)
        sg_entry_free(&es->v[i]);
    free(es->v);
    es->v = NULL;
    es->n = es->cap = 0;
}

/* ---- I/O --------------------------------------------------------------- */

int sg_read_at(int fd, uint64_t pos, void *buf, size_t n, size_t *got)
{
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, (char *)buf + done, n - done, (off_t)(pos + done));
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return sg_fail_errno("read", NULL);
        }
        if (r == 0)
            break;
        done += (size_t)r;
    }
    if (got)
        *got = done;
    return SG_OK;
}

int sg_write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return sg_fail_errno("write", NULL);
        }
        p += w;
        n -= (size_t)w;
    }
    return SG_OK;
}

/* fsync that reaches the platter.  On macOS plain fsync() only hands the
 * data to the drive, whose cache may still lose it; F_FULLFSYNC flushes it. */
int sg_fsync_full(int fd)
{
#ifdef F_FULLFSYNC
    if (fcntl(fd, F_FULLFSYNC) == 0)
        return SG_OK;
#endif
    if (fsync(fd) != 0)
        return sg_fail_errno("fsync", NULL);
    return SG_OK;
}

void sg_fsync_dir(const char *path, int full)
{
#ifdef _WIN32
    /* NTFS journals folder changes itself; a folder handle cannot be
     * flushed without write access */
    (void)path;
    (void)full;
    return;
#endif
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    if (full)
        sg_fsync_full(fd);
    else
        fsync(fd);
    close(fd);
}

/* Advisory lock, released by the system when the process ends: a crash
 * never leaves a stale lock, and there is no lock file. */
int sg_lock(int fd, int exclusive, const char *what)
{
    if (flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0)
        return SG_OK;
    if (errno == EWOULDBLOCK) {
        char *s = sg_show(what);
        int rc = sg_fail(SG_ELOCKED, "%s is in use by another sandglass run; "
                         "wait for it to finish", s ? s : what);
        free(s);
        return rc;
    }
    return SG_OK;              /* filesystem without locks (some NFS) */
}

/* ---- strings and paths ------------------------------------------------- */

char *sg_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

char *sg_join(const char *a, const char *b)
{
    size_t na = strlen(a), nb = strlen(b);
    int slash = na && a[na - 1] != '/';
    char *d = malloc(na + slash + nb + 1);
    if (!d)
        return NULL;
    memcpy(d, a, na);
    if (slash)
        d[na] = '/';
    memcpy(d + na + slash, b, nb + 1);
    return d;
}

const char *sg_basename_ptr(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

char *sg_dirname(const char *p)
{
    const char *s = strrchr(p, '/');
    if (!s)
        return sg_strdup(".");
    if (s == p)
        return sg_strdup("/");
    size_t n = (size_t)(s - p);
    char *d = malloc(n + 1);
    if (!d)
        return NULL;
    memcpy(d, p, n);
    d[n] = 0;
    return d;
}

/* Like Python's os.path.abspath: absolute, normalised, symlinks NOT
 * resolved. */
char *sg_abspath(const char *p)
{
#ifdef _WIN32
    return sg_w_fullpath(p);
#endif
    char *full;
    if (p[0] == '/') {
        full = sg_strdup(p);
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd))
            return NULL;
        full = sg_join(cwd, p);
    }
    if (!full)
        return NULL;
    /* normalise in place: split on '/', handle "." and ".." */
    size_t n = strlen(full);
    char *out = malloc(n + 2);
    if (!out) {
        free(full);
        return NULL;
    }
    size_t o = 0;
    char *save = NULL;
    for (char *tok = strtok_r(full, "/", &save); tok;
         tok = strtok_r(NULL, "/", &save)) {
        if (strcmp(tok, ".") == 0)
            continue;
        if (strcmp(tok, "..") == 0) {
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
            continue;
        }
        out[o++] = '/';
        size_t t = strlen(tok);
        memcpy(out + o, tok, t);
        o += t;
    }
    if (o == 0)
        out[o++] = '/';
    out[o] = 0;
    free(full);
    return out;
}

/* Printable copy: invalid UTF-8 bytes become U+FFFD, as Python's
 * decode("utf-8", "replace") does (simplified: per invalid byte). */
char *sg_show(const char *p)
{
    size_t n = strlen(p);
    char *d = malloc(n * 3 + 1);
    if (!d)
        return NULL;
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)p;
    for (size_t i = 0; i < n;) {
        unsigned c = s[i];
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3
                   : (c >> 3) == 30 ? 4 : 0;
        int ok = len && i + len <= n;
        for (size_t k = 1; ok && k < len; k++)
            ok = (s[i + k] & 0xC0) == 0x80;
        if (ok) {
            memcpy(d + o, s + i, len);
            o += len;
            i += len;
        } else {
            memcpy(d + o, "\xEF\xBF\xBD", 3);
            o += 3;
            i++;
        }
    }
    d[o] = 0;
    return d;
}

void sg_human(uint64_t n, char *out, size_t outn)
{
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    if (n < 1024) {
        snprintf(out, outn, "%llu B", (unsigned long long)n);
        return;
    }
    double v = (double)n;
    int u = 0;
    while (v >= 1024 && u < 4) {
        v /= 1024;
        u++;
    }
    snprintf(out, outn, "%.1f %s", v, units[u]);
}

long sg_cpus(void)
{
#ifdef _WIN32
    long n = sg_w_cpus();
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return n < 1 ? 1 : n;
}

/* ---- crash hooks ------------------------------------------------------- */
/*
 * In-process (unit tests): sg_testhook_crash_at(name, n) makes the n-th
 * sg_probe(name) return SG_ECRASH, which unwinds like an error.
 *
 * Built with -DSG_TESTHOOKS, the binary also reads, once:
 *   SANDGLASS_CRASH=name:n      the n-th probe `name` kills the process
 *                               with SIGKILL (as `kill -9` would)
 *   SANDGLASS_PROBE_LOG=file    counts of each probe, written at exit
 *   SANDGLASS_PEAK=file:p1:p2   at "pushed"/"applied", measure the bytes of
 *                               regular files under p1, p2 (peak written
 *                               to file at exit)
 */

static _Thread_local const char *hook_name;
static _Thread_local long hook_n, hook_seen;
static _Thread_local void (*hook_fn)(const char *name, void *ctx);
static _Thread_local void *hook_ctx;

void sg_testhook_crash_at(const char *name, long n)
{
    hook_name = name;
    hook_n = n;
    hook_seen = 0;
}

void sg_testhook_reset(void)
{
    hook_name = NULL;
    hook_fn = NULL;
}

void sg_testhook_observe(void (*fn)(const char *name, void *ctx), void *ctx)
{
    hook_fn = fn;
    hook_ctx = ctx;
}

#ifdef SG_TESTHOOKS

#define NPROBES 6
static const char *probe_names[NPROBES] = {"pushed", "freed", "entry",
                                           "applied", "popped", "salvaged"};
static long probe_counts[NPROBES];
static int env_read;
static char env_crash[64];
static long env_crash_n, env_crash_seen;
static char *env_log;
static char *env_peak_file;
static char *env_peak_paths[8];
static int env_npeak;
static uint64_t peak_size[2];   /* [0] pack, [1] unpack */

static void write_log(void)
{
    if (env_log) {
        FILE *f = fopen(env_log, "w");
        if (f) {
            for (int i = 0; i < NPROBES; i++)
                fprintf(f, "%s %ld\n", probe_names[i], probe_counts[i]);
            fclose(f);
        }
    }
    if (env_peak_file) {
        FILE *f = fopen(env_peak_file, "w");
        if (f) {
            fprintf(f, "%llu %llu\n", (unsigned long long)peak_size[0],
                    (unsigned long long)peak_size[1]);
            fclose(f);
        }
    }
}

typedef struct { dev_t dev; ino_t ino; } seen_t;

static uint64_t walk_size(const char *p, seen_t **seen, size_t *nseen,
                          size_t *cap)
{
    struct stat st;
    if (lstat(p, &st) != 0)
        return 0;
    if (S_ISREG(st.st_mode)) {
        for (size_t i = 0; i < *nseen; i++)
            if ((*seen)[i].dev == st.st_dev && (*seen)[i].ino == st.st_ino)
                return 0;
        if (*nseen == *cap) {
            *cap = *cap ? *cap * 2 : 256;
            *seen = realloc(*seen, *cap * sizeof **seen);
        }
        (*seen)[(*nseen)++] = (seen_t){st.st_dev, st.st_ino};
        return (uint64_t)st.st_size;
    }
    if (!S_ISDIR(st.st_mode))
        return 0;
    DIR *d = opendir(p);
    if (!d)
        return 0;
    uint64_t total = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char *c = sg_join(p, de->d_name);
        total += walk_size(c, seen, nseen, cap);
        free(c);
    }
    closedir(d);
    return total;
}

static void read_env(void)
{
    env_read = 1;
    const char *c = getenv("SANDGLASS_CRASH");
    if (c) {
        const char *colon = strrchr(c, ':');
        if (colon && (size_t)(colon - c) < sizeof env_crash) {
            memcpy(env_crash, c, (size_t)(colon - c));
            env_crash_n = atol(colon + 1);
        }
    }
    const char *l = getenv("SANDGLASS_PROBE_LOG");
    if (l)
        env_log = sg_strdup(l);
    const char *pk = getenv("SANDGLASS_PEAK");
    if (pk) {
        char *s = sg_strdup(pk), *save = NULL;
        env_peak_file = strtok_r(s, ":", &save);
        char *t;
        while (env_npeak < 8 && (t = strtok_r(NULL, ":", &save)))
            env_peak_paths[env_npeak++] = t;
    }
    if (env_log || env_peak_file)
        atexit(write_log);
}
#endif

int sg_probe(const char *name)
{
#ifdef SG_TESTHOOKS
    if (!env_read)
        read_env();
    for (int i = 0; i < NPROBES; i++)
        if (!strcmp(name, probe_names[i]))
            probe_counts[i]++;
    if (env_npeak && (!strcmp(name, "pushed") || !strcmp(name, "applied"))) {
        seen_t *seen = NULL;
        size_t nseen = 0, cap = 0;
        uint64_t s = 0;
        for (int i = 0; i < env_npeak; i++)
            s += walk_size(env_peak_paths[i], &seen, &nseen, &cap);
        free(seen);
        int ph = !strcmp(name, "applied");
        if (s > peak_size[ph])
            peak_size[ph] = s;
    }
    if (env_crash[0] && !strcmp(name, env_crash) &&
        ++env_crash_seen == env_crash_n) {
        write_log();
#ifdef _WIN32
        sg_w_kill_self();
#else
        kill(getpid(), SIGKILL);
#endif
    }
#endif
    if (hook_fn)
        hook_fn(name, hook_ctx);
    if (hook_name && !strcmp(name, hook_name) && ++hook_seen == hook_n)
        return sg_fail(SG_ECRASH, "simulated crash at %s #%ld", name, hook_n);
    return SG_OK;
}
